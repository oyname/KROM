// =============================================================================
// KROM Engine - tests/test_physics2d.cpp
// 2D physics through Jolt (doc/PLAN_2D.md step 6): Rigidbody2DComponent and the
// Collider2D shapes as a shape source of the physics addon; bodies stay in the
// plane; velocities of the scripts in virtual pixels.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/physics/PhysicsComponents.hpp"
#include "addons/physics/PhysicsWorld.hpp"
#include "addons/script/IPhysicsService.hpp"
#include "addons/sprite2d/Physics2D.hpp"
#include "addons/sprite2d/Sprite2DScriptService.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteSerialization.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "serialization/SceneSerializer.hpp"

#include <cmath>

using namespace engine;
using namespace engine::sprite2d;

namespace {

ecs::ComponentMetaRegistry MakeRegistry()
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterCameraComponents(registry);
    RegisterPhysicsComponents(registry);
    RegisterSprite2DComponents(registry);
    return registry;
}

EntityID Spawn(ecs::World& world, const math::Vec2& position, const Collider2DShape& shape)
{
    const EntityID e = world.CreateEntity();
    world.Add<TransformComponent>(e).localPosition = {position.x, position.y, 0.f};
    Collider2DComponent collider;
    collider.shapes.push_back(shape);
    world.Add<Collider2DComponent>(e, collider);
    return e;
}

Collider2DShape Rect(float w, float h)
{
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Rect;
    shape.size = {w, h};
    return shape;
}

Collider2DShape Circle(float r)
{
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Circle;
    shape.radius = r;
    return shape;
}

void Simulate(physics::PhysicsWorld& physics, ecs::World& world, float seconds)
{
    const int frames = static_cast<int>(seconds * 60.f);
    for (int i = 0; i < frames; ++i)
        physics.Update(world, 1.f / 60.f);
}

// Only a turn about Z (the screen axis).
bool Planar(const TransformComponent& t)
{
    return std::fabs(t.localPosition.z) < 1e-3f && std::fabs(t.localRotation.x) < 1e-3f &&
           std::fabs(t.localRotation.y) < 1e-3f;
}

// The scripts' physics over the PhysicsWorld (as the game simulation does it).
class PhysicsAdapter final : public script::IPhysicsService
{
public:
    explicit PhysicsAdapter(physics::PhysicsWorld& physics) : m_physics(physics) {}
    bool AddForce(EntityID e, const math::Vec3& f) override { return m_physics.AddForce(e, f); }
    bool AddImpulse(EntityID e, const math::Vec3& i) override { return m_physics.AddImpulse(e, i); }
    bool SetLinearVelocity(EntityID e, const math::Vec3& v) override { return m_physics.SetLinearVelocity(e, v); }
    bool GetLinearVelocity(EntityID e, math::Vec3& v) const override { return m_physics.GetLinearVelocity(e, v); }
    bool SetGravity(const math::Vec3& g) override { return m_physics.SetGravity(g); }
    math::Vec3 GetGravity() const override { return m_physics.Gravity(); }

private:
    physics::PhysicsWorld& m_physics;
};

// A box and a circle fall onto a floor without body (static) and lie on it, in the plane.
void TestFallOntoFloor(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    Spawn(world, {0.f, 0.f}, Rect(20.f, 1.f));                  // top at y = 0.5
    const EntityID box = Spawn(world, {-2.f, 4.f}, Rect(1.f, 1.f));
    world.Add<Rigidbody2DComponent>(box);
    const EntityID ball = Spawn(world, {2.f, 6.f}, Circle(0.5f));
    world.Add<Rigidbody2DComponent>(ball);
    // A scaled sprite: the circle scales with X/Y, not with the depth (radius 5 * 0.05 = 0.25).
    const EntityID small = Spawn(world, {6.f, 3.f}, Circle(5.f));
    world.Get<TransformComponent>(small)->localScale = {0.05f, 0.05f, 1.f};
    world.Add<Rigidbody2DComponent>(small);

    Physics2DShapes shapes;
    physics::PhysicsWorld physics;
    CHECK(ctx, physics.Initialize());
    physics.SetShapeSource(&shapes);
    Simulate(physics, world, 3.f);

    CHECK_EQ(ctx, physics.BodyCount(), size_t{4});
    const auto* s = world.Get<TransformComponent>(small);
    CHECK(ctx, std::fabs(s->localPosition.y - 0.75f) < 0.05f && std::fabs(s->localPosition.x - 6.f) < 0.5f);
    const auto* b = world.Get<TransformComponent>(box);
    const auto* c = world.Get<TransformComponent>(ball);
    CHECK(ctx, std::fabs(b->localPosition.y - 1.f) < 0.05f);
    CHECK(ctx, std::fabs(c->localPosition.y - 1.f) < 0.05f);
    CHECK(ctx, Planar(*b) && Planar(*c));
}

// A ball pushed sideways rolls (turns about Z) and stays in the plane; with
// fixedRotation a box slides without turning.
void TestRollAndFixedRotation(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    Spawn(world, {0.f, 0.f}, Rect(40.f, 1.f));
    const EntityID ball = Spawn(world, {0.f, 1.f}, Circle(0.5f));
    world.Add<Rigidbody2DComponent>(ball);
    const EntityID box = Spawn(world, {-5.f, 1.f}, Rect(1.f, 1.f));
    Rigidbody2DComponent fixed;
    fixed.fixedRotation = true;
    fixed.friction = 1.f;
    world.Add<Rigidbody2DComponent>(box, fixed);

    Physics2DShapes shapes;
    physics::PhysicsWorld physics;
    CHECK(ctx, physics.Initialize());
    physics.SetShapeSource(&shapes);
    physics.Sync(world);
    CHECK(ctx, physics.SetLinearVelocity(ball, {3.f, 0.f, 0.f}));
    CHECK(ctx, physics.SetLinearVelocity(box, {3.f, 0.f, 3.f}));   // z is not allowed
    Simulate(physics, world, 1.f);

    const auto* c = world.Get<TransformComponent>(ball);
    const auto* b = world.Get<TransformComponent>(box);
    CHECK(ctx, c->localPosition.x > 0.5f);
    CHECK(ctx, std::fabs(c->localRotation.z) > 0.05f);   // it rolled
    CHECK(ctx, Planar(*c) && Planar(*b));
    CHECK(ctx, std::fabs(b->localRotation.z) < 1e-3f);    // never turns
}

// Polygons and pixels become hulls, triggers no body; the body follows a removed collider.
void TestShapeKinds(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    Spawn(world, {0.f, 0.f}, Rect(20.f, 1.f));
    Collider2DShape triangle;
    triangle.type = Collider2DShapeType::Polygon;
    triangle.points = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.f, 0.5f}};
    const EntityID tri = Spawn(world, {0.f, 3.f}, triangle);
    world.Add<Rigidbody2DComponent>(tri);
    const EntityID zone = Spawn(world, {4.f, 3.f}, Rect(1.f, 1.f));
    world.Get<Collider2DComponent>(zone)->trigger = true;
    world.Add<Rigidbody2DComponent>(zone);

    Physics2DShapes shapes;
    physics::PhysicsWorld physics;
    CHECK(ctx, physics.Initialize());
    physics.SetShapeSource(&shapes);
    Simulate(physics, world, 2.f);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{2});   // floor and triangle
    CHECK(ctx, physics.HasBody(tri) && !physics.HasBody(zone));
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(tri)->localPosition.y - 1.f) < 0.05f);

    // Static body type, then no source: the shapes are gone.
    world.Get<Rigidbody2DComponent>(tri)->type = Body2DType::Static;
    physics.Sync(world);
    CHECK(ctx, physics.HasBody(tri));
    physics.SetShapeSource(nullptr);
    physics.Sync(world);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{0});
}

// The scripts' 2D physics: pixels per second (y down) to world units and back.
void TestScriptVelocity(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID camera = world.CreateEntity();
    world.Add<TransformComponent>(camera);
    CameraComponent main;
    main.isMainCamera = true;
    world.Add<CameraComponent>(camera, main);
    Camera2DComponent camera2d;
    camera2d.pixelsPerUnit = 50.f;
    world.Add<Camera2DComponent>(camera, camera2d);
    const EntityID box = Spawn(world, {0.f, 10.f}, Rect(1.f, 1.f));
    world.Add<Rigidbody2DComponent>(box).gravityScale = 0.f;

    Physics2DShapes shapes;
    physics::PhysicsWorld physics;
    CHECK(ctx, physics.Initialize());
    physics.SetShapeSource(&shapes);
    physics.Sync(world);
    PhysicsAdapter adapter(physics);
    Sprite2DScriptService service;
    service.SetWorld(&world);
    service.SetPhysics(&adapter);

    CHECK(ctx, service.SetVelocity2D(box, {100.f, 50.f}));   // 2 units right, 1 unit down
    math::Vec3 world3{};
    CHECK(ctx, physics.GetLinearVelocity(box, world3));
    CHECK(ctx, std::fabs(world3.x - 2.f) < 1e-3f && std::fabs(world3.y + 1.f) < 1e-3f);
    const math::Vec2 back = service.GetVelocity2D(box);
    CHECK(ctx, std::fabs(back.x - 100.f) < 0.1f && std::fabs(back.y - 50.f) < 0.1f);
    CHECK(ctx, service.SetGravity2D({0.f, 500.f}));
    CHECK(ctx, std::fabs(physics.Gravity().y + 10.f) < 1e-3f);
    CHECK(ctx, !service.SetVelocity2D(camera, {1.f, 1.f}));   // no body
}

// Rigidbody2DComponent in the scene file.
void TestSerialization(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID e = world.CreateEntity();
    world.Add<TransformComponent>(e);
    Rigidbody2DComponent body;
    body.type = Body2DType::Kinematic;
    body.mass = 3.f;
    body.friction = 0.2f;
    body.restitution = 0.7f;
    body.gravityScale = 0.5f;
    body.fixedRotation = true;
    world.Add<Rigidbody2DComponent>(e, body);

    serialization::SceneSerializer serializer(world);
    RegisterSprite2DSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("S");
    ecs::World loaded(registry);
    serialization::SceneDeserializer deserializer(loaded);
    RegisterSprite2DDeserializationHandlers(deserializer);
    CHECK(ctx, deserializer.DeserializeFromJson(json).success);
    bool found = false;
    loaded.View<Rigidbody2DComponent>([&](EntityID, const Rigidbody2DComponent& read) { found = read == body; });
    CHECK(ctx, found);
}


// A tilemap with a collider is a static floor of its filled cells: a box over a
// filled cell lands on it, one over a gap falls to the row below.
void TestTilemapFloor(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID map = world.CreateEntity();
    world.Add<TransformComponent>(map).localPosition = {-5.f, 0.f, 0.f};
    TilemapComponent tiles;
    tiles.tileset = "tiles.png";
    tiles.columns = 10u;
    tiles.rows = 2u;
    tiles.tiles.assign(20u, kTileEmpty);
    for (uint32_t c = 0; c < 10u; ++c)
        tiles.Set(c, 1u, 1);          // row 1: y -1 .. -2
    tiles.Set(0u, 0u, 0);             // row 0: one cell at x -5 .. -4, y 0 .. -1
    tiles.Set(5u, 0u, 2);             // outside the two-frame sheet, still a gap
    world.Add<TilemapComponent>(map, tiles);
    world.Add<Collider2DComponent>(map);
    const EntityID onCell = Spawn(world, {-4.5f, 4.f}, Rect(0.5f, 0.5f));
    world.Add<Rigidbody2DComponent>(onCell);
    const EntityID inGap = Spawn(world, {0.5f, 4.f}, Rect(0.5f, 0.5f));
    world.Add<Rigidbody2DComponent>(inGap);

    Physics2DShapes shapes;
    shapes.SetPictureLookup([](const std::string& path) -> std::optional<SpritePicture> {
        if (path != "tiles.png")
            return std::nullopt;
        SpritePicture picture;   // two 100 x 100 tiles, 1 unit each
        picture.width = 200u;
        picture.height = 100u;
        picture.sheet.image = path;
        picture.sheet.frameWidth = 100u;
        picture.sheet.frameHeight = 100u;
        return picture;
    });
    physics::PhysicsWorld physics;
    CHECK(ctx, physics.Initialize());
    physics.SetShapeSource(&shapes);
    Simulate(physics, world, 3.f);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{3});
    const auto* a = world.Get<TransformComponent>(onCell);
    const auto* b = world.Get<TransformComponent>(inGap);
    CHECK(ctx, std::fabs(a->localPosition.y - 0.25f) < 0.05f);
    CHECK(ctx, std::fabs(b->localPosition.y + 0.75f) < 0.05f);
    CHECK(ctx, Planar(*a) && Planar(*b));
}

} // namespace

int RunPhysics2DTests()
{
    test::TestSuite suite("Physics2D");
    suite.Add("Box and circle fall onto a floor, in the plane", TestFallOntoFloor)
        .Add("Rolling ball and fixed rotation", TestRollAndFixedRotation)
        .Add("Polygon hull, trigger without body, static, no source", TestShapeKinds)
        .Add("Script velocity and gravity in pixels", TestScriptVelocity)
        .Add("Rigidbody2D serialization", TestSerialization);
    suite.Add("Tilemap cells are a static floor", TestTilemapFloor);
    return suite.Run();
}
