#pragma once
#include "krom.h"

// Simulator-style helicopter flight. The rotor pushes along the helicopter's
// own up axis; tilting the helicopter tilts the thrust and makes it fly in
// that direction, like a real helicopter. Nothing flies by itself: forward
// flight needs the nose down, a climb needs more collective.
//
//   W / S  (Up / Down)      cyclic: nose down / nose up
//   A / D  (Left / Right)   cyclic: roll left / right
//   Q / E                   pedals: turn left / right
//   R / F, mouse wheel      collective: more / less thrust
//   H                       collective back to hover thrust
//
// The main rotor's torque turns the helicopter a little when the collective
// changes (counter it with the pedals). In forward flight the tail turns the
// nose into the wind. 'stability' levels the helicopter out when the cyclic is
// released (0 = no help, like a real helicopter without stability system).
//
// Needs a dynamic Rigidbody on the same entity (mass and gravity come from
// it); without one the script moves the entity itself.
// T switches between this simulator and HelicopterControl/HelicopterHover on
// the same entity (they get the event "HeliSimulator", value 1 = simulator
// flies, and pause meanwhile). Put it on the root object; nose direction in
// the model is noseAxis.
class HelicopterSimulator final : public engine::script::ComponentScript
{
public:
    // Direction the nose points in the model's own axes. apache15 looks along -X.
    engine::math::Vec3 noseAxis{ -1.f, 0.f, 0.f };

    // Rotor
    float gravity = 9.81f;              // must match the physics gravity (m/s^2)
    float maxLiftFactor = 2.0f;         // full collective = this many times the weight
    float collectivePerSecond = 0.35f;  // how fast R / F move the collective (0..1)
    float torqueYawDeg = 25.0f;         // turn per second from collective above hover

    // Controls (degrees per second at full input)
    float pitchRateDeg = 45.0f;
    float rollRateDeg = 60.0f;
    float yawRateDeg = 60.0f;
    float rateResponse = 3.0f;          // higher = reacts sooner (less inertia)
    float stability = 1.5f;             // self-levelling, 0 = off

    // Air
    float drag = 0.06f;                 // horizontal air drag (per second)
    float verticalDrag = 0.4f;          // vertical air drag (per second)
    float weathervane = 0.6f;           // how strongly the nose turns into the flight direction

    bool showHud = true;
    bool startInSimulator = false;      // false = starts with HelicopterControl, T switches

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
    void OnFixedUpdate(engine::script::IScriptContext& ctx) override;

private:
    [[nodiscard]] engine::math::Vec3 Nose() const;
    [[nodiscard]] engine::math::Vec3 Thrust(float mass) const;   // world force (N)
    [[nodiscard]] engine::math::Vec3 Drag(const engine::math::Vec3& velocity, float mass) const;
    void DrawHud(engine::script::IScriptContext& ctx, const engine::math::Vec3& velocity);
    void SetActive(engine::script::IScriptContext& ctx, bool on);

    bool active = false;

    engine::math::Quat attitude{};      // world rotation, owned by this script
    engine::math::Vec3 ownVelocity{};   // only without Rigidbody
    float collective = 0.5f;            // 0..1
    float pitchRate = 0.0f;             // deg/s, > 0 nose up
    float rollRate = 0.0f;              // deg/s, > 0 right side down
    float yawRate = 0.0f;               // deg/s, > 0 turn left
};
