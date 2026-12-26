// =============================================================================
// KROM Engine - addons/sprite2d/SpriteAnimation.cpp
// =============================================================================
#include "addons/sprite2d/SpriteAnimation.hpp"

#include "addons/sprite2d/SpriteComponents.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace engine::sprite2d {

uint32_t SpriteClipLength(const SpriteClip& clip, uint32_t sheetFrames) noexcept
{
    return clip.frames.empty() ? sheetFrames : static_cast<uint32_t>(clip.frames.size());
}

uint32_t SpriteClipFrame(const SpriteClip& clip, uint32_t step, uint32_t sheetFrames) noexcept
{
    const uint32_t length = SpriteClipLength(clip, sheetFrames);
    if (length == 0u)
        return 0u;
    step = std::min(step, length - 1u);
    return clip.frames.empty() ? step : clip.frames[step];
}

namespace {

void MakeExplicit(SpriteClip& clip, uint32_t sheetFrames)
{
    if (!clip.frames.empty())
        return;
    clip.frames.reserve(sheetFrames);
    for (uint32_t i = 0u; i < sheetFrames; ++i)
        clip.frames.push_back(i);
}

} // namespace

bool InsertSpriteClipStep(SpriteClip& clip, uint32_t sheetFrames, uint32_t index, uint32_t frame)
{
    MakeExplicit(clip, sheetFrames);
    index = std::min(index, static_cast<uint32_t>(clip.frames.size()));
    clip.frames.insert(clip.frames.begin() + index, frame);
    for (SpriteClipEvent& event : clip.events)
        if (event.step >= index)
            ++event.step;
    return true;
}

bool RemoveSpriteClipStep(SpriteClip& clip, uint32_t sheetFrames, uint32_t index)
{
    MakeExplicit(clip, sheetFrames);
    if (index >= clip.frames.size())
        return false;
    clip.frames.erase(clip.frames.begin() + index);
    std::erase_if(clip.events, [&](const SpriteClipEvent& event) { return event.step == index; });
    for (SpriteClipEvent& event : clip.events)
        if (event.step > index)
            --event.step;
    return true;
}

bool MoveSpriteClipStep(SpriteClip& clip, uint32_t sheetFrames, uint32_t from, uint32_t to)
{
    MakeExplicit(clip, sheetFrames);
    const uint32_t count = static_cast<uint32_t>(clip.frames.size());
    if (from >= count)
        return false;
    to = std::min(to, count - 1u);
    if (from == to)
        return false;
    const uint32_t frame = clip.frames[from];
    clip.frames.erase(clip.frames.begin() + from);
    clip.frames.insert(clip.frames.begin() + to, frame);
    for (SpriteClipEvent& event : clip.events)
    {
        if (event.step == from)
            event.step = to;
        else if (from < to && event.step > from && event.step <= to)
            --event.step;
        else if (to < from && event.step >= to && event.step < from)
            ++event.step;
    }
    return true;
}

std::string SpriteClipStepEvent(const SpriteClip& clip, uint32_t step)
{
    for (const SpriteClipEvent& event : clip.events)
        if (event.step == step)
            return event.name;
    return {};
}

void SetSpriteClipStepEvent(SpriteClip& clip, uint32_t step, std::string_view name)
{
    std::erase_if(clip.events, [&](const SpriteClipEvent& event) { return event.step == step; });
    if (!name.empty())
        clip.events.push_back({step, std::string(name)});
    std::stable_sort(clip.events.begin(), clip.events.end(),
                     [](const SpriteClipEvent& a, const SpriteClipEvent& b) { return a.step < b.step; });
}

namespace {

void SendStepEvents(const SpriteClip& clip, uint32_t step, EntityID entity, std::vector<SpriteAnimEvent>* events)
{
    if (!events)
        return;
    for (const SpriteClipEvent& event : clip.events)
        if (event.step == step)
            events->push_back({entity, clip.name, event.name});
}

struct Update
{
    EntityID entity;
    SpriteAnimatorComponent animator;
    uint32_t frame = 0u;
    bool frameChanged = false;
};

} // namespace

void UpdateSpriteAnimators(ecs::World& world, float dt, const SpritePictureLookup& lookup,
                           std::vector<SpriteAnimEvent>* events)
{
    if (events)
        events->clear();
    if (!std::isfinite(dt) || dt < 0.f)
        dt = 0.f;
    // Read first, write only what changed (change tracking).
    std::vector<Update> updates;
    std::as_const(world).View<SpriteAnimatorComponent, SpriteComponent>(
        [&](EntityID id, const SpriteAnimatorComponent& current, const SpriteComponent& sprite) {
            SpriteAnimatorComponent a = current;
            if (!a.started)
            {
                a.started = true;
                if (a.playOnStart && !a.clip.empty() && a.playing.empty())
                {
                    a.playing = a.clip;
                    a.step = 0u;
                    a.time = 0.f;
                    a.finished = false;
                    a.stepEntered = false;
                }
            }
            uint32_t frame = sprite.frame;
            if (!a.playing.empty() && lookup)
                if (const auto picture = lookup(sprite.image))
                    if (const SpriteClip* clip = FindSpriteClip(picture->sheet, a.playing))
                    {
                        const uint32_t sheetFrames =
                            SpriteFrameCount(picture->sheet, picture->width, picture->height);
                        const uint32_t length = SpriteClipLength(*clip, sheetFrames);
                        if (length > 0u)
                        {
                            a.step = std::min(a.step, length - 1u);
                            if (!a.stepEntered)
                            {
                                SendStepEvents(*clip, a.step, id, events);
                                a.stepEntered = true;
                            }
                            if (a.speed > 0.f && clip->fps > 0.f)
                            {
                                const float duration = 1.f / clip->fps;
                                a.time += dt * a.speed;
                                // A long frame (loading) skips at most one round of the clip.
                                for (uint32_t guard = 0u; a.time >= duration && guard <= length; ++guard)
                                {
                                    a.time -= duration;
                                    if (a.step + 1u < length)
                                        ++a.step;
                                    else if (clip->loop)
                                        a.step = 0u;
                                    else
                                    {
                                        a.time = 0.f;
                                        a.finished = true;
                                        if (events)
                                            events->push_back({id, clip->name, kSpriteClipEndEvent});
                                        a.playing.clear();
                                        break;
                                    }
                                    SendStepEvents(*clip, a.step, id, events);
                                }
                                if (a.time >= duration)
                                    a.time = std::fmod(a.time, duration);
                            }
                            frame = SpriteClipFrame(*clip, a.step, sheetFrames);
                        }
                    }
            if (!(a == current) || frame != sprite.frame)
                updates.push_back({id, std::move(a), frame, frame != sprite.frame});
        });
    for (Update& update : updates)
    {
        if (auto* animator = world.Get<SpriteAnimatorComponent>(update.entity))
            *animator = std::move(update.animator);
        if (update.frameChanged)
            if (auto* sprite = world.Get<SpriteComponent>(update.entity))
                sprite->frame = update.frame;
    }
}

bool PlaySpriteClip(ecs::World& world, EntityID entity, std::string_view clip, bool restart)
{
    if (!world.IsAlive(entity) || !std::as_const(world).Get<SpriteComponent>(entity) || clip.empty())
        return false;
    if (!std::as_const(world).Get<SpriteAnimatorComponent>(entity))
    {
        SpriteAnimatorComponent added;
        added.playOnStart = false;
        added.started = true;
        world.Add<SpriteAnimatorComponent>(entity, added);
    }
    auto* animator = world.Get<SpriteAnimatorComponent>(entity);
    if (!animator)
        return false;
    animator->started = true;
    if (!restart && animator->playing == clip)
        return true;
    animator->playing = std::string(clip);
    animator->step = 0u;
    animator->time = 0.f;
    animator->finished = false;
    animator->stepEntered = false;
    return true;
}

bool StopSpriteClip(ecs::World& world, EntityID entity)
{
    if (!world.IsAlive(entity) || !std::as_const(world).Get<SpriteAnimatorComponent>(entity))
        return false;
    auto* animator = world.Get<SpriteAnimatorComponent>(entity);
    animator->started = true;
    animator->playing.clear();
    animator->time = 0.f;
    return true;
}

bool IsSpriteClipPlaying(const ecs::World& world, EntityID entity)
{
    const auto* animator = world.IsAlive(entity) ? world.Get<SpriteAnimatorComponent>(entity) : nullptr;
    return animator && !animator->playing.empty();
}

bool SetSpriteClipSpeed(ecs::World& world, EntityID entity, float speed)
{
    if (!world.IsAlive(entity) || !std::isfinite(speed) || speed < 0.f ||
        !std::as_const(world).Get<SpriteAnimatorComponent>(entity))
        return false;
    world.Get<SpriteAnimatorComponent>(entity)->speed = speed;
    return true;
}

bool HasSpriteAnimEvent(const std::vector<SpriteAnimEvent>& events, EntityID entity, std::string_view name) noexcept
{
    return std::any_of(events.begin(), events.end(),
                       [&](const SpriteAnimEvent& e) { return e.entity == entity && e.name == name; });
}

} // namespace engine::sprite2d
