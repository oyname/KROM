#include "HelicopterSimulator.hpp"
#include "addons/physics/PhysicsComponents.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
    using engine::math::Quat;
    using engine::math::Vec3;

    float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

    const engine::RigidBodyComponent* DynamicBody(engine::script::IScriptContext& ctx)
    {
        const auto* body = ctx.Get<engine::RigidBodyComponent>();
        return body && body->enabled && body->type == engine::RigidBodyType::Dynamic ? body : nullptr;
    }

    float Follow(float value, float target, float response, float dt)
    {
        return value + (target - value) * (1.0f - std::exp(-response * dt));
    }

    float AsinDeg(float v)
    {
        return engine::math::RAD_TO_DEG * std::asin(std::clamp(v, -1.0f, 1.0f));
    }
}

Vec3 HelicopterSimulator::Nose() const
{
    Vec3 nose{ noseAxis.x, 0.f, noseAxis.z };
    return nose.LengthSq() > 1e-6f ? nose.Normalized() : Vec3{ -1.f, 0.f, 0.f };
}

Vec3 HelicopterSimulator::Thrust(float mass) const
{
    const float weight = std::max(mass, 0.0f) * gravity;
    return attitude.Rotate(Vec3::Up()) * (collective * std::max(maxLiftFactor, 1.0f) * weight);
}

Vec3 HelicopterSimulator::Drag(const Vec3& velocity, float mass) const
{
    return Vec3{ -velocity.x * drag, -velocity.y * verticalDrag, -velocity.z * drag } * std::max(mass, 0.0f);
}

void HelicopterSimulator::OnStart(engine::script::IScriptContext& ctx)
{
    if (startInSimulator)
        SetActive(ctx, true);
}

void HelicopterSimulator::SetActive(engine::script::IScriptContext& ctx, bool on)
{
    active = on;
    if (on)
    {
        // Take over from the current pose and speed, in a hover.
        attitude = ctx.GetRotation().Normalized();
        collective = 1.0f / std::max(maxLiftFactor, 1.0f);
        pitchRate = rollRate = yawRate = 0.0f;
        ownVelocity = Vec3{};
    }
    // HelicopterControl / HelicopterHover pause or take over.
    ctx.SendEvent(ctx.GetEntity(), "HeliSimulator", on ? 1.0f : 0.0f);
}

void HelicopterSimulator::OnUpdate(engine::script::IScriptContext& ctx)
{
    using Krom::Key;

    if (ctx.KeyHit(Key::T))
        SetActive(ctx, !active);

    if (!active)
    {
        if (showHud)
            ctx.DrawScreenText("T: Simulator", 20.0f, 20.0f, 18.0f, engine::math::Vec4{ 1.f, 1.f, 1.f, 0.6f });
        return;
    }

    const float dt = std::min(ctx.DeltaTime(), 0.05f);
    if (dt <= 0.0f)
        return;

    const float hoverCollective = 1.0f / std::max(maxLiftFactor, 1.0f);

    // ── Collective ──────────────────────────────────────────────────────────
    collective += ctx.Axis(Key::F, Key::R) * collectivePerSecond * dt;
    collective += ctx.MouseScroll() * 0.03f;
    if (ctx.KeyHit(Key::H))
        collective = hoverCollective;
    collective = std::clamp(collective, 0.0f, 1.0f);

    // ── Cyclic and pedals ───────────────────────────────────────────────────
    const float pitchInput = std::clamp(ctx.Axis(Key::S, Key::W) + ctx.Axis(Key::Down, Key::Up), -1.0f, 1.0f);
    const float rollInput  = std::clamp(ctx.Axis(Key::A, Key::D) + ctx.Axis(Key::Left, Key::Right), -1.0f, 1.0f);
    const float yawInput   = ctx.Axis(Key::E, Key::Q);   // > 0 turns left

    const Vec3 nose = Nose();
    const Vec3 right = Vec3::Cross(nose, Vec3::Up());

    const Vec3 noseWorld = attitude.Rotate(nose);
    const Vec3 rightWorld = attitude.Rotate(right);
    const float pitchAngle = AsinDeg(noseWorld.y);     // > 0 nose up
    const float rollAngle = AsinDeg(-rightWorld.y);    // > 0 right side down

    float targetPitch = -pitchInput * pitchRateDeg - stability * pitchAngle;
    float targetRoll  =  rollInput * rollRateDeg - stability * rollAngle;
    float targetYaw   =  yawInput * yawRateDeg;

    // Rotor torque: more collective than hover turns the helicopter right.
    targetYaw -= (collective - hoverCollective) * torqueYawDeg;

    // Weathervane: in forward flight the tail pulls the nose into the wind.
    const Vec3 velocity = DynamicBody(ctx) ? ctx.GetVelocity() : ownVelocity;
    const Vec3 flatVelocity{ velocity.x, 0.f, velocity.z };
    const float flatSpeed = std::sqrt(flatVelocity.LengthSq());
    Vec3 flatNose{ noseWorld.x, 0.f, noseWorld.z };
    if (flatSpeed > 2.0f && flatNose.LengthSq() > 1e-4f)
    {
        flatNose = flatNose.Normalized();
        const float side = Vec3::Cross(flatNose, flatVelocity).y;          // > 0: wind from the left
        const float along = std::abs(Dot(flatNose, flatVelocity));
        const float slipDeg = engine::math::RAD_TO_DEG * std::atan2(side, along);
        targetYaw += weathervane * slipDeg * std::min(flatSpeed / 40.0f, 1.0f);
    }

    pitchRate = Follow(pitchRate, targetPitch, rateResponse, dt);
    rollRate  = Follow(rollRate, targetRoll, rateResponse, dt);
    yawRate   = Follow(yawRate, targetYaw, rateResponse, dt);

    // Rotate around the helicopter's own axes.
    attitude = attitude
             * Quat::FromAxisAngleDeg(Vec3::Up(), yawRate * dt)
             * Quat::FromAxisAngleDeg(right, pitchRate * dt)
             * Quat::FromAxisAngleDeg(nose, rollRate * dt);
    attitude = attitude.Normalized();
    ctx.SetRotation(attitude);

    if (showHud)
        DrawHud(ctx, velocity);
}

void HelicopterSimulator::OnFixedUpdate(engine::script::IScriptContext& ctx)
{
    if (!active)
        return;

    const float dt = ctx.DeltaTime();
    if (const auto* body = DynamicBody(ctx))
    {
        // Gravity comes from the physics; the rotor and the air push.
        ctx.AddForce(Thrust(body->mass) + Drag(ctx.GetVelocity(), body->mass));
        return;
    }

    // Without Rigidbody: same model, integrated here (mass 1).
    const Vec3 acceleration = Thrust(1.0f) + Drag(ownVelocity, 1.0f) - Vec3::Up() * gravity;
    ownVelocity = ownVelocity + acceleration * dt;
    ctx.Translate(ownVelocity * dt, engine::script::Space::World);
}

void HelicopterSimulator::DrawHud(engine::script::IScriptContext& ctx, const Vec3& velocity)
{
    const Vec3 position = ctx.GetWorldPosition();
    const float flatSpeed = std::sqrt(velocity.x * velocity.x + velocity.z * velocity.z);

    char text[256];
    std::snprintf(text, sizeof(text),
                  "SIMULATOR (T)\nALT  %6.1f\nSPD  %6.1f\nV/S  %+6.1f\nCOLL %5.0f %%",
                  position.y, flatSpeed, velocity.y, collective * 100.0f);
    ctx.DrawScreenText(text, 20.0f, 20.0f, 22.0f, engine::math::Vec4{ 0.4f, 1.0f, 0.4f, 0.9f });
}
