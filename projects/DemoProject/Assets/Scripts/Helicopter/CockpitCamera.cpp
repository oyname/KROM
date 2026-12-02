#include "CockpitCamera.hpp"

#include <algorithm>
#include <cmath>

void CockpitCamera::OnStart(engine::script::IScriptContext& ctx)
{
    active = startInCockpit;
    ctx.SendEvent(ctx.GetEntity(), "CockpitView", active ? 1.0f : 0.0f);
}

void CockpitCamera::OnUpdate(engine::script::IScriptContext& ctx)
{
    if (!ctx.KeyHit(Krom::Key::C))
        return;
    active = !active;
    lookYawDeg = lookPitchDeg = 0.0f;
    ctx.SendEvent(ctx.GetEntity(), "CockpitView", active ? 1.0f : 0.0f);
}

void CockpitCamera::OnLateUpdate(engine::script::IScriptContext& ctx)
{
    using engine::math::Quat;
    using engine::math::Vec3;

    if (!active || !target.IsValid())
        return;

    const float dt = ctx.UnscaledDeltaTime();

    // ── Look around (right mouse button) ────────────────────────────────────
    if (ctx.MouseButtonDown(Krom::MouseButton::Right))
    {
        const engine::math::Vec2 mouse = ctx.MouseDelta();
        lookYawDeg   = std::clamp(lookYawDeg - mouse.x * mouseSensitivity, -maxLookYawDeg, maxLookYawDeg);
        lookPitchDeg = std::clamp(lookPitchDeg - mouse.y * mouseSensitivity, -maxLookPitchDeg, maxLookPitchDeg);
    }
    else
    {
        const float back = std::exp(-returnSpeed * dt);
        lookYawDeg *= back;
        lookPitchDeg *= back;
    }

    // ── Seat position in the helicopter ─────────────────────────────────────
    const Quat rotation = ctx.GetRotation(target);
    const Vec3 scale = ctx.GetScale(target);
    const Vec3 seat{ seatOffset.x * scale.x, seatOffset.y * scale.y, seatOffset.z * scale.z };
    ctx.SetPosition(ctx.GetWorldPosition(target) + rotation.Rotate(seat));

    // Camera looks along -Z; turn it to the model's nose.
    const float noseYawDeg = engine::math::RAD_TO_DEG * std::atan2(-noseAxis.x, -noseAxis.z);
    const Quat view = rotation
                    * Quat::FromAxisAngleDeg(Vec3::Up(), noseYawDeg + lookYawDeg)
                    * Quat::FromAxisAngleDeg(Vec3{ 1.f, 0.f, 0.f }, lookPitchDeg - lookDownDeg);
    ctx.SetRotation(view.Normalized());
}
