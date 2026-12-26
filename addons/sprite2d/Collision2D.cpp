// =============================================================================
// KROM Engine - addons/sprite2d/Collision2D.cpp
// Shapes of entities in the world, queries and the per-frame pair update.
// =============================================================================
#include "addons/sprite2d/Collision2D.hpp"

#include "ecs/Components.hpp"
#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::sprite2d {

namespace {

using math::Vec2;

float SignedArea(const std::vector<Vec2>& points) noexcept
{
    float area = 0.f;
    for (size_t i = 0; i < points.size(); ++i)
    {
        const Vec2& a = points[i];
        const Vec2& b = points[(i + 1) % points.size()];
        area += a.x * b.y - a.y * b.x;
    }
    return 0.5f * area;
}

void FinishPolygon(WorldShape2D& shape)
{
    if (SignedArea(shape.points) < 0.f)
        std::reverse(shape.points.begin(), shape.points.end());
    Vec2 sum{};
    shape.bounds.min = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    shape.bounds.max = {-shape.bounds.min.x, -shape.bounds.min.y};
    for (const Vec2& p : shape.points)
    {
        sum += p;
        shape.bounds.min = {std::min(shape.bounds.min.x, p.x), std::min(shape.bounds.min.y, p.y)};
        shape.bounds.max = {std::max(shape.bounds.max.x, p.x), std::max(shape.bounds.max.y, p.y)};
    }
    shape.center = shape.points.empty() ? Vec2{} : sum * (1.f / static_cast<float>(shape.points.size()));
}

// The matrix collisions use: a root entity's own transform at once (a move in
// this tick counts before the transform system ran), else its world transform.
bool EntityMatrix(const ecs::World& world, EntityID entity, math::Mat4& out)
{
    const auto* transform = world.Get<TransformComponent>(entity);
    const auto* parent = world.Get<ParentComponent>(entity);
    if (transform && (!parent || !parent->parent.IsValid()))
    {
        out = math::Mat4::TRS(transform->localPosition, transform->localRotation, transform->localScale);
        return true;
    }
    if (const auto* worldTransform = world.Get<WorldTransformComponent>(entity))
    {
        out = worldTransform->matrix;
        return true;
    }
    return false;
}

// The local frame rectangle of a sprite (for the flip), or none.
struct LocalFrame
{
    bool valid = false;
    Vec2 center{};
    Vec2 topLeft{};
    bool flipX = false, flipY = false;
};

LocalFrame FrameOf(const SpriteComponent* sprite, const std::optional<SpritePicture>& picture)
{
    LocalFrame frame;
    SpriteFrameRect rect;
    if (!sprite || !picture || !SpriteFrame(picture->sheet, picture->width, picture->height, sprite->frame, rect))
        return frame;
    const math::Vec2 size = SpriteLocalSize(*sprite, *picture, rect);
    const float w = size.x, h = size.y;
    frame.valid = true;
    frame.topLeft = {-picture->sheet.pivot.x * w, picture->sheet.pivot.y * h};
    frame.center = {(0.5f - picture->sheet.pivot.x) * w, (picture->sheet.pivot.y - 0.5f) * h};
    frame.flipX = sprite->flipX;
    frame.flipY = sprite->flipY;
    return frame;
}

Vec2 Flip(const LocalFrame& frame, Vec2 p) noexcept
{
    // The picture is mirrored inside its frame: the shapes mirror around the frame centre.
    if (frame.flipX)
        p.x = 2.f * frame.center.x - p.x;
    if (frame.flipY)
        p.y = 2.f * frame.center.y - p.y;
    return p;
}

bool PixelShape(const SpriteComponent& sprite, const SpritePicture& picture, const math::Mat4& matrix,
                WorldShape2D& out, float snapUnit = 0.f)
{
    SpriteQuad quad;
    if (!picture.mask || !BuildSpriteQuad(sprite, picture, matrix, snapUnit, quad) || quad.frame.width == 0u ||
        quad.frame.height == 0u)
        return false;
    out = WorldShape2D{};
    out.kind = WorldShape2D::Kind::Pixel;
    out.mask = picture.mask;
    const Vec2 tl{quad.corners[0].x, quad.corners[0].y}, tr{quad.corners[1].x, quad.corners[1].y};
    const Vec2 bl{quad.corners[2].x, quad.corners[2].y}, br{quad.corners[3].x, quad.corners[3].y};
    out.origin = tl;
    out.stepX = (tr - tl) * (1.f / static_cast<float>(quad.frame.width));
    out.stepY = (bl - tl) * (1.f / static_cast<float>(quad.frame.height));
    out.frameX = quad.frame.x;
    out.frameY = quad.frame.y;
    out.frameWidth = quad.frame.width;
    out.frameHeight = quad.frame.height;
    out.flipX = sprite.flipX;
    out.flipY = sprite.flipY;
    out.points = {tl, bl, br, tr};
    FinishPolygon(out);
    return true;
}

Vec2 Mirror(const ColliderSpace2D& space, Vec2 p) noexcept
{
    // The picture is mirrored inside its frame: the shapes mirror around the frame centre.
    if (space.flipX)
        p.x = 2.f * space.frameCenter.x - p.x;
    if (space.flipY)
        p.y = 2.f * space.frameCenter.y - p.y;
    return p;
}

uint64_t PairKey(EntityID a, EntityID b) noexcept
{
    if (b < a)
        std::swap(a, b);
    return (static_cast<uint64_t>(a.value) << 32u) | b.value;
}

} // namespace

math::Vec2 ColliderSpace2D::ToWorld(const math::Vec2& local) const noexcept
{
    return placement.Apply(Mirror(*this, local));
}

math::Vec2 ColliderSpace2D::ToLocal(const math::Vec2& world) const noexcept
{
    return Mirror(*this, placement.Inverse(world));   // mirroring twice is the identity
}

bool BuildColliderSpace2D(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup,
                          ColliderSpace2D& out)
{
    math::Mat4 matrix;
    if (!world.IsAlive(entity) || !EntityMatrix(world, entity, matrix))
        return false;
    const auto* sprite = world.Get<SpriteComponent>(entity);
    std::optional<SpritePicture> picture;
    if (sprite && lookup)
        picture = lookup(sprite->image);
    const LocalFrame frame = FrameOf(sprite, picture);
    out = ColliderSpace2D{};
    out.placement = SpritePlacement(matrix);
    out.frameCenter = frame.center;
    out.flipX = frame.flipX;
    out.flipY = frame.flipY;
    return true;
}

bool BuildSpritePixelShape(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup,
                           WorldShape2D& out)
{
    if (!world.IsAlive(entity) || !lookup)
        return false;
    const auto* sprite = world.Get<SpriteComponent>(entity);
    math::Mat4 matrix;
    if (!sprite || !EntityMatrix(world, entity, matrix))
        return false;
    const auto picture = lookup(sprite->image);
    return picture && PixelShape(*sprite, *picture, matrix, out);
}

std::vector<Collider2DShape> TilemapRects2D(const TilemapComponent& map, const math::Vec2& tile,
                                           const SpriteSheet* sheet, uint32_t available)
{
    const auto solid = [&](uint32_t column, uint32_t row) {
        const int32_t t = map.At(column, row);
        return sheet ? IsTileSolid(*sheet, t, available) : t >= 0 && static_cast<uint32_t>(t) < available;
    };
    std::vector<Collider2DShape> out;
    if (tile.x <= 0.f || tile.y <= 0.f)
        return out;
    for (uint32_t row = 0; row < map.rows; ++row)
    {
        uint32_t column = 0;
        while (column < map.columns)
        {
            if (!solid(column, row))
            {
                ++column;
                continue;
            }
            const uint32_t first = column;
            while (column < map.columns && solid(column, row))
                ++column;
            Collider2DShape rect;
            rect.type = Collider2DShapeType::Rect;
            rect.size = {static_cast<float>(column - first) * tile.x, tile.y};
            rect.offset = {(static_cast<float>(first) + static_cast<float>(column - first) * 0.5f) * tile.x,
                           -(static_cast<float>(row) + 0.5f) * tile.y};
            out.push_back(rect);
        }
    }
    return out;
}

std::vector<Collider2DShape> DefaultCollider2DShapes(const ecs::World& world, EntityID entity,
                                                     const SpritePictureLookup& lookup)
{
    std::vector<Collider2DShape> out;
    if (!lookup)
        return out;
    if (const auto* map = world.Get<TilemapComponent>(entity))
    {
        if (const auto tileset = lookup(map->tileset))
            out = TilemapRects2D(*map, TileSize2D(*tileset), &tileset->sheet, tileset->FrameCount());
        return out;
    }
    const auto* sprite = world.Get<SpriteComponent>(entity);
    if (!sprite)
        return out;
    const auto picture = lookup(sprite->image);
    if (!picture)
        return out;
    SpriteFrameRect frame;
    if (sprite->drawMode == SpriteDrawMode::Sliced)
    {
        if (!SpriteFrame(picture->sheet, picture->width, picture->height, sprite->frame, frame))
            return out;
        const math::Vec2 size = SpriteLocalSize(*sprite, *picture, frame);
        Collider2DShape rect;
        rect.type = Collider2DShapeType::Rect;
        rect.size = size;
        rect.offset = {(0.5f - picture->sheet.pivot.x) * size.x, (picture->sheet.pivot.y - 0.5f) * size.y};
        out.push_back(rect);
        return out;
    }
    if (auto rect = RectFromSprite2D(*picture, sprite->frame, false))
        out.push_back(*rect);
    return out;
}

bool TilemapCellAt2D(const ecs::World& world, EntityID entity, const math::Vec2& worldPoint,
                     const SpritePictureLookup& lookup, uint32_t& column, uint32_t& row)
{
    const auto* map = world.IsAlive(entity) ? world.Get<TilemapComponent>(entity) : nullptr;
    math::Mat4 matrix;
    if (!map || !lookup || !EntityMatrix(world, entity, matrix))
        return false;
    const auto tileset = lookup(map->tileset);
    if (!tileset)
        return false;
    const math::Vec2 tile = TileSize2D(*tileset);
    if (tile.x <= 0.f || tile.y <= 0.f)
        return false;
    const math::Vec2 local = SpritePlacement(matrix).Inverse(worldPoint);
    const float c = std::floor(local.x / tile.x), r = std::floor(-local.y / tile.y);
    if (c < 0.f || r < 0.f || c >= static_cast<float>(map->columns) || r >= static_cast<float>(map->rows))
        return false;
    column = static_cast<uint32_t>(c);
    row = static_cast<uint32_t>(r);
    return true;
}

bool BuildWorldShapes2D(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup,
                        std::vector<WorldShape2D>& outShapes, float snapUnit)
{
    outShapes.clear();
    if (!world.IsAlive(entity) || !IsEntityActiveInHierarchy(world, entity))
        return false;
    const auto* collider = world.Get<Collider2DComponent>(entity);
    math::Mat4 matrix;
    if (!EntityMatrix(world, entity, matrix))
        return false;
    const auto* sprite = world.Get<SpriteComponent>(entity);
    std::optional<SpritePicture> picture;
    if (sprite && lookup)
        picture = lookup(sprite->image);
    const LocalFrame frame = FrameOf(sprite, picture);
    SpritePlacement2D placement = SpritePlacement(matrix);
    if (frame.valid || world.Get<TilemapComponent>(entity))
        placement.Snap(frame.topLeft, snapUnit);

    std::vector<Collider2DShape> shapes = collider ? collider->shapes : std::vector<Collider2DShape>{};
    if (shapes.empty())
    {
        // No shapes: the tiles of a tilemap or the rectangle of the sprite.
        shapes = DefaultCollider2DShapes(world, entity, lookup);
        if (shapes.empty())
            return false;
    }
    std::vector<WorldShape2D>& built = outShapes;
    for (const Collider2DShape& source : shapes)
    {
        WorldShape2D shape;
        switch (source.type)
        {
        case Collider2DShapeType::Rect:
        {
            const Vec2 h{std::abs(source.size.x) * 0.5f, std::abs(source.size.y) * 0.5f};
            const Vec2& o = source.offset;
            for (const Vec2& p : {Vec2{o.x - h.x, o.y - h.y}, Vec2{o.x + h.x, o.y - h.y}, Vec2{o.x + h.x, o.y + h.y},
                                  Vec2{o.x - h.x, o.y + h.y}})
                shape.points.push_back(placement.Apply(Flip(frame, p)));
            FinishPolygon(shape);
            break;
        }
        case Collider2DShapeType::Circle:
        {
            shape.kind = WorldShape2D::Kind::Circle;
            shape.center = placement.Apply(Flip(frame, source.offset));
            // A stretched circle stays a circle around the larger axis.
            shape.radius = std::abs(source.radius) * std::max(std::abs(placement.scaleX), std::abs(placement.scaleY));
            shape.bounds = {{shape.center.x - shape.radius, shape.center.y - shape.radius},
                            {shape.center.x + shape.radius, shape.center.y + shape.radius}};
            break;
        }
        case Collider2DShapeType::Polygon:
        {
            if (source.points.size() < 3u)
                continue;
            for (const Vec2& p : source.points)
                shape.points.push_back(placement.Apply(Flip(frame, p + source.offset)));
            FinishPolygon(shape);
            break;
        }
        case Collider2DShapeType::Pixel:
            if (!sprite || !picture || sprite->drawMode == SpriteDrawMode::Sliced ||
                !PixelShape(*sprite, *picture, matrix, shape, snapUnit))
                continue;
            break;
        }
        built.push_back(std::move(shape));
    }
    return !built.empty();
}

bool BuildBody2D(const ecs::World& world, EntityID entity, const SpritePictureLookup& lookup, Body2D& out)
{
    const auto* collider = world.IsAlive(entity) ? world.Get<Collider2DComponent>(entity) : nullptr;
    if (!collider)
        return false;
    out = Body2D{};
    out.entity = entity;
    out.trigger = collider->trigger;
    out.layerBit = 1u << std::min(collider->layer, kCollider2DLayerCount - 1u);
    out.mask = collider->mask;
    if (!BuildWorldShapes2D(world, entity, lookup, out.shapes))
        return false;
    out.bounds = out.shapes.front().bounds;
    for (const WorldShape2D& shape : out.shapes)
    {
        out.bounds.min = {std::min(out.bounds.min.x, shape.bounds.min.x), std::min(out.bounds.min.y, shape.bounds.min.y)};
        out.bounds.max = {std::max(out.bounds.max.x, shape.bounds.max.x), std::max(out.bounds.max.y, shape.bounds.max.y)};
    }
    return true;
}

bool BodiesOverlap2D(const Body2D& a, const Body2D& b, Contact2D* contact)
{
    if (!a.bounds.Overlaps(b.bounds))
        return false;
    bool hit = false;
    Contact2D deepest;
    deepest.depth = -1.f;
    for (const WorldShape2D& sa : a.shapes)
        for (const WorldShape2D& sb : b.shapes)
        {
            Contact2D c;
            if (!ShapesOverlap2D(sa, sb, contact ? &c : nullptr))
                continue;
            if (!contact)
                return true;
            hit = true;
            if (c.depth > deepest.depth)
                deepest = c;
        }
    if (hit && contact)
        *contact = deepest;
    return hit;
}

bool Overlap2D(const ecs::World& world, EntityID a, EntityID b, const SpritePictureLookup& lookup, Contact2D* contact)
{
    if (a == b)
        return false;
    Body2D bodyA, bodyB;
    return BuildBody2D(world, a, lookup, bodyA) && BuildBody2D(world, b, lookup, bodyB) &&
           BodiesOverlap2D(bodyA, bodyB, contact);
}

bool PixelCollide2D(const ecs::World& world, EntityID a, EntityID b, const SpritePictureLookup& lookup)
{
    if (a == b || !IsEntityActiveInHierarchy(world, a) || !IsEntityActiveInHierarchy(world, b))
        return false;
    WorldShape2D shapeA, shapeB;
    return BuildSpritePixelShape(world, a, lookup, shapeA) && BuildSpritePixelShape(world, b, lookup, shapeB) &&
           ShapesOverlap2D(shapeA, shapeB);
}

std::vector<EntityID> QueryPoint2D(const ecs::World& world, const math::Vec2& point, const SpritePictureLookup& lookup,
                                   uint32_t layerMask)
{
    std::vector<EntityID> found;
    world.View<Collider2DComponent>([&](EntityID id, const Collider2DComponent&) {
        Body2D body;
        if (!BuildBody2D(world, id, lookup, body) || !(body.layerBit & layerMask))
            return;
        if (point.x < body.bounds.min.x || point.x > body.bounds.max.x || point.y < body.bounds.min.y ||
            point.y > body.bounds.max.y)
            return;
        for (const WorldShape2D& shape : body.shapes)
            if (ShapeContainsPoint2D(shape, point))
            {
                found.push_back(id);
                return;
            }
    });
    return found;
}

EntityID FrontMost2D(const ecs::World& world, const std::vector<EntityID>& entities, const SpriteLayers* layers)
{
    EntityID best = NULL_ENTITY;
    uint32_t bestLayer = 0u;
    int32_t bestOrder = 0;
    for (const EntityID id : entities)
    {
        const auto* sprite = world.Get<SpriteComponent>(id);
        const uint32_t layer = sprite && layers ? layers->IndexOf(sprite->sortingLayer) : 0u;
        const int32_t order = sprite ? sprite->order : 0;
        if (!best.IsValid() || layer > bestLayer || (layer == bestLayer && order > bestOrder) ||
            (layer == bestLayer && order == bestOrder && best < id))
        {
            best = id;
            bestLayer = layer;
            bestOrder = order;
        }
    }
    return best;
}

std::optional<RayHit2D> Raycast2D(const ecs::World& world, const math::Vec2& origin, const math::Vec2& dir,
                                  float maxDistance, const SpritePictureLookup& lookup, uint32_t layerMask,
                                  EntityID ignore)
{
    const float length = dir.Length();
    if (length < 1e-12f || !(maxDistance > 0.f))
        return std::nullopt;
    const Vec2 unit = dir * (1.f / length);
    std::optional<RayHit2D> best;
    world.View<Collider2DComponent>([&](EntityID id, const Collider2DComponent&) {
        if (id == ignore)
            return;
        Body2D body;
        if (!BuildBody2D(world, id, lookup, body) || !(body.layerBit & layerMask))
            return;
        const float limit = best ? best->distance : maxDistance;
        for (const WorldShape2D& shape : body.shapes)
        {
            Vec2 normal;
            const auto t = RaycastShape2D(shape, origin, unit, best ? best->distance : limit, &normal);
            if (t && (!best || *t < best->distance))
                best = RayHit2D{id, origin + unit * *t, normal, *t};
        }
    });
    return best;
}

void Collision2DWorld::Clear()
{
    m_contacts.clear();
    m_triggers.clear();
    m_events.clear();
}

void Collision2DWorld::Update(const ecs::World& world, const SpritePictureLookup& lookup)
{
    m_events.clear();
    std::vector<Body2D> bodies;
    world.View<Collider2DComponent>([&](EntityID id, const Collider2DComponent&) {
        Body2D body;
        if (BuildBody2D(world, id, lookup, body))
            bodies.push_back(std::move(body));
    });
    // Sweep over x: only bodies whose x ranges overlap are tested.
    std::sort(bodies.begin(), bodies.end(), [](const Body2D& a, const Body2D& b) {
        return a.bounds.min.x < b.bounds.min.x || (a.bounds.min.x == b.bounds.min.x && a.entity < b.entity);
    });
    std::unordered_set<uint64_t> contacts, triggers;
    for (size_t i = 0; i < bodies.size(); ++i)
        for (size_t j = i + 1; j < bodies.size() && bodies[j].bounds.min.x <= bodies[i].bounds.max.x; ++j)
        {
            const Body2D& a = bodies[i];
            const Body2D& b = bodies[j];
            if (!(a.layerBit & b.mask) || !(b.layerBit & a.mask) || !BodiesOverlap2D(a, b))
                continue;
            const uint64_t key = PairKey(a.entity, b.entity);
            contacts.insert(key);
            if (a.trigger || b.trigger)
                triggers.insert(key);
        }
    auto split = [](uint64_t key) {
        return std::pair{EntityID{static_cast<uint32_t>(key >> 32u)}, EntityID{static_cast<uint32_t>(key)}};
    };
    for (const uint64_t key : contacts)
        if (!m_contacts.contains(key))
        {
            const auto [a, b] = split(key);
            m_events.push_back({a, b, Collision2DPhase::Enter, triggers.contains(key)});
        }
    for (const uint64_t key : m_contacts)
        if (!contacts.contains(key))
        {
            const auto [a, b] = split(key);
            m_events.push_back({a, b, Collision2DPhase::Exit, m_triggers.contains(key)});
        }
    // The same order every frame (sets have none).
    std::sort(m_events.begin(), m_events.end(), [](const Collision2DEvent& x, const Collision2DEvent& y) {
        return x.phase != y.phase ? x.phase < y.phase : x.a != y.a ? x.a < y.a : x.b < y.b;
    });
    m_contacts = std::move(contacts);
    m_triggers = std::move(triggers);
}

bool Collision2DWorld::HasEvent(EntityID entity, EntityID other, Collision2DPhase phase) const noexcept
{
    for (const Collision2DEvent& e : m_events)
        if (e.phase == phase && (e.a == entity || e.b == entity) &&
            (!other.IsValid() || e.a == other || e.b == other))
            return true;
    return false;
}

bool Collision2DWorld::Entered(EntityID entity, EntityID other) const noexcept
{
    return HasEvent(entity, other, Collision2DPhase::Enter);
}

bool Collision2DWorld::Exited(EntityID entity, EntityID other) const noexcept
{
    return HasEvent(entity, other, Collision2DPhase::Exit);
}

bool Collision2DWorld::Touching(EntityID entity, EntityID other) const noexcept
{
    if (other.IsValid())
        return entity != other && m_contacts.contains(PairKey(entity, other));
    for (const uint64_t key : m_contacts)
        if (static_cast<uint32_t>(key >> 32u) == entity.value || static_cast<uint32_t>(key) == entity.value)
            return true;
    return false;
}

std::vector<EntityID> Collision2DWorld::Contacts(EntityID entity) const
{
    std::vector<EntityID> out;
    for (const uint64_t key : m_contacts)
    {
        const EntityID a{static_cast<uint32_t>(key >> 32u)}, b{static_cast<uint32_t>(key)};
        if (a == entity)
            out.push_back(b);
        else if (b == entity)
            out.push_back(a);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace engine::sprite2d
