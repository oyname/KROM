#pragma once
#include "krom.h"

// Camera in the cockpit: sits at a fixed seat in the target's model and turns
// with it completely (pitch, roll and heading), like the pilot's head.
// Hold the right mouse button to look around; on release the view swings
// back to the front. Put it on the camera entity; the camera should not be a
// child of the helicopter.
// C switches between the cockpit and HelicopterCamera on the same entity
// (event "CockpitView", value 1 = cockpit; HelicopterCamera pauses meanwhile).
class CockpitCamera final : public engine::script::ComponentScript
{
public:
    engine::EntityID target{};
    bool startInCockpit = false;       // false = starts with the outside view, C switches
    // Seat in the target's model axes (before its scale). apache15: rear seat.
    engine::math::Vec3 seatOffset{ -0.32f, 0.52f, 0.f };
    // Direction the nose points in the model's own axes. apache15 looks along -X.
    engine::math::Vec3 noseAxis{ -1.f, 0.f, 0.f };
    float lookDownDeg = 4.0f;          // resting view slightly down to the instruments
    float mouseSensitivity = 0.15f;    // degrees per mouse pixel
    float maxLookYawDeg = 140.0f;
    float maxLookPitchDeg = 70.0f;
    float returnSpeed = 4.0f;          // how fast the view swings back to the front

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
    // Late: after physics, so it follows the helicopter's pose of this frame.
    void OnLateUpdate(engine::script::IScriptContext& ctx) override;

private:
    bool active = false;
    float lookYawDeg = 0.0f;           // > 0 left
    float lookPitchDeg = 0.0f;         // > 0 up
};
