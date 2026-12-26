#pragma once
#include "platform/IInput.hpp"
#include <span>

namespace engine::platform {

// Optional capability, independent of desktop input and script-module ABI.
// Coordinates use the same drawable pixels as IInput::MouseX/MouseY.
struct TouchPoint
{
    int id, x, y;
};

class ITouchInput
{
public:
    virtual ~ITouchInput() = default;
    virtual std::span<const TouchPoint> Contacts() const = 0;
};

// Valid until the next event pump. IDs remain stable until release/cancel.
inline std::span<const TouchPoint> ActiveTouches(const IInput* input)
{
    if (const auto* touch = dynamic_cast<const ITouchInput*>(input))
        return touch->Contacts();
    return {};
}

} // namespace engine::platform
