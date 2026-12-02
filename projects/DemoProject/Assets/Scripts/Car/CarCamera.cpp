#include "CarCamera.hpp"

#include <algorithm>
#include <cmath>

engine::math::Vec3 CarCamera::WantedPosition(engine::script::IScriptContext& ctx)
{
    using engine::math::Vec3;

    Vec3 forward = ctx.GetRotation(target).Rotate(Vec3{ 0.f, 0.f, -1.f });
    forward.y = 0.0f;
    forward = forward.LengthSq() > 1e-6f ? forward.Normalized() : Vec3{ 0.f, 0.f, -1.f };

    return ctx.GetWorldPosition(target) - forward * distance + Vec3{ 0.f, height, 0.f };
}

void CarCamera::OnStart(engine::script::IScriptContext& ctx)
{
    // Start right behind the car instead of flying in from the editor position.
    if (target.IsValid())
        ctx.SetPosition(WantedPosition(ctx));
}

void CarCamera::OnLateUpdate(engine::script::IScriptContext& ctx)
{
    using engine::math::Vec3;

    if (!target.IsValid())
        return;

    const float blend = 1.0f - std::exp(-followSpeed * ctx.DeltaTime());
    const Vec3 position = Vec3::Lerp(ctx.GetPosition(), WantedPosition(ctx), blend);
    ctx.SetPosition(position);

    // Look at the target (camera forward is -Z).
    const Vec3 toTarget = ctx.GetWorldPosition(target) + Vec3{ 0.f, lookHeight, 0.f } - position;
    if (toTarget.LengthSq() < 1e-6f)
        return;
    const Vec3 dir = toTarget.Normalized();
    const float yaw = engine::math::RAD_TO_DEG * std::atan2(-dir.x, -dir.z);
    const float pitch = engine::math::RAD_TO_DEG * std::asin(std::clamp(dir.y, -1.0f, 1.0f));
    ctx.SetRotationEulerDeg(pitch, yaw, 0.0f);
}
