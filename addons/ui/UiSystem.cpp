#include "addons/ui/UiSystem.hpp"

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
    if (root == m_root)
        return;
    m_root = root;
    m_frame.layouts.clear();
    m_files.clear();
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
        file.solved = {};   // its boxes point into the old layout
        file.layout = std::move(layout);
        file.usable = true;
        file.version = ++m_versions;
    }
    else
        // A layout that worked before stays on screen (the file may be half written).
        Debug::LogWarning("UI: layout '%s' is not usable: %s", layoutPath.c_str(), error.c_str());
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

    m_frame.layouts.clear();
    m_frame.width = width;
    m_frame.height = height;
    std::vector<uint64_t> now;
    if (!shown.empty() && width > 0u && height > 0u)
    {
        const auto time = std::chrono::steady_clock::now();
        const bool check = time >= m_nextCheck;
        if (check)
        {
            m_nextCheck = time + std::chrono::milliseconds(500);
            m_fonts.RetryMissing();
        }
        const UiScreen screen = Screen(width, height);
        for (const Shown& item : shown)
        {
            auto& slot = m_files[item.component->layoutPath];
            if (!slot)
                slot = std::make_unique<File>();
            File& file = *slot;
            if (check || !file.read)
                Refresh(item.component->layoutPath, file);
            if (!file.usable)
                continue;
            if (file.solvedVersion != file.version || file.solvedScreen != screen || file.solvedFonts != m_fonts.Generation())
            {
                file.solved = SolveUiLayout(file.layout, screen, m_fonts);
                file.solvedVersion = file.version;
                file.solvedScreen = screen;
                file.solvedFonts = m_fonts.Generation();
            }
            m_frame.layouts.push_back(&file.solved);
            now.push_back(file.version);
        }
        now.push_back((static_cast<uint64_t>(width) << 32u) | height);
        now.push_back((static_cast<uint64_t>(std::bit_cast<uint32_t>(m_referenceWidth)) << 32u) |
                      std::bit_cast<uint32_t>(m_referenceHeight));
        now.push_back(m_fonts.Generation());
    }
    if (now != m_shown)
    {
        m_shown = std::move(now);
        ++m_frame.revision;
    }
    return m_frame;
}

} // namespace engine::addons::ui
