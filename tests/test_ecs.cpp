// =============================================================================
// ECS-Tests: EntityID, Generation, Archetype-Migration, View, ECB, QueryCache
// =============================================================================
#include "TestFramework.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/camera/CameraComponents.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "ecs/World.hpp"
#include "ecs/Components.hpp"
#include "ecs/EntityCommandBuffer.hpp"
#include "ecs/QueryCache.hpp"
#include "core/Debug.hpp"
#include "scene/TransformSystem.hpp"
#include <cstdlib>
#include <cmath>
#include <string>

using namespace engine;
using namespace engine::ecs;

namespace {

uint32_t TestHostResolver(const char* name)
{
    return std::string(name) == "test.remote.component" ? 73u : 74u;
}

void TestComponentTypeResolver(test::TestContext& ctx)
{
    const auto transform = ComponentTypeID<TransformComponent>::Get();
    CHECK_EQ(ctx, ResolveComponentTypeId(typeid(TransformComponent).name()), transform);
    CHECK_EQ(ctx, ResolveComponentTypeId("test.same.component"), ResolveComponentTypeId("test.same.component"));
    SetComponentTypeResolver(&TestHostResolver);
    const auto remote = ResolveComponentTypeId("test.remote.component");
    SetComponentTypeResolver(nullptr);
    CHECK_EQ(ctx, remote, 73u);
    CHECK_EQ(ctx, ComponentTypeID<TransformComponent>::Get(), transform);
}

static void RegisterECSTestComponents()
{
    static ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
}

[[nodiscard]] static bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

[[nodiscard]] static ComponentMetaRegistry CreateEcsTestRegistry()
{
    ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterMeshRendererComponents(registry);
    RegisterCameraComponents(registry);
    RegisterLightingComponents(registry);
    RegisterParticleComponents(registry);
    return registry;
}

[[nodiscard]] static int RunDeathCaseProcess(const char* caseName)
{
    const char* exe = std::getenv("KROM_TEST_BINARY");
    if (exe == nullptr || exe[0] == '\0')
        return -1;

#if defined(_WIN32)
    const std::string command = std::string("set KROM_ECS_DEATH_TEST=") + caseName +
                                " && \"" + exe + "\"";
#else
    const std::string command = std::string("KROM_ECS_DEATH_TEST=") + caseName +
                                " \"" + exe + "\" >/dev/null 2>&1";
#endif
    return std::system(command.c_str());
}

static void TestReadPhaseNesting(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    CHECK(ctx, !world.IsReadPhaseActive());
    CHECK_EQ(ctx, world.ReadPhaseDepth(), 0u);

    world.BeginReadPhase();
    CHECK(ctx, world.IsReadPhaseActive());
    CHECK_EQ(ctx, world.ReadPhaseDepth(), 1u);

    world.BeginReadPhase();
    CHECK_EQ(ctx, world.ReadPhaseDepth(), 2u);

    world.EndReadPhase();
    CHECK(ctx, world.IsReadPhaseActive());
    CHECK_EQ(ctx, world.ReadPhaseDepth(), 1u);

    world.EndReadPhase();
    CHECK(ctx, !world.IsReadPhaseActive());
    CHECK_EQ(ctx, world.ReadPhaseDepth(), 0u);
}

static void TestScopedReadPhase(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);
    const EntityID e = world.CreateEntity();

    {
        auto readScope = world.ReadPhaseScope();
        CHECK(ctx, world.IsReadPhaseActive());
        CHECK_EQ(ctx, world.ReadPhaseDepth(), 1u);

        auto nestedScope = world.ReadPhaseScope();
        CHECK_EQ(ctx, world.ReadPhaseDepth(), 2u);
        (void)nestedScope;
    }

    CHECK(ctx, !world.IsReadPhaseActive());
    CHECK_EQ(ctx, world.ReadPhaseDepth(), 0u);

    world.Add<TransformComponent>(e);
    CHECK(ctx, world.Has<TransformComponent>(e));
}

static void TestReadPhaseMutationFatal(test::TestContext& ctx)
{
    CHECK(ctx, RunDeathCaseProcess("create") != 0);
    CHECK(ctx, RunDeathCaseProcess("destroy") != 0);
    CHECK(ctx, RunDeathCaseProcess("add") != 0);
    CHECK(ctx, RunDeathCaseProcess("remove") != 0);
    CHECK(ctx, RunDeathCaseProcess("end_underflow") != 0);
}

// ==========================================================================
// EntityID
// ==========================================================================
static void TestEntityIDLayout(test::TestContext& ctx)
{
    CHECK_EQ(ctx, NULL_ENTITY.value, 0u);
    CHECK(ctx, !NULL_ENTITY.IsValid());

    EntityID id = EntityID::Make(42u, 3u);
    CHECK_EQ(ctx, id.Index(),      42u);
    CHECK_EQ(ctx, id.Generation(), 3u);
    CHECK(ctx, id.IsValid());

    EntityID older = EntityID::Make(42u, 2u);
    CHECK_NE(ctx, id, older);

    EntityID maxIdx = EntityID::Make(EntityID::INDEX_MASK, 1u);
    CHECK_EQ(ctx, maxIdx.Index(), EntityID::INDEX_MASK);
}

// ==========================================================================
// World: Create / Destroy / Alive
// ==========================================================================
static void TestWorldCreateDestroy(test::TestContext& ctx)
{
    RegisterECSTestComponents();
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    CHECK_EQ(ctx, world.EntityCount(), 0u);

    EntityID a = world.CreateEntity();
    EntityID b = world.CreateEntity();
    CHECK(ctx, a.IsValid());
    CHECK(ctx, b.IsValid());
    CHECK_NE(ctx, a, b);
    CHECK_EQ(ctx, world.EntityCount(), 2u);

    world.DestroyEntity(a);
    CHECK(ctx, !world.IsAlive(a));
    CHECK(ctx,  world.IsAlive(b));
    CHECK_EQ(ctx, world.EntityCount(), 1u);

    EntityID a2 = world.CreateEntity();
    CHECK(ctx, a2.IsValid());
    CHECK_NE(ctx, a, a2);
    CHECK_EQ(ctx, a.Index(), a2.Index());
    CHECK_GT(ctx, a2.Generation(), a.Generation());

    world.DestroyEntity(a);
    CHECK_EQ(ctx, world.EntityCount(), 2u);
}

// ==========================================================================
// Komponenten Add / Get / Remove / Has
// ==========================================================================
static void TestComponentCRUD(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);
    EntityID e = world.CreateEntity();

    TransformComponent& tc = world.Add<TransformComponent>(e);
    tc.localPosition = math::Vec3{1, 2, 3};

    TransformComponent* got = world.Get<TransformComponent>(e);
    CHECK(ctx, got != nullptr);
    CHECK_EQ(ctx, got->localPosition.x, 1.f);
    CHECK_EQ(ctx, got->localPosition.y, 2.f);
    CHECK_EQ(ctx, got->localPosition.z, 3.f);

    CHECK(ctx,  world.Has<TransformComponent>(e));
    CHECK(ctx, !world.Has<NameComponent>(e));

    world.Remove<TransformComponent>(e);
    CHECK(ctx, !world.Has<TransformComponent>(e));
    CHECK_NULL(ctx, world.Get<TransformComponent>(e));

    world.DestroyEntity(e);
    CHECK_NULL(ctx, world.Get<TransformComponent>(e));
}

// ==========================================================================
// Archetype-Migration: Add/Remove wechselt Archetype
// ==========================================================================
static void TestArchetypeMigration(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);
    EntityID e = world.CreateEntity();

    CHECK_EQ(ctx, world.ArchetypeCount(), 0u);

    world.Add<TransformComponent>(e);
    const size_t arch1 = world.ArchetypeCount();
    CHECK_GE(ctx, arch1, 1u);

    world.Add<NameComponent>(e, std::string("test"));
    const size_t arch2 = world.ArchetypeCount();
    CHECK_GT(ctx, arch2, arch1);

    CHECK(ctx, world.Has<TransformComponent>(e));
    CHECK(ctx, world.Has<NameComponent>(e));
    CHECK_EQ(ctx, world.Get<NameComponent>(e)->name, std::string("test"));

    world.Remove<NameComponent>(e);
    CHECK(ctx,  world.Has<TransformComponent>(e));
    CHECK(ctx, !world.Has<NameComponent>(e));
}

// ==========================================================================
// Swap-and-Pop bei Destroy
// ==========================================================================
static void TestSwapOnDestroy(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    EntityID a = world.CreateEntity();
    EntityID b = world.CreateEntity();
    EntityID c = world.CreateEntity();
    world.Add<TransformComponent>(a);
    world.Add<TransformComponent>(b);
    world.Add<TransformComponent>(c);

    world.Get<TransformComponent>(a)->localPosition = {1,0,0};
    world.Get<TransformComponent>(b)->localPosition = {2,0,0};
    world.Get<TransformComponent>(c)->localPosition = {3,0,0};

    world.DestroyEntity(b);

    CHECK(ctx, !world.IsAlive(b));
    CHECK(ctx,  world.IsAlive(a));
    CHECK(ctx,  world.IsAlive(c));

    CHECK_EQ(ctx, world.Get<TransformComponent>(a)->localPosition.x, 1.f);
    CHECK_EQ(ctx, world.Get<TransformComponent>(c)->localPosition.x, 3.f);
}

// ==========================================================================
// View<Ts...>
// ==========================================================================
static void TestView(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    for (int i = 0; i < 5; ++i)
    {
        EntityID e = world.CreateEntity();
        world.Add<TransformComponent>(e);
        if (i < 3)
            world.Add<NameComponent>(e, std::string("Entity") + std::to_string(i));
    }

    int countTransform = 0;
    world.View<TransformComponent>([&](EntityID, TransformComponent&) {
        ++countTransform;
    });
    CHECK_EQ(ctx, countTransform, 5);

    int countBoth = 0;
    world.View<TransformComponent, NameComponent>([&](EntityID, TransformComponent&, NameComponent&) {
        ++countBoth;
    });
    CHECK_EQ(ctx, countBoth, 3);

    world.View<TransformComponent>([](EntityID, TransformComponent& tc) {
        tc.localPosition.x = 42.f;
    });
    int countMutated = 0;
    world.View<TransformComponent>([&](EntityID, TransformComponent& tc) {
        if (tc.localPosition.x == 42.f) ++countMutated;
    });
    CHECK_EQ(ctx, countMutated, 5);
}

// ==========================================================================
// View - const World
// ==========================================================================
static void TestViewConst(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);
    EntityID e = world.CreateEntity();
    world.Add<TransformComponent>(e);
    world.Get<TransformComponent>(e)->localPosition = {7,8,9};

    const World& cworld = world;
    int found = 0;
    cworld.View<TransformComponent>([&](EntityID, const TransformComponent& tc) {
        if (tc.localPosition.x == 7.f) ++found;
    });
    CHECK_EQ(ctx, found, 1);
}

// ==========================================================================
// EntityCommandBuffer - deferred changes during iteration
// ==========================================================================
static void TestEntityCommandBuffer(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    std::vector<EntityID> ids;
    for (int i = 0; i < 5; ++i)
    {
        EntityID e = world.CreateEntity();
        world.Add<TransformComponent>(e);
        world.Get<TransformComponent>(e)->localPosition.x = static_cast<float>(i);
        ids.push_back(e);
    }

    EntityCommandBuffer ecb;
    world.View<TransformComponent>([&](EntityID id, TransformComponent& tc) {
        if (static_cast<int>(tc.localPosition.x) % 2 == 0)
            ecb.DestroyEntity(id);
    });
    CHECK_EQ(ctx, ecb.PendingCount(), 3u);

    ecb.Commit(world);
    CHECK_EQ(ctx, world.EntityCount(), 2u);

    int foundOdd = 0;
    world.View<TransformComponent>([&](EntityID, TransformComponent& tc) {
        const int x = static_cast<int>(tc.localPosition.x);
        if (x % 2 != 0) ++foundOdd;
    });
    CHECK_EQ(ctx, foundOdd, 2);

    EntityID newEnt = world.CreateEntity();
    world.Add<TransformComponent>(newEnt);
    EntityCommandBuffer ecb2;
    ecb2.AddComponent<NameComponent>(newEnt, std::string("ECB_Added"));
    ecb2.Commit(world);
    CHECK(ctx, world.Has<NameComponent>(newEnt));
    CHECK_EQ(ctx, world.Get<NameComponent>(newEnt)->name, std::string("ECB_Added"));
}

// ==========================================================================
// QueryCache - version invalidation
// ==========================================================================
static void TestQueryCache(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    EntityID e1 = world.CreateEntity();
    world.Add<TransformComponent>(e1);
    world.Add<NameComponent>(e1, std::string("E1"));

    QueryCache cache;
    ComponentSignature sig;
    sig.Set(ComponentTypeID<TransformComponent>::Get());
    sig.Set(ComponentTypeID<NameComponent>::Get());

    uint64_t version1 = world.StructureVersion();
    int count1 = 0;
    cache.Query(world, sig, [&](Archetype& arch) { count1 += arch.EntityCount(); });
    CHECK_EQ(ctx, count1, 1);
    CHECK_EQ(ctx, cache.EntryCount(), 1u);

    int count2 = 0;
    cache.Query(world, sig, [&](Archetype& arch) { count2 += arch.EntityCount(); });
    CHECK_EQ(ctx, count2, 1);

    EntityID e2 = world.CreateEntity();
    world.Add<TransformComponent>(e2);
    world.Add<NameComponent>(e2, std::string("E2"));
    CHECK(ctx, world.StructureVersion() > version1);

    int count3 = 0;
    cache.Query(world, sig, [&](Archetype& arch) { count3 += arch.EntityCount(); });
    CHECK_EQ(ctx, count3, 2);
}

// ==========================================================================
// Archetype::EntityCount nach Migration (Add/Remove)
// ==========================================================================
static void TestArchetypeEntityCountAfterMigration(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    ComponentSignature transformSig;
    transformSig.Set(ComponentTypeID<TransformComponent>::Get());

    auto countTransformEntities = [&]() {
        uint32_t total = 0u;
        world.ForEachMatchingArchetype(transformSig,
            [&](Archetype& arch) { total += arch.EntityCount(); });
        return total;
    };

    EntityID e1 = world.CreateEntity();
    EntityID e2 = world.CreateEntity();
    world.Add<TransformComponent>(e1);
    world.Add<TransformComponent>(e2);
    CHECK_EQ(ctx, countTransformEntities(), 2u);

    // Migration Transform -> Transform+Name: alter Archetype muss e1 abgeben
    world.Add<NameComponent>(e1, std::string("E1"));
    CHECK_EQ(ctx, countTransformEntities(), 2u);

    // Migration zurück (Remove-Pfad mit skipTypeId)
    world.Remove<NameComponent>(e1);
    CHECK_EQ(ctx, countTransformEntities(), 2u);
    CHECK(ctx, world.Has<TransformComponent>(e2));

    world.DestroyEntity(e1);
    world.DestroyEntity(e2);
    CHECK_EQ(ctx, countTransformEntities(), 0u);
}

// ==========================================================================
// ChunkLayout lehnt Komponenten ab, die nicht in einen Chunk passen
// ==========================================================================
struct OversizedTestComponent { uint8_t bytes[ChunkLayout::CHUNK_SIZE]; };
struct HalfChunkTestComponentA { uint8_t bytes[ChunkLayout::CHUNK_SIZE / 2u + 64u]; };
struct HalfChunkTestComponentB { uint8_t bytes[ChunkLayout::CHUNK_SIZE / 2u + 64u]; };

static void TestChunkLayoutRejectsOversizedComponents(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    const uint32_t oversized = RegisterComponent<OversizedTestComponent>(registry);
    const uint32_t halfA     = RegisterComponent<HalfChunkTestComponentA>(registry);
    const uint32_t halfB     = RegisterComponent<HalfChunkTestComponentB>(registry);

    ChunkLayout layout;
    CHECK(ctx, !ChunkLayout::TryBuild({ oversized }, registry, layout));
    CHECK(ctx, !ChunkLayout::TryBuild({ halfA, halfB }, registry, layout));

    // Einzeln passt eine halbe Chunk-Komponente noch (Kapazität 1)
    CHECK(ctx, ChunkLayout::TryBuild({ halfA }, registry, layout));
    CHECK_EQ(ctx, layout.entityCapacity, size_t{1});
    CHECK(ctx, layout.slots.size() == 1u
        && layout.slots[0].offsetInChunk + layout.slots[0].typeSize <= ChunkLayout::CHUNK_SIZE);

    const uint32_t transformId = ComponentTypeID<TransformComponent>::Get();
    CHECK(ctx, ChunkLayout::TryBuild({ transformId }, registry, layout));
    CHECK_GT(ctx, layout.entityCapacity, size_t{1});
}

// ==========================================================================
// Mat4::InverseAffine mit Rotation und nicht-uniformer Skalierung
// ==========================================================================
static void TestInverseAffineRotatedNonUniformScale(test::TestContext& ctx)
{
    const float angles[] = { 90.f, 45.f, 30.f };
    for (float angle : angles)
    {
        const math::Mat4 m = math::Mat4::TRS(
            math::Vec3{ 3.f, 4.f, 5.f },
            math::Quat::FromAxisAngleDeg(math::Vec3{ 0.f, 0.f, 1.f }, angle),
            math::Vec3{ 2.f, 1.f, 0.5f });
        const math::Mat4 product = m * m.InverseAffine();
        const math::Mat4 identity = math::Mat4::Identity();

        bool close = true;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                close = close && Near(product.m[c][r], identity.m[c][r]);
        CHECK(ctx, close);

        const math::Vec3 p{ 1.f, -2.f, 0.5f };
        const math::Vec3 back = m.InverseAffine().TransformPoint(m.TransformPoint(p));
        CHECK(ctx, Near(back.x, p.x) && Near(back.y, p.y) && Near(back.z, p.z));
    }
}

static void TestTransformParentRotationPropagates(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    const EntityID parent = world.CreateEntity();
    world.Add<TransformComponent>(parent);
    world.Add<WorldTransformComponent>(parent);
    world.Add<ChildrenComponent>(parent);

    const EntityID child = world.CreateEntity();
    auto& childTransform = world.Add<TransformComponent>(child);
    childTransform.localPosition = { 1.f, 0.f, 0.f };
    world.Add<WorldTransformComponent>(child);
    world.Add<ParentComponent>(child, ParentComponent{ parent });
    world.Get<ChildrenComponent>(parent)->Add(child);

    TransformSystem transforms;
    transforms.Update(world);

    auto* parentTransform = world.Get<TransformComponent>(parent);
    CHECK(ctx, parentTransform != nullptr);
    if (parentTransform == nullptr)
        return;
    parentTransform->SetEulerDeg(0.f, 90.f, 0.f);
    transforms.Update(world);

    const auto* childWorld = world.Get<WorldTransformComponent>(child);
    CHECK(ctx, childWorld != nullptr);
    if (childWorld == nullptr)
        return;

    const math::Vec3 childOrigin = childWorld->matrix.TransformPoint(math::Vec3::Zero());
    CHECK(ctx, Near(childOrigin.x, 0.f));
    CHECK(ctx, Near(childOrigin.y, 0.f));
    CHECK(ctx, Near(childOrigin.z, -1.f));
}

static void TestParentScaleReachesAllParentLinkedChildren(test::TestContext& ctx)
{
    auto registry = CreateEcsTestRegistry(); World world(registry);
    const auto root = world.CreateEntity();
    world.Add<TransformComponent>(root); world.Add<WorldTransformComponent>(root);
    const auto seat = world.CreateEntity();
    world.Add<TransformComponent>(seat).localPosition = {4.f, 0.f, 0.f};
    world.Add<WorldTransformComponent>(seat); world.Add<ParentComponent>(seat, ParentComponent{root});
    const auto dragon = world.CreateEntity();
    world.Add<TransformComponent>(dragon).localPosition = {-2.f, 2.f, 0.f};
    world.Add<WorldTransformComponent>(dragon); world.Add<ParentComponent>(dragon, ParentComponent{root});
    const auto detail = world.CreateEntity();
    world.Add<TransformComponent>(detail).localPosition = {0.f, 2.f, 0.f};
    world.Add<WorldTransformComponent>(detail); world.Add<ParentComponent>(detail, ParentComponent{dragon});
    // Simulate a stale reverse index: the hierarchy shows both Parent links,
    // but only the first child is present in the optional Children cache.
    world.Add<ChildrenComponent>(root).Add(seat);
    TransformSystem transforms; transforms.Update(world);
    auto* transform = world.Get<TransformComponent>(root);
    transform->localScale = {0.5f, 0.5f, 0.5f}; transform->dirty = true;
    transforms.Update(world);
    CHECK_EQ(ctx, transforms.SortedEntityCount(), size_t{4});
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(seat)->scale.x, 0.5f);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(dragon)->scale.x, 0.5f);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(seat)->position.x, 2.f);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(dragon)->position.x, -1.f);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(detail)->position.y, 2.f);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(detail)->scale.x, 0.5f);
    // Stale reverse entries must not schedule a child twice or with the wrong parent.
    world.Get<ChildrenComponent>(root)->Add(dragon);
    world.Add<ChildrenComponent>(seat).Add(dragon);
    transforms.Update(world);
    CHECK_EQ(ctx, transforms.SortedEntityCount(), size_t{4});
    CHECK_EQ(ctx, world.Get<ParentComponent>(dragon)->parent, root);
    transform = world.Get<TransformComponent>(root);
    transform->localScale = {2.f, 2.f, 2.f}; transform->dirty = true;
    transforms.Update(world);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(seat)->scale.x, 2.f);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(dragon)->scale.x, 2.f);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(detail)->scale.x, 2.f);
}

static bool NearV(const math::Vec3& a, const math::Vec3& b, float eps = 1e-4f)
{
    return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps && std::fabs(a.z - b.z) <= eps;
}

static bool SameRot(const math::Quat& a, const math::Quat& b)
{
    const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    return std::fabs(std::fabs(dot) - 1.f) <= 1e-4f;
}

static bool NearMat(const math::Mat4& a, const math::Mat4& b, float eps = 1e-4f)
{
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (std::fabs(a.m[c][r] - b.m[c][r]) > eps)
                return false;
    return true;
}

static bool SameWorld(const WorldTransformComponent& a, const WorldTransformComponent& b)
{
    return NearV(a.position, b.position) && SameRot(a.rotation, b.rotation) && NearV(a.scale, b.scale) &&
           NearMat(a.matrix, b.matrix) && NearMat(a.inverse, b.inverse);
}

static bool SameTransformState(const TransformComponent& a, const TransformComponent& b)
{
    return a.dirty == b.dirty && a.localVersion == b.localVersion &&
           a.worldVersion == b.worldVersion && a.parentWorldVersion == b.parentWorldVersion;
}

// ComputeCurrentWorldTransform gives what Update() writes, also while the chain is
// still dirty, and leaves every component untouched.
static void TestComputeCurrentWorldTransformMatchesUpdate(test::TestContext& ctx)
{
    auto registry = CreateEcsTestRegistry(); World world(registry);
    const auto root = world.CreateEntity();
    auto& rootT = world.Add<TransformComponent>(root);
    rootT.localPosition = {1.f, 2.f, 3.f};
    rootT.localRotation = math::Quat::FromEulerDeg(10.f, 30.f, 5.f);
    rootT.localScale = {2.f, 1.f, 0.5f};
    world.Add<WorldTransformComponent>(root);
    const auto mid = world.CreateEntity();
    auto& midT = world.Add<TransformComponent>(mid);
    midT.localPosition = {0.5f, -1.f, 2.f};
    midT.localRotation = math::Quat::FromEulerDeg(0.f, -45.f, 20.f);
    midT.localScale = {1.f, 3.f, 1.f};
    midT.inheritParentScale = false;
    world.Add<WorldTransformComponent>(mid);
    world.Add<ParentComponent>(mid, ParentComponent{root});
    const auto leaf = world.CreateEntity();
    auto& leafT = world.Add<TransformComponent>(leaf);
    leafT.localPosition = {1.f, 1.f, -1.f};
    leafT.localRotation = math::Quat::FromEulerDeg(30.f, 0.f, 0.f);
    leafT.localScale = {0.5f, 2.f, 1.f};
    world.Add<WorldTransformComponent>(leaf);
    world.Add<ParentComponent>(leaf, ParentComponent{mid});
    const EntityID ids[3] = {root, mid, leaf};

    const auto snapshot = [&](TransformComponent (&t)[3], WorldTransformComponent (&w)[3]) {
        for (int i = 0; i < 3; ++i) { t[i] = *world.Get<TransformComponent>(ids[i]); w[i] = *world.Get<WorldTransformComponent>(ids[i]); }
    };
    const auto unchanged = [&](const TransformComponent (&t)[3], const WorldTransformComponent (&w)[3]) {
        bool same = true;
        for (int i = 0; i < 3; ++i)
            same = same && SameTransformState(*world.Get<TransformComponent>(ids[i]), t[i]) &&
                   SameWorld(*world.Get<WorldTransformComponent>(ids[i]), w[i]);
        return same;
    };

    TransformSystem transforms;
    for (int pass = 0; pass < 2; ++pass)
    {
        // pass 0: never updated; pass 1: updated once, then the middle level changed.
        TransformComponent tBefore[3]; WorldTransformComponent wBefore[3];
        snapshot(tBefore, wBefore);
        WorldTransformComponent computed[3];
        for (int i = 0; i < 3; ++i)
            computed[i] = TransformSystem::ComputeCurrentWorldTransform(world, ids[i]);
        CHECK(ctx, unchanged(tBefore, wBefore));   // no dirty flag, version or world value written
        CHECK(ctx, world.Get<TransformComponent>(leaf)->dirty || world.Get<TransformComponent>(mid)->dirty);
        CHECK(ctx, !SameWorld(computed[2], *world.Get<WorldTransformComponent>(leaf)));   // stored is stale

        transforms.Update(world);
        for (int i = 0; i < 3; ++i)
            CHECK(ctx, SameWorld(computed[i], *world.Get<WorldTransformComponent>(ids[i])));
        // Up to date: computes the stored value again.
        CHECK(ctx, SameWorld(TransformSystem::ComputeCurrentWorldTransform(world, leaf),
                             *world.Get<WorldTransformComponent>(leaf)));

        auto* m = world.Get<TransformComponent>(mid);
        m->localRotation = math::Quat::FromEulerDeg(-15.f, 70.f, 0.f);
        m->localPosition = {-2.f, 0.f, 1.f};
        m->dirty = true;
    }
    // inheritParentScale = false on the middle level: its world scale is its local one.
    CHECK(ctx, NearV(TransformSystem::ComputeCurrentWorldTransform(world, mid).scale, {1.f, 3.f, 1.f}));
    CHECK(ctx, NearV(TransformSystem::ComputeCurrentWorldTransform(world, leaf).scale, {0.5f, 6.f, 1.f}));
}

static void TestComputeCurrentWorldTransformBrokenData(test::TestContext& ctx)
{
    auto registry = CreateEcsTestRegistry(); World world(registry);
    const WorldTransformComponent identity{};

    // No TransformComponent / dead entity / null: identity.
    const auto bare = world.CreateEntity();
    world.Add<WorldTransformComponent>(bare).position = {7.f, 7.f, 7.f};
    CHECK(ctx, SameWorld(TransformSystem::ComputeCurrentWorldTransform(world, bare), identity));
    const auto dead = world.CreateEntity();
    world.Add<TransformComponent>(dead).localPosition = {1.f, 0.f, 0.f};
    world.DestroyEntity(dead);
    CHECK(ctx, SameWorld(TransformSystem::ComputeCurrentWorldTransform(world, dead), identity));
    CHECK(ctx, SameWorld(TransformSystem::ComputeCurrentWorldTransform(world, NULL_ENTITY), identity));

    // Self parent: a root, like RebuildSortedList treats it.
    const auto self = world.CreateEntity();
    world.Add<TransformComponent>(self).localPosition = {1.f, 2.f, 3.f};
    world.Add<WorldTransformComponent>(self);
    world.Add<ParentComponent>(self, ParentComponent{self});
    CHECK(ctx, NearV(TransformSystem::ComputeCurrentWorldTransform(world, self).position, {1.f, 2.f, 3.f}));

    // Parent without TransformComponent / dead parent: a root.
    const auto child = world.CreateEntity();
    world.Add<TransformComponent>(child).localPosition = {4.f, 0.f, 0.f};
    world.Add<WorldTransformComponent>(child);
    world.Add<ParentComponent>(child, ParentComponent{bare});
    CHECK(ctx, NearV(TransformSystem::ComputeCurrentWorldTransform(world, child).position, {4.f, 0.f, 0.f}));
    world.Get<ParentComponent>(child)->parent = dead;
    CHECK(ctx, NearV(TransformSystem::ComputeCurrentWorldTransform(world, child).position, {4.f, 0.f, 0.f}));

    // Cycle a <-> b (Update() never reaches it): terminates, returns the stored value.
    const auto a = world.CreateEntity();
    const auto b = world.CreateEntity();
    world.Add<TransformComponent>(a).localPosition = {1.f, 0.f, 0.f};
    world.Add<WorldTransformComponent>(a).position = {9.f, 8.f, 7.f};
    world.Add<ParentComponent>(a, ParentComponent{b});
    world.Add<TransformComponent>(b).localPosition = {0.f, 1.f, 0.f};
    world.Add<WorldTransformComponent>(b);
    world.Add<ParentComponent>(b, ParentComponent{a});
    CHECK(ctx, NearV(TransformSystem::ComputeCurrentWorldTransform(world, a).position, {9.f, 8.f, 7.f}));
    TransformSystem transforms; transforms.Update(world);
    CHECK(ctx, NearV(world.Get<WorldTransformComponent>(a)->position, {9.f, 8.f, 7.f}));   // as documented

    // A chain deeper than the inline buffer (40 levels, each +1 on X).
    EntityID parent = NULL_ENTITY;
    EntityID last = NULL_ENTITY;
    for (int i = 0; i < 40; ++i)
    {
        const auto e = world.CreateEntity();
        world.Add<TransformComponent>(e).localPosition = {1.f, 0.f, 0.f};
        world.Add<WorldTransformComponent>(e);
        if (parent.IsValid())
            world.Add<ParentComponent>(e, ParentComponent{parent});
        parent = last = e;
    }
    CHECK(ctx, NearV(TransformSystem::ComputeCurrentWorldTransform(world, last).position, {40.f, 0.f, 0.f}));
    transforms.Update(world);
    CHECK(ctx, NearV(world.Get<WorldTransformComponent>(last)->position, {40.f, 0.f, 0.f}));
}

static void TestTransformEulerSetVsRotate(test::TestContext& ctx)
{
    TransformComponent transform;

    transform.SetEulerDeg(180.f, 0.f, 0.f);
    transform.SetEulerDeg(0.f, 180.f, 0.f);

    const math::Vec3 setForward = transform.localRotation.Rotate(math::Vec3::Forward());
    CHECK(ctx, Near(setForward.x, 0.f));
    CHECK(ctx, Near(setForward.y, 0.f));
    CHECK(ctx, Near(setForward.z, 1.f));

    transform.localRotation = math::Quat::Identity();
    transform.RotateLocalEulerDeg(180.f, 0.f, 0.f);
    transform.RotateLocalEulerDeg(0.f, 180.f, 0.f);

    const math::Vec3 rotatedForward = transform.localRotation.Rotate(math::Vec3::Forward());
    CHECK(ctx, Near(rotatedForward.x, 0.f));
    CHECK(ctx, Near(rotatedForward.y, 0.f));
    CHECK(ctx, Near(rotatedForward.z, -1.f));
}

static void TestComponentRegistrationBundles(test::TestContext& ctx)
{
    ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    CHECK(ctx, registry.Get<TransformComponent>() != nullptr);
    CHECK(ctx, registry.Get<BoundsComponent>() != nullptr);
    CHECK(ctx, registry.Get<SkinComponent>() == nullptr);
    CHECK(ctx, registry.Get<AnimationPlayerComponent>() == nullptr);
    CHECK(ctx, registry.Get<MeshComponent>() == nullptr);
    CHECK(ctx, registry.Get<CameraComponent>() == nullptr);
    CHECK(ctx, registry.Get<LightComponent>() == nullptr);
    CHECK(ctx, registry.Get<ParticleEmitterComponent>() == nullptr);

    RegisterMeshRendererComponents(registry);
    RegisterCameraComponents(registry);
    RegisterLightingComponents(registry);
    RegisterParticleComponents(registry);
    RegisterAnimationComponents(registry);

    CHECK(ctx, registry.Get<MeshComponent>() != nullptr);
    CHECK(ctx, registry.Get<MaterialComponent>() != nullptr);
    CHECK(ctx, registry.Get<CameraComponent>() != nullptr);
    CHECK(ctx, registry.Get<LightComponent>() != nullptr);
    CHECK(ctx, registry.Get<ParticleEmitterComponent>() != nullptr);
    CHECK(ctx, registry.Get<SkinComponent>() != nullptr);
    CHECK(ctx, registry.Get<AnimationPlayerComponent>() != nullptr);

    registry.Clear();
    RegisterCoreComponents(registry);
    RegisterMeshRendererComponents(registry);
    CHECK(ctx, registry.Get<TransformComponent>() != nullptr);
    CHECK(ctx, registry.Get<SkinComponent>() == nullptr);
    CHECK(ctx, registry.Get<AnimationPlayerComponent>() == nullptr);
    CHECK(ctx, registry.Get<MeshComponent>() != nullptr);
    CHECK(ctx, registry.Get<CameraComponent>() == nullptr);
    CHECK(ctx, registry.Get<LightComponent>() == nullptr);
    CHECK(ctx, registry.Get<ParticleEmitterComponent>() == nullptr);
}

} // namespace

// Write accesses stamp change versions per chunk and component; reads do not.
static void TestWorldChangeVersions(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);
    const EntityID a = world.CreateEntity();
    world.Add<TransformComponent>(a);
    world.Add<MeshComponent>(a);
    const EntityID b = world.CreateEntity();
    world.Add<TransformComponent>(b);
    world.Add<MeshComponent>(b);

    const uint32_t meshType = ComponentTypeID<MeshComponent>::Get();
    const uint32_t transformType = ComponentTypeID<TransformComponent>::Get();
    const Archetype* archetype = nullptr;
    ComponentSignature query{};
    query.Set(meshType);
    const World& readOnly = world;
    readOnly.ForEachMatchingArchetypeRead(query, [&](const Archetype& arch) { archetype = &arch; });
    CHECK(ctx, archetype != nullptr);
    if (!archetype)
        return;
    const size_t meshIndex = archetype->ComponentIndex(meshType);
    const size_t transformIndex = archetype->ComponentIndex(transformType);

    // Reads: const Get, const View, a non-const View with a const function.
    const uint64_t start = world.ChangeVersion();
    (void)readOnly.Get<MeshComponent>(a);
    readOnly.View<MeshComponent>([](EntityID, const MeshComponent&) {});
    world.View<MeshComponent, TransformComponent>([](EntityID, const MeshComponent&, const TransformComponent&) {});
    CHECK_EQ(ctx, world.ChangeVersion(), start);

    // A write of one component stamps that component only.
    const uint64_t meshBefore = archetype->ChunkComponentVersion(0u, meshIndex);
    const uint64_t transformBefore = archetype->ChunkComponentVersion(0u, transformIndex);
    const uint64_t structureBefore = archetype->ChunkStructureVersion(0u);
    world.Get<MeshComponent>(a)->visible = false;
    CHECK(ctx, world.ChangeVersion() > start);
    CHECK(ctx, archetype->ChunkComponentVersion(0u, meshIndex) > meshBefore);
    CHECK_EQ(ctx, archetype->ChunkComponentVersion(0u, transformIndex), transformBefore);
    CHECK_EQ(ctx, archetype->ChunkStructureVersion(0u), structureBefore);
    CHECK_EQ(ctx, world.TypeChangeVersion(meshType), archetype->ChunkComponentVersion(0u, meshIndex));

    // A View writes the components its function takes by non-const reference.
    const uint64_t meshViewBefore = archetype->ChunkComponentVersion(0u, meshIndex);
    world.View<MeshComponent, TransformComponent>([](EntityID, const MeshComponent&, TransformComponent&) {});
    CHECK_EQ(ctx, archetype->ChunkComponentVersion(0u, meshIndex), meshViewBefore);
    CHECK(ctx, archetype->ChunkComponentVersion(0u, transformIndex) > transformBefore);

    // Structure: entities leaving, entering or swapping inside the chunk.
    const uint64_t structureA = archetype->ChunkStructureVersion(0u);
    world.Add<BoundsComponent>(a);   // a leaves, b swaps into its slot
    CHECK(ctx, archetype->ChunkStructureVersion(0u) > structureA);
    CHECK(ctx, world.TypeChangeVersion(ComponentTypeID<BoundsComponent>::Get()) > structureA);
    const uint64_t destroyBefore = world.DestroyVersion();
    const uint64_t structureB = archetype->ChunkStructureVersion(0u);
    world.DestroyEntity(b);
    CHECK(ctx, world.DestroyVersion() > destroyBefore);
    CHECK(ctx, archetype->ChunkStructureVersion(0u) > structureB);
    CHECK(ctx, world.TypeChangeVersion(meshType) >= world.DestroyVersion());
    const uint64_t removeBefore = world.ChangeVersion();
    world.Remove<BoundsComponent>(a);
    CHECK(ctx, world.TypeChangeVersion(ComponentTypeID<BoundsComponent>::Get()) > removeBefore);

    // A pointer kept from an earlier Get: MarkChanged stamps the write.
    MeshComponent* kept = world.Get<MeshComponent>(a);
    const uint64_t keptBefore = world.TypeChangeVersion(meshType);
    kept->visible = true;
    CHECK_EQ(ctx, world.TypeChangeVersion(meshType), keptBefore);
    world.MarkChanged<MeshComponent>(a);
    CHECK(ctx, world.TypeChangeVersion(meshType) > keptBefore);

    // QueryCache hands out archetypes for writing, also from the cache.
    QueryCache queries;
    ComponentSignature meshQuery{};
    meshQuery.Set(meshType);
    queries.Query(world, meshQuery, [](Archetype&) {});
    const uint64_t hitBefore = world.TypeChangeVersion(meshType);
    queries.Query(world, meshQuery, [](Archetype&) {});   // cache hit
    CHECK(ctx, world.TypeChangeVersion(meshType) > hitBefore);

    // Every World has its own instance id.
    World other(registry);
    CHECK(ctx, other.InstanceId() != world.InstanceId());
}

int RunECSReadPhaseDeathTest(const char* caseName)
{
    RegisterECSTestComponents();
    engine::Debug::MinLevel = engine::LogLevel::Fatal;

    ComponentMetaRegistry registry = CreateEcsTestRegistry();
    World world(registry);

    if (std::string(caseName) == "create")
    {
        const auto readScope = world.ReadPhaseScope();
        (void)readScope;
        world.CreateEntity();
        return 0;
    }

    if (std::string(caseName) == "destroy")
    {
        const EntityID e = world.CreateEntity();
        const auto readScope = world.ReadPhaseScope();
        (void)readScope;
        world.DestroyEntity(e);
        return 0;
    }

    if (std::string(caseName) == "add")
    {
        const EntityID e = world.CreateEntity();
        const auto readScope = world.ReadPhaseScope();
        (void)readScope;
        world.Add<TransformComponent>(e);
        return 0;
    }

    if (std::string(caseName) == "remove")
    {
        const EntityID e = world.CreateEntity();
        world.Add<TransformComponent>(e);
        const auto readScope = world.ReadPhaseScope();
        (void)readScope;
        world.Remove<TransformComponent>(e);
        return 0;
    }

    if (std::string(caseName) == "end_underflow")
    {
        world.EndReadPhase();
        return 0;
    }

    return 3;
}

int RunECSTests()
{
    RegisterECSTestComponents();
    engine::Debug::MinLevel = engine::LogLevel::Fatal;

    test::TestSuite suite("ECS");
    suite
        .Add("Component IDs resolve through host", TestComponentTypeResolver)
        .Add("Component registration bundles", TestComponentRegistrationBundles)
        .Add("EntityID layout",           TestEntityIDLayout)
        .Add("World create/destroy",      TestWorldCreateDestroy)
        .Add("World change versions",     TestWorldChangeVersions)
        .Add("Component CRUD",            TestComponentCRUD)
        .Add("Archetype migration",       TestArchetypeMigration)
        .Add("Swap-on-destroy",           TestSwapOnDestroy)
        .Add("Read phase nesting",        TestReadPhaseNesting)
        .Add("Scoped read phase",         TestScopedReadPhase)
        .Add("Read phase mutation fatal", TestReadPhaseMutationFatal)
        .Add("View<Ts...>",               TestView)
        .Add("View const",                TestViewConst)
        .Add("EntityCommandBuffer",       TestEntityCommandBuffer)
        .Add("QueryCache invalidation",   TestQueryCache)
        .Add("Archetype entity count after migration", TestArchetypeEntityCountAfterMigration)
        .Add("ChunkLayout rejects oversized components", TestChunkLayoutRejectsOversizedComponents)
        .Add("InverseAffine rotated non-uniform scale", TestInverseAffineRotatedNonUniformScale)
        .Add("Transform parent rotation propagates", TestTransformParentRotationPropagates)
        .Add("Parent scale reaches all parent-linked children", TestParentScaleReachesAllParentLinkedChildren)
        .Add("Transform Euler set vs rotate", TestTransformEulerSetVsRotate)
        .Add("ComputeCurrentWorldTransform matches Update", TestComputeCurrentWorldTransformMatchesUpdate)
        .Add("ComputeCurrentWorldTransform broken data", TestComputeCurrentWorldTransformBrokenData);

    return suite.Run();
}
