#include "addons/ui/UiSystem.hpp"

#include "addons/ui/UiEdit.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/HierarchyState.hpp"

#include <algorithm>
#include <bit>
#include <fstream>
#include <iterator>

namespace engine::addons::ui {

void UiSystem::SetAssetRoot(const std::filesystem::path& root)
{
    m_fonts.SetAssetRoot(root);
    m_images.SetAssetRoot(root);
    if (root == m_root)
        return;
    m_root = root;
    m_files.clear();
    ResetValues();
}

std::filesystem::path UiSystem::PathOf(const std::string& layoutPath) const
{
    const std::filesystem::path path = PathFromUtf8(layoutPath);
    return path.is_relative() ? m_root / path : path;
}

bool UiSystem::LoadLayout(const std::string& layoutPath, UiLayout& out, std::string& error) const
{
    std::ifstream stream(PathOf(layoutPath), std::ios::binary);
    if (!stream)
    {
        error = "file not found";
        return false;
    }
    const std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    return ParseUiLayout(text, out, error);
}

void UiSystem::Refresh(const std::string& layoutPath, File& file)
{
    std::error_code ec;
    std::filesystem::file_time_type written = std::filesystem::last_write_time(PathOf(layoutPath), ec);
    if (ec)
        written = {};
    if (file.read && written == file.written)
        return;
    file.read = true;
    file.written = written;
    UiLayout layout;
    std::string error;
    if (LoadLayout(layoutPath, layout, error))
    {
        file.layout = std::move(layout);
        (void)MakeUiNamesUnique(file.layout);   // paths must lead to one element
        file.usable = true;
        file.version = ++m_versions;
    }
    else
        // A layout that worked before stays on screen (the file may be half written).
        Debug::LogWarning("UI: layout '%s' is not usable: %s", layoutPath.c_str(), error.c_str());
}

UiSystem::File& UiSystem::FileOf(const std::string& layoutPath, bool check)
{
    auto& slot = m_files[layoutPath];
    if (!slot)
        slot = std::make_unique<File>();
    if (check || !slot->read)
        Refresh(layoutPath, *slot);
    return *slot;
}

UiSystem::Instance* UiSystem::InstanceOf(EntityID entity, const std::string& layoutPath, bool check)
{
    const File& file = FileOf(layoutPath, check);
    if (!file.usable)
        return nullptr;
    auto& slot = m_instances[entity.value];
    if (!slot)
        slot = std::make_unique<Instance>();
    if (slot->path != layoutPath || slot->fileVersion != file.version)
    {
        slot->solved = {};   // its boxes point into the old layout
        slot->path = layoutPath;
        slot->fileVersion = file.version;
        slot->layout = file.layout;
        slot->version = ++m_versions;
        slot->solve = true;
    }
    return slot.get();
}

UiElement* UiSystem::Element(ecs::World& world, EntityID entity, std::string_view nameOrPath)
{
    const std::string name(nameOrPath);
    const auto* component = world.IsAlive(entity) ? world.Get<UiLayoutComponent>(entity) : nullptr;
    if (!component || component->layoutPath.empty())
    {
        WarnOnce("UI: a script asks for '" + name + "', but its object has no UI layout");
        return nullptr;
    }
    Instance* instance = InstanceOf(entity, component->layoutPath, false);
    if (!instance)
        return nullptr;   // the unusable file was reported
    UiElement* element = FindUiElement(instance->layout, ResolveUiPath(instance->layout, name));
    if (!element)
        WarnOnce("UI: '" + component->layoutPath + "' has no element '" + name +
                 "', or several with that name (then use the path, e.g. Health/Bar)");
    return element;
}

void UiSystem::Changed(EntityID entity)
{
    if (const auto it = m_instances.find(entity.value); it != m_instances.end())
    {
        it->second->version = ++m_versions;
        it->second->solve = true;
    }
}

void UiSystem::WarnOnce(std::string message)
{
    const auto [it, isNew] = m_warned.insert(std::move(message));
    if (isNew)
        Debug::LogWarning("%s", it->c_str());
}

void UiSystem::ResetValues()
{
    m_frame.layouts.clear();
    m_menu = {};
    m_instances.clear();
    m_warned.clear();
    m_chosenEntity = NULL_ENTITY;
    m_chosenPath.clear();
    m_chosenPressed = false;
}

void UiSystem::SetChosenButton(EntityID entity, std::string path, bool pressed)
{
    m_chosenEntity = entity;
    m_chosenPath = std::move(path);
    m_chosenPressed = pressed;
}

void UiSystem::ApplyButtonStates(EntityID entity, Instance& instance)
{
    const UiElement* chosen = entity == m_chosenEntity && !m_chosenPath.empty() ? FindUiElement(instance.layout, m_chosenPath) : nullptr;
    for (UiBox& box : instance.solved.boxes)
    {
        if (box.element->type != UiElementType::Button)
            continue;
        const UiButtonState state = !box.element->button.enabled ? UiButtonState::Disabled
                                  : box.element != chosen        ? UiButtonState::Normal
                                  : m_chosenPressed              ? UiButtonState::Pressed : UiButtonState::Hover;
        if (box.state == state)
            continue;
        box.state = state;
        instance.version = ++m_versions;   // another picture, same places
    }
}

const UiFrame& UiSystem::Update(ecs::World& world, uint32_t width, uint32_t height)
{
    struct Shown { const UiLayoutComponent* component; EntityID entity; };
    std::vector<Shown> shown;
    m_frame.present = false;
    world.View<UiLayoutComponent>([&](EntityID entity, UiLayoutComponent& component) {
        m_frame.present = true;
        if (component.visible && !component.layoutPath.empty() && IsEntityActiveInHierarchy(world, entity))
            shown.push_back({&component, entity});
    });
    std::sort(shown.begin(), shown.end(), [](const Shown& a, const Shown& b) {
        return a.component->order != b.component->order ? a.component->order < b.component->order
                                                        : a.entity.value < b.entity.value;
    });
    // Values of hidden layouts are kept, those of removed ones not.
    std::erase_if(m_instances, [&](const auto& entry) {
        const EntityID entity(entry.first);
        return !world.IsAlive(entity) || !world.Has<UiLayoutComponent>(entity);
    });

    m_frame.layouts.clear();
    m_frame.width = width;
    m_frame.height = height;
    m_menu = {};
    std::vector<uint64_t> now;
    if (!shown.empty() && width > 0u && height > 0u)
    {
        const auto time = std::chrono::steady_clock::now();
        const bool check = time >= m_nextCheck;
        if (check)
        {
            m_nextCheck = time + std::chrono::milliseconds(500);
            m_fonts.RetryMissing();
            m_images.Refresh();
        }
        const UiScreen screen = Screen(width, height);
        for (const Shown& item : shown)
        {
            Instance* instance = InstanceOf(item.entity, item.component->layoutPath, check);
            if (!instance)
                continue;
            if (instance->solve || instance->solvedScreen != screen || instance->solvedAssets != AssetGeneration())
            {
                instance->solved = SolveUiLayout(instance->layout, screen, m_fonts, &m_images);
                instance->solve = false;
                instance->solvedScreen = screen;
                instance->solvedAssets = AssetGeneration();
            }
            ApplyButtonStates(item.entity, *instance);
            m_frame.layouts.push_back(&instance->solved);
            now.push_back(instance->version);
            if (item.component->menu)
                m_menu = {item.entity, &instance->layout, &instance->solved};
        }
        now.push_back((static_cast<uint64_t>(width) << 32u) | height);
        now.push_back((static_cast<uint64_t>(std::bit_cast<uint32_t>(m_referenceWidth)) << 32u) |
                      std::bit_cast<uint32_t>(m_referenceHeight));
        now.push_back(AssetGeneration());
    }
    if (now != m_shown)
    {
        m_shown = std::move(now);
        ++m_frame.revision;
    }
    return m_frame;
}

} // namespace engine::addons::ui
