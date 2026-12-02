#pragma once
#include "krom.h"

// Simple arcade car without wheels: W / Up = throttle, S / Down = brake
// (reverses slowly once stopped), Left / Right (or A / D) = steer,
// Space = handbrake for drifting. The car's nose is its -Z axis.
//
// With a dynamic RigidBodyComponent the physics moves the car, so it collides
// with and pushes other bodies; the script only sets the horizontal velocity
// in OnFixedUpdate (the vertical part, gravity, stays with the physics).
// Without a body it moves the transform directly.
//
// Drift: the car keeps a velocity of its own that is separate from where the
// nose points. Grip pulls the sideways part of that velocity back to zero; with
// the handbrake (or when steering hard at high speed) grip drops and the rear
// slides out.
class CarController final : public engine::script::ComponentScript
{
public:
    float maxSpeed = 15.0f;            // m/s forward
    float maxReverseSpeed = 4.0f;      // m/s backwards
    float acceleration = 6.0f;         // m/s^2 with throttle
    float brakeDeceleration = 14.0f;   // m/s^2 when braking
    float rollingDrag = 2.0f;          // m/s^2 without input
    float turnSpeedDeg = 90.0f;        // degrees per second at full steering

    float grip = 8.0f;                 // sideways grip when driving normally (higher = less sliding)
    float driftGrip = 1.2f;            // sideways grip with handbrake
    float handbrakeDrag = 3.0f;        // m/s^2 the handbrake slows the car
    float driftTurnBoost = 1.6f;       // steering is this much stronger while drifting
    float autoDriftSpeed = 11.0f;      // above this speed, full steering alone starts a light drift (0 = off)

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
    void OnFixedUpdate(engine::script::IScriptContext& ctx) override;

private:
    [[nodiscard]] bool HasDynamicBody(engine::script::IScriptContext& ctx);
    [[nodiscard]] engine::math::Quat Heading() const;
    // Applies gas, brake, grip and drift to 'velocity' (horizontal part only).
    void Drive(float dt);

    engine::math::Quat startRotation{};
    engine::math::Vec3 velocity{};     // world space, horizontal
    float yawDeg = 0.0f;
    float drift = 0.0f;                // 0 = full grip, 1 = full drift

    // Input, read in OnUpdate.
    bool throttle = false;
    bool brake = false;
    bool handbrake = false;
    float steer = 0.0f;
};
