#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiLayoutComponent.hpp
// Shows a UI layout file (*.kui) while the entity is active. A scene can hold
// several (one entity per layout), and scenes can share the same file.
// =============================================================================
#include "ecs/ComponentMeta.hpp"

#include <cstdint>
#include <string>

namespace engine {

struct UiLayoutComponent
{
    std::string layoutPath;        // relative to the asset root, e.g. "UI/HUD.kui"
    bool        visible = true;
    int32_t     order = 0;         // higher is drawn later (on top)
    bool        menu = false;      // gets mouse, keys and gamepad instead of the game while it is shown

    bool operator==(const UiLayoutComponent&) const = default;
};

inline void RegisterUiComponents(ecs::ComponentMetaRegistry& registry)
{
    ecs::RegisterComponent<UiLayoutComponent>(registry, "UiLayoutComponent");
}

} // namespace engine
