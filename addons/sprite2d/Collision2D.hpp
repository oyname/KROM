#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/Collision2D.hpp
// 2D collision without a physics engine (doc/PLAN_2D.md, step 5): rectangles,
// circles, convex polygons and pixel masks of sprites, on the 2D plane in world
// units (y up). Shapes move, turn and scale with the entity like its sprite
// (SpritePlacement) and follow the sprite's flip.
//
//   Overlap2D       colliders of two entities touch (with normal and depth)
//   PixelCollide2D  the solid pixels of two sprites touch (giDX2D ImagesCollide),
//                   colliders or not
//   QueryPoint2D / Raycast2D   what is at a point / along a ray
//   Collision2DWorld           all pairs each frame: enter/exit events, touching
//
// Pixel shapes test the pixel centres of one sprite against the other; a pixel
// shape against a polygon or circle has no depth (normal between the centres).
// =============================================================================
#include "addons/sprite2d/SpriteBatch.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

namespace engine::ecs { class World; }

namespace engine::sprite2d {

struct Aabb2D
{
    math::Vec2 min{}, max{};
    [[nodiscard]] bool Overlaps(const Aabb2D& o) const noexcept
    {
        return min.x <= o.max.x && o.min.x <= max.x && min.y <= o.max.y && o.min.y <= max.y;
    }
};

// A shape placed in the world.
struct WorldShape2D
{
    enum class Kind : uint8_t { Polygon, Circle, Pixel };
    Kind kind = Kind::Polygon;
    std::vector<math::Vec2> points;   // Polygon (and Pixel: the 4 frame corners), counter-clockwise
    math::Vec2 center{};              // Circle centre; Polygon/Pixel: mean of the points
    float radius = 0.f;               // Circle
    Aabb2D bounds;
    // Pixel: frame pixel (i, j) has its centre at origin + stepX * (i + 0.5) + stepY * (j + 0.5).
    std::shared_ptr<const SpriteAlphaMask> mask;
    math::Vec2 origin{}, stepX{}, stepY{};
    uint32_t frameX = 0u, frameY = 0u, frameWidth = 0u, frameHeight = 0u;   // in the picture
    bool flipX = false, flipY = false;
    [[nodiscard]] bool SolidFramePixel(uint32_t i, uint32_t j) const noexcept;
    // Pixel: whether the frame pixel under a world point is solid.
    [[nodiscard]] bool PixelAt(const math::Vec2& world) const noexcept;
};

struct Body2D
{
    EntityID entity;
    std::vector<WorldShape2D> shapes;
    Aabb2D bounds;
    bool trigger = false;
    uint32_t layerBit = 1u;
    uint32_t mask = 0xFFFFFFFFu;
};

struct Contact2D
{
    math::Vec2 normal{};   // from the first entity to the second, unit length
    float depth = 0.f;     // how far the second must move along normal to come free (0 for pixels)
};

// Where the shapes of an entity's collider lie: its placement and the sprite's flip.
struct ColliderSpace2D
{
    SpritePlacement2D placement;
    math::Vec2 frameCenter{};   // the flip mirrors around it (local units)
    bool flipX = false, flipY = false;
    [[nodiscard]] math::Vec2 ToWorld(const math::Vec2& local) const noexcept;
    [[nodiscard]] math::Vec2 ToLocal(const math::Vec2& world) const noexcept;
};
bool BuildColliderSpace2D(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup,
                          ColliderSpace2D& out);

// The shapes of an entity in the world as its collider has them (without a
// collider or shapes: the tiles or the sprite rectangle). False when none.
// Only rendering supplies a snap unit. Physics stays in continuous world space.
bool BuildWorldShapes2D(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup,
                        std::vector<WorldShape2D>& outShapes, float snapUnit = 0.f);
// The shapes of an entity's Collider2DComponent in the world; false without collider,
// world transform or (for sprite shapes) a loaded picture. Inactive entities give false.
bool BuildBody2D(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup, Body2D& out);
// The sprite's current frame as a pixel shape (no collider needed); false without picture or mask.
bool BuildSpritePixelShape(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup,
                           WorldShape2D& out);

[[nodiscard]] bool ShapesOverlap2D(const WorldShape2D& a, const WorldShape2D& b, Contact2D* contact = nullptr);
[[nodiscard]] bool ShapeContainsPoint2D(const WorldShape2D& shape, const math::Vec2& point);
// Distance along dir (unit length) to where the ray enters the shape; nullopt = misses within maxDistance.
[[nodiscard]] std::optional<float> RaycastShape2D(const WorldShape2D& shape, const math::Vec2& origin,
                                                  const math::Vec2& dir, float maxDistance,
                                                  math::Vec2* normal = nullptr);
[[nodiscard]] bool BodiesOverlap2D(const Body2D& a, const Body2D& b, Contact2D* contact = nullptr);

bool Overlap2D(const ecs::World& world, EntityID a, EntityID b, const SpritePictureLookup& lookup,
               Contact2D* contact = nullptr);
bool PixelCollide2D(const ecs::World& world, EntityID a, EntityID b, const SpritePictureLookup& lookup);
// Entities whose colliders contain the point and whose layer is in layerMask.
[[nodiscard]] std::vector<EntityID> QueryPoint2D(const ecs::World& world, const math::Vec2& point,
                                                 const SpritePictureLookup& lookup, uint32_t layerMask = 0xFFFFFFFFu);

// The one drawn in front (sorting layer, then order, then the later entity); NULL_ENTITY when empty.
[[nodiscard]] EntityID FrontMost2D(const ecs::World& world, const std::vector<EntityID>& entities,
                                   const SpriteLayers* layers = nullptr);

struct RayHit2D
{
    EntityID entity;
    math::Vec2 point{};
    math::Vec2 normal{};
    float distance = 0.f;
};
// The nearest collider along the ray (dir need not be unit length); ignore is skipped.
[[nodiscard]] std::optional<RayHit2D> Raycast2D(const ecs::World& world, const math::Vec2& origin,
                                                const math::Vec2& dir, float maxDistance,
                                                const SpritePictureLookup& lookup,
                                                uint32_t layerMask = 0xFFFFFFFFu, EntityID ignore = NULL_ENTITY);

// Convex hull, counter-clockwise, without collinear points.
[[nodiscard]] std::vector<math::Vec2> ConvexHull2D(std::vector<math::Vec2> points);
// Fewer points (at most maxPoints) by dropping the corner that changes the area least.
[[nodiscard]] std::vector<math::Vec2> SimplifyHull2D(std::vector<math::Vec2> hull, size_t maxPoints);
// A polygon shape around the solid pixels of one frame of a picture, in the
// sprite's local units (pivot and pixels per unit of the sheet); nullopt when the frame is empty.
[[nodiscard]] std::optional<Collider2DShape> PolygonFromAlpha2D(const SpritePicture& picture, uint32_t frame,
                                                                size_t maxPoints = 8u);
// The rectangle of the solid pixels of a frame (the whole frame without a mask), local units.
[[nodiscard]] std::optional<Collider2DShape> RectFromSprite2D(const SpritePicture& picture, uint32_t frame,
                                                              bool solidOnly = true);

// The shapes of a collider without own shapes, local units: the filled cells of
// a tilemap (runs of a row as one rectangle), the size of a sliced sprite or
// the frame of a sprite. Empty when nothing is known (picture not loaded).
[[nodiscard]] std::vector<Collider2DShape> DefaultCollider2DShapes(const ecs::World& world, EntityID entity,
                                                                   const SpritePictureLookup& lookup);
// The rectangles of the solid cells of a tilemap, local units; a row's runs are
// merged. With the tile set's sheet, tiles marked not solid (water ...) are left
// out; without it every filled cell counts.
[[nodiscard]] std::vector<Collider2DShape> TilemapRects2D(const TilemapComponent& map, const math::Vec2& tileSize,
                                                          const SpriteSheet* sheet = nullptr,
                                                          uint32_t available = UINT32_MAX);
// Which cell of a tilemap is under a world point; false outside the grid.
bool TilemapCellAt2D(const ecs::World& world, EntityID map, const math::Vec2& worldPoint,
                     const SpritePictureLookup& lookup, uint32_t& column, uint32_t& row);

enum class Collision2DPhase : uint8_t { Enter, Exit };
struct Collision2DEvent
{
    EntityID a, b;          // a < b
    Collision2DPhase phase = Collision2DPhase::Enter;
    bool trigger = false;   // one of the two is a trigger
};

// All colliders of a world against each other, once per frame (sweep over x,
// layers and masks of both must agree). Keeps who touches whom between updates.
class Collision2DWorld
{
public:
    void Update(const ecs::World& world, const SpritePictureLookup& lookup);
    void Clear();

    // Events of the last update.
    [[nodiscard]] const std::vector<Collision2DEvent>& Events() const noexcept { return m_events; }
    // other = NULL_ENTITY: with anyone.
    [[nodiscard]] bool Entered(EntityID entity, EntityID other = NULL_ENTITY) const noexcept;
    [[nodiscard]] bool Exited(EntityID entity, EntityID other = NULL_ENTITY) const noexcept;
    [[nodiscard]] bool Touching(EntityID entity, EntityID other = NULL_ENTITY) const noexcept;
    [[nodiscard]] std::vector<EntityID> Contacts(EntityID entity) const;

private:
    [[nodiscard]] bool HasEvent(EntityID entity, EntityID other, Collision2DPhase phase) const noexcept;
    std::unordered_set<uint64_t> m_contacts;   // (smaller id << 32) | larger id
    std::unordered_set<uint64_t> m_triggers;   // contacts where one is a trigger
    std::vector<Collision2DEvent> m_events;
};

} // namespace engine::sprite2d
