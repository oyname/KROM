#pragma once
// =============================================================================
// KROM Engine - addons/script/ISprite2DService.hpp
// How scripts reach 2D (sprites, 2D cameras) without depending on the 2D addon:
// the runtime hands in an adapter (addons/sprite2d/Sprite2DScriptService).
// Without 2D, ScriptServices::sprites2d is null and the helpers of
// IScriptContext do nothing.
//
// Positions are virtual pixels of the 2D main camera (y down, 0,0 top left of
// its start view), as in krom2d.h. Without a 2D camera 100 pixels are one unit.
// =============================================================================
#include "core/Math.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace engine::script {

class ISprite2DService
{
public:
    virtual ~ISprite2DService() = default;

    // Camera: 2D (orthographic, virtual pixels) and back to 3D. stretch:
    // 0 pixel (whole multiples), 1 fit, 2 expand.
    virtual bool Set2DMode(EntityID camera, uint32_t virtualWidth, uint32_t virtualHeight, int stretch,
                           float pixelsPerUnit) = 0;
    virtual bool Set3DMode(EntityID camera, float fovYDeg) = 0;
    [[nodiscard]] virtual bool Is2DMode(EntityID camera) const = 0;
    // Scrolling: the virtual pixel at the top left of the camera's virtual area.
    virtual bool SetCamera2DPosition(EntityID camera, const math::Vec2& topLeft) = 0;
    // A window pixel (mouse) to virtual pixels of the 2D main camera.
    [[nodiscard]] virtual math::Vec2 ScreenToVirtual(const math::Vec2& windowPixel) const = 0;
    // Size in pixels of the picture the game is shown in (window, game tab); the
    // runtime sets it when it changes.
    virtual void SetScreenSize(uint32_t width, uint32_t height) noexcept { (void)width; (void)height; }

    // Sprites (SpriteComponent). Frame 0 is the first.
    virtual bool SetFrame(EntityID sprite, uint32_t frame) = 0;
    [[nodiscard]] virtual uint32_t GetFrame(EntityID sprite) const = 0;
    virtual bool SetImage(EntityID sprite, std::string_view path) = 0;
    [[nodiscard]] virtual std::string GetImage(EntityID sprite) const = 0;
    virtual bool SetColor(EntityID sprite, const math::Vec4& srgb) = 0;
    virtual bool SetFlip(EntityID sprite, bool flipX, bool flipY) = 0;
    virtual bool SetOrder(EntityID sprite, std::string_view layer, int order) = 0;
    virtual bool SetVisible(EntityID sprite, bool visible) = 0;
    // Local position in virtual pixels (z stays).
    virtual bool SetPosition(EntityID entity, const math::Vec2& pixels) = 0;
    [[nodiscard]] virtual math::Vec2 GetPosition(EntityID entity) const = 0;

    // Animation: clips of the sprite's .sprite sheet. restart = false lets a clip
    // that already runs go on (call it every frame while walking).
    virtual bool PlayAnimation(EntityID sprite, std::string_view clip, bool restart) = 0;
    virtual bool StopAnimation(EntityID sprite) = 0;
    [[nodiscard]] virtual bool IsAnimationPlaying(EntityID sprite) const = 0;
    virtual bool SetAnimationSpeed(EntityID sprite, float speed) = 0;
    // An event of a clip (footstep ...) or "end" fired in this frame.
    [[nodiscard]] virtual bool AnimationEvent(EntityID sprite, std::string_view event) const = 0;

    // 2D collision (Collider2DComponent); points and lengths in virtual pixels.
    // Overlaps: the colliders touch now. PixelsTouch: solid pixels of both sprites
    // touch, colliders or not. Entered/Exited: in this frame; other = NULL_ENTITY: anyone.
    [[nodiscard]] virtual bool Overlaps(EntityID a, EntityID b) const = 0;
    [[nodiscard]] virtual bool PixelsTouch(EntityID a, EntityID b) const = 0;
    [[nodiscard]] virtual bool CollisionEntered(EntityID entity, EntityID other) const = 0;
    [[nodiscard]] virtual bool CollisionExited(EntityID entity, EntityID other) const = 0;
    [[nodiscard]] virtual bool IsTouching(EntityID entity, EntityID other) const = 0;
    // The collider at a point, the front-most sprite first; NULL_ENTITY when none.
    [[nodiscard]] virtual EntityID ColliderAt(const math::Vec2& pixels) const = 0;
    // The first collider along a ray (ignore is skipped); hit = where it was met.
    [[nodiscard]] virtual EntityID Raycast(const math::Vec2& from, const math::Vec2& direction, float maxPixels,
                                           EntityID ignore, math::Vec2* hit) const = 0;

    // 2D physics (Rigidbody2DComponent, Jolt): virtual pixels per second, y down.
    // false without physics in the build or without a dynamic body.
    virtual bool SetVelocity2D(EntityID entity, const math::Vec2& pixelsPerSecond) { (void)entity; (void)pixelsPerSecond; return false; }
    [[nodiscard]] virtual math::Vec2 GetVelocity2D(EntityID entity) const { (void)entity; return {}; }
    // Impulse: mass (kg) * pixels per second; force: mass * pixels per second^2.
    virtual bool AddImpulse2D(EntityID entity, const math::Vec2& impulse) { (void)entity; (void)impulse; return false; }
    virtual bool AddForce2D(EntityID entity, const math::Vec2& force) { (void)entity; (void)force; return false; }
    // Gravity of the world in pixels per second^2 (y down, so 981 pulls down at 100 px per unit).
    virtual bool SetGravity2D(const math::Vec2& pixelsPerSecond2) { (void)pixelsPerSecond2; return false; }

    // Tilemaps (TilemapComponent): tile = frame of the tile set, -1 = empty.
    virtual bool SetTile(EntityID map, uint32_t column, uint32_t row, int tile) = 0;
    [[nodiscard]] virtual int GetTile(EntityID map, uint32_t column, uint32_t row) const = 0;
    // The cell under a point in virtual pixels; false outside the map.
    virtual bool TileAt(EntityID map, const math::Vec2& pixels, uint32_t& column, uint32_t& row) const = 0;

    // 9-slice: the sprite drawn sliced at this size in virtual pixels (0,0 = back to Simple).
    virtual bool SetSpriteSize(EntityID sprite, const math::Vec2& pixels) = 0;

    // 2D light (Light2DComponent): colour sRGB 0..1, radius in virtual pixels.
    virtual bool SetLight2D(EntityID light, const math::Vec3& color, float intensity, float radiusPixels) = 0;
    virtual bool SetLight2DEnabled(EntityID light, bool enabled) = 0;

    // Tile tools like the editor's: a rectangle (corners in any order), auto-tile
    // terrain of the tile set by name (empty = clear and fit the neighbours), and
    // whether a cell is solid (filled and not marked passable in the tile set).
    virtual bool FillTiles(EntityID map, uint32_t column0, uint32_t row0, uint32_t column1, uint32_t row1, int tile) = 0;
    virtual bool PaintTerrain(EntityID map, uint32_t column, uint32_t row, const char* terrain) = 0;
    [[nodiscard]] virtual bool IsTileSolid(EntityID map, uint32_t column, uint32_t row) const = 0;
    // 2D shadows: a point light casts them (strength 0..1), objects with a shadow
    // caster block it (added when missing; selfShadow darkens their own picture too).
    virtual bool SetLight2DShadows(EntityID light, bool enabled, float strength) = 0;
    virtual bool SetShadowCaster2D(EntityID entity, bool enabled, bool selfShadow) = 0;
};

} // namespace engine::script
