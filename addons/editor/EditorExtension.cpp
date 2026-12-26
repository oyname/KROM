// =============================================================================
// KROM Engine - addons/editor/EditorExtension.cpp
// =============================================================================
#include "addons/editor/EditorExtension.hpp"

#include "core/Debug.hpp"

#include <algorithm>
#include <cstring>

namespace engine::renderer::addons::editor {

namespace {

std::vector<std::unique_ptr<IEditorExtension>>& Extensions()
{
    static std::vector<std::unique_ptr<IEditorExtension>> extensions;
    return extensions;
}

} // namespace

void RegisterEditorExtension(std::unique_ptr<IEditorExtension> extension)
{
    if (!extension)
        return;
    auto& extensions = Extensions();
    const char* name = extension->Name();
    const bool known = std::any_of(extensions.begin(), extensions.end(), [&](const auto& existing) {
        return std::strcmp(existing->Name(), name) == 0;
    });
    if (known)
    {
        Debug::LogWarning("Editor: extension '%s' is already registered", name);
        return;
    }
    extensions.push_back(std::move(extension));
}

std::span<const std::unique_ptr<IEditorExtension>> EditorExtensions()
{
    return Extensions();
}

void ClearEditorExtensions()
{
    Extensions().clear();
}

bool IsPlanar2DEntity(const EditorFrameContext& ctx, EntityID entity)
{
    for (const auto& extension : EditorExtensions())
        if (extension->IsPlanar2D(ctx, entity))
            return true;
    return false;
}

void RegisterEditorExtensionComponents(ecs::ComponentMetaRegistry& registry)
{
    for (const auto& extension : Extensions())
        extension->RegisterComponents(registry);
}

void RegisterEditorExtensionSerialization(serialization::SceneSerializer& serializer)
{
    for (const auto& extension : Extensions())
        extension->RegisterSerialization(serializer);
}

void RegisterEditorExtensionDeserialization(serialization::SceneDeserializer& deserializer)
{
    for (const auto& extension : Extensions())
        extension->RegisterDeserialization(deserializer);
}

} // namespace engine::renderer::addons::editor
