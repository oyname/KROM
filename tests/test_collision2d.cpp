// =============================================================================
// KROM Engine - tests/test_collision2d.cpp
// 2D collision of the sprite addon: shapes (separating axes), pixel masks,
// bodies of entities (scale, turn, flip), queries, enter/exit pairs, hulls,
// serialization and the script service.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/Sprite2DScriptService.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteSerialization.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "serialization/SceneSerializer.hpp"

#include <cmath>
#include <memory>
#include <string>

using namespace engine;
using namespace engine::sprite2d;

namespace {

bool Near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

ecs::ComponentMetaRegistry MakeRegistry()
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterCameraComponents(registry);
    RegisterSprite2DComponents(registry);
    return registry;
}

// 8 x 8 pictures at 8 pixels per unit (1 x 1 unit, pivot in the centre):
// solid.png all solid, ring.png a 1-pixel border, half.png the left half;
// dot.png is 2 x 2 solid (0.25 units).
std::shared_ptr<const SpriteAlphaMask> Mask(uint32_t w, uint32_t h, bool (*solid)(uint32_t, uint32_t))
{
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u, 255u);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
            rgba[(static_cast<size_t>(y) * w + x) * 4u + 3u] = solid(x, y) ? 255u : 0u;
    return std::make_shared<const SpriteAlphaMask>(BuildSpriteAlphaMask(w, h, rgba.data()));
}

SpritePictureLookup Lookup()
{
    static const auto solid = Mask(8u, 8u, [](uint32_t, uint32_t) { return true; });
    static const auto ring = Mask(8u, 8u, [](uint32_t x, uint32_t y) { return x == 0u || y == 0u || x == 7u || y == 7u; });
    static const auto half = Mask(8u, 8u, [](uint32_t x, uint32_t) { return x < 4u; });
    static const auto dot = Mask(2u, 2u, [](uint32_t, uint32_t) { return true; });
    return [](const std::string& path) -> std::optional<SpritePicture> {
        SpritePicture picture;
        picture.sheet.image = path;
        picture.sheet.pixelsPerUnit = 8.f;
        picture.width = picture.height = 8u;
        if (path == "solid.png") picture.mask = solid;
        else if (path == "ring.png") picture.mask = ring;
        else if (path == "half.png") picture.mask = half;
        else if (path == "dot.png") { picture.mask = dot; picture.width = picture.height = 2u; }
        else return std::nullopt;
        return picture;
    };
}

EntityID AddSprite(ecs::World& world, const char* image, float x, float y, bool collider = true)
{
    const EntityID id = world.CreateEntity();
    TransformComponent transform;
    transform.localPosition = {x, y, 0.f};
    world.Add<TransformComponent>(id, transform);
    SpriteComponent sprite;
    sprite.image = image;
    world.Add<SpriteComponent>(id, sprite);
    if (collider)
        world.Add<Collider2DComponent>(id);
    return id;
}

void MoveTo(ecs::World& world, EntityID id, float x, float y)
{
    world.Get<TransformComponent>(id)->localPosition = {x, y, 0.f};
}

WorldShape2D Box(float cx, float cy, float hw, float hh, float angle = 0.f)
{
    WorldShape2D shape;
    const float c = std::cos(angle), s = std::sin(angle);
    for (const math::Vec2& p : {math::Vec2{-hw, -hh}, math::Vec2{hw, -hh}, math::Vec2{hw, hh}, math::Vec2{-hw, hh}})
        shape.points.push_back({cx + c * p.x - s * p.y, cy + s * p.x + c * p.y});
    shape.center = {cx, cy};
    shape.bounds = {{cx - 2.f * std::max(hw, hh), cy - 2.f * std::max(hw, hh)}, {cx + 2.f * std::max(hw, hh), cy + 2.f * std::max(hw, hh)}};
    return shape;
}

WorldShape2D Circle(float cx, float cy, float r)
{
    WorldShape2D shape;
    shape.kind = WorldShape2D::Kind::Circle;
    shape.center = {cx, cy};
    shape.radius = r;
    shape.bounds = {{cx - r, cy - r}, {cx + r, cy + r}};
    return shape;
}

void TestShapes(test::TestContext& ctx)
{
    Contact2D contact;
    CHECK(ctx, ShapesOverlap2D(Box(0.f, 0.f, 0.5f, 0.5f), Box(0.9f, 0.f, 0.5f, 0.5f), &contact));
    CHECK(ctx, Near(contact.depth, 0.1f) && Near(contact.normal.x, 1.f) && Near(contact.normal.y, 0.f));
    CHECK(ctx, !ShapesOverlap2D(Box(0.f, 0.f, 0.5f, 0.5f), Box(1.f, 0.f, 0.5f, 0.5f)));   // touching edges
    CHECK(ctx, !ShapesOverlap2D(Box(0.f, 0.f, 0.5f, 0.5f), Box(1.2f, 0.f, 0.5f, 0.5f)));
    // A turned square: the bounds overlap, the shapes do not.
    CHECK(ctx, !ShapesOverlap2D(Box(0.f, 0.f, 0.5f, 0.5f, 0.785398f), Box(1.15f, 1.15f, 0.5f, 0.5f)));
    CHECK(ctx, ShapesOverlap2D(Box(0.f, 0.f, 0.5f, 0.5f, 0.785398f), Box(1.05f, 0.f, 0.5f, 0.5f)));
    // Circles.
    CHECK(ctx, ShapesOverlap2D(Circle(0.f, 0.f, 0.5f), Circle(0.8f, 0.f, 0.5f), &contact));
    CHECK(ctx, Near(contact.depth, 0.2f) && Near(contact.normal.x, 1.f));
    CHECK(ctx, !ShapesOverlap2D(Circle(0.f, 0.f, 0.5f), Circle(1.1f, 0.f, 0.5f)));
    // Circle against the corner of a square.
    CHECK(ctx, !ShapesOverlap2D(Box(0.f, 0.f, 0.5f, 0.5f), Circle(0.9f, 0.9f, 0.5f)));
    CHECK(ctx, ShapesOverlap2D(Box(0.f, 0.f, 0.5f, 0.5f), Circle(0.8f, 0.8f, 0.5f), &contact));
    CHECK(ctx, contact.normal.x > 0.5f && contact.normal.y > 0.5f);
    // Points and rays.
    CHECK(ctx, ShapeContainsPoint2D(Box(0.f, 0.f, 0.5f, 0.5f, 0.3f), {0.f, 0.4f}));
    CHECK(ctx, !ShapeContainsPoint2D(Box(0.f, 0.f, 0.5f, 0.5f, 0.785398f), {0.6f, 0.6f}));
    math::Vec2 normal;
    const auto t = RaycastShape2D(Box(0.f, 0.f, 0.5f, 0.5f), {-5.f, 0.f}, {1.f, 0.f}, 10.f, &normal);
    CHECK(ctx, t && Near(*t, 4.5f) && Near(normal.x, -1.f));
    CHECK(ctx, !RaycastShape2D(Box(0.f, 0.f, 0.5f, 0.5f), {-5.f, 0.f}, {1.f, 0.f}, 4.f));
    CHECK(ctx, !RaycastShape2D(Box(0.f, 0.f, 0.5f, 0.5f), {-5.f, 2.f}, {1.f, 0.f}, 10.f));
    const auto tc = RaycastShape2D(Circle(0.f, 0.f, 1.f), {0.f, -3.f}, {0.f, 1.f}, 10.f, &normal);
    CHECK(ctx, tc && Near(*tc, 2.f) && Near(normal.y, -1.f));
}

void TestPixels(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const SpritePictureLookup lookup = Lookup();
    // No colliders needed for pixel-exact collision.
    const EntityID ring = AddSprite(world, "ring.png", 0.f, 0.f, false);
    const EntityID dot = AddSprite(world, "dot.png", 0.f, 0.f, false);
    CHECK(ctx, !PixelCollide2D(world, ring, dot, lookup));   // inside the hollow middle
    MoveTo(world, dot, 0.44f, 0.f);
    CHECK(ctx, PixelCollide2D(world, ring, dot, lookup));    // on the border
    CHECK(ctx, PixelCollide2D(world, dot, ring, lookup));
    MoveTo(world, dot, 0.7f, 0.f);
    CHECK(ctx, !PixelCollide2D(world, ring, dot, lookup));

    // The flip mirrors the solid half.
    const EntityID half = AddSprite(world, "half.png", 5.f, 0.f, false);
    MoveTo(world, dot, 5.25f, 0.f);
    CHECK(ctx, !PixelCollide2D(world, half, dot, lookup));
    world.Get<SpriteComponent>(half)->flipX = true;
    CHECK(ctx, PixelCollide2D(world, half, dot, lookup));
    // Turned half a turn: the solid half is on the right as well.
    world.Get<SpriteComponent>(half)->flipX = false;
    world.Get<TransformComponent>(half)->localRotation = math::Quat::FromAxisAngleDeg({0.f, 0.f, 1.f}, 180.f);
    CHECK(ctx, PixelCollide2D(world, half, dot, lookup));

    // A pixel shape against a rectangle collider.
    const EntityID wall = AddSprite(world, "solid.png", 10.f, 0.f, false);
    Collider2DComponent pixels;
    pixels.shapes.push_back({});
    pixels.shapes[0].type = Collider2DShapeType::Pixel;
    world.Add<Collider2DComponent>(wall, pixels);
    Collider2DComponent box;
    box.shapes.push_back({});
    box.shapes[0].size = {0.2f, 0.2f};
    const EntityID probe = world.CreateEntity();
    TransformComponent transform;
    // Pixels count at their centres: the last column's centre is at 10.4375.
    transform.localPosition = {10.5f, 0.f, 0.f};
    world.Add<TransformComponent>(probe, transform);
    world.Add<Collider2DComponent>(probe, box);
    CHECK(ctx, Overlap2D(world, wall, probe, lookup));
    MoveTo(world, probe, 10.65f, 0.f);
    CHECK(ctx, !Overlap2D(world, wall, probe, lookup));
}

void TestBodies(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const SpritePictureLookup lookup = Lookup();
    // No shapes: the frame rectangle, scaled with the entity.
    const EntityID a = AddSprite(world, "solid.png", 0.f, 0.f);
    const EntityID b = AddSprite(world, "solid.png", 0.9f, 0.f);
    Contact2D contact;
    CHECK(ctx, Overlap2D(world, a, b, lookup, &contact));
    CHECK(ctx, Near(contact.depth, 0.1f) && Near(contact.normal.x, 1.f));
    MoveTo(world, b, 1.5f, 0.f);
    CHECK(ctx, !Overlap2D(world, a, b, lookup));
    world.Get<TransformComponent>(a)->localScale = {2.f, 1.f, 1.f};   // -1 .. 1 against 1 .. 2: touching
    CHECK(ctx, !Overlap2D(world, a, b, lookup));
    world.Get<TransformComponent>(a)->localScale = {2.2f, 1.f, 1.f};
    CHECK(ctx, Overlap2D(world, a, b, lookup));
    world.Get<TransformComponent>(a)->localScale = {1.f, 1.f, 1.f};

    // A shape off the centre follows the flip around the frame centre.
    Collider2DComponent right;
    Collider2DShape shape;
    shape.size = {0.25f, 0.25f};
    shape.offset = {0.375f, 0.f};
    right.shapes.push_back(shape);
    *world.Get<Collider2DComponent>(a) = right;
    MoveTo(world, b, 0.95f, 0.f);   // b from 0.45 meets the shape (0.25 .. 0.5)
    CHECK(ctx, Overlap2D(world, a, b, lookup));
    world.Get<SpriteComponent>(a)->flipX = true;
    CHECK(ctx, !Overlap2D(world, a, b, lookup));

    // Inactive entities do not collide; polygons and circles build.
    world.Get<SpriteComponent>(a)->flipX = false;
    world.Add<ActiveComponent>(a, ActiveComponent{false});
    CHECK(ctx, !Overlap2D(world, a, b, lookup));
    world.Get<ActiveComponent>(a)->active = true;
    Collider2DComponent mixed;
    Collider2DShape circle;
    circle.type = Collider2DShapeType::Circle;
    circle.radius = 0.25f;
    Collider2DShape polygon;
    polygon.type = Collider2DShapeType::Polygon;
    polygon.points = {{0.f, 0.f}, {0.f, 0.5f}, {0.5f, 0.f}};   // clockwise: turned around when built
    mixed.shapes = {circle, polygon};
    *world.Get<Collider2DComponent>(a) = mixed;
    Body2D body;
    CHECK(ctx, BuildBody2D(world, a, lookup, body));
    CHECK_EQ(ctx, body.shapes.size(), size_t{2});
    CHECK(ctx, ShapeContainsPoint2D(body.shapes[1], {0.1f, 0.1f}));
    CHECK(ctx, Near(body.bounds.max.x, 0.5f) && Near(body.bounds.min.x, -0.25f));
}

void TestQueries(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const SpritePictureLookup lookup = Lookup();
    const EntityID back = AddSprite(world, "solid.png", 0.f, 0.f);
    const EntityID front = AddSprite(world, "solid.png", 0.3f, 0.f);
    const EntityID far = AddSprite(world, "solid.png", 3.f, 0.f);
    world.Get<SpriteComponent>(front)->order = 5;
    const auto found = QueryPoint2D(world, {0.2f, 0.f}, lookup);
    CHECK_EQ(ctx, found.size(), size_t{2});
    CHECK(ctx, FrontMost2D(world, found) == front);
    CHECK(ctx, QueryPoint2D(world, {2.f, 0.f}, lookup).empty());
    world.Get<Collider2DComponent>(far)->layer = 3;
    CHECK(ctx, QueryPoint2D(world, {3.f, 0.f}, lookup, ~(1u << 3u)).empty());
    CHECK_EQ(ctx, QueryPoint2D(world, {3.f, 0.f}, lookup).size(), size_t{1});

    const auto hit = Raycast2D(world, {-5.f, 0.f}, {2.f, 0.f}, 20.f, lookup);
    CHECK(ctx, hit && hit->entity == back && Near(hit->distance, 4.5f) && Near(hit->point.x, -0.5f));
    const auto skip = Raycast2D(world, {-5.f, 0.f}, {1.f, 0.f}, 20.f, lookup, 0xFFFFFFFFu, back);
    CHECK(ctx, skip && skip->entity == front);
    const auto fromRight = Raycast2D(world, {10.f, 0.f}, {-1.f, 0.f}, 20.f, lookup);
    CHECK(ctx, fromRight && fromRight->entity == far && Near(fromRight->normal.x, 1.f));
    CHECK(ctx, !Raycast2D(world, {-5.f, 3.f}, {1.f, 0.f}, 20.f, lookup));
}

void TestPairs(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const SpritePictureLookup lookup = Lookup();
    const EntityID player = AddSprite(world, "solid.png", 0.f, 0.f);
    const EntityID coin = AddSprite(world, "solid.png", 3.f, 0.f);
    const EntityID ghost = AddSprite(world, "solid.png", 0.2f, 0.f);
    world.Get<Collider2DComponent>(coin)->trigger = true;
    // The ghost is on layer 2, the player does not collide with it.
    world.Get<Collider2DComponent>(ghost)->layer = 2;
    world.Get<Collider2DComponent>(player)->mask = ~(1u << 2u);

    Collision2DWorld pairs;
    pairs.Update(world, lookup);
    CHECK(ctx, pairs.Events().empty());
    CHECK(ctx, !pairs.Touching(player, ghost));

    MoveTo(world, coin, 0.5f, 0.f);
    pairs.Update(world, lookup);
    CHECK(ctx, pairs.Entered(player, coin) && pairs.Entered(coin) && pairs.Touching(player));
    CHECK(ctx, !pairs.Entered(player, ghost));
    CHECK(ctx, pairs.Events().size() == 2u);   // player-coin, coin-ghost
    for (const Collision2DEvent& e : pairs.Events())
        CHECK(ctx, e.trigger && e.a < e.b);
    CHECK(ctx, (pairs.Contacts(coin) == std::vector<EntityID>{player, ghost}) ||
                   (pairs.Contacts(coin) == std::vector<EntityID>{ghost, player}));

    pairs.Update(world, lookup);   // still touching: no events
    CHECK(ctx, pairs.Events().empty() && pairs.Touching(player, coin));

    MoveTo(world, coin, 5.f, 0.f);
    pairs.Update(world, lookup);
    CHECK(ctx, pairs.Exited(player, coin) && !pairs.Touching(player, coin));

    // Destroyed while touching: exit next update.
    MoveTo(world, coin, 0.5f, 0.f);
    pairs.Update(world, lookup);
    world.DestroyEntity(coin);
    pairs.Update(world, lookup);
    CHECK(ctx, pairs.Exited(player, coin));
    pairs.Clear();
    CHECK(ctx, !pairs.Touching(player));
}

void TestHulls(test::TestContext& ctx)
{
    const auto hull = ConvexHull2D({{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}, {0.5f, 0.5f}, {0.5f, 0.f}});
    CHECK_EQ(ctx, hull.size(), size_t{4});
    float area = 0.f;
    for (size_t i = 0; i < hull.size(); ++i)
        area += hull[i].x * hull[(i + 1) % hull.size()].y - hull[i].y * hull[(i + 1) % hull.size()].x;
    CHECK(ctx, area > 0.f);   // counter-clockwise
    std::vector<math::Vec2> circle;
    for (int i = 0; i < 32; ++i)
        circle.push_back({std::cos(0.19635f * i), std::sin(0.19635f * i)});
    CHECK_EQ(ctx, SimplifyHull2D(ConvexHull2D(circle), 8u).size(), size_t{8});

    // The half picture: a polygon over the left half, a rectangle there too.
    const auto picture = Lookup()("half.png");
    const auto polygon = picture ? PolygonFromAlpha2D(*picture, 0u) : std::nullopt;
    CHECK(ctx, polygon && polygon->type == Collider2DShapeType::Polygon && polygon->points.size() == 4u);
    if (polygon)
        for (const math::Vec2& p : polygon->points)
            CHECK(ctx, p.x <= 1e-4f && p.x >= -0.5f - 1e-4f);
    const auto rect = picture ? RectFromSprite2D(*picture, 0u) : std::nullopt;
    CHECK(ctx, rect && Near(rect->offset.x, -0.25f) && Near(rect->size.x, 0.5f) && Near(rect->size.y, 1.f));
    const auto whole = picture ? RectFromSprite2D(*picture, 0u, false) : std::nullopt;
    CHECK(ctx, whole && Near(whole->offset.x, 0.f) && Near(whole->size.x, 1.f));

    // Colour key: the key colour counts as empty.
    const uint8_t rgba[8] = {255, 0, 255, 255, 10, 20, 30, 255};
    const uint8_t key[3] = {255, 0, 255};
    const SpriteAlphaMask mask = BuildSpriteAlphaMask(2u, 1u, rgba, key);
    CHECK(ctx, !mask.Test(0u, 0u) && mask.Test(1u, 0u) && !mask.Test(2u, 0u));
}

void TestSerialization(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World first(registry);
    const EntityID id = first.CreateEntity();
    Collider2DComponent collider;
    collider.trigger = true;
    collider.layer = 7u;
    collider.mask = 0x0F0Fu;
    Collider2DShape rect;
    rect.offset = {0.25f, -0.5f};
    rect.size = {1.5f, 0.75f};
    Collider2DShape circle;
    circle.type = Collider2DShapeType::Circle;
    circle.radius = 0.3f;
    Collider2DShape polygon;
    polygon.type = Collider2DShapeType::Polygon;
    polygon.points = {{0.f, 0.f}, {1.f, 0.f}, {0.f, 1.f}};
    Collider2DShape pixel;
    pixel.type = Collider2DShapeType::Pixel;
    collider.shapes = {rect, circle, polygon, pixel};
    first.Add<Collider2DComponent>(id, collider);

    serialization::SceneSerializer serializer(first);
    RegisterSprite2DSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("S");
    ecs::World second(registry);
    serialization::SceneDeserializer deserializer(second);
    RegisterSprite2DDeserializationHandlers(deserializer);
    CHECK(ctx, deserializer.DeserializeFromJson(json).success);
    const Collider2DComponent* loaded = nullptr;
    second.View<Collider2DComponent>([&](EntityID, const Collider2DComponent& c) { loaded = &c; });
    CHECK(ctx, loaded && *loaded == collider);
}

void TestScriptService(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const SpritePictureLookup lookup = Lookup();
    // Without a 2D camera one virtual pixel is 1/100 unit, y down.
    const EntityID a = AddSprite(world, "solid.png", 0.f, 0.f);
    const EntityID b = AddSprite(world, "solid.png", 0.9f, 0.f);
    const EntityID ringA = AddSprite(world, "ring.png", 10.f, 0.f, false);
    const EntityID dot = AddSprite(world, "dot.png", 10.44f, 0.f, false);
    Collision2DWorld pairs;
    Sprite2DScriptService service;
    service.SetWorld(&world);
    service.SetCollision(&pairs, lookup);
    pairs.Update(world, lookup);

    CHECK(ctx, service.Overlaps(a, b));
    CHECK(ctx, service.CollisionEntered(a, b) && service.CollisionEntered(b, NULL_ENTITY));
    CHECK(ctx, service.IsTouching(a, b) && !service.CollisionExited(a, NULL_ENTITY));
    CHECK(ctx, service.PixelsTouch(ringA, dot));
    CHECK(ctx, service.ColliderAt({45.f, 0.f}) == b);   // in both: the later entity is in front at equal order
    CHECK(ctx, service.ColliderAt({-40.f, 0.f}) == a);
    CHECK(ctx, !service.ColliderAt({0.f, 300.f}).IsValid());
    math::Vec2 hit;
    CHECK(ctx, service.Raycast({-500.f, 0.f}, {1.f, 0.f}, 1000.f, NULL_ENTITY, &hit) == a);
    CHECK(ctx, Near(hit.x, -50.f, 0.1f) && Near(hit.y, 0.f, 0.1f));
    CHECK(ctx, service.Raycast({-500.f, 0.f}, {1.f, 0.f}, 1000.f, a, nullptr) == b);
    CHECK(ctx, !service.Raycast({-500.f, 0.f}, {1.f, 0.f}, 100.f, NULL_ENTITY, nullptr).IsValid());
    // Pixels point down: a ray up from below hits.
    CHECK(ctx, service.Raycast({0.f, 300.f}, {0.f, -1.f}, 1000.f, NULL_ENTITY, &hit).IsValid());
    CHECK(ctx, Near(hit.y, 50.f, 0.1f));
}

} // namespace

int RunCollision2DTests()
{
    test::TestSuite suite("Collision2D");
    suite
        .Add("Shapes overlap by separating axes, points and rays", TestShapes)
        .Add("Pixel masks collide pixel-exact, with flip and turn", TestPixels)
        .Add("Bodies of entities: frame rectangle, scale, flip, inactive", TestBodies)
        .Add("Point and ray queries, layers and the front-most sprite", TestQueries)
        .Add("Pairs report enter and exit once, layers and triggers", TestPairs)
        .Add("Hulls, rectangles and polygons from alpha, colour key", TestHulls)
        .Add("Collider 2D serialization round trip", TestSerialization)
        .Add("Script service: overlaps, hits, point and ray in pixels", TestScriptService);
    return suite.Run();
}
