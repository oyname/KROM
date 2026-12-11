#include "CubeShuttle.hpp"

#include <cmath>

void CubeShuttle::OnStart(engine::script::IScriptContext& ctx)
{
    x = startX;
    towardsEnd = true;

    engine::math::Vec3 position = ctx.GetPosition();
    position.x = x;
    ctx.SetPosition(position);
}

void CubeShuttle::OnUpdate(engine::script::IScriptContext& ctx)
{
    const float goal = towardsEnd ? endX : startX;
    const float step = std::abs(speed) * ctx.DeltaTime();
    const float distance = goal - x;

    if (std::abs(distance) <= step)
    {
        x = goal;
        towardsEnd = !towardsEnd;
    }
    else
    {
        x += distance > 0.0f ? step : -step;
    }

    engine::math::Vec3 position = ctx.GetPosition();
    position.x = x;
    ctx.SetPosition(position);
}
