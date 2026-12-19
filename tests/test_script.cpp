#include "TestFramework.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/animation/AnimationSystem.hpp"
#include "addons/gameplay/GameSimulation.hpp"
#include "core/FrameDeltaSmoother.hpp"
#include "addons/physics/PhysicsComponents.hpp"
#include "assets/AssetRegistry.hpp"
#include "addons/script/ScriptList.hpp"
#include "addons/script/ScriptSerialization.hpp"
#include "addons/script/ScriptTriggers.hpp"
#include "ecs/World.hpp"
#include "ecs/ComponentMeta.hpp"
#include "platform/PlatformInput.hpp"
#include "scene/BoundsSystem.hpp"
#include "scene/TransformSystem.hpp"
#include "serialization/SceneSerializer.hpp"
#include "jobs/JobSystem.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <vector>
#include <string>

using namespace engine;
using namespace engine::script;

namespace {

void TestProjectActionBindings(test::TestContext& ctx)
{
    struct TestInput : platform::StandardInput
    {
        bool south = false;
        bool GamepadDown(platform::GamepadButton button) const override
        {
            return button == platform::GamepadButton::South && south;
        }
    } input;
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    ecs::World world(registry);
    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    ProjectSettings settings;
    settings.actions.push_back({"Jump", platform::Key::Space, platform::GamepadButton::South});
    game.SetProjectSettings(settings);

    input.BeginFrame();
    input.OnKeyEvent({platform::Key::Space, true, false});
    game.UpdateScripts(world, &input, {});
    CHECK(ctx, game.ActionHit("Jump") && game.ActionDown("Jump"));
    input.BeginFrame();
    input.OnKeyEvent({platform::Key::Space, false, false});
    input.south = true;
    game.UpdateScripts(world, &input, {});
    CHECK(ctx, !game.ActionHit("Jump") && game.ActionDown("Jump"));
    game.UpdateScripts(world, nullptr, {});
    CHECK(ctx, !game.ActionHit("Jump") && !game.ActionDown("Jump"));
    game.UpdateScripts(world, &input, {});
    CHECK(ctx, game.ActionHit("Jump") && game.ActionDown("Jump"));
    CHECK(ctx, !game.ActionHit("Unknown"));
}

// RunFrame is the single place that fixes the frame order for runtime and
// editor play: caller hooks run in their slots, transforms see the hook's writes.
void TestRunFrameOrder(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    ecs::World world(registry);
    const EntityID entity = world.CreateEntity();
    world.Add<TransformComponent>(entity, TransformComponent{});
    world.Add<WorldTransformComponent>(entity, WorldTransformComponent{});

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    TransformSystem transforms;
    BoundsSystem bounds;

    std::vector<std::string> order;
    float hookDelta = -1.f;
    gameplay::GameFrameSteps steps{};
    steps.transforms = &transforms;
    steps.bounds     = &bounds;
    steps.beforeScripts = [&](float dt) { order.push_back("beforeScripts"); hookDelta = dt; };
    steps.beforeTransforms = [&]()
    {
        order.push_back("beforeTransforms");
        if (auto* tc = world.Get<TransformComponent>(entity))
        {
            tc->localPosition = {5.f, 0.f, 0.f};
            tc->dirty = true;
        }
    };

    game.Clock().timeScale = 0.5f;
    const float dt = game.RunFrame(world, 0.1f, nullptr, {}, steps);

    CHECK(ctx, order.size() == 2u && order[0] == "beforeScripts" && order[1] == "beforeTransforms");
    CHECK(ctx, std::abs(dt - 0.05f) < 1e-6f);
    CHECK(ctx, std::abs(hookDelta - dt) < 1e-6f);
    const auto* wt = world.Get<WorldTransformComponent>(entity);
    CHECK(ctx, wt && std::abs(wt->position.x - 5.f) < 1e-5f);
}

// OnLateUpdate runs after OnUpdate, OnFixedUpdate and the physics write-back,
// before the TransformSystem: a camera reading a falling body there sees the
// pose of this frame, not the one of the previous frame.
class LatePoseProbe : public engine::script::ComponentScript
{
public:
    std::vector<std::string> calls;
    float updateY = 0.f;
    float lateY = 0.f;
    void OnUpdate(engine::script::IScriptContext& c) override
    {
        calls.push_back("update");
        updateY = c.GetWorldPosition().y;
    }
    void OnFixedUpdate(engine::script::IScriptContext&) override { calls.push_back("fixed"); }
    void OnLateUpdate(engine::script::IScriptContext& c) override
    {
        calls.push_back("late");
        lateY = c.GetWorldPosition().y;
    }
};

void TestLateUpdateSeesPhysicsPoseOfFrame(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterPhysicsComponents(registry);
    ecs::RegisterComponent<ScriptList>(registry, "ScriptList");
    ecs::World world(registry);
    const EntityID body = world.CreateEntity();
    world.Add<TransformComponent>(body).localPosition = {0.f, 10.f, 0.f};
    world.Add<WorldTransformComponent>(body);
    world.Add<RigidBodyComponent>(body);
    world.Add<ColliderComponent>(body).shapes.emplace_back();
    auto probe = std::make_unique<LatePoseProbe>();
    LatePoseProbe* raw = probe.get();
    ScriptList list;
    list.Add("LatePoseProbe", std::move(probe), body);
    world.Add<ScriptList>(body, std::move(list));

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    TransformSystem transforms;
    gameplay::GameFrameSteps steps{};
    steps.transforms = &transforms;
    float transformYBeforeSystem = 0.f;
    steps.beforeTransforms = [&]() { transformYBeforeSystem = world.Get<TransformComponent>(body)->localPosition.y; };

    for (int frame = 0; frame < 30; ++frame)
        game.RunFrame(world, 1.f / 60.f, nullptr, {}, steps);

    // Order within the last frame: update, (fixed steps), late.
    CHECK(ctx, raw->calls.size() >= 3u);
    if (raw->calls.size() >= 3u)
    {
        CHECK_EQ(ctx, raw->calls.back(), std::string("late"));
        const auto lastUpdate = std::find(raw->calls.rbegin(), raw->calls.rend(), std::string("update"));
        CHECK(ctx, lastUpdate != raw->calls.rend());
        CHECK(ctx, std::find(raw->calls.rbegin(), lastUpdate, std::string("fixed")) != lastUpdate);
    }
#ifdef KROM_TESTS_HAVE_PHYSICS
    // The body fell during the frame: late sees the new height, update the old one.
    CHECK(ctx, raw->lateY < raw->updateY - 1e-4f);
#else
    CHECK(ctx, raw->updateY == 10.f && raw->lateY == 10.f);
#endif
    CHECK(ctx, std::abs(raw->lateY - transformYBeforeSystem) < 1e-5f);
    game.Shutdown();
}

// Scripts that do not override OnFixedUpdate: the registry knows it, and the
// simulation then skips the per-step write-back/sync without changing results.
class NoFixedScript : public engine::script::ComponentScript
{
public:
    void OnUpdate(engine::script::IScriptContext&) override {}
};
class FixedScript : public engine::script::ComponentScript
{
public:
    int fixedCalls = 0;
    void OnFixedUpdate(engine::script::IScriptContext&) override { ++fixedCalls; }
};
class DerivedFromFixed : public FixedScript
{
};

void TestRegistryKnowsFixedUpdateOverride(test::TestContext& ctx)
{
    static_assert(!ScriptOverridesFixedUpdate<NoFixedScript>());
    static_assert(ScriptOverridesFixedUpdate<FixedScript>());
    static_assert(ScriptOverridesFixedUpdate<DerivedFromFixed>());
    ScriptRegistry registry;
    registry.Register<NoFixedScript>("NoFixed");
    registry.Register<FixedScript>("Fixed");
    registry.Register("Untyped", [] { return std::make_unique<NoFixedScript>(); });
    CHECK(ctx, !registry.HasFixedUpdate("NoFixed"));
    CHECK(ctx, registry.HasFixedUpdate("Fixed"));
    CHECK(ctx, registry.HasFixedUpdate("Untyped"));    // no information: assumed to have one
    CHECK(ctx, registry.HasFixedUpdate("Missing"));
    // Re-registered without the information (reload of an older module): unknown again.
    registry.Register("NoFixed", [] { return std::make_unique<NoFixedScript>(); });
    CHECK(ctx, registry.HasFixedUpdate("NoFixed"));
    registry.Register<NoFixedScript>("NoFixed");
    registry.Clear();
    CHECK(ctx, registry.HasFixedUpdate("NoFixed"));
}

namespace {
// A body falls onto a static floor that an OnUpdate script lowers in frame 5.
// Returns the body height after 40 frames and the OnFixedUpdate calls.
std::pair<float, int> RunFloorScene(bool scriptHasFixedUpdate, bool& outNeedsFixed)
{
    ecs::ComponentMetaRegistry meta;
    RegisterCoreComponents(meta);
    RegisterPhysicsComponents(meta);
    ecs::RegisterComponent<ScriptList>(meta, "ScriptList");
    ecs::World world(meta);

    const EntityID body = world.CreateEntity();
    world.Add<TransformComponent>(body).localPosition = {0.f, 2.f, 0.f};
    world.Add<WorldTransformComponent>(body);
    world.Add<RigidBodyComponent>(body);
    world.Add<ColliderComponent>(body).shapes.emplace_back();

    const EntityID floor = world.CreateEntity();
    world.Add<TransformComponent>(floor).localPosition = {0.f, 0.f, 0.f};
    world.Add<WorldTransformComponent>(floor);
    auto& floorShape = world.Add<ColliderComponent>(floor).shapes.emplace_back();
    floorShape.type = ColliderShapeType::Box;
    floorShape.halfExtents = {10.f, 0.5f, 10.f};

    struct Lowerer : public engine::script::ComponentScript
    {
        ecs::World* w = nullptr;
        EntityID target;
        int frame = 0;
        void OnUpdate(engine::script::IScriptContext&) override
        {
            if (++frame == 5)
                if (auto* tc = w->Get<TransformComponent>(target))
                {
                    tc->localPosition.y = -1.f;
                    tc->dirty = true;
                }
        }
    };
    struct LowererFixed : public Lowerer
    {
        int calls = 0;
        void OnFixedUpdate(engine::script::IScriptContext&) override { ++calls; }
    };
    ScriptRegistry registry;
    registry.Register<Lowerer>("Lowerer");
    registry.Register<LowererFixed>("LowererFixed");
    const EntityID holder = world.CreateEntity();
    world.Add<TransformComponent>(holder);
    world.Add<WorldTransformComponent>(holder);
    ScriptList list;
    list.Add(scriptHasFixedUpdate ? "LowererFixed" : "Lowerer", holder, registry);
    auto* script = static_cast<Lowerer*>(list.Instances().front().script.get());
    script->w = &world;
    script->target = floor;
    world.Add<ScriptList>(holder, std::move(list));

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    TransformSystem transforms;
    gameplay::GameFrameSteps steps{};
    steps.transforms = &transforms;
    outNeedsFixed = false;
    for (int frame = 0; frame < 40; ++frame)
    {
        game.RunFrame(world, 1.f / 30.f, nullptr, {}, steps);   // two fixed steps per frame
        outNeedsFixed = outNeedsFixed || world.Get<ScriptList>(holder)->NeedsFixedUpdate(world, holder);
    }
    const auto* instance = world.Get<ScriptList>(holder)->Instances().front().script.get();
    const int calls = scriptHasFixedUpdate ? static_cast<const LowererFixed*>(instance)->calls : 0;
    const float y = world.Get<TransformComponent>(body)->localPosition.y;
    game.Shutdown();
    return {y, calls};
}
} // namespace

void TestNoFixedUpdateScriptsKeepPhysicsResult(test::TestContext& ctx)
{
    bool needsWith = false, needsWithout = true;
    const auto [yWith, callsWith] = RunFloorScene(true, needsWith);
    const auto [yWithout, callsWithout] = RunFloorScene(false, needsWithout);
    CHECK(ctx, needsWith);
    CHECK(ctx, !needsWithout);
    CHECK_EQ(ctx, callsWith, 80);           // 40 frames x 2 steps
    (void)callsWithout;
#ifdef KROM_TESTS_HAVE_PHYSICS
    // The floor was lowered by OnUpdate in both runs: the body fell below 1 (it
    // would rest at about 1 on the old floor) and lands at the same height.
    CHECK(ctx, yWith < 0.9f);
#else
    CHECK(ctx, yWith == 2.f);
#endif
    CHECK(ctx, std::abs(yWith - yWithout) < 1e-4f);
}

// Alternating measured deltas (vsync, measured in the editor: 2.8 / 14.5 ms)
// come out nearly constant, and in total game time still equals real time.
void TestFrameDeltaSmootherEvensOutAlternation(test::TestContext& ctx)
{
    FrameDeltaSmoother smoother;
    double rawSum = 0.0, smoothSum = 0.0;
    float minOut = 1.f, maxOut = 0.f;
    for (int i = 0; i < 400; ++i)
    {
        const float raw = (i % 2) ? 0.0145f : 0.0028f;
        const float out = smoother.Smooth(raw);
        rawSum += raw;
        smoothSum += out;
        if (i >= 16)
        {
            minOut = std::min(minOut, out);
            maxOut = std::max(maxOut, out);
        }
    }
    CHECK(ctx, maxOut - minOut < 1e-5f);
    CHECK(ctx, std::abs(minOut - 0.00865f) < 1e-5f);
    // Only the first window can differ from real time.
    CHECK(ctx, std::abs(smoothSum - rawSum) < 0.0145 * FrameDeltaSmoother::kWindow);

    // A long frame is spread over the window instead of one jump.
    smoother.Reset();
    for (int i = 0; i < 16; ++i)
        (void)smoother.Smooth(1.f / 144.f);
    const float hitch = smoother.Smooth(0.15f);
    CHECK(ctx, hitch < 0.03f);
}

// With vsync every frame advances by whole refresh periods, however much the
// measured CPU time jumps; a missed vblank gives two periods; game time stays
// with real time. Without vsync or off refresh multiples (variable refresh)
// the smoothed delta is used.
void TestFrameDeltaClockLocksToDisplay(test::TestContext& ctx)
{
    constexpr double hz = 143.998;
    const float period = static_cast<float>(1.0 / hz);
    FrameDeltaClock clock;
    clock.SetDisplay(hz, true);
    double realSum = 0.0, gameSum = 0.0;
    int offPeriod = 0;
    for (int i = 0; i < 600; ++i)
    {
        // Measured: 2.8 ms and the rest of two periods, alternating.
        const float raw = (i % 2) ? 2.f * period - 0.0028f : 0.0028f;
        const float out = clock.Next(raw);
        realSum += raw;
        gameSum += out;
        if (i >= 16 && std::abs(out - period) > 0.005f * period)
            ++offPeriod;
    }
    CHECK(ctx, clock.IsLockedToDisplay());
    CHECK_EQ(ctx, offPeriod, 0);
    CHECK(ctx, std::abs(gameSum - realSum) < 5.0 * period);

    // A missed vblank: that frame took two periods.
    const float missed = clock.Next(2.f * period + 0.0003f);
    CHECK(ctx, std::abs(missed - 2.f * period) < 0.01f * period);

    // The platform reports whole hertz (60 or 59 for 59.94 Hz): the clock
    // measures the real period and never makes a double step out of it.
    for (const double reported : { 60.0, 59.0 })
    {
        const double real = 1.0 / 59.94;
        FrameDeltaClock rounded;
        rounded.SetDisplay(reported, true);
        int doubles = 0;
        double realTotal = 0.0, gameTotal = 0.0;
        for (int i = 0; i < 20000; ++i)
        {
            const float raw = static_cast<float>((i % 2) ? 2.0 * real - 0.003 : 0.003);
            const float out = rounded.Next(raw);
            realTotal += raw;
            gameTotal += out;
            if (i >= 600 && out > 1.5 * real)
                ++doubles;
        }
        CHECK(ctx, rounded.IsLockedToDisplay());
        CHECK_EQ(ctx, doubles, 0);
        CHECK(ctx, std::abs(rounded.RefreshPeriodSeconds() / real - 1.0) < 0.001);
        CHECK(ctx, std::abs(gameTotal - realTotal) < 5.0 * real);
    }

    // Without vsync: smoothed measured time.
    FrameDeltaClock free;
    free.SetDisplay(hz, false);
    float lastFree = 0.f;
    for (int i = 0; i < 32; ++i)
        lastFree = free.Next((i % 2) ? 0.004f : 0.006f);
    CHECK(ctx, !free.IsLockedToDisplay());
    CHECK(ctx, std::abs(lastFree - 0.005f) < 1e-5f);

    // Variable refresh rate: 100 fps on a 144 Hz monitor is not a refresh multiple.
    FrameDeltaClock vrr;
    vrr.SetDisplay(hz, true);
    float lastVrr = 0.f;
    for (int i = 0; i < 32; ++i)
        lastVrr = vrr.Next(0.010f);
    CHECK(ctx, !vrr.IsLockedToDisplay());
    CHECK(ctx, std::abs(lastVrr - 0.010f) < 1e-5f);
}

// ─── Hilftypen ───────────────────────────────────────────────────────────────

struct CallLog
{
    std::vector<std::string> events;
};

class LoggingScript : public ComponentScript
{
public:
    explicit LoggingScript(CallLog& log, std::string name)
        : m_log(log), m_name(std::move(name)) {}

    void OnStart  (IScriptContext&) override { m_log.events.push_back(m_name + ":start");   }
    void OnUpdate (IScriptContext&) override { m_log.events.push_back(m_name + ":update");  }
    void OnDestroy(IScriptContext&) override { m_log.events.push_back(m_name + ":destroy"); }

private:
    CallLog&    m_log;
    std::string m_name;
};

class DeltaCapture : public ComponentScript
{
public:
    float lastDelta = 0.0f;
    void OnUpdate(IScriptContext& ctx) override { lastDelta = ctx.DeltaTime(); }
};

class EntityCapture : public ComponentScript
{
public:
    EntityID captured{};
    void OnStart(IScriptContext& ctx) override { captured = ctx.GetEntity(); }
};

// ─── Tests ───────────────────────────────────────────────────────────────────


void TestScriptsRespectInactiveParents(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    ecs::World world(registry);
    const EntityID parent = world.CreateEntity(), child = world.CreateEntity();
    world.Add<ActiveComponent>(parent, ActiveComponent{false});
    world.Add<ActiveComponent>(child, ActiveComponent{true});
    world.Add<ParentComponent>(child, ParentComponent{parent});
    CallLog log;
    ScriptList list;
    list.Add("A", std::make_unique<LoggingScript>(log, "A"), child);
    ScriptServices services;
    services.world = &world;
    list.Update(0.016f, child, services);
    CHECK(ctx, log.events.empty());
    CHECK(ctx, world.Get<ActiveComponent>(child)->active);
    world.Get<ActiveComponent>(parent)->active = true;
    list.Update(0.016f, child, services);
    CHECK_EQ(ctx, log.events.size(), size_t{2});
    world.Get<ActiveComponent>(child)->active = false;
    list.Update(0.016f, child, services);
    CHECK_EQ(ctx, log.events.size(), size_t{2});
}

void TestOnStartCalledOnce(test::TestContext& ctx)
{
    CallLog log;
    EntityID entity = EntityID::Make(1u, 1u);

    ScriptList list;
    list.Add("A", std::make_unique<LoggingScript>(log, "A"), entity);

    list.Update(0.016f, entity);
    list.Update(0.016f, entity);
    list.Update(0.016f, entity);

    int startCount = 0;
    for (const auto& e : log.events)
        if (e == "A:start") ++startCount;

    CHECK_EQ(ctx, startCount, 1);
}

void TestUpdateCalledEveryFrame(test::TestContext& ctx)
{
    CallLog log;
    EntityID entity = EntityID::Make(1u, 1u);

    ScriptList list;
    list.Add("A", std::make_unique<LoggingScript>(log, "A"), entity);

    list.Update(0.016f, entity);
    list.Update(0.016f, entity);
    list.Update(0.016f, entity);

    int updateCount = 0;
    for (const auto& e : log.events)
        if (e == "A:update") ++updateCount;

    CHECK_EQ(ctx, updateCount, 3);
}

void TestDestroyCalledOnce(test::TestContext& ctx)
{
    CallLog log;
    EntityID entity = EntityID::Make(1u, 1u);

    ScriptList list;
    list.Add("A", std::make_unique<LoggingScript>(log, "A"), entity);

    list.Update(0.016f, entity);
    list.DestroyAll(entity);
    list.DestroyAll(entity); // Doppelaufruf muss sicher sein (Liste ist leer)

    int destroyCount = 0;
    for (const auto& e : log.events)
        if (e == "A:destroy") ++destroyCount;

    CHECK_EQ(ctx, destroyCount, 1);
}

void TestDestroyNotCalledIfNotStarted(test::TestContext& ctx)
{
    CallLog log;
    EntityID entity = EntityID::Make(1u, 1u);

    ScriptList list;
    list.Add("A", std::make_unique<LoggingScript>(log, "A"), entity);

    // Kein Update → OnStart nie aufgerufen → OnDestroy darf nicht folgen
    list.DestroyAll(entity);

    int destroyCount = 0;
    for (const auto& e : log.events)
        if (e == "A:destroy") ++destroyCount;

    CHECK_EQ(ctx, destroyCount, 0);
}

void TestMultipleScriptsOrder(test::TestContext& ctx)
{
    CallLog log;
    EntityID entity = EntityID::Make(1u, 1u);

    ScriptList list;
    list.Add("A", std::make_unique<LoggingScript>(log, "A"), entity);
    list.Add("B", std::make_unique<LoggingScript>(log, "B"), entity);

    list.Update(0.016f, entity);

    CHECK_EQ(ctx, (int)log.events.size(), 4);
    if (log.events.size() == 4u)
    {
        CHECK_EQ(ctx, log.events[0], std::string("A:start"));
        CHECK_EQ(ctx, log.events[1], std::string("A:update"));
        CHECK_EQ(ctx, log.events[2], std::string("B:start"));
        CHECK_EQ(ctx, log.events[3], std::string("B:update"));
    }
}

void TestDestroyReverseOrder(test::TestContext& ctx)
{
    CallLog log;
    EntityID entity = EntityID::Make(1u, 1u);

    ScriptList list;
    list.Add("A", std::make_unique<LoggingScript>(log, "A"), entity);
    list.Add("B", std::make_unique<LoggingScript>(log, "B"), entity);

    list.Update(0.016f, entity);
    log.events.clear();
    list.DestroyAll(entity);

    CHECK_EQ(ctx, (int)log.events.size(), 2);
    if (log.events.size() == 2u)
    {
        CHECK_EQ(ctx, log.events[0], std::string("B:destroy"));
        CHECK_EQ(ctx, log.events[1], std::string("A:destroy"));
    }
}

void TestDeltaTimePassedThrough(test::TestContext& ctx)
{
    EntityID entity = EntityID::Make(1u, 1u);
    auto raw = std::make_unique<DeltaCapture>();
    DeltaCapture* ptr = raw.get();

    ScriptList list;
    list.Add("DeltaCapture", std::move(raw), entity);
    list.Update(0.033f, entity);

    CHECK_EQ(ctx, ptr->lastDelta, 0.033f);
}

void TestEntityIdPassedThrough(test::TestContext& ctx)
{
    EntityID entity = EntityID::Make(42u, 3u);
    auto raw = std::make_unique<EntityCapture>();
    EntityCapture* ptr = raw.get();

    ScriptList list;
    list.Add("EntityCapture", std::move(raw), entity);
    list.Update(0.016f, entity);

    CHECK(ctx, ptr->captured == entity);
}

void TestGetEntityOnScript(test::TestContext& ctx)
{
    EntityID entity = EntityID::Make(7u, 2u);
    ScriptList list;
    list.Add("A", std::make_unique<DeltaCapture>(), entity);
    CHECK(ctx, list.Instances()[0].script->GetEntity() == entity);
}

void TestRegistryHitAndMiss(test::TestContext& ctx)
{
    ScriptRegistry reg;
    reg.Register<DeltaCapture>("DeltaCapture");

    CHECK(ctx,  reg.Has("DeltaCapture"));
    CHECK(ctx, !reg.Has("Unknown"));

    EntityID entity = EntityID::Make(1u, 1u);
    ScriptList list;

    bool addedOk   = list.Add("DeltaCapture", entity, reg);
    bool addedFail = list.Add("Unknown",      entity, reg);

    CHECK(ctx,  addedOk);
    CHECK(ctx, !addedFail);
    CHECK_EQ(ctx, (int)list.Count(), 1);
}

void TestClassNamePreserved(test::TestContext& ctx)
{
    EntityID entity = EntityID::Make(1u, 1u);
    ScriptList list;
    list.Add("MyScript", std::make_unique<DeltaCapture>(), entity);
    CHECK_EQ(ctx, list.Instances()[0].className, std::string("MyScript"));
}

void TestIsEmptyAndCount(test::TestContext& ctx)
{
    EntityID entity = EntityID::Make(1u, 1u);
    ScriptList list;

    CHECK(ctx, list.IsEmpty());
    CHECK_EQ(ctx, (int)list.Count(), 0);

    list.Add("A", std::make_unique<DeltaCapture>(), entity);

    CHECK(ctx, !list.IsEmpty());
    CHECK_EQ(ctx, (int)list.Count(), 1);
}

void TestDestructorCallsOnDestroy(test::TestContext& ctx)
{
    CallLog log;
    EntityID entity = EntityID::Make(1u, 1u);

    {
        ScriptList list;
        list.Add("A", std::make_unique<LoggingScript>(log, "A"), entity);
        list.Update(0.016f, entity); // OnStart + OnUpdate -> started = true
        // kein explizites DestroyAll — Destruktor übernimmt
    }

    int destroyCount = 0;
    for (const auto& e : log.events)
        if (e == "A:destroy") ++destroyCount;

    CHECK_EQ(ctx, destroyCount, 1);
}

// ─── Roundtrip-Hilfsfunktion ─────────────────────────────────────────────────

static ecs::ComponentMetaRegistry MakeScriptRegistry()
{
    ecs::ComponentMetaRegistry reg;
    ecs::RegisterComponent<engine::NameComponent>(reg, "NameComponent");
    ecs::RegisterComponent<engine::script::ScriptList>(reg, "ScriptList");
    return reg;
}

// ─── Roundtrip-Tests ─────────────────────────────────────────────────────────

void TestRoundtripClassNamePreserved(test::TestContext& ctx)
{
    auto compReg = MakeScriptRegistry();
    ecs::World world(compReg);

    ScriptRegistry scriptReg;
    scriptReg.Register<DeltaCapture>("DeltaCapture");

    // Entity mit ScriptList anlegen
    const EntityID entity = world.CreateEntity();
    world.Add<engine::NameComponent>(entity, engine::NameComponent{"RoundtripEntity"});
    {
        ScriptList sl;
        sl.SetOwnerEntity(entity);
        sl.Add("DeltaCapture", entity, scriptReg);
        world.Add<ScriptList>(entity, std::move(sl));
    }

    // Serialisieren
    serialization::SceneSerializer ser(world);
    ser.RegisterDefaultHandlers();
    engine::script::RegisterScriptSerializationHandlers(ser);
    const std::string json = ser.SerializeToJson("Test");

    // Neue World, deserialisieren
    ecs::ComponentMetaRegistry compReg2 = MakeScriptRegistry();
    ecs::World world2(compReg2);
    serialization::SceneDeserializer deser(world2);
    deser.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser, &scriptReg);
    const auto result = deser.DeserializeFromJson(json);

    CHECK(ctx, result.success);

    // ScriptList in neuer World finden
    bool found = false;
    world2.ForEachAlive([&](EntityID id)
    {
        const auto* sl = world2.Get<ScriptList>(id);
        if (!sl) return;
        found = true;
        CHECK_EQ(ctx, (int)sl->Count(), 1);
        if (sl->Count() == 1u)
            CHECK_EQ(ctx, sl->Instances()[0].className, std::string("DeltaCapture"));
    });
    CHECK(ctx, found);
}

void TestRoundtripMultipleScripts(test::TestContext& ctx)
{
    auto compReg = MakeScriptRegistry();
    ecs::World world(compReg);

    ScriptRegistry scriptReg;
    scriptReg.Register<DeltaCapture>("DeltaCapture");
    scriptReg.Register<EntityCapture>("EntityCapture");

    const EntityID entity = world.CreateEntity();
    world.Add<engine::NameComponent>(entity, engine::NameComponent{"Multi"});
    {
        ScriptList sl;
        sl.SetOwnerEntity(entity);
        sl.Add("DeltaCapture",  entity, scriptReg);
        sl.Add("EntityCapture", entity, scriptReg);
        world.Add<ScriptList>(entity, std::move(sl));
    }

    serialization::SceneSerializer ser(world);
    ser.RegisterDefaultHandlers();
    engine::script::RegisterScriptSerializationHandlers(ser);
    const std::string json = ser.SerializeToJson("Test");

    ecs::ComponentMetaRegistry compReg2 = MakeScriptRegistry();
    ecs::World world2(compReg2);
    serialization::SceneDeserializer deser(world2);
    deser.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser, &scriptReg);
    const auto result = deser.DeserializeFromJson(json);

    CHECK(ctx, result.success);

    bool found = false;
    world2.ForEachAlive([&](EntityID id)
    {
        const auto* sl = world2.Get<ScriptList>(id);
        if (!sl) return;
        found = true;
        CHECK_EQ(ctx, (int)sl->Count(), 2);
        if (sl->Count() == 2u)
        {
            CHECK_EQ(ctx, sl->Instances()[0].className, std::string("DeltaCapture"));
            CHECK_EQ(ctx, sl->Instances()[1].className, std::string("EntityCapture"));
        }
    });
    CHECK(ctx, found);
}

void TestRoundtripInstanceName(test::TestContext& ctx)
{
    auto compReg = MakeScriptRegistry();
    ecs::World world(compReg);

    ScriptRegistry scriptReg;
    scriptReg.Register<DeltaCapture>("DeltaCapture");

    const EntityID entity = world.CreateEntity();
    world.Add<engine::NameComponent>(entity, engine::NameComponent{"InstName"});
    {
        ScriptList sl;
        sl.SetOwnerEntity(entity);
        sl.Add("DeltaCapture", entity, scriptReg);
        sl.Instances_Mutable()[0].instanceName = "Mein Speed-Script";
        world.Add<ScriptList>(entity, std::move(sl));
    }

    serialization::SceneSerializer ser(world);
    ser.RegisterDefaultHandlers();
    engine::script::RegisterScriptSerializationHandlers(ser);
    const std::string json = ser.SerializeToJson("Test");

    ecs::ComponentMetaRegistry compReg2 = MakeScriptRegistry();
    ecs::World world2(compReg2);
    serialization::SceneDeserializer deser(world2);
    deser.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser, &scriptReg);
    const auto result = deser.DeserializeFromJson(json);

    CHECK(ctx, result.success);

    bool found = false;
    world2.ForEachAlive([&](EntityID id)
    {
        const auto* sl = world2.Get<ScriptList>(id);
        if (!sl) return;
        found = true;
        if (sl->Count() >= 1u)
        {
            CHECK_EQ(ctx, sl->Instances()[0].className,    std::string("DeltaCapture"));
            CHECK_EQ(ctx, sl->Instances()[0].instanceName, std::string("Mein Speed-Script"));
        }
    });
    CHECK(ctx, found);
}

void TestRoundtripUnknownClassKeptAsPlaceholder(test::TestContext& ctx)
{
    // Serialisiertes JSON mit bekannter + unbekannter Klasse. Die unbekannte
    // bleibt als Platzhalter ohne Live-Objekt erhalten (frueher verworfen,
    // dadurch gingen Scripts beim naechsten Speichern verloren).
    const std::string json = R"({
        "name": "Test",
        "entities": [{
            "id": 1,
            "components": [{
                "type": "NameComponent", "name": "E"
            },{
                "type": "ScriptList",
                "scripts": [
                    { "class": "DeltaCapture" },
                    { "class": "NoSuchScript" }
                ]
            }]
        }]
    })";

    auto compReg = MakeScriptRegistry();
    ecs::World world(compReg);
    ScriptRegistry scriptReg;
    scriptReg.Register<DeltaCapture>("DeltaCapture");

    serialization::SceneDeserializer deser(world);
    deser.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser, &scriptReg);
    const auto result = deser.DeserializeFromJson(json);

    CHECK(ctx, result.success);

    bool found = false;
    world.ForEachAlive([&](EntityID id)
    {
        auto* sl = world.Get<ScriptList>(id);
        if (!sl) return;
        found = true;
        CHECK_EQ(ctx, (int)sl->Count(), 2);
        if (sl->Count() == 2u)
        {
            CHECK_EQ(ctx, sl->Instances()[0].className, std::string("DeltaCapture"));
            CHECK(ctx, sl->Instances()[0].script != nullptr);
            CHECK_EQ(ctx, sl->Instances()[1].className, std::string("NoSuchScript"));
            CHECK(ctx, sl->Instances()[1].script == nullptr);
        }
        // Platzhalter stoeren die Laufzeit nicht.
        sl->Update(0.016f, id);
    });
    CHECK(ctx, found);
}

void TestRoundtripUnknownClassPreservesFields(test::TestContext& ctx)
{
    // Laden ohne passende Klasse und erneutes Speichern darf nichts verlieren:
    // Klassenname, Instanzname und alle Feldwerte bleiben erhalten.
    const std::string json = R"({
        "name": "Test",
        "entities": [{
            "id": 1,
            "components": [{
                "type": "NameComponent", "name": "Zeitsteuerung"
            },{
                "type": "ScriptList",
                "scripts": [{
                    "class": "TimeControl",
                    "name": "Uhr",
                    "fields": {
                        "speed": 1.5,
                        "count": 15,
                        "enabled": true,
                        "offset": [1, 2.5, -3],
                        "target": "94427fc3-c650-590e-be63-a5446faceab6",
                        "label": "Größe"
                    }
                }]
            }]
        }]
    })";

    auto compReg = MakeScriptRegistry();
    ecs::World world(compReg);
    ScriptRegistry scriptReg; // TimeControl ist nicht registriert

    serialization::SceneDeserializer deser(world);
    deser.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser, &scriptReg);
    CHECK(ctx, deser.DeserializeFromJson(json).success);

    // Erneut speichern und ohne Registry laden: liest die gespeicherten Werte roh.
    serialization::SceneSerializer ser(world);
    ser.RegisterDefaultHandlers();
    engine::script::RegisterScriptSerializationHandlers(ser);
    const std::string saved = ser.SerializeToJson("Test");

    ecs::ComponentMetaRegistry compReg2 = MakeScriptRegistry();
    ecs::World world2(compReg2);
    serialization::SceneDeserializer deser2(world2);
    deser2.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser2, nullptr);
    CHECK(ctx, deser2.DeserializeFromJson(saved).success);

    bool found = false;
    world2.ForEachAlive([&](EntityID id)
    {
        const auto* sl = world2.Get<ScriptList>(id);
        if (!sl) return;
        found = true;
        CHECK_EQ(ctx, (int)sl->Count(), 1);
        if (sl->Count() != 1u)
            return;
        const ScriptInstance& inst = sl->Instances()[0];
        CHECK_EQ(ctx, inst.className, std::string("TimeControl"));
        CHECK_EQ(ctx, inst.instanceName, std::string("Uhr"));
        CHECK_EQ(ctx, (int)inst.fieldValues.size(), 6);

        const auto get = [&](const char* name) -> const ScriptFieldValue* {
            const auto it = inst.fieldValues.find(name);
            return it == inst.fieldValues.end() ? nullptr : &it->second;
        };
        const ScriptFieldValue* speed = get("speed");
        CHECK(ctx, speed && speed->type == ScriptFieldType::Float &&
                   std::fabs(speed->floatValue - 1.5f) < 1e-5f);
        const ScriptFieldValue* count = get("count");
        CHECK(ctx, count && count->type == ScriptFieldType::Int && count->intValue == 15);
        const ScriptFieldValue* enabled = get("enabled");
        CHECK(ctx, enabled && enabled->type == ScriptFieldType::Bool && enabled->boolValue);
        const ScriptFieldValue* offset = get("offset");
        CHECK(ctx, offset && offset->type == ScriptFieldType::Vec3 &&
                   std::fabs(offset->vec3Value.y - 2.5f) < 1e-5f &&
                   std::fabs(offset->vec3Value.z + 3.f) < 1e-5f);
        const ScriptFieldValue* target = get("target");
        CHECK(ctx, target && target->stringValue == "94427fc3-c650-590e-be63-a5446faceab6");
        const ScriptFieldValue* label = get("label");
        CHECK(ctx, label && label->stringValue == "Größe");
    });
    CHECK(ctx, found);
}

void TestRoundtripNoRegistryNameOnly(test::TestContext& ctx)
{
    // Ohne Registry → AddNameOnly; Klassennamen bleiben erhalten
    const std::string json = R"({
        "name": "Test",
        "entities": [{
            "id": 1,
            "components": [{
                "type": "NameComponent", "name": "E"
            },{
                "type": "ScriptList",
                "scripts": [
                    { "class": "DoorController", "name": "Tuer Eingang" }
                ]
            }]
        }]
    })";

    auto compReg = MakeScriptRegistry();
    ecs::World world(compReg);

    serialization::SceneDeserializer deser(world);
    deser.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser, nullptr); // kein Registry
    const auto result = deser.DeserializeFromJson(json);

    CHECK(ctx, result.success);

    bool found = false;
    world.ForEachAlive([&](EntityID id)
    {
        const auto* sl = world.Get<ScriptList>(id);
        if (!sl) return;
        found = true;
        CHECK_EQ(ctx, (int)sl->Count(), 1);
        if (sl->Count() == 1u)
        {
            CHECK_EQ(ctx, sl->Instances()[0].className,    std::string("DoorController"));
            CHECK_EQ(ctx, sl->Instances()[0].instanceName, std::string("Tuer Eingang"));
            CHECK(ctx, sl->Instances()[0].script == nullptr); // kein Live-Objekt
        }
    });
    CHECK(ctx, found);
}

void TestConvertScriptFieldValue(test::TestContext& ctx)
{
    ScriptFieldValue intValue{};
    intValue.type = ScriptFieldType::Int;
    intValue.intValue = 10;
    const ScriptFieldValue asFloat = ConvertScriptFieldValue(intValue, ScriptFieldType::Float);
    CHECK(ctx, asFloat.type == ScriptFieldType::Float && asFloat.floatValue == 10.f);

    ScriptFieldValue floatValue{};
    floatValue.type = ScriptFieldType::Float;
    floatValue.floatValue = 2.6f;
    const ScriptFieldValue asInt = ConvertScriptFieldValue(floatValue, ScriptFieldType::Int);
    CHECK(ctx, asInt.type == ScriptFieldType::Int && asInt.intValue == 3);

    floatValue.floatValue = 1.0e12f;
    CHECK_EQ(ctx, ConvertScriptFieldValue(floatValue, ScriptFieldType::Int).intValue,
             std::numeric_limits<int32_t>::max());
    floatValue.floatValue = -1.0e12f;
    CHECK_EQ(ctx, ConvertScriptFieldValue(floatValue, ScriptFieldType::Int).intValue,
             std::numeric_limits<int32_t>::min());
    floatValue.floatValue = std::numeric_limits<float>::quiet_NaN();
    CHECK_EQ(ctx, ConvertScriptFieldValue(floatValue, ScriptFieldType::Int).intValue, 0);

    ScriptFieldValue stringValue{};
    stringValue.type = ScriptFieldType::String;
    stringValue.stringValue = "94427fc3-c650-590e-be63-a5446faceab6";
    const ScriptFieldValue asEntity = ConvertScriptFieldValue(stringValue, ScriptFieldType::Entity);
    CHECK(ctx, asEntity.type == ScriptFieldType::Entity && asEntity.stringValue == stringValue.stringValue);

    ScriptFieldValue boolValue{};
    boolValue.type = ScriptFieldType::Bool;
    boolValue.boolValue = true;
    const ScriptFieldValue boolAsFloat = ConvertScriptFieldValue(boolValue, ScriptFieldType::Float);
    CHECK(ctx, boolAsFloat.type == ScriptFieldType::Float && boolAsFloat.floatValue == 0.f);
}

void TestPlaceholderIntegralFloatEditRoundtrip(test::TestContext& ctx)
{
    // Codex-Befund zu a9b1a5f: "speed": 10 wird beim Platzhalter als Int
    // abgeleitet. Ein Float-Editor (deklarierter Typ Float) muss 10 sehen,
    // nicht 0, und die Bearbeitung muss als Float gespeichert werden.
    const std::string json = R"({
        "name": "Test",
        "entities": [{
            "id": 1,
            "components": [{
                "type": "NameComponent", "name": "E"
            },{
                "type": "ScriptList",
                "scripts": [{ "class": "Mover", "fields": { "speed": 10 } }]
            }]
        }]
    })";

    auto compReg = MakeScriptRegistry();
    ecs::World world(compReg);
    ScriptRegistry scriptReg;
    serialization::SceneDeserializer deser(world);
    deser.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser, &scriptReg);
    CHECK(ctx, deser.DeserializeFromJson(json).success);

    world.ForEachAlive([&](EntityID id)
    {
        auto* sl = world.Get<ScriptList>(id);
        if (!sl || sl->Count() != 1u)
            return;
        ScriptInstance& inst = sl->Instances_Mutable()[0];
        const auto it = inst.fieldValues.find("speed");
        CHECK(ctx, it != inst.fieldValues.end());
        if (it == inst.fieldValues.end())
            return;

        // So bereitet der Inspector den Wert fuer den Float-Editor auf.
        ScriptFieldValue shown = ConvertScriptFieldValue(it->second, ScriptFieldType::Float);
        CHECK(ctx, std::fabs(shown.floatValue - 10.f) < 1e-5f);

        // Bearbeitung im Editor: von 10 aus, nicht von 0.
        shown.floatValue += 0.5f;
        inst.fieldValues["speed"] = shown;
    });

    serialization::SceneSerializer ser(world);
    ser.RegisterDefaultHandlers();
    engine::script::RegisterScriptSerializationHandlers(ser);
    const std::string saved = ser.SerializeToJson("Test");

    // Mit der echten Klasse laden: der bearbeitete Wert kommt an.
    ScriptRegistry liveReg;
    liveReg.Register<DeltaCapture>("Mover");
    liveReg.RegisterField<DeltaCapture>("Mover", "speed", ScriptFieldType::Float, &DeltaCapture::lastDelta);
    ecs::ComponentMetaRegistry compReg2 = MakeScriptRegistry();
    ecs::World world2(compReg2);
    serialization::SceneDeserializer deser2(world2);
    deser2.RegisterDefaultHandlers();
    engine::script::RegisterScriptDeserializationHandlers(deser2, &liveReg);
    CHECK(ctx, deser2.DeserializeFromJson(saved).success);

    bool found = false;
    world2.ForEachAlive([&](EntityID id)
    {
        const auto* sl = world2.Get<ScriptList>(id);
        if (!sl || sl->Count() != 1u || !sl->Instances()[0].script)
            return;
        found = true;
        const auto* mover = static_cast<const DeltaCapture*>(sl->Instances()[0].script.get());
        CHECK(ctx, std::fabs(mover->lastDelta - 10.5f) < 1e-5f);
    });
    CHECK(ctx, found);
}

void TestApplyStoredFieldValuesConvertsType(test::TestContext& ctx)
{
    // Gespeicherter Int-Wert (z. B. aus einem Prefab eines Platzhalters) fuer
    // ein Float-Feld: muss umgerechnet statt von WriteField verworfen werden.
    ScriptRegistry reg;
    reg.Register<DeltaCapture>("Mover");
    reg.RegisterField<DeltaCapture>("Mover", "speed", ScriptFieldType::Float, &DeltaCapture::lastDelta);

    const EntityID entity = EntityID::Make(1u, 1u);
    ScriptList sl;
    sl.SetOwnerEntity(entity);
    CHECK(ctx, sl.Add("Mover", entity, reg));
    ScriptFieldValue stored{};
    stored.type = ScriptFieldType::Int;
    stored.intValue = 7;
    sl.Instances_Mutable()[0].fieldValues["speed"] = stored;
    sl.ApplyStoredFieldValues(0u, reg);

    const auto* mover = static_cast<const DeltaCapture*>(sl.Instances()[0].script.get());
    CHECK(ctx, mover && std::fabs(mover->lastDelta - 7.f) < 1e-5f);
    CHECK(ctx, sl.Instances()[0].fieldValues.at("speed").type == ScriptFieldType::Float);
    sl.DestroyAll(entity);
}

// ─── Gameplay-API (IScriptContext-Helfer) ────────────────────────────────────

struct HealthComponent
{
    float hp = 100.f;
};

static ecs::ComponentMetaRegistry MakeGameplayRegistry()
{
    ecs::ComponentMetaRegistry reg;
    ecs::RegisterComponent<engine::NameComponent>(reg, "NameComponent");
    ecs::RegisterComponent<engine::TransformComponent>(reg, "TransformComponent");
    ecs::RegisterComponent<HealthComponent>(reg, "HealthComponent");
    return reg;
}

static bool Near(const math::Vec3& a, const math::Vec3& b)
{
    return (a - b).LengthSq() < 1e-6f;
}

void TestContextTransformMarksDirty(test::TestContext& ctx)
{
    auto reg = MakeGameplayRegistry();
    ecs::World world(reg);
    const EntityID e = world.CreateEntity();
    auto& t = world.Add<engine::TransformComponent>(e);
    t.dirty = false;
    const uint32_t versionBefore = t.localVersion;

    ScriptServices services{};
    services.world = &world;
    ScriptFrameContext sc{0.016f, e, services};

    sc.SetPosition({1.f, 2.f, 3.f});
    const auto* after = world.Get<engine::TransformComponent>(e);
    CHECK(ctx, Near(after->localPosition, {1.f, 2.f, 3.f}));
    CHECK(ctx, after->dirty);
    CHECK_GT(ctx, after->localVersion, versionBefore);

    sc.Translate({0.f, 0.f, 1.f});
    CHECK(ctx, Near(sc.GetPosition(), {1.f, 2.f, 4.f}));
}

void TestContextTranslateLocalFollowsRotation(test::TestContext& ctx)
{
    auto reg = MakeGameplayRegistry();
    ecs::World world(reg);
    const EntityID e = world.CreateEntity();
    world.Add<engine::TransformComponent>(e);

    ScriptServices services{};
    services.world = &world;
    ScriptFrameContext sc{0.016f, e, services};

    sc.SetRotationEulerDeg(0.f, 90.f, 0.f);
    sc.Translate({0.f, 0.f, -2.f}, Space::Local);   // 2 Einheiten "vorwaerts"
    CHECK(ctx, Near(sc.GetPosition(), sc.Forward() * 2.f));
    CHECK(ctx, !Near(sc.Forward(), math::Vec3::Forward()));
}

// GetWorldPosition is current right after a setter in the same frame (before the
// TransformSystem update) and includes the parent's rotation and scale.
void TestContextWorldPositionAfterSetter(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry reg;
    RegisterCoreComponents(reg);
    ecs::World world(reg);
    const EntityID parent = world.CreateEntity();
    world.Add<engine::TransformComponent>(parent);
    world.Add<engine::WorldTransformComponent>(parent);
    const EntityID child = world.CreateEntity();
    world.Add<engine::TransformComponent>(child);
    world.Add<engine::WorldTransformComponent>(child);
    world.Add<engine::ParentComponent>(child, engine::ParentComponent{parent});
    TransformSystem transforms;
    transforms.Update(world);

    ScriptServices services{};
    services.world = &world;
    ScriptFrameContext sc{0.016f, child, services};

    sc.SetPosition({1.f, 0.f, 0.f}, parent);
    sc.SetRotationEulerDeg(0.f, 90.f, 0.f, parent);
    sc.SetScale({2.f, 2.f, 2.f}, parent);
    sc.SetPosition({1.f, 0.f, 0.f});
    // Parent at (1,0,0), yaw 90 turns +X into -Z, scale 2: child at (1, 0, -2).
    CHECK(ctx, Near(sc.GetWorldPosition(parent), {1.f, 0.f, 0.f}));
    CHECK(ctx, Near(sc.GetWorldPosition(), {1.f, 0.f, -2.f}));
    CHECK(ctx, Near(sc.GetPosition(), {1.f, 0.f, 0.f}));   // GetPosition stays local
    sc.Translate({0.f, 3.f, 0.f});
    CHECK(ctx, Near(sc.GetWorldPosition(), {1.f, 6.f, -2.f}));

    // The regular update afterwards produces the same world position.
    transforms.Update(world);
    CHECK(ctx, Near(world.Get<engine::WorldTransformComponent>(child)->position, {1.f, 6.f, -2.f}));
    CHECK(ctx, Near(sc.GetWorldPosition(), {1.f, 6.f, -2.f}));

    // Without a world transform the local position is returned, as before.
    const EntityID loose = world.CreateEntity();
    world.Add<engine::TransformComponent>(loose).localPosition = {4.f, 5.f, 6.f};
    CHECK(ctx, Near(sc.GetWorldPosition(loose), {4.f, 5.f, 6.f}));
}

// SetParent hangs an object below another one (a weapon below a hand bone object)
// and takes it off again, keeping its world pose or its local values.
void TestContextSetParent(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry reg;
    RegisterCoreComponents(reg);
    ecs::World world(reg);
    const auto add = [&](const math::Vec3& position) {
        const EntityID e = world.CreateEntity();
        world.Add<engine::TransformComponent>(e).localPosition = position;
        world.Add<engine::WorldTransformComponent>(e);
        return e;
    };
    const EntityID hand = add({1.f, 0.f, 0.f});
    const EntityID weapon = add({5.f, 6.f, 7.f});
    const EntityID sight = add({0.f, 1.f, 0.f});
    TransformSystem transforms;
    transforms.Update(world);

    ScriptServices services{};
    services.world = &world;
    ScriptFrameContext sc{0.016f, weapon, services};
    sc.SetRotationEulerDeg(0.f, 90.f, 0.f, hand);   // +X of the hand points to world -Z
    sc.SetScale({2.f, 2.f, 2.f}, hand);
    CHECK(ctx, !sc.GetParent().IsValid());
    CHECK(ctx, sc.SetParent(weapon, false, sight));   // the sight rides on the weapon, 1 above it

    // Keep the world pose: the same place and size, now expressed below the hand.
    CHECK(ctx, sc.SetParent(hand));
    CHECK(ctx, sc.GetParent() == hand && sc.GetRoot(sight) == hand);
    CHECK(ctx, world.Get<engine::ChildrenComponent>(hand)->children.size() == 1u);
    CHECK(ctx, Near(sc.GetWorldPosition(), {5.f, 6.f, 7.f}));
    CHECK(ctx, Near(sc.GetWorldPosition(sight), {5.f, 7.f, 7.f}));
    CHECK(ctx, Near(sc.GetScale(), {0.5f, 0.5f, 0.5f}));
    transforms.Update(world);
    CHECK(ctx, Near(world.Get<engine::WorldTransformComponent>(weapon)->position, {5.f, 6.f, 7.f}));
    // It follows the parent from now on, with the parent's rotation.
    sc.Translate({0.f, 10.f, 0.f}, Space::World, hand);
    CHECK(ctx, Near(sc.GetWorldPosition(), {5.f, 16.f, 7.f}));
    CHECK(ctx, Near(sc.GetWorldRotation().Rotate({1.f, 0.f, 0.f}), {1.f, 0.f, 0.f}));   // world rotation unchanged
    CHECK(ctx, Near(sc.GetWorldRotation(hand).Rotate({1.f, 0.f, 0.f}), {0.f, 0.f, -1.f}));

    // Never below itself or its own children; a dead parent is refused.
    CHECK(ctx, !sc.SetParent(weapon) && !sc.SetParent(sight));
    const EntityID gone = add({});
    world.DestroyEntity(gone);
    CHECK(ctx, !sc.SetParent(gone) && sc.GetParent() == hand);

    // Without keeping the world pose the local values stay: zero sits on the parent.
    CHECK(ctx, sc.SetParent(NULL_ENTITY));
    CHECK(ctx, !sc.GetParent().IsValid() && world.Get<engine::ChildrenComponent>(hand)->children.empty());
    CHECK(ctx, Near(sc.GetWorldPosition(), {5.f, 16.f, 7.f}) && Near(sc.GetScale(), {1.f, 1.f, 1.f}));
    sc.SetPosition({0.f, 0.f, 0.f});
    CHECK(ctx, sc.SetParent(hand, false));
    CHECK(ctx, Near(sc.GetPosition(), {0.f, 0.f, 0.f}) && Near(sc.GetWorldPosition(), sc.GetWorldPosition(hand)));
    transforms.Update(world);
    CHECK(ctx, Near(world.Get<engine::WorldTransformComponent>(weapon)->position, {1.f, 10.f, 0.f}));
}

void TestContextComponentAccess(test::TestContext& ctx)
{
    auto reg = MakeGameplayRegistry();
    ecs::World world(reg);
    const EntityID self  = world.CreateEntity();
    const EntityID other = world.CreateEntity();
    world.Add<engine::NameComponent>(other, engine::NameComponent{"Gegner"});

    ScriptServices services{};
    services.world = &world;
    ScriptFrameContext sc{0.016f, self, services};

    CHECK(ctx, !sc.Has<HealthComponent>());
    HealthComponent* hp = sc.Add<HealthComponent>(self, HealthComponent{50.f});
    CHECK(ctx, hp != nullptr);
    CHECK(ctx, sc.Has<HealthComponent>());
    CHECK_EQ(ctx, sc.Get<HealthComponent>()->hp, 50.f);
    // Add auf vorhandene Komponente liefert die bestehende zurueck
    CHECK(ctx, sc.Add<HealthComponent>(self, HealthComponent{1.f}) == hp);

    CHECK_EQ(ctx, sc.FindEntity("Gegner").value, other.value);
    CHECK_INVALID(ctx, sc.FindEntity("Gibtsnicht"));
    CHECK_NULL(ctx, sc.Get<HealthComponent>(other));
}

class SelfDestroyScript : public ComponentScript
{
public:
    void OnUpdate(IScriptContext& ctx) override { ctx.Destroy(); }
};

void TestContextDestroyIsDeferred(test::TestContext& ctx)
{
    auto reg = MakeGameplayRegistry();
    ecs::World world(reg);
    const EntityID e = world.CreateEntity();

    std::vector<EntityID> pending;
    ScriptServices services{};
    services.world = &world;
    services.pendingDestroy = &pending;

    ScriptList list;
    list.Add("SelfDestroy", std::make_unique<SelfDestroyScript>(), e);
    list.Update(0.016f, e, services);

    CHECK_EQ(ctx, pending.size(), size_t{1});
    CHECK_EQ(ctx, pending.empty() ? 0u : pending[0].value, e.value);
    CHECK(ctx, world.IsAlive(e));   // erst die Runtime zerstoert
}

void TestContextInput(test::TestContext& ctx)
{
    platform::StandardInput input;
    input.BeginFrame();
    input.OnKeyEvent({platform::Key::W, true, false});

    ScriptServices services{};
    services.input = &input;
    ScriptFrameContext sc{0.016f, EntityID::Make(1u, 1u), services};

    CHECK(ctx, sc.KeyDown(platform::Key::W));
    CHECK(ctx, sc.KeyHit(platform::Key::W));
    CHECK(ctx, !sc.KeyDown(platform::Key::S));
    CHECK_EQ(ctx, sc.Axis(platform::Key::S, platform::Key::W), 1.f);
}

void TestContextWithoutServicesIsNeutral(test::TestContext& ctx)
{
    ScriptFrameContext sc{0.016f, EntityID::Make(1u, 1u)};
    CHECK(ctx, sc.GetWorld() == nullptr);
    CHECK(ctx, !sc.KeyDown(platform::Key::W));
    CHECK_NULL(ctx, sc.Get<engine::TransformComponent>());
    sc.SetPosition({1.f, 1.f, 1.f});   // darf nicht abstuerzen
    sc.Destroy();
    CHECK(ctx, Near(sc.GetPosition(), math::Vec3::Zero()));
    CHECK(ctx, !sc.AddForce({1.f, 0.f, 0.f}));          // keine Physik → neutral
    CHECK(ctx, !sc.AddImpulse({1.f, 0.f, 0.f}));
    CHECK(ctx, !sc.SetVelocity({1.f, 0.f, 0.f}));
    CHECK(ctx, Near(sc.GetVelocity(), math::Vec3::Zero()));
    CHECK(ctx, !sc.SetMoveVelocity({1.f, 0.f, 0.f}));
    CHECK(ctx, !sc.Jump(5.f));
    CHECK(ctx, !sc.IsGrounded());
    CHECK(ctx, !sc.PlayAudio());                         // kein Audio → neutral
    CHECK(ctx, !sc.IsAudioPlaying());
    CHECK(ctx, !sc.PlayOneShot("Sounds/jump.wav"));
}

// Merkt sich die Aufrufe, statt zu simulieren.
class RecordingPhysics final : public IPhysicsService
{
public:
    EntityID   lastEntity{};
    math::Vec3 force{}, impulse{}, velocity{};
    int        calls = 0;

    bool AddForce(EntityID e, const math::Vec3& f) override { lastEntity = e; force = f; ++calls; return true; }
    bool AddImpulse(EntityID e, const math::Vec3& i) override { lastEntity = e; impulse = i; ++calls; return true; }
    bool SetLinearVelocity(EntityID e, const math::Vec3& v) override { lastEntity = e; velocity = v; ++calls; return true; }
    bool GetLinearVelocity(EntityID e, math::Vec3& out) const override
    {
        out = e.value == 7u ? math::Vec3{0.f, 3.f, 0.f} : math::Vec3{0.f, 0.f, 0.f};
        return true;
    }
};

void TestContextPhysicsForwardsToService(test::TestContext& ctx)
{
    RecordingPhysics physics;
    ScriptServices services{};
    services.physics = &physics;
    const EntityID self = EntityID::Make(1u, 1u);
    ScriptFrameContext fixed{1.f / 60.f, self, services, true};

    CHECK(ctx, fixed.AddForce({1.f, 2.f, 3.f}));
    CHECK_EQ(ctx, physics.lastEntity.value, self.value);   // Default = eigene Entity
    CHECK(ctx, Near(physics.force, {1.f, 2.f, 3.f}));      // OnFixedUpdate: echte Kraft

    ScriptFrameContext sc{0.016f, self, services};
    const EntityID other(7u);
    CHECK(ctx, sc.AddImpulse({0.f, 5.f, 0.f}, other));
    CHECK_EQ(ctx, physics.lastEntity.value, other.value);
    CHECK(ctx, Near(physics.impulse, {0.f, 5.f, 0.f}));

    CHECK(ctx, sc.SetVelocity({4.f, 0.f, 0.f}));
    CHECK(ctx, Near(physics.velocity, {4.f, 0.f, 0.f}));
    CHECK(ctx, Near(sc.GetVelocity(other), {0.f, 3.f, 0.f}));
    CHECK_EQ(ctx, physics.calls, 3);
}

void TestContextFrameForceBecomesImpulse(test::TestContext& ctx)
{
    RecordingPhysics physics;
    ScriptClock clock;
    clock.deltaTime = 0.25f;
    ScriptServices services{};
    services.physics = &physics;
    services.clock   = &clock;
    const EntityID self = EntityID::Make(1u, 1u);

    // Frame-Takt: Kraft * skaliertes Frame-Delta als Impuls (framerate-unabhaengig).
    ScriptFrameContext sc{0.25f, self, services};
    CHECK(ctx, sc.AddForce({4.f, 0.f, 8.f}));
    CHECK(ctx, Near(physics.impulse, {1.f, 0.f, 2.f}));
    CHECK(ctx, Near(physics.force, {0.f, 0.f, 0.f}));

    // Callbacks bekommen DeltaTime 0, nutzen aber das Frame-Delta der Uhr.
    ScriptFrameContext callback{0.f, self, services};
    CHECK(ctx, callback.AddForce({0.f, 4.f, 0.f}));
    CHECK(ctx, Near(physics.impulse, {0.f, 1.f, 0.f}));
}

void TestContextClock(test::TestContext& ctx)
{
    const EntityID self = EntityID::Make(1u, 1u);
    {
        ScriptFrameContext sc{0.02f, self};   // ohne Uhr neutral
        CHECK_EQ(ctx, sc.Time(), 0.f);
        CHECK_EQ(ctx, sc.UnscaledDeltaTime(), 0.02f);
        CHECK_EQ(ctx, sc.FrameCount(), uint64_t{0});
        CHECK_EQ(ctx, sc.GetTimeScale(), 1.f);
        CHECK(ctx, std::fabs(sc.FixedDeltaTime() - 1.f / 60.f) < 1e-7f);
        sc.SetTimeScale(0.5f);                // ohne Uhr wirkungslos
        CHECK_EQ(ctx, sc.GetTimeScale(), 1.f);
        CHECK(ctx, !sc.IsFixedStep());
    }

    ScriptClock clock;
    clock.deltaTime         = 0.01f;
    clock.unscaledDeltaTime = 0.02f;
    clock.time              = 3.5;
    clock.unscaledTime      = 7.0;
    clock.frameCount        = 42u;
    clock.fixedDeltaTime    = 0.01f;
    ScriptServices services{};
    services.clock = &clock;
    ScriptFrameContext sc{0.01f, self, services};
    CHECK_EQ(ctx, sc.Time(), 3.5f);
    CHECK_EQ(ctx, sc.UnscaledTime(), 7.f);
    CHECK_EQ(ctx, sc.UnscaledDeltaTime(), 0.02f);
    CHECK_EQ(ctx, sc.FixedDeltaTime(), 0.01f);
    CHECK_EQ(ctx, sc.FrameCount(), uint64_t{42});

    sc.SetTimeScale(0.5f);
    CHECK_EQ(ctx, clock.timeScale, 0.5f);
    sc.SetTimeScale(-3.f);
    CHECK_EQ(ctx, sc.GetTimeScale(), 0.f);
    sc.SetTimeScale(1000.f);
    CHECK_EQ(ctx, sc.GetTimeScale(), 100.f);

    CHECK(ctx, sc.GetPhysicsInterpolation());
    sc.SetPhysicsInterpolation(false);
    CHECK(ctx, !clock.physicsInterpolation);
    CHECK(ctx, !sc.GetPhysicsInterpolation());
}

class FixedCapture : public ComponentScript
{
public:
    int   fixedCalls = 0;
    float lastDelta  = 0.f;
    bool  wasFixed   = false;
    void OnFixedUpdate(IScriptContext& ctx) override
    {
        ++fixedCalls;
        lastDelta = ctx.DeltaTime();
        wasFixed  = ctx.IsFixedStep();
    }
};

void TestFixedUpdateOnlyForStartedScripts(test::TestContext& ctx)
{
    const EntityID e = EntityID::Make(1u, 1u);
    ScriptList list;
    auto script = std::make_unique<FixedCapture>();
    FixedCapture* raw = script.get();
    list.Add("Fixed", std::move(script), e);

    list.FixedUpdate(1.f / 60.f, e);   // noch kein OnStart → kein OnFixedUpdate
    CHECK_EQ(ctx, raw->fixedCalls, 0);

    list.Update(0.03f, e);
    list.FixedUpdate(1.f / 60.f, e);
    list.FixedUpdate(1.f / 60.f, e);
    CHECK_EQ(ctx, raw->fixedCalls, 2);
    CHECK(ctx, std::fabs(raw->lastDelta - 1.f / 60.f) < 1e-7f);
    CHECK(ctx, raw->wasFixed);
}

// ─── Kollision, Trigger, Szenenwechsel ───────────────────────────────────────

static ecs::ComponentMetaRegistry MakeCollisionRegistry()
{
    ecs::ComponentMetaRegistry reg;
    ecs::RegisterComponent<engine::NameComponent>(reg, "NameComponent");
    ecs::RegisterComponent<engine::TransformComponent>(reg, "TransformComponent");
    ecs::RegisterComponent<engine::WorldTransformComponent>(reg, "WorldTransformComponent");
    ecs::RegisterComponent<engine::ParentComponent>(reg, "ParentComponent");
    ecs::RegisterComponent<engine::BoundsComponent>(reg, "BoundsComponent");
    ecs::RegisterComponent<engine::OBBComponent>(reg, "OBBComponent");
    ecs::RegisterComponent<ScriptList>(reg, "ScriptList");
    return reg;
}

// Box-Kollision (OBB) an Weltposition, ohne Hierarchie.
static EntityID SpawnBox(ecs::World& world, const math::Vec3& position, bool isTrigger = false)
{
    const EntityID e = world.CreateEntity();
    world.Add<engine::WorldTransformComponent>(e).position = position;
    engine::OBBComponent obb{};
    obb.isTrigger = isTrigger;
    world.Add<engine::OBBComponent>(e, obb);
    return e;
}

void TestContextRaycastHitsRootAndIgnoresSelf(test::TestContext& ctx)
{
    auto reg = MakeCollisionRegistry();
    ecs::World world(reg);
    const EntityID self   = SpawnBox(world, {0.f, 0.f, 0.f});
    const EntityID parent = world.CreateEntity();
    const EntityID wall   = SpawnBox(world, {0.f, 0.f, -10.f});
    world.Add<engine::ParentComponent>(wall).parent = parent;
    SpawnBox(world, {0.f, 0.f, -5.f}, /*isTrigger*/ true);   // Trigger blockiert keine Raycasts

    collision::SceneQueries queries;
    queries.BuildColliders(world);
    ScriptServices services{};
    services.world = &world;
    services.sceneQueries = &queries;
    ScriptFrameContext sc{0.016f, self, services};

    collision::RaycastHit hit{};
    CHECK(ctx, sc.Raycast({0.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, 100.f, hit));
    CHECK_EQ(ctx, hit.entity.value, parent.value);              // Wurzel, nicht das Child
    CHECK(ctx, hit.distance > 9.f && hit.distance < 10.f);
    CHECK(ctx, !sc.Raycast({0.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, 5.f, hit));
    // ohne ignoreSelf trifft der Strahl die eigene Box (Start innerhalb)
    CHECK(ctx, sc.Raycast({0.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, 100.f, hit, false));
    CHECK_EQ(ctx, hit.entity.value, self.value);
}

void TestContextOverlapSphere(test::TestContext& ctx)
{
    auto reg = MakeCollisionRegistry();
    ecs::World world(reg);
    const EntityID self = SpawnBox(world, {0.f, 0.f, 0.f});
    const EntityID near = SpawnBox(world, {2.f, 0.f, 0.f});
    SpawnBox(world, {20.f, 0.f, 0.f});

    collision::SceneQueries queries;
    queries.BuildColliders(world);
    ScriptServices services{};
    services.world = &world;
    services.sceneQueries = &queries;
    ScriptFrameContext sc{0.016f, self, services};

    const auto hits = sc.OverlapSphere({0.f, 0.f, 0.f}, 2.f);
    CHECK_EQ(ctx, hits.size(), size_t{1});
    CHECK_EQ(ctx, hits.empty() ? 0u : hits[0].value, near.value);
    CHECK_EQ(ctx, sc.OverlapSphere({0.f, 0.f, 0.f}, 2.f, false).size(), size_t{2});
}

class TriggerCounter : public ComponentScript
{
public:
    int enters = 0;
    int exits  = 0;
    EntityID lastOther{};
    void OnTriggerEnter(IScriptContext&, EntityID other) override { ++enters; lastOther = other; }
    void OnTriggerExit (IScriptContext&, EntityID other) override { ++exits;  lastOther = other; }
};

static TriggerCounter* AttachCounter(ecs::World& world, EntityID e)
{
    auto counter = std::make_unique<TriggerCounter>();
    TriggerCounter* raw = counter.get();
    ScriptList sl;
    sl.SetOwnerEntity(e);
    sl.Add("TriggerCounter", std::move(counter), e);
    sl.Update(0.f, e);   // OnStart — nur gestartete Scripts bekommen Trigger-Events
    world.Add<ScriptList>(e, std::move(sl));
    return raw;
}

void TestTriggerEnterAndExit(test::TestContext& ctx)
{
    auto reg = MakeCollisionRegistry();
    ecs::World world(reg);
    const EntityID zone   = SpawnBox(world, {0.f, 0.f, 0.f}, true);
    const EntityID player = SpawnBox(world, {10.f, 0.f, 0.f});
    TriggerCounter* zoneScript   = AttachCounter(world, zone);
    TriggerCounter* playerScript = AttachCounter(world, player);

    ScriptServices services{};
    services.world = &world;
    ScriptTriggerSystem triggers;

    triggers.Update(world, services);
    CHECK_EQ(ctx, zoneScript->enters, 0);

    world.Get<engine::WorldTransformComponent>(player)->position = {0.5f, 0.f, 0.f};
    triggers.Update(world, services);
    triggers.Update(world, services);   // bleibt drin → kein zweites Enter
    CHECK_EQ(ctx, zoneScript->enters, 1);
    CHECK_EQ(ctx, playerScript->enters, 1);
    CHECK_EQ(ctx, zoneScript->lastOther.value, player.value);
    CHECK_EQ(ctx, playerScript->lastOther.value, zone.value);

    world.Get<engine::WorldTransformComponent>(player)->position = {10.f, 0.f, 0.f};
    triggers.Update(world, services);
    CHECK_EQ(ctx, zoneScript->exits, 1);
    CHECK_EQ(ctx, playerScript->exits, 1);
    CHECK_EQ(ctx, triggers.ActiveContactCount(), size_t{0});
}

// Triggers run in the script phase, after OnUpdate and before the frame's
// transform update. Something a script moved in this OnUpdate (only the local
// transform is changed and marked dirty) must be tested at its new place, so
// enter/exit come in the same frame.
void TestTriggerSeesTransformsMovedInScriptPhase(test::TestContext& ctx)
{
    auto reg = MakeCollisionRegistry();

    // Entity with local + world transform at a local position (no transform update yet).
    const auto spawnMovable = [](ecs::World& world, const math::Vec3& localPosition) {
        const EntityID e = world.CreateEntity();
        auto& tc = world.Add<engine::TransformComponent>(e);
        tc.localPosition = localPosition;
        tc.dirty = true;
        world.Add<engine::WorldTransformComponent>(e);
        return e;
    };
    const auto moveTo = [](ecs::World& world, EntityID e, const math::Vec3& localPosition) {
        auto* tc = world.Get<engine::TransformComponent>(e);
        tc->localPosition = localPosition;
        tc->dirty = true;
    };

    // Runs: settle (one transform + bounds update), check no contact, move in
    // (local only), check enter, move out (local only), check exit.
    const auto runScenario = [&](const char* label, ecs::World& world, EntityID zone, EntityID mover,
                                 EntityID expectedOther, const math::Vec3& inside, const math::Vec3& outside) {
        TransformSystem transforms;
        BoundsSystem bounds;
        transforms.Update(world);
        bounds.Update(world);

        TriggerCounter* zoneScript = AttachCounter(world, zone);
        ScriptServices services{};
        services.world = &world;
        ScriptTriggerSystem triggers;

        triggers.Update(world, services);
        const bool noneAtStart = zoneScript->enters == 0;
        moveTo(world, mover, inside);
        triggers.Update(world, services);
        const bool enteredNow = zoneScript->enters == 1 && zoneScript->lastOther.value == expectedOther.value;
        moveTo(world, mover, outside);
        triggers.Update(world, services);
        const bool exitedNow = zoneScript->exits == 1 && triggers.ActiveContactCount() == 0u;
        if (!noneAtStart || !enteredNow || !exitedNow)
            std::fprintf(stdout, "  trigger scenario failed: %s\n", label);
        CHECK(ctx, noneAtStart);
        CHECK(ctx, enteredNow);
        CHECK(ctx, exitedNow);
    };

    {   // Box collider (OBB) moved by its local transform.
        ecs::World world(reg);
        const EntityID zone   = SpawnBox(world, {0.f, 0.f, 0.f}, true);
        const EntityID player = spawnMovable(world, {10.f, 0.f, 0.f});
        world.Add<engine::OBBComponent>(player);
        runScenario("OBB collider", world, zone, player, player, {0.5f, 0.f, 0.f}, {10.f, 0.f, 0.f});
    }
    {   // Mesh-bounds collider (BoundsComponent, no OBB).
        ecs::World world(reg);
        const EntityID zone   = SpawnBox(world, {0.f, 0.f, 0.f}, true);
        const EntityID player = spawnMovable(world, {10.f, 0.f, 0.f});
        auto& b = world.Add<engine::BoundsComponent>(player);
        b.centerLocal  = {0.f, 0.f, 0.f};
        b.extentsLocal = {0.5f, 0.5f, 0.5f};
        runScenario("mesh bounds collider", world, zone, player, player, {0.5f, 0.f, 0.f}, {10.f, 0.f, 0.f});
    }
    {   // OBB child whose PARENT is moved.
        ecs::World world(reg);
        const EntityID zone   = SpawnBox(world, {0.f, 0.f, 0.f}, true);
        const EntityID parent = spawnMovable(world, {10.f, 0.f, 0.f});
        const EntityID child  = spawnMovable(world, {1.f, 0.f, 0.f});
        world.Add<engine::ParentComponent>(child, engine::ParentComponent{parent});
        world.Add<engine::OBBComponent>(child);
        runScenario("OBB child of a moved parent", world, zone, parent, parent, {-1.f, 0.f, 0.f}, {10.f, 0.f, 0.f});
    }
    {   // Mesh-bounds child whose PARENT is moved.
        ecs::World world(reg);
        const EntityID zone   = SpawnBox(world, {0.f, 0.f, 0.f}, true);
        const EntityID parent = spawnMovable(world, {10.f, 0.f, 0.f});
        const EntityID child  = spawnMovable(world, {1.f, 0.f, 0.f});
        world.Add<engine::ParentComponent>(child, engine::ParentComponent{parent});
        auto& b = world.Add<engine::BoundsComponent>(child);
        b.centerLocal  = {0.f, 0.f, 0.f};
        b.extentsLocal = {0.5f, 0.5f, 0.5f};
        runScenario("mesh bounds child of a moved parent", world, zone, parent, parent, {-1.f, 0.f, 0.f}, {10.f, 0.f, 0.f});
    }
    {   // The trigger itself is moved by its local transform onto a static box.
        ecs::World world(reg);
        const EntityID zone = spawnMovable(world, {10.f, 0.f, 0.f});
        engine::OBBComponent obb{};
        obb.isTrigger = true;
        world.Add<engine::OBBComponent>(zone, obb);
        const EntityID box = SpawnBox(world, {0.f, 0.f, 0.f});
        runScenario("moved trigger", world, zone, zone, box, {0.5f, 0.f, 0.f}, {10.f, 0.f, 0.f});
    }
}

class CollisionCounter : public ComponentScript
{
public:
    int enters = 0;
    int exits  = 0;
    EntityID lastOther{};
    void OnCollisionEnter(IScriptContext&, EntityID other) override { ++enters; lastOther = other; }
    void OnCollisionExit (IScriptContext&, EntityID other) override { ++exits;  lastOther = other; }
};

static CollisionCounter* AttachCollisionCounter(ecs::World& world, EntityID e)
{
    auto counter = std::make_unique<CollisionCounter>();
    CollisionCounter* raw = counter.get();
    ScriptList sl;
    sl.SetOwnerEntity(e);
    sl.Add("CollisionCounter", std::move(counter), e);
    sl.Update(0.f, e);   // OnStart
    world.Add<ScriptList>(e, std::move(sl));
    return raw;
}

void TestDispatchCollisionBothSides(test::TestContext& ctx)
{
    auto reg = MakeCollisionRegistry();
    ecs::World world(reg);
    const EntityID crate = world.CreateEntity();
    const EntityID level = world.CreateEntity();
    const EntityID wall  = world.CreateEntity();               // statischer Collider als Kind
    world.Add<engine::ParentComponent>(wall, engine::ParentComponent{level});
    CollisionCounter* crateScript = AttachCollisionCounter(world, crate);
    CollisionCounter* wallScript  = AttachCollisionCounter(world, wall);

    ScriptServices services{};
    services.world = &world;
    DispatchCollision(world, true, crate, wall, services);
    CHECK_EQ(ctx, crateScript->enters, 1);
    CHECK_EQ(ctx, crateScript->lastOther.value, level.value);   // Gegenseite = Wurzel
    CHECK_EQ(ctx, wallScript->enters, 1);
    CHECK_EQ(ctx, wallScript->lastOther.value, crate.value);

    world.DestroyEntity(crate);
    DispatchCollision(world, false, crate, wall, services);     // tote Seite wird uebersprungen
    CHECK_EQ(ctx, wallScript->exits, 1);
}

// Scripts reach the worker pool of the engine through their context, without a renderer.
class JobUser : public ComponentScript
{
public:
    bool sawPool = false;
    bool ranOnWorker = false;
    long long sum = 0;
    void OnUpdate(IScriptContext& ctx) override
    {
        jobs::JobSystem* pool = ctx.GetJobSystem();
        sawPool = pool != nullptr;
        if (!pool)
            return;
        std::vector<long long> parts(4000, 0);
        std::atomic<bool> worker{ false };
        (void)pool->ParallelFor(parts.size(), [&](size_t begin, size_t end) {
            if (pool->IsWorkerThread())
                worker = true;
            for (size_t i = begin; i < end; ++i)
                parts[i] = static_cast<long long>(i);
        }, 16u);
        ranOnWorker = worker.load();
        sum = 0;
        for (long long v : parts)
            sum += v;
    }
};

void TestScriptReachesJobSystem(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    ecs::RegisterComponent<ScriptList>(registry, "ScriptList");
    ecs::World world(registry);
    const EntityID e = world.CreateEntity();
    auto script = std::make_unique<JobUser>();
    JobUser* raw = script.get();
    ScriptList sl;
    sl.Add("JobUser", std::move(script), e);
    world.Add<ScriptList>(e, std::move(sl));

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    gameplay::GameFrameSteps steps{};

    // Without a pool in the hooks the context reports none.
    game.RunFrame(world, 0.016f, nullptr, {}, steps);
    game.RunFrame(world, 0.016f, nullptr, {}, steps);
    CHECK(ctx, !raw->sawPool);

    jobs::JobSystem pool;
    pool.Initialize(3u);
    gameplay::GameSimulationHooks hooks{};
    hooks.jobs = &pool;
    game.RunFrame(world, 0.016f, nullptr, hooks, steps);
    CHECK(ctx, raw->sawPool);
    CHECK(ctx, raw->ranOnWorker);
    CHECK_EQ(ctx, raw->sum, 3999LL * 4000LL / 2LL);

    game.Shutdown();
    pool.Shutdown();
}

class EventLog : public ComponentScript
{
public:
    std::vector<ScriptEvent> received;
    std::string              replyWith;   // nicht leer: antwortet per Broadcast
    void OnEvent(IScriptContext& ctx, const ScriptEvent& event) override
    {
        received.push_back(event);
        if (!replyWith.empty())
            ctx.BroadcastEvent(replyWith);
    }
};

static EventLog* AttachEventLog(ecs::World& world, EntityID e)
{
    auto log = std::make_unique<EventLog>();
    EventLog* raw = log.get();
    ScriptList sl;
    sl.SetOwnerEntity(e);
    sl.Add("EventLog", std::move(log), e);
    sl.Update(0.f, e);
    world.Add<ScriptList>(e, std::move(sl));
    return raw;
}

// Clip events reach OnEvent of the animator's scripts with the next script update.
void TestRunFrameAnimationEvents(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterAnimationComponents(registry);
    ecs::RegisterComponent<ScriptList>(registry, "ScriptList");
    ecs::World world(registry);
    assets::AssetRegistry assets;
    auto clip = std::make_unique<assets::AnimationClip>();
    clip->duration = 1.f;
    clip->looping = true;
    clip->events = {{0.05f, "Footstep", 2.f, "left"}};
    const AnimationHandle handle = assets.GetOrAddAnimation("Clips/walk.anim#Walk", std::move(clip));

    const EntityID walker = world.CreateEntity();
    world.Add<TransformComponent>(walker, TransformComponent{});
    AnimationPlayerComponent player;
    player.SetClip(handle);
    player.looping = true;
    player.Play();
    world.Add<AnimationPlayerComponent>(walker, player);
    EventLog* log = AttachEventLog(world, walker);

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    addons::animation::AnimationSystem animation(assets);
    gameplay::GameFrameSteps steps{};
    steps.animation = &animation;
    game.RunFrame(world, 0.1f, nullptr, {}, steps);   // passes 0.05
    CHECK(ctx, log->received.empty());
    game.RunFrame(world, 0.1f, nullptr, {}, steps);
    CHECK_EQ(ctx, log->received.size(), size_t(1));
    if (!log->received.empty())
    {
        const ScriptEvent& e = log->received[0];
        CHECK(ctx, e.name == "Footstep" && e.value == 2.f && e.text == "left" && e.sender == walker && e.target == walker);
    }
}

// Root motion of an animator moves its object in RunFrame, along its heading.
void TestRunFrameRootMotion(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterAnimationComponents(registry);
    ecs::RegisterComponent<ScriptList>(registry, "ScriptList");
    ecs::World world(registry);
    assets::AssetRegistry assets;
    auto skeleton = std::make_unique<assets::SkeletonAsset>();
    skeleton->bones.push_back({"Root", -1, math::Mat4::Identity()});
    const SkeletonHandle skeletonHandle = assets.GetOrAddSkeleton("Models/w.glb#skeleton/0", std::move(skeleton));
    auto clip = std::make_unique<assets::AnimationClip>();
    clip->duration = 1.f;
    clip->looping = true;
    clip->rootMotion.enabled = true;
    assets::AnimationChannel channel;
    channel.targetIndex = 0;
    channel.targetName = "Root";
    channel.property = assets::AnimationTargetProperty::Translation;
    channel.times = {0.f, 1.f};
    channel.vec3Values = {{0.f, 0.f, 0.f}, {0.f, 0.f, 2.f}};
    clip->channels.push_back(channel);
    const AnimationHandle handle = assets.GetOrAddAnimation("Models/w.glb#clip/walk", std::move(clip));

    const EntityID walker = world.CreateEntity();
    TransformComponent tf{};
    tf.localRotation = math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f); // facing +X
    world.Add<TransformComponent>(walker, tf);
    SkinComponent skin;
    skin.skeleton = skeletonHandle;
    world.Add<SkinComponent>(walker, skin);
    AnimationPlayerComponent player;
    player.SetClip(handle);
    player.looping = true;
    player.applyRootMotion = true;
    player.Play();
    world.Add<AnimationPlayerComponent>(walker, player);

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    addons::animation::AnimationSystem animation(assets);
    TransformSystem transforms;
    BoundsSystem bounds;
    gameplay::GameFrameSteps steps{};
    steps.animation = &animation;
    steps.transforms = &transforms;
    steps.bounds = &bounds;
    float total = 0.f;
    for (int i = 0; i < 30; ++i) // crosses the loop point twice
        total += game.RunFrame(world, 0.1f, nullptr, {}, steps);
    const math::Vec3 p = world.Get<TransformComponent>(walker)->localPosition;
    CHECK(ctx, std::fabs(p.x - 2.f * total) < 1e-2f && std::fabs(p.z) < 1e-3f && std::fabs(p.y) < 1e-4f);

    // Switched off: the object stays where it is.
    world.Get<AnimationPlayerComponent>(walker)->applyRootMotion = false;
    game.RunFrame(world, 0.1f, nullptr, {}, steps);
    CHECK(ctx, std::fabs(world.Get<TransformComponent>(walker)->localPosition.x - p.x) < 1e-5f);
}

void TestScriptEventsTargetAndBroadcast(test::TestContext& ctx)
{
    auto reg = MakeCollisionRegistry();
    ecs::World world(reg);
    const EntityID button = world.CreateEntity();
    const EntityID door   = world.CreateEntity();
    const EntityID lamp   = world.CreateEntity();
    AttachEventLog(world, button);
    EventLog* doorLog = AttachEventLog(world, door);
    EventLog* lampLog = AttachEventLog(world, lamp);
    doorLog->replyWith = "door_opened";

    std::vector<ScriptEvent> pending;
    ScriptServices services{};
    services.world = &world;
    services.pendingEvents = &pending;

    ScriptFrameContext buttonCtx{0.016f, button, services};
    CHECK(ctx, buttonCtx.SendEvent(door, "open", 1.5f, {1.f, 2.f, 3.f}, "fast"));
    CHECK(ctx, !buttonCtx.SendEvent(NULL_ENTITY, "invalid"));
    CHECK_EQ(ctx, pending.size(), size_t{1});

    DispatchScriptEvents(world, services);
    CHECK_EQ(ctx, doorLog->received.size(), size_t{1});
    CHECK_EQ(ctx, lampLog->received.size(), size_t{0});            // nur das Ziel
    if (!doorLog->received.empty())
    {
        const ScriptEvent& e = doorLog->received[0];
        CHECK_EQ(ctx, e.name, std::string("open"));
        CHECK_EQ(ctx, e.sender.value, button.value);
        CHECK(ctx, e.value == 1.5f && e.vector.z == 3.f && e.text == "fast");
    }
    // Die Antwort der Tuer kommt erst beim naechsten Zustellen an.
    CHECK_EQ(ctx, pending.size(), size_t{1});
    CHECK_EQ(ctx, lampLog->received.size(), size_t{0});

    DispatchScriptEvents(world, services);
    CHECK_EQ(ctx, lampLog->received.size(), size_t{1});            // Broadcast erreicht alle
    CHECK(ctx, !lampLog->received.empty() && lampLog->received[0].name == "door_opened");
    CHECK_EQ(ctx, doorLog->received.size(), size_t{2});            // auch den Absender

    // Ohne Event-Ziel in den Services ist SendEvent neutral.
    ScriptFrameContext bare{0.016f, button};
    CHECK(ctx, !bare.BroadcastEvent("nobody"));
}

class SceneSwitcher : public ComponentScript
{
public:
    void OnUpdate(IScriptContext& ctx) override
    {
        ctx.LoadScene("Scenes/level 2.kscene");
        ctx.LoadScene(3);   // letzter Request gewinnt
    }
};

void TestContextLoadSceneIsDeferred(test::TestContext& ctx)
{
    std::optional<SceneLoadRequest> pending;
    ScriptServices services{};
    services.pendingSceneLoad = &pending;

    const EntityID e = EntityID::Make(1u, 1u);
    ScriptList list;
    list.Add("SceneSwitcher", std::make_unique<SceneSwitcher>(), e);
    list.Update(0.016f, e, services);

    CHECK(ctx, pending.has_value());
    CHECK_EQ(ctx, pending ? pending->index : 0, 3);
    CHECK(ctx, pending && pending->path.empty() && !pending->additive);
}

} // namespace

namespace {
class ReloadScript : public ComponentScript
{
public:
    float speed = 1.f;
    std::string label = "default";
    EntityID target{};
    static inline int destroyed = 0;
    void OnDestroy(IScriptContext&) override { ++destroyed; speed = -1.f; }
};

void TestDetachReattach(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry meta;
    ecs::RegisterComponent<GuidComponent>(meta, "GuidComponent");
    ecs::RegisterComponent<ScriptList>(meta, "ScriptList");
    ecs::World world(meta);
    ScriptRegistry registry;
    auto registerScript = [&] {
        registry.Register<ReloadScript>("Reload");
        registry.RegisterField<ReloadScript>("Reload", "speed", ScriptFieldType::Float, &ReloadScript::speed);
        registry.RegisterField<ReloadScript>("Reload", "label", ScriptFieldType::String, &ReloadScript::label);
        registry.RegisterField<ReloadScript>("Reload", "target", ScriptFieldType::Entity, &ReloadScript::target);
    };
    registerScript();
    const auto entity = world.CreateEntity();
    world.Add<GuidComponent>(entity, GuidComponent{"reload-owner-guid"});
    auto& list = world.Add<ScriptList>(entity);
    CHECK(ctx, list.Add("Reload", entity, registry));
    CHECK(ctx, list.Add("Reload", entity, registry));
    list.AddNameOnly("Missing", "Unbekannt");
    auto& first = list.Instances_Mutable()[0];
    first.instanceName = "Custom";
    auto& object = static_cast<ReloadScript&>(*first.script);
    object.speed = 42.f;
    object.label = "preserved";
    object.target = entity;
    ScriptFieldValue target;
    target.type = ScriptFieldType::Entity;
    target.entityValue = entity;
    target.stringValue = "reload-owner-guid";
    first.fieldValues["target"] = target;
    first.started = true;
    ReloadScript::destroyed = 0;
    DetachScriptObjects(world, registry);
    CHECK_EQ(ctx, ReloadScript::destroyed, 1);
    CHECK(ctx, !first.script && !first.started);
    CHECK_EQ(ctx, first.fieldValues.at("speed").floatValue, 42.f);
    CHECK_EQ(ctx, first.fieldValues.at("target").stringValue, std::string("reload-owner-guid"));
    registry.Clear();
    CHECK_EQ(ctx, registry.GetFactoryCount(), size_t{0});
    CHECK_NULL(ctx, registry.GetFields("Reload"));
    registerScript();
    ReattachScriptObjects(world, registry);
    ResolveScriptEntityReferences(world, registry);
    CHECK_EQ(ctx, list.Count(), size_t{3});
    CHECK(ctx, first.script && !first.started);
    CHECK_EQ(ctx, first.instanceName, std::string("Custom"));
    const auto& restored = static_cast<const ReloadScript&>(*first.script);
    CHECK_EQ(ctx, restored.speed, 42.f);
    CHECK_EQ(ctx, restored.label, std::string("preserved"));
    CHECK_EQ(ctx, restored.target.value, entity.value);
    CHECK_EQ(ctx, restored.GetEntity().value, entity.value);
    CHECK(ctx, !list.Instances()[2].script);
    const auto other = world.CreateEntity();
    world.Add<GuidComponent>(other, GuidComponent{"reload-other-guid"});
    static_cast<ReloadScript&>(*first.script).target = other;
    DetachScriptObjects(world, registry);
    CHECK_EQ(ctx, first.fieldValues.at("target").stringValue, std::string("reload-other-guid"));
    registry.Clear();
    registerScript();
    ReattachScriptObjects(world, registry);
    ResolveScriptEntityReferences(world, registry);
    CHECK_EQ(ctx, static_cast<ReloadScript&>(*first.script).target.value, other.value);
    static_cast<ReloadScript&>(*first.script).target = NULL_ENTITY;
    DetachScriptObjects(world, registry);
    CHECK(ctx, first.fieldValues.at("target").stringValue.empty());
    CHECK(ctx, !first.fieldValues.at("target").entityValue.IsValid());
    registry.Clear();
    registerScript();
    ReattachScriptObjects(world, registry);
    first.fieldValues["target"].stringValue = "unloaded-target-guid";
    DetachScriptObjects(world, registry);
    CHECK_EQ(ctx, first.fieldValues.at("target").stringValue, std::string("unloaded-target-guid"));
    DetachScriptObjects(world, registry);
    CHECK_EQ(ctx, ReloadScript::destroyed, 1);
    registry.Clear();
}
}

int RunScriptTests()
{
    test::TestSuite suite("Script");
    suite
        .Add("Detach/Clear/Reattach preserves fields and lifecycle", TestDetachReattach)
        .Add("OnStart called once",              TestOnStartCalledOnce)
        .Add("Scripts respect inactive parents", TestScriptsRespectInactiveParents)
        .Add("OnUpdate called every frame",      TestUpdateCalledEveryFrame)
        .Add("OnDestroy called once",            TestDestroyCalledOnce)
        .Add("OnDestroy not called if unstarted",TestDestroyNotCalledIfNotStarted)
        .Add("Multiple scripts order",           TestMultipleScriptsOrder)
        .Add("Destroy reverse order",            TestDestroyReverseOrder)
        .Add("DeltaTime passed through",         TestDeltaTimePassedThrough)
        .Add("EntityID passed through",          TestEntityIdPassedThrough)
        .Add("GetEntity on script",              TestGetEntityOnScript)
        .Add("Registry hit and miss",            TestRegistryHitAndMiss)
        .Add("ClassName preserved",              TestClassNamePreserved)
        .Add("IsEmpty and Count",                TestIsEmptyAndCount)
        .Add("Destructor calls OnDestroy",       TestDestructorCallsOnDestroy)
        .Add("Roundtrip: ClassName preserved",   TestRoundtripClassNamePreserved)
        .Add("Roundtrip: multiple scripts",      TestRoundtripMultipleScripts)
        .Add("Roundtrip: instanceName",          TestRoundtripInstanceName)
        .Add("Roundtrip: unknown class kept as placeholder", TestRoundtripUnknownClassKeptAsPlaceholder)
        .Add("Roundtrip: unknown class preserves fields", TestRoundtripUnknownClassPreservesFields)
        .Add("Field value: convert to declared type", TestConvertScriptFieldValue)
        .Add("Placeholder: integral float edit roundtrip", TestPlaceholderIntegralFloatEditRoundtrip)
        .Add("ApplyStoredFieldValues: converts type", TestApplyStoredFieldValuesConvertsType)
        .Add("Roundtrip: no registry nameOnly",  TestRoundtripNoRegistryNameOnly)
        .Add("Context: transform marks dirty",   TestContextTransformMarksDirty)
        .Add("Context: local translate",         TestContextTranslateLocalFollowsRotation)
        .Add("Context: world position after setter", TestContextWorldPositionAfterSetter)
        .Add("Context: SetParent, GetParent, world rotation", TestContextSetParent)
        .Add("Context: component access",        TestContextComponentAccess)
        .Add("Context: destroy is deferred",     TestContextDestroyIsDeferred)
        .Add("Context: input",                   TestContextInput)
        .Add("Project action: keyboard and gamepad", TestProjectActionBindings)
        .Add("Game frame: RunFrame order",       TestRunFrameOrder)
        .Add("Game frame: delta smoothing",      TestFrameDeltaSmootherEvensOutAlternation)
        .Add("Game frame: delta locks to display", TestFrameDeltaClockLocksToDisplay)
        .Add("Game frame: late update sees physics pose", TestLateUpdateSeesPhysicsPoseOfFrame)
        .Add("Script registry knows OnFixedUpdate overrides", TestRegistryKnowsFixedUpdateOverride)
        .Add("Game frame: scripts without OnFixedUpdate keep physics result", TestNoFixedUpdateScriptsKeepPhysicsResult)
        .Add("Game frame: animation events",     TestRunFrameAnimationEvents)
        .Add("Game frame: root motion",          TestRunFrameRootMotion)
        .Add("Script reaches the job system",    TestScriptReachesJobSystem)
        .Add("Context: no services is neutral",  TestContextWithoutServicesIsNeutral)
        .Add("Context: physics forwards",        TestContextPhysicsForwardsToService)
        .Add("Context: frame force as impulse",  TestContextFrameForceBecomesImpulse)
        .Add("Context: clock and time scale",    TestContextClock)
        .Add("FixedUpdate only when started",    TestFixedUpdateOnlyForStartedScripts)
        .Add("Context: raycast root/ignoreSelf", TestContextRaycastHitsRootAndIgnoresSelf)
        .Add("Context: overlap sphere",          TestContextOverlapSphere)
        .Add("Trigger: enter and exit",          TestTriggerEnterAndExit)
        .Add("Trigger: sees transforms moved in the script phase", TestTriggerSeesTransformsMovedInScriptPhase)
        .Add("Collision: dispatch both sides",   TestDispatchCollisionBothSides)
        .Add("Events: target and broadcast",     TestScriptEventsTargetAndBroadcast)
        .Add("Context: LoadScene is deferred",   TestContextLoadSceneIsDeferred);
    return suite.Run();
}
