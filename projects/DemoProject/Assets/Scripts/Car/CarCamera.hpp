#pragma once
#include "krom.h"

// Chase camera: stays behind and above the target, swings around with it
// with a short delay and always looks at it. The target's nose is its -Z axis.
class CarCamera final : public engine::script::ComponentScript
{
public:
    engine::EntityID target{};
    float distance = 6.0f;      // metres behind the target
    float height = 2.5f;        // metres above the target
    float lookHeight = 0.6f;    // aims this far above the target's origin
    float followSpeed = 5.0f;   // higher = camera sticks closer to its spot

    void OnStart(engine::script::IScriptContext& ctx) override;
    // Late: after the car moved this frame.
    void OnLateUpdate(engine::script::IScriptContext& ctx) override;

private:
    [[nodiscard]] engine::math::Vec3 WantedPosition(engine::script::IScriptContext& ctx);
};
