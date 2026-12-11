#pragma once
// =============================================================================
// KROM Engine - addons/script/IUiService.hpp
// Values of UI layouts for scripts. No dependency on the UI addon: the runtime
// provides an adapter. Without it ScriptServices::ui is null and the helpers of
// IScriptContext are neutral. `element` is a name or a path ("Health/Bar") in the
// layout at the entity; false if there is none or it has no such value.
// =============================================================================
#include "core/Math.hpp"
#include "core/Types.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace engine::script {

// Numbers use x only; switches are 0 or 1. Focus (set only) chooses a button or text field
// of the menu at the entity, also before it is shown.
enum class UiValue : uint8_t { Value, Visible, Enabled, Opacity, Offset, Size, Focus };
enum class UiString : uint8_t { Text, Image };

class IUiService
{
public:
    virtual ~IUiService() = default;

    virtual bool Set(EntityID entity, std::string_view element, UiValue kind, const math::Vec2& value) = 0;
    virtual bool Get(EntityID entity, std::string_view element, UiValue kind, math::Vec2& out) = 0;
    virtual bool SetString(EntityID entity, std::string_view element, UiString kind, std::string_view value) = 0;
    virtual bool GetString(EntityID entity, std::string_view element, UiString kind, std::string& out) = 0;
    // Corners: top left, top right, bottom left, bottom right; sRGB with alpha.
    virtual bool SetColors(EntityID entity, std::string_view element, const std::array<math::Vec4, 4>& corners) = 0;
    virtual bool GetColors(EntityID entity, std::string_view element, std::array<math::Vec4, 4>& corners) = 0;
    // The whole layout (its component).
    virtual bool SetShown(EntityID entity, bool shown) = 0;
    virtual bool IsShown(EntityID entity) = 0;
};

} // namespace engine::script
