// =============================================================================
// KROM Engine - addons/sprite2d/Sprite2DScriptService.cpp
// =============================================================================
#include "addons/sprite2d/Sprite2DScriptService.hpp"

#include "addons/script/IPhysicsService.hpp"
#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Physics2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/Tilemap2D.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace engine::sprite2d {

namespace {

Camera2DComponent ActiveCamera(const ecs::World& world)
{
    if (const Camera2DComponent* camera = FindMainCamera2D(world))
        return *camera;
    return Camera2DComponent{};
}

} // namespace

bool Sprite2DScriptService::Set2DMode(EntityID camera, uint32_t virtualWidth, uint32_t virtualHeight, int stretch,
                                      float pixelsPerUnit)
{
    if (!m_world || stretch < 0 || stretch > 2)
        return false;
    Camera2DComponent settings;
    if (const Camera2DComponent* existing = m_world->IsAlive(camera) ? std::as_const(*m_world).Get<Camera2DComponent>(camera) : nullptr)
        settings = *existing;
    settings.virtualWidth = virtualWidth;
    settings.virtualHeight = virtualHeight;
    settings.stretch = static_cast<Stretch2D>(stretch);
    settings.pixelsPerUnit = pixelsPerUnit;
    return SetCamera2D(*m_world, camera, settings, m_width, m_height);
}

bool Sprite2DScriptService::Set3DMode(EntityID camera, float fovYDeg)
{
    return m_world && SetCamera3D(*m_world, camera, fovYDeg);
}

bool Sprite2DScriptService::Is2DMode(EntityID camera) const
{
    return m_world && m_world->IsAlive(camera) && std::as_const(*m_world).Get<Camera2DComponent>(camera) != nullptr;
}

bool Sprite2DScriptService::SetCamera2DPosition(EntityID camera, const math::Vec2& topLeft)
{
    return m_world && SetCamera2DTopLeft(*m_world, camera, topLeft);
}

math::Vec2 Sprite2DScriptService::ScreenToVirtual(const math::Vec2& windowPixel) const
{
    if (!m_world)
        return {};
    EntityID camera = NULL_ENTITY;
    const Camera2DComponent* camera2d = FindMainCamera2D(*m_world, &camera);
    if (!camera2d)
        return {};
    math::Vec3 position{};
    const auto* transform = std::as_const(*m_world).Get<TransformComponent>(camera);
    const auto* worldTransform = std::as_const(*m_world).Get<WorldTransformComponent>(camera);
    if (worldTransform && !(transform && transform->dirty))
        position = worldTransform->position;
    else if (transform)
        position = transform->localPosition;
    return WindowToVirtual(*camera2d, position, m_width, m_height, windowPixel.x, windowPixel.y);
}

#define KROM_SPRITE_OR(fallback)                                                         \
    SpriteComponent* sprite = m_world && m_world->IsAlive(entity) ? m_world->Get<SpriteComponent>(entity) : nullptr; \
    if (!sprite) return fallback

bool Sprite2DScriptService::SetFrame(EntityID entity, uint32_t frame)
{
    KROM_SPRITE_OR(false);
    sprite->frame = frame;
    return true;
}

uint32_t Sprite2DScriptService::GetFrame(EntityID entity) const
{
    const SpriteComponent* sprite = m_world && m_world->IsAlive(entity) ? std::as_const(*m_world).Get<SpriteComponent>(entity) : nullptr;
    return sprite ? sprite->frame : 0u;
}

bool Sprite2DScriptService::SetImage(EntityID entity, std::string_view path)
{
    KROM_SPRITE_OR(false);
    sprite->image = std::string(path);
    return true;
}

std::string Sprite2DScriptService::GetImage(EntityID entity) const
{
    const SpriteComponent* sprite = m_world && m_world->IsAlive(entity) ? std::as_const(*m_world).Get<SpriteComponent>(entity) : nullptr;
    return sprite ? sprite->image : std::string{};
}

bool Sprite2DScriptService::SetColor(EntityID entity, const math::Vec4& srgb)
{
    KROM_SPRITE_OR(false);
    sprite->color = {std::clamp(srgb.x, 0.f, 1.f), std::clamp(srgb.y, 0.f, 1.f), std::clamp(srgb.z, 0.f, 1.f),
                     std::clamp(srgb.w, 0.f, 1.f)};
    return true;
}

bool Sprite2DScriptService::SetFlip(EntityID entity, bool flipX, bool flipY)
{
    KROM_SPRITE_OR(false);
    sprite->flipX = flipX;
    sprite->flipY = flipY;
    return true;
}

bool Sprite2DScriptService::SetOrder(EntityID entity, std::string_view layer, int order)
{
    KROM_SPRITE_OR(false);
    sprite->sortingLayer = layer.empty() ? std::string("Default") : std::string(layer);
    sprite->order = order;
    return true;
}

bool Sprite2DScriptService::SetVisible(EntityID entity, bool visible)
{
    KROM_SPRITE_OR(false);
    sprite->visible = visible;
    return true;
}

#undef KROM_SPRITE_OR

bool Sprite2DScriptService::SetPosition(EntityID entity, const math::Vec2& pixels)
{
    if (!m_world || !m_world->IsAlive(entity) || !std::isfinite(pixels.x) || !std::isfinite(pixels.y))
        return false;
    const Camera2DComponent camera = ActiveCamera(*m_world);
    TransformComponent* transform = m_world->Get<TransformComponent>(entity);
    if (!transform)
        return false;
    transform->localPosition = VirtualToWorld(camera, pixels.x, pixels.y, transform->localPosition.z);
    transform->dirty = true;
    return true;
}

math::Vec2 Sprite2DScriptService::GetPosition(EntityID entity) const
{
    if (!m_world || !m_world->IsAlive(entity))
        return {};
    const TransformComponent* transform = std::as_const(*m_world).Get<TransformComponent>(entity);
    return transform ? WorldToVirtual(ActiveCamera(*m_world), transform->localPosition) : math::Vec2{};
}

bool Sprite2DScriptService::PlayAnimation(EntityID sprite, std::string_view clip, bool restart)
{
    return m_world && PlaySpriteClip(*m_world, sprite, clip, restart);
}

bool Sprite2DScriptService::StopAnimation(EntityID sprite)
{
    return m_world && StopSpriteClip(*m_world, sprite);
}

bool Sprite2DScriptService::IsAnimationPlaying(EntityID sprite) const
{
    return m_world && IsSpriteClipPlaying(*m_world, sprite);
}

bool Sprite2DScriptService::SetAnimationSpeed(EntityID sprite, float speed)
{
    return m_world && SetSpriteClipSpeed(*m_world, sprite, speed);
}

bool Sprite2DScriptService::AnimationEvent(EntityID sprite, std::string_view event) const
{
    return m_events && HasSpriteAnimEvent(*m_events, sprite, event);
}

bool Sprite2DScriptService::Overlaps(EntityID a, EntityID b) const
{
    return m_world && Overlap2D(*m_world, a, b, m_lookup);
}

bool Sprite2DScriptService::PixelsTouch(EntityID a, EntityID b) const
{
    return m_world && PixelCollide2D(*m_world, a, b, m_lookup);
}

bool Sprite2DScriptService::CollisionEntered(EntityID entity, EntityID other) const
{
    return m_collisions && m_collisions->Entered(entity, other);
}

bool Sprite2DScriptService::CollisionExited(EntityID entity, EntityID other) const
{
    return m_collisions && m_collisions->Exited(entity, other);
}

bool Sprite2DScriptService::IsTouching(EntityID entity, EntityID other) const
{
    return m_collisions && m_collisions->Touching(entity, other);
}

EntityID Sprite2DScriptService::ColliderAt(const math::Vec2& pixels) const
{
    if (!m_world)
        return NULL_ENTITY;
    const math::Vec3 p = VirtualToWorld(ActiveCamera(*m_world), pixels.x, pixels.y);
    return FrontMost2D(*m_world, QueryPoint2D(*m_world, {p.x, p.y}, m_lookup), m_layers);
}

EntityID Sprite2DScriptService::Raycast(const math::Vec2& from, const math::Vec2& direction, float maxPixels,
                                        EntityID ignore, math::Vec2* hit) const
{
    if (!m_world || !std::isfinite(maxPixels) || maxPixels <= 0.f)
        return NULL_ENTITY;
    const Camera2DComponent camera = ActiveCamera(*m_world);
    const float ppu = camera.pixelsPerUnit > 0.f ? camera.pixelsPerUnit : 100.f;
    const math::Vec3 origin = VirtualToWorld(camera, from.x, from.y);
    // Virtual pixels point down, the world up.
    const auto result = Raycast2D(*m_world, {origin.x, origin.y}, {direction.x, -direction.y}, maxPixels / ppu,
                                  m_lookup, 0xFFFFFFFFu, ignore);
    if (!result)
        return NULL_ENTITY;
    if (hit)
        *hit = WorldToVirtual(camera, {result->point.x, result->point.y, 0.f});
    return result->entity;
}

namespace {

// A Rigidbody2D on the entity or above it (the topmost owns the shapes below).
bool HasBody2D(const ecs::World& world, EntityID entity)
{
    for (uint32_t depth = 0u; entity.IsValid() && world.IsAlive(entity) && depth < 1024u; ++depth)
    {
        if (world.Get<Rigidbody2DComponent>(entity))
            return true;
        const auto* parent = world.Get<ParentComponent>(entity);
        entity = parent ? parent->parent : NULL_ENTITY;
    }
    return false;
}

} // namespace

float Sprite2DScriptService::PixelsPerUnit() const
{
    if (!m_world)
        return 100.f;
    const Camera2DComponent camera = ActiveCamera(*m_world);
    return camera.pixelsPerUnit > 0.f ? camera.pixelsPerUnit : 100.f;
}

bool Sprite2DScriptService::SetVelocity2D(EntityID entity, const math::Vec2& pixelsPerSecond)
{
    return m_physics && m_world && HasBody2D(*m_world, entity) && m_physics->SetLinearVelocity(entity, PixelsToWorld2D(pixelsPerSecond, PixelsPerUnit()));
}

math::Vec2 Sprite2DScriptService::GetVelocity2D(EntityID entity) const
{
    math::Vec3 velocity{};
    if (!m_physics || !m_world || !HasBody2D(*m_world, entity) || !m_physics->GetLinearVelocity(entity, velocity))
        return {};
    return WorldToPixels2D(velocity, PixelsPerUnit());
}

bool Sprite2DScriptService::AddImpulse2D(EntityID entity, const math::Vec2& impulse)
{
    return m_physics && m_world && HasBody2D(*m_world, entity) && m_physics->AddImpulse(entity, PixelsToWorld2D(impulse, PixelsPerUnit()));
}

bool Sprite2DScriptService::AddForce2D(EntityID entity, const math::Vec2& force)
{
    return m_physics && m_world && HasBody2D(*m_world, entity) && m_physics->AddForce(entity, PixelsToWorld2D(force, PixelsPerUnit()));
}

bool Sprite2DScriptService::SetGravity2D(const math::Vec2& pixelsPerSecond2)
{
    return m_physics && m_physics->SetGravity(PixelsToWorld2D(pixelsPerSecond2, PixelsPerUnit()));
}

bool Sprite2DScriptService::SetTile(EntityID map, uint32_t column, uint32_t row, int tile)
{
    auto* tilemap = m_world && m_world->IsAlive(map) ? m_world->Get<TilemapComponent>(map) : nullptr;
    return tilemap && tilemap->Set(column, row, tile);
}

int Sprite2DScriptService::GetTile(EntityID map, uint32_t column, uint32_t row) const
{
    const auto* tilemap = m_world && m_world->IsAlive(map) ? std::as_const(*m_world).Get<TilemapComponent>(map) : nullptr;
    return tilemap ? tilemap->At(column, row) : kTileEmpty;
}

bool Sprite2DScriptService::TileAt(EntityID map, const math::Vec2& pixels, uint32_t& column, uint32_t& row) const
{
    if (!m_world)
        return false;
    const math::Vec3 p = VirtualToWorld(ActiveCamera(*m_world), pixels.x, pixels.y);
    return TilemapCellAt2D(*m_world, map, {p.x, p.y}, m_lookup, column, row);
}

bool Sprite2DScriptService::SetSpriteSize(EntityID entity, const math::Vec2& pixels)
{
    SpriteComponent* sprite = m_world && m_world->IsAlive(entity) ? m_world->Get<SpriteComponent>(entity) : nullptr;
    if (!sprite)
        return false;
    if (!std::isfinite(pixels.x) || !std::isfinite(pixels.y))
        return false;
    if (pixels.x <= 0.f && pixels.y <= 0.f)
    {
        sprite->drawMode = SpriteDrawMode::Simple;
        return true;
    }
    const float ppu = PixelsPerUnit();
    sprite->drawMode = SpriteDrawMode::Sliced;
    sprite->size = {std::max(pixels.x, 0.f) / ppu, std::max(pixels.y, 0.f) / ppu};
    return true;
}

bool Sprite2DScriptService::SetLight2D(EntityID entity, const math::Vec3& color, float intensity, float radiusPixels)
{
    auto* light = m_world && m_world->IsAlive(entity) ? m_world->Get<Light2DComponent>(entity) : nullptr;
    if (!light || !std::isfinite(intensity) || !std::isfinite(radiusPixels))
        return false;
    light->color = {std::clamp(color.x, 0.f, 1.f), std::clamp(color.y, 0.f, 1.f), std::clamp(color.z, 0.f, 1.f), 1.f};
    light->intensity = std::max(intensity, 0.f);
    if (radiusPixels > 0.f)
        light->radius = radiusPixels / PixelsPerUnit();
    return true;
}

bool Sprite2DScriptService::SetLight2DEnabled(EntityID entity, bool enabled)
{
    auto* light = m_world && m_world->IsAlive(entity) ? m_world->Get<Light2DComponent>(entity) : nullptr;
    if (!light)
        return false;
    light->enabled = enabled;
    return true;
}

bool Sprite2DScriptService::FillTiles(EntityID map, uint32_t column0, uint32_t row0, uint32_t column1, uint32_t row1,
                                      int tile)
{
    auto* tilemap = m_world && m_world->IsAlive(map) ? m_world->Get<TilemapComponent>(map) : nullptr;
    // At least one corner column and row inside the map; the rest is clipped.
    if (!tilemap || std::min(column0, column1) >= tilemap->columns || std::min(row0, row1) >= tilemap->rows)
        return false;
    const std::vector<TileCell> cells = TileRectCells(*tilemap, {column0, row0}, {column1, row1});
    SetTiles2D(*tilemap, cells, tile);
    return !cells.empty();
}

bool Sprite2DScriptService::PaintTerrain(EntityID map, uint32_t column, uint32_t row, const char* terrain)
{
    auto* tilemap = m_world && m_world->IsAlive(map) ? m_world->Get<TilemapComponent>(map) : nullptr;
    if (!tilemap || !m_lookup || column >= tilemap->columns || row >= tilemap->rows)
        return false;
    const auto tileset = m_lookup(tilemap->tileset);
    if (!tileset)
        return false;
    int32_t index = -1;
    if (terrain && *terrain)
    {
        for (size_t i = 0; i < tileset->sheet.terrains.size(); ++i)
            if (tileset->sheet.terrains[i].name == terrain)
                index = static_cast<int32_t>(i);
        if (index < 0)
            return false;
    }
    const TileCell cell{column, row};
    PaintTerrain2D(*tilemap, tileset->sheet, index, std::span<const TileCell>(&cell, 1u));
    return true;
}

bool Sprite2DScriptService::IsTileSolid(EntityID map, uint32_t column, uint32_t row) const
{
    const auto* tilemap = m_world && m_world->IsAlive(map) ? std::as_const(*m_world).Get<TilemapComponent>(map) : nullptr;
    if (!tilemap)
        return false;
    const int32_t tile = tilemap->At(column, row);
    if (tile < 0)
        return false;
    const auto tileset = m_lookup ? m_lookup(tilemap->tileset) : std::nullopt;
    return tileset && sprite2d::IsTileSolid(tileset->sheet, tile, tileset->FrameCount());
}

bool Sprite2DScriptService::SetLight2DShadows(EntityID entity, bool enabled, float strength)
{
    auto* light = m_world && m_world->IsAlive(entity) ? m_world->Get<Light2DComponent>(entity) : nullptr;
    if (!light || !std::isfinite(strength))
        return false;
    light->shadows = enabled;
    light->shadowStrength = std::clamp(strength, 0.f, 1.f);
    return true;
}

bool Sprite2DScriptService::SetShadowCaster2D(EntityID entity, bool enabled, bool selfShadow)
{
    if (!m_world || !m_world->IsAlive(entity))
        return false;
    if (auto* caster = m_world->Get<ShadowCaster2DComponent>(entity))
    {
        caster->enabled = enabled;
        caster->selfShadow = selfShadow;
        return true;
    }
    ShadowCaster2DComponent caster;
    caster.enabled = enabled;
    caster.selfShadow = selfShadow;
    m_world->Add<ShadowCaster2DComponent>(entity, caster);
    return true;
}

} // namespace engine::sprite2d
