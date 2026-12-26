#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/Sprite2DScriptService.hpp
// Adapter of script::ISprite2DService on the components of the 2D addon. The
// host (wrapper, editor) keeps one, tells it the window size each frame and
// hands it to the game simulation (GameSimulationHooks::sprites2d).
// =============================================================================
#include "addons/script/ISprite2DService.hpp"
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/SpriteAnimation.hpp"

#include <cstdint>
#include <vector>

namespace engine::ecs { class World; }
namespace engine::script { class IPhysicsService; }

namespace engine::sprite2d {

class Sprite2DScriptService final : public script::ISprite2DService
{
public:
    void SetWorld(ecs::World* world) noexcept { m_world = world; }
    void SetViewport(uint32_t width, uint32_t height) noexcept { m_width = width; m_height = height; }
    void SetScreenSize(uint32_t width, uint32_t height) noexcept override { SetViewport(width, height); }
    // Events of this frame's animation update (UpdateSpriteAnimators), owned by the host.
    void SetAnimationEvents(const std::vector<SpriteAnimEvent>* events) noexcept { m_events = events; }
    // 2D collision of the host: its pair update (events, touching), how pictures
    // resolve (sprite shapes, pixel masks) and the sorting layers (front-most).
    void SetCollision(const Collision2DWorld* collisions, SpritePictureLookup lookup,
                      const SpriteLayers* layers = nullptr)
    {
        m_collisions = collisions;
        m_lookup = std::move(lookup);
        m_layers = layers;
    }

    // The physics of the host (2D bodies); null = no physics.
    void SetPhysics(script::IPhysicsService* physics) noexcept { m_physics = physics; }

    bool Set2DMode(EntityID camera, uint32_t virtualWidth, uint32_t virtualHeight, int stretch,
                   float pixelsPerUnit) override;
    bool Set3DMode(EntityID camera, float fovYDeg) override;
    [[nodiscard]] bool Is2DMode(EntityID camera) const override;
    bool SetCamera2DPosition(EntityID camera, const math::Vec2& topLeft) override;
    [[nodiscard]] math::Vec2 ScreenToVirtual(const math::Vec2& windowPixel) const override;

    bool SetFrame(EntityID sprite, uint32_t frame) override;
    [[nodiscard]] uint32_t GetFrame(EntityID sprite) const override;
    bool SetImage(EntityID sprite, std::string_view path) override;
    [[nodiscard]] std::string GetImage(EntityID sprite) const override;
    bool SetColor(EntityID sprite, const math::Vec4& srgb) override;
    bool SetFlip(EntityID sprite, bool flipX, bool flipY) override;
    bool SetOrder(EntityID sprite, std::string_view layer, int order) override;
    bool SetVisible(EntityID sprite, bool visible) override;
    bool SetPosition(EntityID entity, const math::Vec2& pixels) override;
    [[nodiscard]] math::Vec2 GetPosition(EntityID entity) const override;

    bool PlayAnimation(EntityID sprite, std::string_view clip, bool restart) override;
    bool StopAnimation(EntityID sprite) override;
    [[nodiscard]] bool IsAnimationPlaying(EntityID sprite) const override;
    bool SetAnimationSpeed(EntityID sprite, float speed) override;
    [[nodiscard]] bool AnimationEvent(EntityID sprite, std::string_view event) const override;

    [[nodiscard]] bool Overlaps(EntityID a, EntityID b) const override;
    [[nodiscard]] bool PixelsTouch(EntityID a, EntityID b) const override;
    [[nodiscard]] bool CollisionEntered(EntityID entity, EntityID other) const override;
    [[nodiscard]] bool CollisionExited(EntityID entity, EntityID other) const override;
    [[nodiscard]] bool IsTouching(EntityID entity, EntityID other) const override;
    [[nodiscard]] EntityID ColliderAt(const math::Vec2& pixels) const override;
    [[nodiscard]] EntityID Raycast(const math::Vec2& from, const math::Vec2& direction, float maxPixels,
                                   EntityID ignore, math::Vec2* hit) const override;

    bool SetVelocity2D(EntityID entity, const math::Vec2& pixelsPerSecond) override;
    [[nodiscard]] math::Vec2 GetVelocity2D(EntityID entity) const override;
    bool AddImpulse2D(EntityID entity, const math::Vec2& impulse) override;
    bool AddForce2D(EntityID entity, const math::Vec2& force) override;
    bool SetGravity2D(const math::Vec2& pixelsPerSecond2) override;

    bool SetTile(EntityID map, uint32_t column, uint32_t row, int tile) override;
    [[nodiscard]] int GetTile(EntityID map, uint32_t column, uint32_t row) const override;
    bool TileAt(EntityID map, const math::Vec2& pixels, uint32_t& column, uint32_t& row) const override;
    bool SetSpriteSize(EntityID sprite, const math::Vec2& pixels) override;
    bool SetLight2D(EntityID light, const math::Vec3& color, float intensity, float radiusPixels) override;
    bool SetLight2DEnabled(EntityID light, bool enabled) override;
    bool FillTiles(EntityID map, uint32_t column0, uint32_t row0, uint32_t column1, uint32_t row1, int tile) override;
    bool PaintTerrain(EntityID map, uint32_t column, uint32_t row, const char* terrain) override;
    [[nodiscard]] bool IsTileSolid(EntityID map, uint32_t column, uint32_t row) const override;
    bool SetLight2DShadows(EntityID light, bool enabled, float strength) override;
    bool SetShadowCaster2D(EntityID entity, bool enabled, bool selfShadow) override;

private:
    [[nodiscard]] float PixelsPerUnit() const;
    script::IPhysicsService* m_physics = nullptr;
    const std::vector<SpriteAnimEvent>* m_events = nullptr;
    const Collision2DWorld* m_collisions = nullptr;
    SpritePictureLookup m_lookup;
    const SpriteLayers* m_layers = nullptr;
    ecs::World* m_world = nullptr;
    uint32_t m_width = 0u;
    uint32_t m_height = 0u;
};

} // namespace engine::sprite2d
