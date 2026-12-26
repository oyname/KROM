#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/SpriteAnimation.hpp
// Plays the clips of sprite sheets (SpriteAnimatorComponent): advances the
// frame of the SpriteComponent and reports the events of the clip. Runs in the
// game (wrapper, editor Play), not in the edited scene.
// =============================================================================
#include "addons/sprite2d/SpriteBatch.hpp"
#include "core/Types.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace engine::ecs { class World; }

namespace engine::sprite2d {

// An event of a clip that fired in this update (or "end": a clip without loop finished).
struct SpriteAnimEvent
{
    EntityID    entity;
    std::string clip;
    std::string name;
};
inline constexpr const char* kSpriteClipEndEvent = "end";

// Number of steps of a clip and the sheet frame of one step (empty frames = all frames).
[[nodiscard]] uint32_t SpriteClipLength(const SpriteClip& clip, uint32_t sheetFrames) noexcept;
[[nodiscard]] uint32_t SpriteClipFrame(const SpriteClip& clip, uint32_t step, uint32_t sheetFrames) noexcept;

// Editing the steps of a clip (sprite editor). A clip with empty frames gets the
// explicit list 0..sheetFrames-1 first; events move with their step, the events
// of a removed step go away. Indices are clamped; false when nothing changed.
bool InsertSpriteClipStep(SpriteClip& clip, uint32_t sheetFrames, uint32_t index, uint32_t frame);
bool RemoveSpriteClipStep(SpriteClip& clip, uint32_t sheetFrames, uint32_t index);
bool MoveSpriteClipStep(SpriteClip& clip, uint32_t sheetFrames, uint32_t from, uint32_t to);
// The first event name of a step ("" = none); setting "" removes the step's events.
[[nodiscard]] std::string SpriteClipStepEvent(const SpriteClip& clip, uint32_t step);
void SetSpriteClipStepEvent(SpriteClip& clip, uint32_t step, std::string_view name);

// Advances every animator by dt seconds. lookup resolves the sprite's image (as
// the sprite view does); sprites whose picture is not loaded yet wait. Events go
// to events when given (cleared first).
void UpdateSpriteAnimators(ecs::World& world, float dt, const SpritePictureLookup& lookup,
                           std::vector<SpriteAnimEvent>* events = nullptr);

// Starts a clip on a sprite (adds the animator when missing). restart = false:
// a clip that already runs goes on. False without a SpriteComponent.
bool PlaySpriteClip(ecs::World& world, EntityID entity, std::string_view clip, bool restart = true);
bool StopSpriteClip(ecs::World& world, EntityID entity);
[[nodiscard]] bool IsSpriteClipPlaying(const ecs::World& world, EntityID entity);
bool SetSpriteClipSpeed(ecs::World& world, EntityID entity, float speed);
// Whether events contains that event of the entity (this update).
[[nodiscard]] bool HasSpriteAnimEvent(const std::vector<SpriteAnimEvent>& events, EntityID entity,
                                      std::string_view name) noexcept;

} // namespace engine::sprite2d
