#include "CarController.hpp"
#include "addons/physics/PhysicsComponents.hpp"

#include <algorithm>
#include <cmath>

namespace
{
    float Dot(const engine::math::Vec3& a, const engine::math::Vec3& b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    // Moves value towards zero by amount.
    float Reduce(float value, float amount)
    {
        if (std::abs(value) <= amount)
            return 0.0f;
        return value - amount * (value > 0.0f ? 1.0f : -1.0f);
    }
}

bool CarController::HasDynamicBody(engine::script::IScriptContext& ctx)
{
    const auto* body = ctx.Get<engine::RigidBodyComponent>();
    return body && body->enabled && body->type == engine::RigidBodyType::Dynamic;
}

engine::math::Quat CarController::Heading() const
{
    return engine::math::Quat::FromAxisAngleDeg(engine::math::Vec3::Up(), yawDeg) * startRotation;
}

void CarController::OnStart(engine::script::IScriptContext& ctx)
{
    startRotation = ctx.GetRotation();
    velocity = engine::math::Vec3{ 0.f, 0.f, 0.f };
    yawDeg = 0.0f;
    drift = 0.0f;
}

void CarController::Drive(float dt)
{
    using engine::math::Vec3;

    Vec3 forward = Heading().Rotate(Vec3{ 0.f, 0.f, -1.f });
    forward.y = 0.0f;
    forward = forward.LengthSq() > 1e-6f ? forward.Normalized() : Vec3{ 0.f, 0.f, -1.f };
    const Vec3 right = Vec3::Cross(forward, Vec3::Up());

    // Split the velocity into "along the nose" and "sideways".
    float forwardSpeed = Dot(velocity, forward);
    float sideSpeed    = Dot(velocity, right);

    // Along the nose: gas, brake, rolling.
    if (throttle && !brake)
        forwardSpeed += (forwardSpeed < 0.0f ? brakeDeceleration : acceleration) * dt;
    else if (brake)
        forwardSpeed = forwardSpeed > 0.1f ? std::max(0.0f, forwardSpeed - brakeDeceleration * dt)
                                           : forwardSpeed - acceleration * 0.5f * dt;   // stopped: slowly backwards
    else
        forwardSpeed = Reduce(forwardSpeed, rollingDrag * dt);
    if (handbrake)
        forwardSpeed = Reduce(forwardSpeed, handbrakeDrag * dt);
    forwardSpeed = std::clamp(forwardSpeed, -maxReverseSpeed, maxSpeed);

    // Sideways: grip, less of it while drifting.
    drift = handbrake ? 1.0f : 0.0f;
    if (autoDriftSpeed > 0.0f && forwardSpeed > autoDriftSpeed)
    {
        const float overSpeed = std::clamp((forwardSpeed - autoDriftSpeed) / std::max(maxSpeed - autoDriftSpeed, 0.1f), 0.0f, 1.0f);
        drift = std::max(drift, 0.5f * overSpeed * std::abs(steer));
    }
    const float currentGrip = grip + (driftGrip - grip) * drift;
    sideSpeed *= std::exp(-currentGrip * dt);

    velocity = forward * forwardSpeed + right * sideSpeed;
}

void CarController::OnUpdate(engine::script::IScriptContext& ctx)
{
    using Krom::Key;
    using engine::math::Vec3;

    throttle  = ctx.KeyDown(Key::W) || ctx.KeyDown(Key::Up);
    brake     = ctx.KeyDown(Key::S) || ctx.KeyDown(Key::Down);
    handbrake = ctx.KeyDown(Key::Space);
    steer     = std::clamp(ctx.Axis(Key::Right, Key::Left) + ctx.Axis(Key::D, Key::A), -1.0f, 1.0f);

    const float dt = std::min(ctx.DeltaTime(), 0.05f);
    if (dt <= 0.0f)
        return;

    const bool physical = HasDynamicBody(ctx);
    if (physical)
    {
        // Take what the physics made of the car (bumps, pushes, walls).
        const Vec3 bodyVelocity = ctx.GetVelocity();
        velocity = Vec3{ bodyVelocity.x, 0.f, bodyVelocity.z };
    }

    // Steering needs speed; reversing steers the other way. Turns faster while sliding.
    Vec3 forward = Heading().Rotate(Vec3{ 0.f, 0.f, -1.f });
    const float forwardSpeed = Dot(velocity, forward);
    const float speed = std::sqrt(velocity.LengthSq());
    const float direction = forwardSpeed >= 0.0f ? 1.0f : -1.0f;
    const float steerFactor = std::clamp(speed / 3.0f, 0.0f, 1.0f) * direction;
    yawDeg += steer * turnSpeedDeg * steerFactor * (1.0f + (driftTurnBoost - 1.0f) * drift) * dt;
    ctx.SetRotation(Heading());

    if (!physical)
    {
        Drive(dt);
        ctx.Translate(velocity * dt, engine::script::Space::World);
    }
}

void CarController::OnFixedUpdate(engine::script::IScriptContext& ctx)
{
    using engine::math::Vec3;

    if (!HasDynamicBody(ctx))
        return;

    const Vec3 bodyVelocity = ctx.GetVelocity();
    velocity = Vec3{ bodyVelocity.x, 0.f, bodyVelocity.z };
    Drive(ctx.DeltaTime());

    // Horizontal from the car, vertical (gravity, bumps) stays with the physics.
    ctx.SetVelocity(Vec3{ velocity.x, bodyVelocity.y, velocity.z });
}
