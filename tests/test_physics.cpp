// =============================================================================
// KROM Engine - tests/test_physics.cpp
// Tests fuer das Physics-Addon (PhysicsWorld, Komponenten-Serialisierung).
// =============================================================================
#include "TestFramework.hpp"

#include "addons/physics/PhysicsComponents.hpp"
#include "addons/physics/PhysicsSerialization.hpp"
#include "addons/physics/PhysicsWorld.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "core/FixedTimestep.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cmath>

using namespace engine;
using namespace engine::physics;

namespace {

ecs::ComponentMetaRegistry MakePhysicsRegistry()
{
    ecs::ComponentMetaRegistry reg;
    RegisterCoreComponents(reg);
    RegisterPhysicsComponents(reg);
    return reg;
}

EntityID SpawnBox(ecs::World& world, const math::Vec3& position, const math::Vec3& halfExtents,
                  EntityID parent = NULL_ENTITY)
{
    const EntityID e = world.CreateEntity();
    world.Add<TransformComponent>(e).localPosition = position;
    OBBComponent obb{};
    obb.halfExtents = halfExtents;
    world.Add<OBBComponent>(e, obb);
    if (parent.IsValid())
        world.Add<ParentComponent>(e, ParentComponent{ parent });
    return e;
}

void Simulate(PhysicsWorld& physics, ecs::World& world, float seconds)
{
    const int frames = static_cast<int>(seconds * 60.f);
    for (int i = 0; i < frames; ++i)
        physics.Update(world, 1.f / 60.f);
}

void TestBoxFallsOntoStaticFloor(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    SpawnBox(world, { 0.f, 0.f, 0.f }, { 10.f, 0.5f, 10.f });            // Boden, Oberkante y = 0.5
    const EntityID box = SpawnBox(world, { 0.f, 5.f, 0.f }, { 0.5f, 0.5f, 0.5f });
    world.Add<RigidBodyComponent>(box);

    PhysicsWorld physics;
    CHECK(ctx, physics.Initialize());
    Simulate(physics, world, 3.f);

    CHECK_EQ(ctx, physics.BodyCount(), size_t{2});
    const auto* tc = world.Get<TransformComponent>(box);
    CHECK(ctx, std::fabs(tc->localPosition.y - 1.0f) < 0.05f);   // liegt auf dem Boden
    CHECK(ctx, tc->dirty);
}

void TestDisabledAndDestroyedBodies(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID box = SpawnBox(world, { 0.f, 5.f, 0.f }, { 0.5f, 0.5f, 0.5f });
    world.Add<RigidBodyComponent>(box).enabled = false;

    PhysicsWorld physics;
    physics.Initialize();
    Simulate(physics, world, 0.5f);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{0});
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(box)->localPosition.y - 5.f) < 1e-6f);

    world.Get<RigidBodyComponent>(box)->enabled = true;
    physics.Sync(world);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{1});

    world.DestroyEntity(box);
    physics.Sync(world);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{0});
}

void TestCollisionMatrixUsesBodyLayers(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    RegisterMeshRendererComponents(reg);
    ecs::World world(reg);
    SpawnBox(world, {0.f, 0.f, 0.f}, {10.f, .5f, 10.f});
    const auto drop = [&](float x, uint32_t layer) {
        const EntityID box = SpawnBox(world, {x, 5.f, 0.f}, {.5f, .5f, .5f});
        world.Add<RigidBodyComponent>(box);
        world.Add<MeshComponent>(box).layerMask = 1u << layer;
        return box;
    };
    const auto falling = drop(-2.f, 31);
    const auto stopping = drop(2.f, 0);
    PhysicsSettings settings;
    settings.collisionMask[0] &= ~(1u << 31);
    settings.collisionMask[31] &= ~1u;
    PhysicsWorld physics;
    CHECK(ctx, physics.Initialize(settings));
    Simulate(physics, world, 2.f);
    CHECK(ctx, world.Get<TransformComponent>(falling)->localPosition.y < -1.f);
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(stopping)->localPosition.y - 1.f) < .05f);
}

void TestChildCollidersFormOneBody(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    SpawnBox(world, { 0.f, 0.f, 0.f }, { 10.f, 0.5f, 10.f });
    const EntityID root = world.CreateEntity();
    world.Add<TransformComponent>(root).localPosition = { 0.f, 5.f, 0.f };
    world.Add<RigidBodyComponent>(root);
    const EntityID left  = SpawnBox(world, { -1.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, root);
    const EntityID right = SpawnBox(world, {  1.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, root);

    PhysicsWorld physics;
    physics.Initialize();
    Simulate(physics, world, 3.f);

    CHECK_EQ(ctx, physics.BodyCount(), size_t{2});   // Boden + ein zusammengesetzter Koerper
    CHECK(ctx, physics.HasBody(left));
    CHECK(ctx, physics.HasBody(right));
    // Nur die Rigidbody-Entity wird bewegt, die Kinder behalten ihre lokale Pose.
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(root)->localPosition.y - 1.0f) < 0.05f);
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(left)->localPosition.x + 1.f) < 1e-6f);
}

void TestImpulseMovesDynamicBody(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID box = SpawnBox(world, { 0.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f });
    world.Add<RigidBodyComponent>(box).gravityScale = 0.f;
    const EntityID wall = SpawnBox(world, { 5.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f });

    PhysicsWorld physics;
    physics.Initialize();
    physics.Sync(world);
    CHECK(ctx,  physics.AddImpulse(box, { 2.f, 0.f, 0.f }));   // 1 kg → 2 m/s
    CHECK(ctx, !physics.AddImpulse(wall, { 1.f, 0.f, 0.f }));  // statisch
    Simulate(physics, world, 0.5f);

    math::Vec3 velocity{};
    CHECK(ctx, physics.GetLinearVelocity(box, velocity));
    CHECK(ctx, std::fabs(velocity.x - 2.f) < 0.1f);
    CHECK(ctx, world.Get<TransformComponent>(box)->localPosition.x > 0.8f);
}

void TestCommandsBeforeFirstSyncAreQueued(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    // Wie ein im selben Frame gespawntes Prefab: Rigidbody + Collider-Kind,
    // Physik hat noch keinen Sync gesehen.
    const EntityID root = world.CreateEntity();
    world.Add<TransformComponent>(root);
    world.Add<RigidBodyComponent>(root).gravityScale = 0.f;
    const EntityID child = SpawnBox(world, { 0.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, root);

    PhysicsWorld physics;
    physics.Initialize();
    CHECK(ctx, !physics.HasBody(root));
    CHECK(ctx, physics.AddImpulse(child, { 3.f, 0.f, 0.f }));   // vorgemerkt, ueber das Kind

    physics.Update(world, 1.f / 60.f);
    math::Vec3 velocity{};
    CHECK(ctx, physics.GetLinearVelocity(root, velocity));
    CHECK(ctx, std::fabs(velocity.x - 3.f) < 0.05f);

    // Statischer Koerper lehnt ab, unbekannte Entity ohne Koerper verfaellt still.
    const EntityID wall = SpawnBox(world, { 10.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f });
    const EntityID empty = world.CreateEntity();
    physics.Sync(world);
    CHECK(ctx, !physics.AddImpulse(wall, { 1.f, 0.f, 0.f }));
    CHECK(ctx, physics.AddForce(empty, { 1.f, 0.f, 0.f }));
    physics.Sync(world);   // darf nichts tun / nicht abstuerzen
    CHECK(ctx, !physics.HasBody(empty));
}

void TestCollisionEventsEnterOncePerBodyPair(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID floor = SpawnBox(world, { 0.f, 0.f, 0.f }, { 10.f, 0.5f, 10.f });
    // Zusammengesetzter Koerper: zwei Kind-Boxen landen gleichzeitig.
    const EntityID root = world.CreateEntity();
    world.Add<TransformComponent>(root).localPosition = { 0.f, 3.f, 0.f };
    world.Add<RigidBodyComponent>(root);
    SpawnBox(world, { -1.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, root);
    SpawnBox(world, {  1.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, root);

    PhysicsWorld physics;
    physics.Initialize();
    std::vector<CollisionEvent> events;
    for (int i = 0; i < 180; ++i)
    {
        physics.Update(world, 1.f / 60.f);
        const auto frame = physics.TakeCollisionEvents();
        events.insert(events.end(), frame.begin(), frame.end());
    }

    int enters = 0, exits = 0;
    for (const CollisionEvent& e : events)
    {
        const bool pair = (e.a == root && e.b == floor) || (e.a == floor && e.b == root);
        CHECK(ctx, pair);
        e.enter ? ++enters : ++exits;
    }
    CHECK_EQ(ctx, enters, 1);   // nicht pro Kind-Box
    CHECK_EQ(ctx, exits, 0);    // liegt ruhig auf (auch nach dem Einschlafen)

    auto countEvents = [&](float seconds, int& outEnters, int& outExits) {
        outEnters = outExits = 0;
        for (int i = 0; i < static_cast<int>(seconds * 60.f); ++i)
        {
            physics.Update(world, 1.f / 60.f);
            for (const CollisionEvent& e : physics.TakeCollisionEvents())
                e.enter ? ++outEnters : ++outExits;
        }
    };

    // Aufwecken ohne Abheben: kein Exit/Enter.
    CHECK(ctx, physics.AddImpulse(root, { 0.2f, 0.f, 0.f }));
    countEvents(0.25f, enters, exits);
    CHECK_EQ(ctx, enters, 0);
    CHECK_EQ(ctx, exits, 0);

    // Abheben: Exit, nach der Landung wieder Enter.
    CHECK(ctx, physics.AddImpulse(root, { 0.f, 8.f, 0.f }));
    countEvents(0.3f, enters, exits);
    CHECK_EQ(ctx, exits, 1);
    countEvents(3.f, enters, exits);
    CHECK_EQ(ctx, enters, 1);

    // Koerper verschwindet → Beruehrung endet mit einem Exit.
    world.DestroyEntity(root);
    physics.Sync(world);
    const auto afterDestroy = physics.TakeCollisionEvents();
    CHECK_EQ(ctx, afterDestroy.size(), size_t{1});
    CHECK(ctx, !afterDestroy.empty() && !afterDestroy[0].enter);

    // Reset verwirft ohne Events.
    physics.Reset();
    CHECK(ctx, physics.TakeCollisionEvents().empty());
}

void TestCharacterWalksAndJumps(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    SpawnBox(world, { 0.f, -0.5f, 0.f }, { 20.f, 0.5f, 20.f });          // Boden, Oberkante y = 0
    SpawnBox(world, { 3.f, 0.15f, 0.f }, { 1.f, 0.15f, 2.f });            // Stufe 0.3 m hoch bei x 2..4
    const EntityID hero = world.CreateEntity();
    world.Add<TransformComponent>(hero).localPosition = { 0.f, 0.5f, 0.f };
    world.Add<CharacterControllerComponent>(hero);
    world.Get<TransformComponent>(hero)->localRotation = math::Quat::FromEulerDeg(0.f, 45.f, 0.f);

    PhysicsWorld physics;
    physics.Initialize();
    Simulate(physics, world, 1.f);
    CHECK_EQ(ctx, physics.CharacterCount(), size_t{1});
    CHECK_EQ(ctx, physics.BodyCount(), size_t{2});                         // Collider der Figur zaehlen nicht
    CHECK(ctx, physics.IsCharacterGrounded(hero));
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(hero)->localPosition.y) < 0.05f);   // steht auf dem Boden

    // Laufen in +X ueber die Stufe.
    CHECK(ctx, physics.SetCharacterMove(hero, { 2.f, 0.f, 0.f }));
    Simulate(physics, world, 1.5f);
    const math::Vec3 onStep = world.Get<TransformComponent>(hero)->localPosition;
    CHECK(ctx, onStep.x > 2.4f);                                            // ist vorangekommen
    CHECK(ctx, std::fabs(onStep.y - 0.3f) < 0.05f);                         // steht auf der Stufe
    // Die Physik schreibt nur die Position; die Blickrichtung bleibt beim Script.
    const math::Quat r = world.Get<TransformComponent>(hero)->localRotation;
    const math::Quat expected = math::Quat::FromEulerDeg(0.f, 45.f, 0.f);
    CHECK(ctx, std::fabs(r.x * expected.x + r.y * expected.y + r.z * expected.z + r.w * expected.w) > 0.9999f);

    // Springen: hebt ab und landet wieder.
    physics.SetCharacterMove(hero, { 0.f, 0.f, 0.f });
    Simulate(physics, world, 0.5f);
    CHECK(ctx, physics.CharacterJump(hero, 5.f));
    Simulate(physics, world, 0.2f);
    CHECK(ctx, !physics.IsCharacterGrounded(hero));
    CHECK(ctx, world.Get<TransformComponent>(hero)->localPosition.y > 0.6f);
    Simulate(physics, world, 2.f);
    CHECK(ctx, physics.IsCharacterGrounded(hero));

    world.DestroyEntity(hero);
    physics.Sync(world);
    CHECK_EQ(ctx, physics.CharacterCount(), size_t{0});
}

void TestRaycastHitsExactShapes(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    // Um 45 Grad gedrehte Box (Raute) bei x=5: ein AABB-Test wuerde schon bei x≈3.59 treffen.
    const EntityID diamond = SpawnBox(world, { 5.f, 0.f, 0.f }, { 1.f, 1.f, 1.f });
    world.Get<TransformComponent>(diamond)->localRotation = math::Quat::FromEulerDeg(0.f, 45.f, 0.f);
    // Kugel bei x=5, z=10 (Radius 1).
    const EntityID ball = world.CreateEntity();
    world.Add<TransformComponent>(ball).localPosition = { 5.f, 0.f, 10.f };
    {
        ColliderShape sphere{};
        sphere.type = ColliderShapeType::Sphere;
        sphere.radius = 1.f;
        world.Add<ColliderComponent>(ball).shapes.push_back(sphere);
    }
    // Rigidbody mit Kollisions-Kind: Treffer meldet die Rigidbody-Entity.
    const EntityID crate = world.CreateEntity();
    world.Add<TransformComponent>(crate).localPosition = { 0.f, 0.f, 20.f };
    world.Add<RigidBodyComponent>(crate).gravityScale = 0.f;
    const EntityID crateCollider = SpawnBox(world, { 0.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, crate);

    PhysicsWorld physics;
    physics.Initialize();
    physics.Sync(world);

    collision::RaycastHit hit{};
    CHECK(ctx, physics.Raycast({ 0.f, 0.f, 1.2f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK_EQ(ctx, hit.entity.value, diamond.value);
    CHECK(ctx, std::fabs(hit.distance - (5.f - (std::sqrt(2.f) - 1.2f))) < 0.02f);   // ≈ 4.786

    CHECK(ctx, physics.Raycast({ 0.f, 0.f, 10.9f }, { 2.f, 0.f, 0.f }, 50.f, hit));    // Richtung unnormiert
    CHECK_EQ(ctx, hit.entity.value, ball.value);
    CHECK(ctx, std::fabs(hit.distance - (5.f - std::sqrt(1.f - 0.81f))) < 0.02f);      // ≈ 4.564
    CHECK(ctx, hit.normal.x < -0.4f);                                                   // zeigt zum Strahl

    CHECK(ctx, physics.Raycast({ -5.f, 0.f, 20.f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK_EQ(ctx, hit.entity.value, crate.value);
    CHECK(ctx, std::fabs(hit.distance - 4.5f) < 0.02f);

    // Eigenen Koerper ausblenden (auch ueber das Collider-Kind) → trifft dahinter nichts.
    CHECK(ctx, !physics.Raycast({ -5.f, 0.f, 20.f }, { 1.f, 0.f, 0.f }, 50.f, hit, crateCollider));
    CHECK(ctx, !physics.Raycast({ 0.f, 0.f, 1.2f }, { 1.f, 0.f, 0.f }, 3.f, hit));       // zu kurz
}

void TestKinematicStopsWithTransform(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID platform = SpawnBox(world, { 0.f, 0.f, 0.f }, { 1.f, 0.1f, 1.f });
    world.Add<RigidBodyComponent>(platform).type = RigidBodyType::Kinematic;

    PhysicsWorld physics;
    physics.Initialize();
    physics.Update(world, 1.f / 60.f);

    // Ein Frame Bewegung um 1 m, danach steht die Transform still.
    auto* tc = world.Get<TransformComponent>(platform);
    tc->localPosition.x = 1.f;
    ++tc->localVersion;
    Simulate(physics, world, 1.f);

    math::Vec3 position{};
    math::Quat rotation{};
    CHECK(ctx, physics.GetBodyPose(platform, position, rotation));
    CHECK(ctx, std::fabs(position.x - 1.f) < 1e-3f);   // laeuft nicht weiter
}

void TestColliderChildRespectsInheritParentScale(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    SpawnBox(world, { 0.f, 0.f, 0.f }, { 10.f, 0.5f, 10.f });            // Oberkante y = 0.5
    const EntityID root = world.CreateEntity();
    auto& rootTc = world.Add<TransformComponent>(root);
    rootTc.localPosition = { 0.f, 5.f, 0.f };
    rootTc.localScale    = { 2.f, 2.f, 2.f };
    world.Add<RigidBodyComponent>(root).lockRotationX = true;
    world.Get<RigidBodyComponent>(root)->lockRotationZ = true;
    const EntityID child = SpawnBox(world, { 0.f, -1.f, 0.f }, { 0.5f, 0.5f, 0.5f }, root);
    world.Get<TransformComponent>(child)->inheritParentScale = false;

    PhysicsWorld physics;
    physics.Initialize();
    Simulate(physics, world, 3.f);

    // Ohne Parent-Skalierung: Box-Unterkante bei root - 1.5 → root ruht bei y = 2.0
    // (mit faelschlich geerbter Skalierung waere es y = 3.5).
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(root)->localPosition.y - 2.0f) < 0.05f);
}

void TestDirtyOnlyRotationTeleportsDynamicBody(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID box = SpawnBox(world, { 0.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f });
    world.Add<RigidBodyComponent>(box).gravityScale = 0.f;

    PhysicsWorld physics;
    physics.Initialize();
    physics.Update(world, 1.f / 60.f);

    // Wie TransformSystem: dirty nach dem Frame geloescht.
    auto* tc = world.Get<TransformComponent>(box);
    tc->dirty = false;
    tc->SetEulerDeg(0.f, 90.f, 0.f);   // setzt nur dirty, nicht localVersion
    const math::Quat expected = tc->localRotation;
    physics.Update(world, 1.f / 60.f);

    const math::Quat actual = world.Get<TransformComponent>(box)->localRotation;
    const float dot = expected.x * actual.x + expected.y * actual.y +
                      expected.z * actual.z + expected.w * actual.w;
    CHECK(ctx, std::fabs(std::fabs(dot) - 1.f) < 1e-4f);   // nicht zurueckgeschrieben
}

void TestFixedTimestepAccumulates(test::TestContext& ctx)
{
    FixedTimestep clock(0.1f, 4u);
    CHECK_EQ(ctx, clock.Advance(0.05f), 0u);
    CHECK(ctx, std::fabs(clock.Alpha() - 0.5f) < 1e-4f);
    CHECK_EQ(ctx, clock.Advance(0.06f), 1u);     // 0.11 → 1 Schritt, Rest 0.01
    CHECK(ctx, std::fabs(clock.Alpha() - 0.1f) < 1e-3f);
    CHECK_EQ(ctx, clock.Advance(0.f), 0u);
    CHECK_EQ(ctx, clock.Advance(10.f), 4u);      // gedeckelt, Rueckstand verworfen
    CHECK_EQ(ctx, clock.Alpha(), 0.f);
}

// Laeuft wie die Runtime: Sync, n feste Schritte (optional mit Callback davor),
// WriteBack mit alpha. Liefert die Geschwindigkeit nach 'seconds'.
template<typename PerFrame, typename PerStep>
math::Vec3 RunLikeRuntime(PhysicsWorld& physics, ecs::World& world, EntityID body, float fps,
                          float seconds, PerFrame perFrame, PerStep perStep, bool interpolate = false)
{
    FixedTimestep clock(physics.FixedTimeStep(), physics.MaxSubSteps());
    const float dt = 1.f / fps;
    const int frames = static_cast<int>(std::lround(seconds * fps));
    for (int f = 0; f < frames; ++f)
    {
        perFrame(dt);
        physics.Sync(world);
        const uint32_t steps = clock.Advance(dt);
        for (uint32_t s = 0; s < steps; ++s)
        {
            perStep();
            physics.StepFixed(steps - s);
        }
        physics.WriteBack(world, interpolate ? clock.Alpha() : 1.f);
    }
    math::Vec3 velocity{};
    physics.GetLinearVelocity(body, velocity);
    return velocity;
}

EntityID SpawnFloatingBox(ecs::World& world, const math::Vec3& position)
{
    const EntityID box = SpawnBox(world, position, { 0.5f, 0.5f, 0.5f });
    auto& rb = world.Add<RigidBodyComponent>(box);
    rb.gravityScale  = 0.f;
    rb.linearDamping = 0.f;   // Standard 0.05 bremst sonst ~2,5 % pro Sekunde
    rb.mass = 2.f;
    return box;
}

void TestContinuousForceIsFramerateIndependent(test::TestContext& ctx)
{
    // Konstante Kraft 10 N auf 2 kg ueber 1 s → 5 m/s, egal bei welcher Framerate.
    const math::Vec3 force{ 10.f, 0.f, 0.f };
    for (const float fps : { 30.f, 60.f, 144.f, 240.f })
    {
        // a) Frame-Takt (OnUpdate): Kraft * dt als Impuls, wie IScriptContext::AddForce.
        {
            auto reg = MakePhysicsRegistry();
            ecs::World world(reg);
            const EntityID box = SpawnFloatingBox(world, { 0.f, 0.f, 0.f });
            PhysicsWorld physics;
            physics.Initialize();
            physics.Update(world, 0.f);   // Koerper anlegen
            const math::Vec3 v = RunLikeRuntime(physics, world, box, fps, 1.f,
                [&](float dt) { physics.AddImpulse(box, force * dt); }, [] {});
            CHECK(ctx, std::fabs(v.x - 5.f) < 0.1f);   // max. ein Schritt im Akkumulator
        }
        // b) OnFixedUpdate: echte Kraft pro festem Schritt.
        {
            auto reg = MakePhysicsRegistry();
            ecs::World world(reg);
            const EntityID box = SpawnFloatingBox(world, { 0.f, 0.f, 0.f });
            PhysicsWorld physics;
            physics.Initialize();
            physics.Update(world, 0.f);
            const math::Vec3 v = RunLikeRuntime(physics, world, box, fps, 1.f,
                [](float) {}, [&] { physics.AddForce(box, force); });
            CHECK(ctx, std::fabs(v.x - 5.f) < 0.1f);   // max. ein Schritt im Akkumulator
        }
    }
}

void TestInterpolationSmoothsHighFramerate(test::TestContext& ctx)
{
    // 144 FPS, 60-Hz-Physik, konstante Geschwindigkeit: ohne Interpolation steht
    // die Transform in manchen Frames still, mit Interpolation waechst sie jeden Frame.
    for (const bool interpolate : { false, true })
    {
        auto reg = MakePhysicsRegistry();
        ecs::World world(reg);
        const EntityID box = SpawnFloatingBox(world, { 0.f, 0.f, 0.f });
        PhysicsWorld physics;
        physics.Initialize();
        physics.Update(world, 0.f);
        physics.SetLinearVelocity(box, { 6.f, 0.f, 0.f });

        FixedTimestep clock(physics.FixedTimeStep(), physics.MaxSubSteps());
        float lastX = world.Get<TransformComponent>(box)->localPosition.x;
        int stalls = 0;
        float maxJump = 0.f;
        for (int f = 0; f < 144; ++f)
        {
            physics.Sync(world);
            const uint32_t steps = clock.Advance(1.f / 144.f);
            for (uint32_t s = 0; s < steps; ++s)
                physics.StepFixed(steps - s);
            physics.WriteBack(world, interpolate ? clock.Alpha() : 1.f);
            world.Get<TransformComponent>(box)->dirty = false;   // wie TransformSystem
            const float x = world.Get<TransformComponent>(box)->localPosition.x;
            if (f > 2)
            {
                if (x - lastX < 1e-5f)
                    ++stalls;
                maxJump = std::max(maxJump, x - lastX);
            }
            lastX = x;
        }
        if (interpolate)
        {
            CHECK_EQ(ctx, stalls, 0);
            CHECK(ctx, maxJump < 6.f / 144.f * 1.5f);   // gleichmaessige Schritte
        }
        else
        {
            CHECK_GT(ctx, stalls, 40);                  // ~59 % der Frames ohne Bewegung
        }
        // Physik selbst laeuft gleich weit: ~6 m nach 1 s.
        math::Vec3 position{};
        math::Quat rotation{};
        physics.GetBodyPose(box, position, rotation);
        CHECK(ctx, std::fabs(position.x - 6.f) < 0.15f);
    }
}

// Ein Script setzt jedes Frame nur die Drehung (Hubschrauber neigt sich): die
// interpolierte Position muss trotzdem gleichmaessig weiterlaufen, auch in
// Frames ohne Physikschritt (144 FPS, 60-Hz-Physik).
void TestRotationEveryFrameKeepsSmoothInterpolation(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID box = SpawnFloatingBox(world, { 0.f, 0.f, 0.f });
    PhysicsWorld physics;
    physics.Initialize();
    physics.Update(world, 0.f);
    physics.SetLinearVelocity(box, { 6.f, 0.f, 0.f });

    FixedTimestep clock(physics.FixedTimeStep(), physics.MaxSubSteps());
    float lastX = world.Get<TransformComponent>(box)->localPosition.x;
    int stalls = 0;
    float minStep = 1e9f, maxStep = 0.f;
    for (int f = 0; f < 144; ++f)
    {
        world.Get<TransformComponent>(box)->SetEulerDeg(0.f, static_cast<float>(f), 0.f);
        physics.Sync(world);
        const uint32_t steps = clock.Advance(1.f / 144.f);
        for (uint32_t s = 0; s < steps; ++s)
            physics.StepFixed(steps - s);
        physics.WriteBack(world, clock.Alpha());
        world.Get<TransformComponent>(box)->dirty = false;   // wie TransformSystem
        const float x = world.Get<TransformComponent>(box)->localPosition.x;
        if (f > 2)
        {
            if (x - lastX < 1e-5f)
                ++stalls;
            minStep = std::min(minStep, x - lastX);
            maxStep = std::max(maxStep, x - lastX);
        }
        lastX = x;
    }
    CHECK_EQ(ctx, stalls, 0);
    CHECK(ctx, minStep > 0.f);                       // nie zurueck
    CHECK(ctx, maxStep < 6.f / 144.f * 1.5f);        // gleichmaessige Schritte
}

void TestRotationChangeKeepsPhysicsPositionWhenInterpolated(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID box = SpawnFloatingBox(world, { 0.f, 0.f, 0.f });
    PhysicsWorld physics;
    physics.Initialize();
    physics.Update(world, 0.f);
    physics.SetLinearVelocity(box, { 6.f, 0.f, 0.f });
    physics.Sync(world);
    physics.StepFixed();
    physics.StepFixed();
    physics.WriteBack(world, 0.5f);   // Transform zeigt eine zurueckliegende Pose

    auto* tc = world.Get<TransformComponent>(box);
    tc->dirty = false;
    math::Vec3 before{};
    math::Quat rotation{};
    physics.GetBodyPose(box, before, rotation);
    CHECK(ctx, tc->localPosition.x < before.x - 0.01f);

    tc->SetEulerDeg(0.f, 45.f, 0.f);   // Script dreht nur
    physics.Sync(world);
    math::Vec3 after{};
    physics.GetBodyPose(box, after, rotation);
    CHECK(ctx, std::fabs(after.x - before.x) < 1e-4f);   // nicht auf die alte Pose zurueck
    const math::Quat expected = tc->localRotation;
    const float dot = expected.x * rotation.x + expected.y * rotation.y +
                      expected.z * rotation.z + expected.w * rotation.w;
    CHECK(ctx, std::fabs(std::fabs(dot) - 1.f) < 1e-4f);
}

void TestKinematicTargetSpreadOverFrameSteps(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID platform = SpawnBox(world, { 0.f, 0.f, 0.f }, { 1.f, 0.1f, 1.f });
    world.Add<RigidBodyComponent>(platform).type = RigidBodyType::Kinematic;
    PhysicsWorld physics;
    physics.Initialize();
    physics.Update(world, 0.f);

    auto* tc = world.Get<TransformComponent>(platform);
    tc->localPosition.x = 1.f;
    ++tc->localVersion;
    physics.Sync(world);

    // Frame mit zwei Schritten: Ziel ueber beide verteilt, nicht im ersten erreicht.
    math::Vec3 position{};
    math::Quat rotation{};
    physics.StepFixed(2u);
    physics.GetBodyPose(platform, position, rotation);
    CHECK(ctx, std::fabs(position.x - 0.5f) < 1e-3f);
    physics.StepFixed(1u);
    physics.GetBodyPose(platform, position, rotation);
    CHECK(ctx, std::fabs(position.x - 1.f) < 1e-3f);
    physics.Update(world, 0.5f);   // steht danach still
    physics.GetBodyPose(platform, position, rotation);
    CHECK(ctx, std::fabs(position.x - 1.f) < 1e-3f);
}

void TestSerializationRoundtrip(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID e = world.CreateEntity();
    RigidBodyComponent rb{};
    rb.type = RigidBodyType::Kinematic;
    rb.mass = 7.5f;
    rb.lockRotationY = true;
    world.Add<RigidBodyComponent>(e, rb);
    ColliderComponent collider{};
    collider.showInEditor = false;
    ColliderShape sphere{};
    sphere.type = ColliderShapeType::Sphere;
    sphere.radius = 1.25f;
    collider.shapes.push_back(sphere);
    ColliderShape capsule{};
    capsule.type = ColliderShapeType::Capsule;
    capsule.axis = ColliderAxis::Z;
    capsule.height = 3.f;
    collider.shapes.push_back(capsule);
    ColliderShape box{};
    box.centerOffset = { 0.f, 2.f, 0.f };
    box.halfExtents = { 0.25f, 0.5f, 0.75f };
    box.orientation = math::Quat::FromEulerDeg(0.f, 30.f, 0.f);
    collider.shapes.push_back(box);
    world.Add<ColliderComponent>(e, collider);

    serialization::SceneSerializer ser(world);
    ser.RegisterDefaultHandlers();
    RegisterPhysicsSerializationHandlers(ser);
    const std::string json = ser.SerializeToJson("Test");

    auto reg2 = MakePhysicsRegistry();
    ecs::World world2(reg2);
    serialization::SceneDeserializer deser(world2);
    deser.RegisterDefaultHandlers();
    RegisterPhysicsDeserializationHandlers(deser);
    CHECK(ctx, deser.DeserializeFromJson(json).success);

    int found = 0;
    world2.ForEachAlive([&](EntityID id)
    {
        const auto* rb2 = world2.Get<RigidBodyComponent>(id);
        if (!rb2) return;
        ++found;
        CHECK(ctx, rb2->type == RigidBodyType::Kinematic);
        CHECK(ctx, std::fabs(rb2->mass - 7.5f) < 1e-5f);
        CHECK(ctx, rb2->lockRotationY && !rb2->lockRotationX);
        const auto* c = world2.Get<ColliderComponent>(id);
        CHECK(ctx, c != nullptr);
        if (!c) return;
        CHECK(ctx, !c->showInEditor);
        CHECK_EQ(ctx, c->shapes.size(), size_t{3});
        if (c->shapes.size() != 3u) return;
        CHECK(ctx, c->shapes[0].type == ColliderShapeType::Sphere && std::fabs(c->shapes[0].radius - 1.25f) < 1e-5f);
        CHECK(ctx, c->shapes[1].type == ColliderShapeType::Capsule && c->shapes[1].axis == ColliderAxis::Z &&
                   std::fabs(c->shapes[1].height - 3.f) < 1e-5f);
        CHECK(ctx, c->shapes[2].type == ColliderShapeType::Box && c->shapes[2].centerOffset == box.centerOffset &&
                   c->shapes[2].halfExtents == box.halfExtents);
        CHECK(ctx, std::fabs(c->shapes[2].orientation.y - box.orientation.y) < 1e-4f);
    });
    CHECK_EQ(ctx, found, 1);
}

// Older scenes stored a solid OBB, SphereColliderComponent and
// CapsuleColliderComponent separately; they load as one collider. A trigger
// OBB stays an OBBComponent.
void TestLegacyCollidersLoadIntoOneCollider(test::TestContext& ctx)
{
    const std::string json = R"({"scene":"Legacy","entities":[
        {"entityId":1,"components":[
            {"type":"OBBComponent","centerOffset":[0,1,0],"halfExtents":[1,2,3],"orientation":[0,0,0,1],"showInEditor":true,"isTrigger":false},
            {"type":"SphereColliderComponent","centerOffset":[0,0,1],"radius":0.75,"showInEditor":false},
            {"type":"CapsuleColliderComponent","centerOffset":[0,0,0],"radius":0.4,"height":2.5,"axis":0,"showInEditor":false}]},
        {"entityId":2,"components":[
            {"type":"OBBComponent","centerOffset":[0,0,0],"halfExtents":[2,2,2],"orientation":[0,0,0,1],"showInEditor":true,"isTrigger":true}]}]})";

    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    serialization::SceneDeserializer deser(world);
    deser.RegisterDefaultHandlers();
    RegisterPhysicsDeserializationHandlers(deser);
    const auto result = deser.DeserializeFromJson(json);
    CHECK(ctx, result.success);

    const EntityID solid = result.entityRemap.at(1u);
    const EntityID trigger = result.entityRemap.at(2u);
    CHECK(ctx, !world.Has<OBBComponent>(solid));
    const auto* collider = world.Get<ColliderComponent>(solid);
    CHECK(ctx, collider != nullptr);
    if (collider)
    {
        CHECK(ctx, collider->showInEditor);
        CHECK_EQ(ctx, collider->shapes.size(), size_t{3});
        if (collider->shapes.size() == 3u)
        {
            CHECK(ctx, collider->shapes[0].type == ColliderShapeType::Box &&
                       collider->shapes[0].halfExtents == math::Vec3(1.f, 2.f, 3.f));
            CHECK(ctx, collider->shapes[1].type == ColliderShapeType::Sphere &&
                       std::fabs(collider->shapes[1].radius - 0.75f) < 1e-5f);
            CHECK(ctx, collider->shapes[2].type == ColliderShapeType::Capsule &&
                       collider->shapes[2].axis == ColliderAxis::X &&
                       std::fabs(collider->shapes[2].height - 2.5f) < 1e-5f);
        }
    }
    const auto* zone = world.Get<OBBComponent>(trigger);
    CHECK(ctx, zone && zone->isTrigger);
    CHECK(ctx, !world.Has<ColliderComponent>(trigger));
}

// Two boxes on one entity: one body, both shapes block.
void TestSeveralShapesOnOneEntity(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID wall = world.CreateEntity();
    world.Add<TransformComponent>(wall).localPosition = { 0.f, 0.f, 0.f };
    ColliderComponent collider{};
    ColliderShape left{};
    left.centerOffset = { -5.f, 0.f, 0.f };
    collider.shapes.push_back(left);
    ColliderShape right{};
    right.centerOffset = { 5.f, 0.f, 0.f };
    collider.shapes.push_back(right);
    world.Add<ColliderComponent>(wall, collider);

    PhysicsWorld physics;
    physics.Initialize();
    physics.Sync(world);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{1});

    collision::RaycastHit hit{};
    CHECK(ctx, physics.Raycast({ -5.f, 10.f, 0.f }, { 0.f, -1.f, 0.f }, 50.f, hit));
    CHECK_EQ(ctx, hit.entity.value, wall.value);
    CHECK(ctx, std::fabs(hit.distance - 9.5f) < 0.02f);
    CHECK(ctx, physics.Raycast({ 5.f, 10.f, 0.f }, { 0.f, -1.f, 0.f }, 50.f, hit));
    CHECK_EQ(ctx, hit.entity.value, wall.value);
    CHECK(ctx, !physics.Raycast({ 0.f, 10.f, 0.f }, { 0.f, -1.f, 0.f }, 50.f, hit));
}

// Sync behaelt die gelesenen Beschreibungen ueber Aufrufe hinweg (Wertvergleich).
// Jede Aenderung an Form, Pose, Shapes, Hierarchie und Rigidbody-Parametern muss
// trotzdem im naechsten Sync ankommen.
void TestSyncCacheFollowsChanges(test::TestContext& ctx)
{
    auto reg = MakePhysicsRegistry();
    ecs::World world(reg);
    const EntityID wall = SpawnBox(world, { 5.f, 0.f, 0.f }, { 1.f, 1.f, 1.f });

    PhysicsWorld physics;
    physics.Initialize();
    physics.Sync(world);
    physics.Sync(world);   // unveraendert: kein Neuaufbau
    CHECK_EQ(ctx, physics.BodyCount(), size_t{1});
    collision::RaycastHit hit{};
    CHECK(ctx, physics.Raycast({ 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK(ctx, std::fabs(hit.distance - 4.f) < 0.02f);

    // Groesse geaendert → neue Form.
    world.Get<OBBComponent>(wall)->halfExtents = { 2.f, 1.f, 1.f };
    physics.Sync(world);
    CHECK(ctx, physics.Raycast({ 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK(ctx, std::fabs(hit.distance - 3.f) < 0.02f);

    // Statischer Koerper verschoben.
    world.Get<TransformComponent>(wall)->localPosition = { 8.f, 0.f, 0.f };
    physics.Sync(world);
    CHECK(ctx, physics.Raycast({ 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK(ctx, std::fabs(hit.distance - 6.f) < 0.02f);

    // Zweite Shape dazu, dann wieder weg.
    const EntityID post = world.CreateEntity();
    world.Add<TransformComponent>(post).localPosition = { 0.f, 0.f, 10.f };
    ColliderShape a{};
    a.centerOffset = { -3.f, 0.f, 0.f };
    world.Add<ColliderComponent>(post).shapes.push_back(a);
    physics.Sync(world);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{2});
    CHECK(ctx, !physics.Raycast({ 3.f, 10.f, 10.f }, { 0.f, -1.f, 0.f }, 50.f, hit));
    ColliderShape b{};
    b.centerOffset = { 3.f, 0.f, 0.f };
    world.Get<ColliderComponent>(post)->shapes.push_back(b);
    physics.Sync(world);
    CHECK(ctx, physics.Raycast({ 3.f, 10.f, 10.f }, { 0.f, -1.f, 0.f }, 50.f, hit));
    CHECK_EQ(ctx, hit.entity.value, post.value);
    world.Get<ColliderComponent>(post)->shapes.erase(world.Get<ColliderComponent>(post)->shapes.begin());
    physics.Sync(world);
    CHECK(ctx, !physics.Raycast({ -3.f, 10.f, 10.f }, { 0.f, -1.f, 0.f }, 50.f, hit));
    CHECK(ctx, physics.Raycast({ 3.f, 10.f, 10.f }, { 0.f, -1.f, 0.f }, 50.f, hit));

    // Collider-Kind wechselt den Rigidbody: Treffer und Ausblenden folgen.
    const EntityID crateA = world.CreateEntity();
    world.Add<TransformComponent>(crateA).localPosition = { 0.f, 0.f, 20.f };
    world.Add<RigidBodyComponent>(crateA).gravityScale = 0.f;
    const EntityID crateB = world.CreateEntity();
    world.Add<TransformComponent>(crateB).localPosition = { 0.f, 0.f, 30.f };
    world.Add<RigidBodyComponent>(crateB).gravityScale = 0.f;
    const EntityID child = SpawnBox(world, { 0.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, crateA);
    SpawnBox(world, { 0.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, crateB);
    physics.Sync(world);
    CHECK(ctx, physics.Raycast({ -5.f, 0.f, 20.f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK_EQ(ctx, hit.entity.value, crateA.value);
    world.Get<ParentComponent>(child)->parent = crateB;
    physics.Sync(world);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{3});   // wall, post, crateB (crateA hat keinen Collider mehr)
    CHECK(ctx, !physics.Raycast({ -5.f, 0.f, 20.f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK(ctx, physics.Raycast({ -5.f, 0.f, 30.f }, { 1.f, 0.f, 0.f }, 50.f, hit));
    CHECK_EQ(ctx, hit.entity.value, crateB.value);
    CHECK(ctx, !physics.Raycast({ -5.f, 0.f, 30.f }, { 1.f, 0.f, 0.f }, 50.f, hit, child));

    // Rigidbody-Parameter geaendert → greift (Schwerkraft an).
    world.Get<RigidBodyComponent>(crateB)->gravityScale = 1.f;
    Simulate(physics, world, 0.5f);
    CHECK(ctx, world.Get<TransformComponent>(crateB)->localPosition.y < -0.5f);

    // Collider-Entity zerstoert → Koerper weg.
    world.DestroyEntity(wall);
    physics.Sync(world);
    CHECK_EQ(ctx, physics.BodyCount(), size_t{2});
    CHECK(ctx, !physics.HasBody(wall));
}

} // namespace

int RunPhysicsTests()
{
    test::TestSuite suite("Physics");
    suite
        .Add("Box falls onto static floor",    TestBoxFallsOntoStaticFloor)
        .Add("Collision matrix uses body layers", TestCollisionMatrixUsesBodyLayers)
        .Add("Disabled and destroyed bodies",  TestDisabledAndDestroyedBodies)
        .Add("Child colliders form one body",  TestChildCollidersFormOneBody)
        .Add("Several shapes on one entity",   TestSeveralShapesOnOneEntity)
        .Add("Sync cache follows changes",     TestSyncCacheFollowsChanges)
        .Add("Legacy colliders load into one", TestLegacyCollidersLoadIntoOneCollider)
        .Add("Impulse moves dynamic body",     TestImpulseMovesDynamicBody)
        .Add("Commands before first sync queued", TestCommandsBeforeFirstSyncAreQueued)
        .Add("Collision events once per pair", TestCollisionEventsEnterOncePerBodyPair)
        .Add("Character walks, steps and jumps", TestCharacterWalksAndJumps)
        .Add("Raycast hits exact shapes",      TestRaycastHitsExactShapes)
        .Add("Kinematic stops with transform", TestKinematicStopsWithTransform)
        .Add("Child respects inheritParentScale", TestColliderChildRespectsInheritParentScale)
        .Add("Dirty-only rotation teleports",  TestDirtyOnlyRotationTeleportsDynamicBody)
        .Add("Fixed timestep accumulates",     TestFixedTimestepAccumulates)
        .Add("Continuous force fps-independent", TestContinuousForceIsFramerateIndependent)
        .Add("Interpolation smooths high fps", TestInterpolationSmoothsHighFramerate)
        .Add("Rotation keeps interpolated pos", TestRotationChangeKeepsPhysicsPositionWhenInterpolated)
        .Add("Rotation every frame stays smooth", TestRotationEveryFrameKeepsSmoothInterpolation)
        .Add("Kinematic spread over steps",    TestKinematicTargetSpreadOverFrameSteps)
        .Add("Serialization roundtrip",        TestSerializationRoundtrip);
    return suite.Run();
}
