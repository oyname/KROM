// =============================================================================
// KROM Engine - src/app/Krom2DAnimation.cpp
// Krom:: sprite animation (krom2d.h): plays the clips of a sprite sheet on a
// sprite entity. The frames advance before the tick callback of each frame
// (Update2DAnimations); SpriteEvent sees the events of that frame.
// =============================================================================
#include "krom2d.h"
#include "src/app/Krom2DSetup.hpp"

#include "addons/sprite2d/SpriteAnimation.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"

#include <cmath>

namespace Krom {

namespace {

engine::ecs::World* AliveWorld(LPENTITY entity)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    return (world && world->IsAlive(entity)) ? world : nullptr;
}

} // namespace

bool SpritePlay(LPENTITY entity, const char* clip, bool restart)
{
    engine::ecs::World* world = AliveWorld(entity);
    if (!world || !clip || clip[0] == '\0')
        return false;
    return engine::sprite2d::PlaySpriteClip(*world, entity, clip, restart);
}

bool SpriteStop(LPENTITY entity)
{
    engine::ecs::World* world = AliveWorld(entity);
    return world && engine::sprite2d::StopSpriteClip(*world, entity);
}

bool SpritePlaying(LPENTITY entity)
{
    const engine::ecs::World* world = AliveWorld(entity);
    return world && engine::sprite2d::IsSpriteClipPlaying(*world, entity);
}

bool SpriteAnimSpeed(LPENTITY entity, float speed)
{
    engine::ecs::World* world = AliveWorld(entity);
    if (!world || !std::isfinite(speed))
        return false;
    return engine::sprite2d::SetSpriteClipSpeed(*world, entity, speed);
}

bool SpriteEvent(LPENTITY entity, const char* event)
{
    if (!event || event[0] == '\0' || !AliveWorld(entity))
        return false;
    return engine::sprite2d::HasSpriteAnimEvent(internal::AnimationEvents2D(), entity, event);
}

} // namespace Krom
