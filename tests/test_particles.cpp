// =============================================================================
// KROM Engine - tests/test_particles.cpp
// Tests fuer das Partikel-Addon (CPU-Simulation, Serialisierung, Pass, Shader).
// =============================================================================
#include "TestFramework.hpp"

#include "addons/forward/StandardFramePipeline.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/particles/ParticleRenderer.hpp"
#include "addons/particles/ParticleScriptService.hpp"
#include "addons/particles/ParticleSerialization.hpp"
#include "addons/particles/ParticleSystem.hpp"
#include "addons/script/ScriptList.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "assets/BuiltinMeshes.hpp"
#include "assets/MeshTangents.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include "serialization/SceneSerializer.hpp"

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <wrl/client.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>
#include <limits>

namespace engine::particles {
struct ParticleSystemTestAccess
{
    static ParticleID ExhaustGeneration(ParticleSystem& system, ParticleID id)
    {
        auto& slot = system.m_slots[id.slot];
        slot.generation = std::numeric_limits<uint32_t>::max();
        auto& particle = slot.pool->particles[slot.index];
        particle.id.generation = slot.generation;
        return particle.id;
    }
};
}

using namespace engine;
using namespace engine::particles;

namespace {

ecs::ComponentMetaRegistry MakeParticleRegistry()
{
    ecs::ComponentMetaRegistry reg;
    RegisterCoreComponents(reg);
    RegisterParticleComponents(reg);
    return reg;
}

// Emitter ohne Zufall und ohne Schwerkraft: Ergebnisse exakt vorhersagbar.
ParticleEmitterComponent MakeQuietEmitter()
{
    ParticleEmitterComponent e{};
    e.emitRate = 0.f;
    e.lifetimeRandom = 0.f;
    e.velocityRandom = math::Vec3{0.f, 0.f, 0.f};
    e.gravity = math::Vec3{0.f, 0.f, 0.f};
    return e;
}

EntityID AddEmitter(ecs::World& world, const ParticleEmitterComponent& emitter,
                    const math::Vec3& position = math::Vec3{0.f, 0.f, 0.f})
{
    const EntityID e = world.CreateEntity();
    world.Add<ParticleEmitterComponent>(e, emitter);
    WorldTransformComponent transform{};
    transform.position = position;
    world.Add<WorldTransformComponent>(e, transform);
    return e;
}

void TestEmitRateAccumulates(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.emitRate = 10.f;          // 1 Partikel je 0.1 s
    emitter.particleLifetime = 100.f;
    const EntityID e = AddEmitter(world, emitter);

    ParticleSystem system;
    for (int i = 0; i < 10; ++i)
        system.Update(world, 0.05f);  // 0.5 s → 5 Partikel (Bruchteile werden aufgespart)
    CHECK_EQ(ctx, system.EmitterCount(), size_t(1));
    CHECK_EQ(ctx, system.ParticleCount(e), 5u);
}

void TestPrewarmStartsWithSimulatedParticles(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.emitRate = 60.f;
    emitter.duration = 0.1f;
    emitter.particleLifetime = 1.f;
    const auto cold = AddEmitter(world, emitter);
    emitter.prewarm = true;
    const auto warm = AddEmitter(world, emitter);
    emitter.playing = false;
    const auto stopped = AddEmitter(world, emitter);
    emitter.playing = true;
    emitter.looping = false;
    const auto oneShot = AddEmitter(world, emitter);

    ParticleSystem system;
    const auto manual = system.SpawnParticle(world, warm, {});
    system.Update(world, 0.f);
    CHECK_EQ(ctx, system.ParticleCount(cold), 0u);
    CHECK_EQ(ctx, system.ParticleCount(stopped), 0u);
    CHECK_EQ(ctx, system.ParticleCount(oneShot), 0u);
    const auto* particles = system.Particles(warm);
    CHECK(ctx, particles && particles->size() >= 58u && particles->size() <= 61u);
    if (!particles || particles->size() < 2u)
        return;
    CHECK(ctx, particles->front().id == manual && particles->front().age == 0.f);
    const auto previous = (*particles)[1].id;
    const auto count = system.ParticleCount(warm);
    CHECK(ctx, std::any_of(particles->begin(), particles->end(), [](const Particle& particle) {
        return particle.age > 0.9f && particle.position.y > 0.9f;
    }));

    system.Update(world, 0.f);
    CHECK_EQ(ctx, system.ParticleCount(warm), count);
    CHECK(ctx, system.IsParticleAlive(previous));

    system.Restart(warm);
    ParticleScriptService service(system, world);
    CHECK(ctx, service.Play(stopped));
    system.Update(world, 0.f);
    CHECK_EQ(ctx, system.ParticleCount(warm), count - 1u);
    CHECK_EQ(ctx, system.ParticleCount(stopped), count - 1u);
    CHECK(ctx, !system.IsParticleAlive(previous));
}

void TestPrewarmAgesBurstsBeforeFirstFrame(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.prewarm = true;
    emitter.burstCount = 56u;
    emitter.maxParticles = 2000u;
    emitter.duration = 0.1f;
    emitter.particleLifetime = 2.92f;
    const auto dust = AddEmitter(world, emitter);
    emitter.duration = 2.f;
    emitter.particleLifetime = 1.f;
    const auto sparse = AddEmitter(world, emitter);

    ParticleSystem system;
    system.Update(world, 0.1f);
    const auto dustCount = system.ParticleCount(dust);
    CHECK(ctx, dustCount >= 28u * emitter.burstCount);
    CHECK_EQ(ctx, system.ParticleCount(sparse), emitter.burstCount);
    for (const auto id : {dust, sparse})
    {
        const auto* particles = system.Particles(id);
        CHECK(ctx, particles && std::all_of(particles->begin(), particles->end(), [](const Particle& particle) {
            return particle.age >= 0.049f && particle.position.y >= 0.049f;
        }));
    }
    system.Update(world, 0.f);
    CHECK_EQ(ctx, system.ParticleCount(dust), dustCount);
    CHECK_EQ(ctx, system.ParticleCount(sparse), emitter.burstCount);
}

void TestBurstLifetimeAndMovement(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.burstCount = 20u;
    emitter.particleLifetime = 0.5f;
    emitter.initialVelocity = math::Vec3{0.f, 2.f, 0.f};
    const EntityID e = AddEmitter(world, emitter, math::Vec3{1.f, 0.f, 0.f});

    ParticleSystem system;
    system.Update(world, 0.05f);      // Burst entsteht nach dem Bewegen: Alter 0
    CHECK_EQ(ctx, system.ParticleCount(e), 20u);
    system.Update(world, 0.05f);
    const auto* particles = system.Particles(e);
    CHECK(ctx, particles != nullptr && !particles->empty());
    if (particles && !particles->empty())
    {
        const Particle& p = particles->front();
        CHECK(ctx, std::fabs(p.position.x - 1.f) < 1e-5f);
        CHECK(ctx, std::fabs(p.position.y - 0.1f) < 1e-5f);   // 2 m/s * 0.05 s
    }

    for (int i = 0; i < 10; ++i)
        system.Update(world, 0.05f);  // Gesamtalter 0.55 s > 0.5 s
    CHECK_EQ(ctx, system.ParticleCount(e), 0u);
}

void TestSpawnShapes(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    const math::Vec3 origin{2.f, 3.f, 4.f};
    const auto rotation = math::Quat::FromAxisAngleDeg(math::Vec3::Right(), 35.f);
    const auto inverse = rotation.Conjugate();
    auto emitter = MakeQuietEmitter();
    emitter.burstCount = 256u;
    emitter.emitterRadius = 1.5f;
    emitter.boxSize = {2.f, 4.f, 6.f};
    emitter.torusRadius = 2.f;
    emitter.torusTubeRadius = 0.5f;
    emitter.planeWidth = 2.f;
    emitter.planeDepth = 6.f;
    emitter.spawnOffset = {0.5f, 7.f, -1.f};   // turns with the emitter

    for (auto shape : {ParticleSpawnShape::Sphere, ParticleSpawnShape::Box,
                       ParticleSpawnShape::Torus, ParticleSpawnShape::Plane})
    {
        emitter.spawnShape = shape;
        const EntityID id = AddEmitter(world, emitter, origin);
        world.Get<WorldTransformComponent>(id)->rotation = rotation;
        ParticleSystem system(123u);
        system.Update(world, 0.01f);
        const auto* particles = system.Particles(id);
        CHECK(ctx, particles && particles->size() == emitter.burstCount);
        if (!particles || particles->empty()) continue;
        bool inside = true;
        bool spread = false;
        for (const auto& particle : *particles)
        {
            const auto local = inverse.Rotate(particle.position - origin) - emitter.spawnOffset;
            spread |= (particle.position - particles->front().position).LengthSq() > 0.01f;
            switch (shape)
            {
            case ParticleSpawnShape::Sphere:
                inside &= local.LengthSq() <= 2.2501f;
                break;
            case ParticleSpawnShape::Box:
                inside &= std::fabs(local.x) <= 1.0001f && std::fabs(local.y) <= 2.0001f && std::fabs(local.z) <= 3.0001f;
                break;
            case ParticleSpawnShape::Torus:
            {
                const float fromRing = std::hypot(local.x, local.z) - emitter.torusRadius;
                inside &= fromRing * fromRing + local.y * local.y <= 0.2501f;
                break;
            }
            case ParticleSpawnShape::Plane:
                inside &= std::fabs(local.x) <= 1.0001f && std::fabs(local.y) <= 0.0001f && std::fabs(local.z) <= 3.0001f;
                break;
            }
        }
        CHECK(ctx, inside);
        CHECK(ctx, spread);
        CHECK_VALID(ctx, system.SpawnParticle(world, id, origin));
        CHECK(ctx, particles->back().position == origin);
    }
}

void TestGravityAndDrag(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.burstCount = 1u;
    emitter.particleLifetime = 10.f;
    emitter.initialVelocity = math::Vec3{0.f, 0.f, 0.f};
    emitter.gravity = math::Vec3{0.f, -10.f, 0.f};
    const EntityID e = AddEmitter(world, emitter);

    ParticleSystem system;
    system.Update(world, 0.1f);
    system.Update(world, 0.1f);
    const auto* particles = system.Particles(e);
    CHECK(ctx, particles && particles->size() == 1u);
    if (particles && particles->size() == 1u)
        CHECK(ctx, std::fabs((*particles)[0].velocity.y + 1.f) < 1e-5f);

    // Mit Luftwiderstand faellt die Geschwindigkeit kleiner aus.
    auto reg2 = MakeParticleRegistry();
    ecs::World world2(reg2);
    emitter.drag = 2.f;
    const EntityID e2 = AddEmitter(world2, emitter);
    ParticleSystem system2;
    system2.Update(world2, 0.1f);
    system2.Update(world2, 0.1f);
    const auto* dragged = system2.Particles(e2);
    CHECK(ctx, dragged && dragged->size() == 1u);
    if (dragged && dragged->size() == 1u)
        CHECK(ctx, (*dragged)[0].velocity.y > -1.f && (*dragged)[0].velocity.y < 0.f);
}

void TestMaxParticlesAndDuration(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent capped = MakeQuietEmitter();
    capped.emitRate = 1000.f;
    capped.maxParticles = 7u;
    capped.particleLifetime = 100.f;
    const EntityID a = AddEmitter(world, capped);

    ParticleEmitterComponent oneShot = MakeQuietEmitter();
    oneShot.emitRate = 10.f;
    oneShot.looping = false;
    oneShot.duration = 0.3f;
    oneShot.particleLifetime = 100.f;
    const EntityID b = AddEmitter(world, oneShot);

    ParticleSystem system;
    for (int i = 0; i < 20; ++i)
        system.Update(world, 0.05f);  // 1 s, Emission von b endet nach 0.3 s
    CHECK_EQ(ctx, system.ParticleCount(a), 7u);
    CHECK_EQ(ctx, system.ParticleCount(b), 3u);
    CHECK_EQ(ctx, system.ParticleCount(), 10u);

    // Restart: Partikel weg, die Emissionsdauer laeuft erneut.
    system.Restart(b);
    CHECK_EQ(ctx, system.ParticleCount(b), 0u);
    for (int i = 0; i < 20; ++i)
        system.Update(world, 0.05f);
    CHECK_EQ(ctx, system.ParticleCount(b), 3u);
}

void TestPausedAndRemovedEmitters(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.emitRate = 100.f;
    emitter.burstCount = 4u;
    emitter.particleLifetime = 100.f;
    emitter.playing = false;
    const EntityID e = AddEmitter(world, emitter);

    ParticleSystem system;
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(e), 0u);   // pausiert: kein Burst, keine Rate

    world.Get<ParticleEmitterComponent>(e)->playing = true;
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(e), 14u);  // Burst 4 + 10

    world.DestroyEntity(e);
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.EmitterCount(), size_t(0));
    CHECK_EQ(ctx, system.ParticleCount(), 0u);
}

void TestSelectionFilter(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.emitRate = 10.f;
    emitter.particleLifetime = 100.f;
    const EntityID a = AddEmitter(world, emitter);
    const EntityID b = AddEmitter(world, emitter);

    ParticleSystem system;
    const std::unordered_set<EntityID> onlyA{a};
    for (int i = 0; i < 5; ++i)
        system.Update(world, 0.1f, &onlyA);
    CHECK_EQ(ctx, system.ParticleCount(a), 5u);
    CHECK_EQ(ctx, system.ParticleCount(b), 0u);   // nicht ausgewaehlt: laeuft nicht
    CHECK_EQ(ctx, system.EmitterCount(), size_t(1));

    // Auswahl wechselt: a wird verworfen, b startet von vorn.
    const std::unordered_set<EntityID> onlyB{b};
    system.Update(world, 0.1f, &onlyB);
    CHECK_EQ(ctx, system.ParticleCount(a), 0u);
    CHECK_EQ(ctx, system.ParticleCount(b), 1u);

    // Ohne Filter laufen alle.
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(a), 1u);
    CHECK_EQ(ctx, system.ParticleCount(b), 2u);
}

void TestScriptBurstAndEmitAt(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.particleLifetime = 0.25f;
    emitter.playing = false;               // Vorlage: spielt selbst nicht
    emitter.initialVelocity = math::Vec3{0.f, 0.f, 0.f};
    const EntityID e = AddEmitter(world, emitter, math::Vec3{1.f, 2.f, 3.f});

    ParticleSystem system;
    ParticleScriptService service(system, world);

    // Burst wirkt auch auf einen pausierten Emitter, im naechsten Update.
    CHECK(ctx, service.Burst(e, 4u));
    system.Update(world, 0.05f);
    CHECK_EQ(ctx, system.ParticleCount(e), 4u);

    // EmitAt: eigener Effekt an anderer Stelle, verschwindet nach der Lebensdauer.
    CHECK(ctx, service.EmitAt(e, math::Vec3{10.f, 0.f, 0.f}, 6u));
    CHECK_EQ(ctx, system.DetachedEffectCount(), size_t(1));
    CHECK_EQ(ctx, system.ParticleCount(), 10u);
    std::vector<ParticleBillboard> alpha;
    std::vector<ParticleBillboard> additive;
    system.CollectBillboards(math::Vec3{0.f, 0.f, 0.f}, alpha, additive);
    int atTen = 0;
    for (const auto& b : alpha)
        atTen += std::fabs(b.position.x - 10.f) < 1e-4f ? 1 : 0;
    CHECK_EQ(ctx, atTen, 6);
    for (int i = 0; i < 5; ++i)
        system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.DetachedEffectCount(), size_t(0));
    CHECK_EQ(ctx, system.ParticleCount(), 0u);

    // Ohne Emitter an der Entity: false, nichts passiert.
    const EntityID plain = world.CreateEntity();
    CHECK(ctx, !service.Burst(plain, 3u));
    CHECK(ctx, !service.EmitAt(plain, math::Vec3{}, 3u));
    CHECK(ctx, !service.Play(plain));
}

void TestScriptPlayStop(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.emitRate = 10.f;
    emitter.burstCount = 2u;
    emitter.particleLifetime = 100.f;
    emitter.playing = false;
    const EntityID e = AddEmitter(world, emitter);

    ParticleSystem system;
    ParticleScriptService service(system, world);
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(e), 0u);
    CHECK(ctx, !service.IsPlaying(e));

    CHECK(ctx, service.Play(e));
    CHECK(ctx, service.IsPlaying(e));
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(e), 3u);   // Burst 2 + 1

    // Weicher Stopp: Partikel bleiben; harter Stopp: sofort weg.
    CHECK(ctx, service.Stop(e, false));
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(e), 3u);
    CHECK(ctx, service.Stop(e, true));
    CHECK_EQ(ctx, system.ParticleCount(e), 0u);
    CHECK(ctx, !world.Get<ParticleEmitterComponent>(e)->playing);

    // Play startet von vorn: Burst erneut.
    CHECK(ctx, service.Play(e));
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(e), 3u);
}

void TestFlipbookAndTexture(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.burstCount = 1u;
    emitter.particleLifetime = 1.f;
    emitter.texturePath = "Textures/feuer.png";
    emitter.flipbookColumns = 2u;
    emitter.flipbookRows = 2u;
    AddEmitter(world, emitter);

    ParticleSystem system;
    system.Update(world, 0.f);
    std::vector<ParticleBillboard> alpha;
    std::vector<ParticleBillboard> additive;
    system.CollectBillboards(math::Vec3{}, alpha, additive);
    CHECK_EQ(ctx, alpha.size(), size_t(1));
    if (alpha.size() == 1u)
    {
        CHECK(ctx, alpha[0].texture != nullptr && *alpha[0].texture == "Textures/feuer.png");
        // Alter 0: erstes Bild oben links.
        CHECK(ctx, alpha[0].uvRect.x == 0.f && alpha[0].uvRect.y == 0.f);
        CHECK(ctx, std::fabs(alpha[0].uvRect.z - 0.5f) < 1e-6f && std::fabs(alpha[0].uvRect.w - 0.5f) < 1e-6f);
    }

    // Nach 80 % der Lebensdauer: Bild 3 (unten rechts) bei 4 Bildern.
    for (int i = 0; i < 8; ++i)
        system.Update(world, 0.1f);
    system.CollectBillboards(math::Vec3{}, alpha, additive);
    CHECK_EQ(ctx, alpha.size(), size_t(1));
    if (alpha.size() == 1u)
        CHECK(ctx, std::fabs(alpha[0].uvRect.x - 0.5f) < 1e-6f && std::fabs(alpha[0].uvRect.y - 0.5f) < 1e-6f);
}

void TestRendererBatchesAndSoftDisc(test::TestContext& ctx)
{
    const std::string fire = "Textures/feuer.png";
    const std::string smoke = "Textures/rauch.png";
    std::vector<ParticleBillboard> alpha(4);
    alpha[0].texture = &smoke;
    alpha[1].texture = &smoke;
    alpha[2].texture = nullptr;
    alpha[3].texture = &smoke;
    std::vector<ParticleBillboard> additive(2);
    additive[0].texture = &fire;
    additive[1].texture = &fire;

    ParticleRenderer renderer;
    renderer.Submit(alpha, additive);
    const auto batches = renderer.PendingBatches();
    // Sortierte Alpha-Reihenfolge bleibt: rauch | Scheibe | rauch, dann additiv feuer.
    CHECK_EQ(ctx, batches.size(), size_t(4));
    if (batches.size() == 4u)
    {
        CHECK(ctx, batches[0].blend == ParticleBlendMode::Alpha && batches[0].texture == smoke && batches[0].vertexCount == 12u);
        CHECK(ctx, batches[1].texture.empty() && batches[1].firstVertex == 12u);
        CHECK(ctx, batches[2].texture == smoke && batches[2].vertexCount == 6u);
        CHECK(ctx, batches[3].blend == ParticleBlendMode::Additive && batches[3].texture == fire && batches[3].firstVertex == 24u);
    }

    const ParticleImage disc = MakeSoftDiscImage(16u);
    CHECK_EQ(ctx, disc.rgba.size(), size_t(16u * 16u * 4u));
    const uint8_t centerAlpha = disc.rgba[(8u * 16u + 8u) * 4u + 3u];
    const uint8_t cornerAlpha = disc.rgba[3u];
    CHECK(ctx, centerAlpha > 240u && cornerAlpha == 0u);
}

void TestScriptContextParticleHelpers(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.particleLifetime = 100.f;
    const EntityID e = AddEmitter(world, emitter);

    // Ohne Partikel-Dienst: neutral.
    script::ScriptServices none{};
    script::ScriptFrameContext without(0.016f, e, none);
    CHECK(ctx, !without.BurstParticles(3u));
    CHECK_EQ(ctx, without.GetParticleCount(), 0u);

    ParticleSystem system;
    ParticleScriptService service(system, world);
    script::ScriptServices services{};
    services.world = &world;
    services.particles = &service;
    script::ScriptFrameContext context(0.016f, e, services);
    CHECK(ctx, context.BurstParticles(3u));        // eigene Entity
    system.Update(world, 0.05f);
    CHECK_EQ(ctx, context.GetParticleCount(), 3u);
    CHECK(ctx, context.StopParticles(true));
    CHECK_EQ(ctx, context.GetParticleCount(), 0u);
    CHECK(ctx, !context.AreParticlesPlaying());
}

void TestFloorBounceAndRest(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.burstCount = 1u;
    emitter.particleLifetime = 100.f;
    emitter.looping = false;                     // ein einzelner Burst
    emitter.sizeOverLifetime = {{0.f, 0.f}};     // Unterkante = Mittelpunkt
    emitter.initialVelocity = math::Vec3{1.f, -4.f, 0.f};
    emitter.collideWithFloor = true;
    emitter.floorRelative = true;
    emitter.floorHeight = -0.5f;                 // Boden 0.5 m unter dem Emitter
    emitter.bounce = 0.5f;
    emitter.floorFriction = 0.5f;
    const EntityID e = AddEmitter(world, emitter, math::Vec3{0.f, 2.f, 0.f});

    ParticleSystem system;
    system.Update(world, 0.f);
    system.Update(world, 0.1f);                  // y = 1.6
    system.Update(world, 0.1f);                  // y = 1.2 -> unter 1.5: Aufprall
    const auto* particles = system.Particles(e);
    CHECK(ctx, particles && particles->size() == 1u);
    if (particles && particles->size() == 1u)
    {
        const Particle& p = (*particles)[0];
        CHECK(ctx, std::fabs(p.position.y - 1.5f) < 1e-5f);
        CHECK(ctx, std::fabs(p.velocity.y - 2.f) < 1e-5f);     // 4 m/s * 0.5 nach oben
        CHECK(ctx, std::fabs(p.velocity.x - 0.5f) < 1e-5f);    // Reibung halbiert
    }

    // Ohne Schwerkraft nie wieder unter den Boden; mit Schwerkraft kommt es zur Ruhe.
    world.Get<ParticleEmitterComponent>(e)->gravity = math::Vec3{0.f, -9.81f, 0.f};
    for (int i = 0; i < 60; ++i)
        system.Update(world, 0.1f);
    particles = system.Particles(e);
    CHECK(ctx, particles && particles->size() == 1u);
    if (particles && particles->size() == 1u)
    {
        CHECK(ctx, (*particles)[0].position.y >= 1.5f - 1e-5f);
        CHECK(ctx, std::fabs((*particles)[0].position.y - 1.5f) < 1e-3f);
    }
}

void TestFloorDieAndWorldHeight(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.burstCount = 5u;
    emitter.particleLifetime = 100.f;
    emitter.sizeOverLifetime = {{0.f, 0.f}};
    emitter.initialVelocity = math::Vec3{0.f, -5.f, 0.f};
    emitter.collideWithFloor = true;
    emitter.floorRelative = false;
    emitter.floorHeight = 1.f;                   // Welt-Y = 1
    emitter.dieOnFloor = true;
    const EntityID e = AddEmitter(world, emitter, math::Vec3{0.f, 3.f, 0.f});

    ParticleSystem system;
    system.Update(world, 0.f);
    CHECK_EQ(ctx, system.ParticleCount(e), 5u);
    for (int i = 0; i < 3; ++i)
        system.Update(world, 0.1f);              // y = 1.5: noch da
    CHECK_EQ(ctx, system.ParticleCount(e), 5u);
    system.Update(world, 0.1f);                  // y = 1.0 -> nicht unter 1
    system.Update(world, 0.1f);                  // y = 0.5 -> verschwunden
    CHECK_EQ(ctx, system.ParticleCount(e), 0u);

    // EmitAt: relativer Boden bezieht sich auf die Emissionsposition.
    ParticleEmitterComponent relative = emitter;
    relative.floorRelative = true;
    relative.floorHeight = -1.f;
    system.EmitAt(relative, math::Vec3{0.f, 10.f, 0.f}, 3u);
    system.Update(world, 0.1f);                  // y = 9.5
    CHECK_EQ(ctx, system.ParticleCount(), 3u);
    system.Update(world, 0.1f);                  // y = 9.0 -> Boden 9: noch da
    system.Update(world, 0.1f);                  // y = 8.5 -> weg
    CHECK_EQ(ctx, system.ParticleCount(), 0u);
}

void TestBillboardsColorAndSort(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent smoke = MakeQuietEmitter();
    smoke.burstCount = 1u;
    smoke.particleLifetime = 1.f;
    smoke.startSize = 1.f;
    smoke.sizeOverLifetime = {{0.f, 1.f}, {1.f, 3.f}};
    smoke.colorOverLifetime = {{0.f, {1.f, 0.5f, 0.f}}};
    smoke.alphaOverLifetime = {{0.f, 1.f}, {1.f, 0.f}};
    smoke.intensity = 2.f;
    AddEmitter(world, smoke, math::Vec3{0.f, 0.f, 1.f});    // nah
    AddEmitter(world, smoke, math::Vec3{0.f, 0.f, 10.f});   // fern

    ParticleEmitterComponent sparks = smoke;
    sparks.blendMode = ParticleBlendMode::Additive;
    AddEmitter(world, sparks, math::Vec3{5.f, 0.f, 0.f});

    ParticleSystem system;
    system.Update(world, 0.f);
    for (int i = 0; i < 5; ++i)
        system.Update(world, 0.1f);   // Mitte der Lebensdauer (Schritte max. 0.1 s)

    std::vector<ParticleBillboard> alpha;
    std::vector<ParticleBillboard> additive;
    system.CollectBillboards(math::Vec3{0.f, 0.f, 0.f}, alpha, additive);
    CHECK_EQ(ctx, alpha.size(), size_t(2));
    CHECK_EQ(ctx, additive.size(), size_t(1));
    if (alpha.size() == 2u)
    {
        CHECK(ctx, alpha[0].position.z > alpha[1].position.z);          // hinten zuerst
        CHECK(ctx, std::fabs(alpha[0].size.x - 2.f) < 1e-5f && std::fabs(alpha[0].size.y - 2.f) < 1e-5f);
        CHECK(ctx, std::fabs(alpha[0].color.w - 0.5f) < 1e-5f);
        CHECK(ctx, std::fabs(alpha[0].color.x - 2.f) < 1e-5f);          // 1.0 sRGB = 1.0 linear, * 2
        CHECK(ctx, std::fabs(alpha[0].color.y - SrgbToLinear(0.5f) * 2.f) < 1e-5f);
    }
    CHECK(ctx, std::fabs(SrgbToLinear(0.f)) < 1e-7f && std::fabs(SrgbToLinear(1.f) - 1.f) < 1e-5f);
}

void TestRendererQuads(test::TestContext& ctx)
{
    ParticleRenderer renderer;
    renderer.SetCamera(math::Mat4::Identity(), math::Mat4::Identity());
    std::vector<ParticleBillboard> alpha(3);
    std::vector<ParticleBillboard> additive(2);
    renderer.Submit(alpha, additive);
    CHECK_EQ(ctx, renderer.PendingParticleCount(), 5u);
    renderer.Clear();
    CHECK(ctx, !renderer.HasPending());
}

void TestSerializationRoundTrip(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter{};
    emitter.maxParticles = 321u;
    emitter.emitRate = 12.5f;
    emitter.burstCount = 9u;
    emitter.emitterRadius = 0.75f;
    emitter.spawnShape = ParticleSpawnShape::Torus;
    emitter.boxSize = {2.f, 3.f, 4.f};
    emitter.torusRadius = 2.f;
    emitter.torusTubeRadius = 0.5f;
    emitter.planeWidth = 3.f;
    emitter.planeDepth = 4.f;
    emitter.initialVelocity = math::Vec3{1.f, 2.f, 3.f};
    emitter.gravity = math::Vec3{0.f, -1.f, 0.f};
    emitter.colorOverLifetime = {{0.f, {0.9f, 0.4f, 0.1f}}, {1.f, {0.2f, 0.2f, 0.2f}}};
    emitter.alphaOverLifetime = {{0.f, 0.8f}, {1.f, 0.f}};
    emitter.intensity = 4.f;
    emitter.blendMode = ParticleBlendMode::Additive;
    emitter.looping = false;
    emitter.prewarm = true;
    emitter.duration = 2.5f;
    emitter.texturePath = "Textures/Effekte/rauch.png";
    emitter.flipbookColumns = 4u;
    emitter.flipbookRows = 2u;
    emitter.frameAnimation = ParticleFrameAnimation::Random;
    emitter.collideWithFloor = true;
    emitter.floorHeight = -0.25f;
    emitter.floorRelative = false;
    emitter.bounce = 0.7f;
    emitter.floorFriction = 0.1f;
    emitter.dieOnFloor = true;
    const EntityID e = world.CreateEntity();
    world.Add<ParticleEmitterComponent>(e, emitter);

    serialization::SceneSerializer ser(world);
    ser.RegisterDefaultHandlers();
    RegisterParticleSerializationHandlers(ser);
    const std::string json = ser.SerializeToJson("Test");

    auto reg2 = MakeParticleRegistry();
    ecs::World world2(reg2);
    serialization::SceneDeserializer deser(world2);
    deser.RegisterDefaultHandlers();
    RegisterParticleDeserializationHandlers(deser);
    CHECK(ctx, deser.DeserializeFromJson(json).success);

    int found = 0;
    world2.ForEachAlive([&](EntityID id) {
        const auto* c = world2.Get<ParticleEmitterComponent>(id);
        if (!c) return;
        ++found;
        CHECK_EQ(ctx, c->maxParticles, 321u);
        CHECK_EQ(ctx, c->burstCount, 9u);
        CHECK(ctx, std::fabs(c->emitRate - 12.5f) < 1e-5f);
        CHECK(ctx, std::fabs(c->emitterRadius - 0.75f) < 1e-5f);
        CHECK(ctx, c->spawnShape == emitter.spawnShape && c->boxSize == emitter.boxSize);
        CHECK(ctx, c->torusRadius == emitter.torusRadius && c->torusTubeRadius == emitter.torusTubeRadius);
        CHECK(ctx, c->planeWidth == emitter.planeWidth && c->planeDepth == emitter.planeDepth);
        CHECK(ctx, std::fabs(c->initialVelocity.z - 3.f) < 1e-5f);
        CHECK(ctx, c->colorOverLifetime.size() == 2u);
        CHECK(ctx, std::fabs(c->colorOverLifetime.front().color.y - 0.4f) < 1e-5f);
        CHECK(ctx, (c->alphaOverLifetime == std::vector<ParticleCurveKey>{{0.f, 0.8f}, {1.f, 0.f}}));
        CHECK(ctx, std::fabs(c->intensity - 4.f) < 1e-5f);
        CHECK(ctx, c->blendMode == ParticleBlendMode::Additive);
        CHECK(ctx, !c->looping && std::fabs(c->duration - 2.5f) < 1e-5f);
        CHECK(ctx, c->prewarm);
        CHECK_EQ(ctx, c->texturePath, std::string("Textures/Effekte/rauch.png"));
        CHECK(ctx, c->flipbookColumns == 4u && c->flipbookRows == 2u && c->frameAnimation == ParticleFrameAnimation::Random);
        CHECK(ctx, c->collideWithFloor && !c->floorRelative && c->dieOnFloor);
        CHECK(ctx, std::fabs(c->floorHeight + 0.25f) < 1e-5f && std::fabs(c->bounce - 0.7f) < 1e-5f &&
                   std::fabs(c->floorFriction - 0.1f) < 1e-5f);
    });
    CHECK_EQ(ctx, found, 1);

    std::string error;
    const auto legacy = serialization::JsonParser::Parse(R"({"emitterRadius":0.75})", error);
    ParticleEmitterComponent restored;
    ReadParticleEmitterFields(legacy, restored);
    CHECK(ctx, error.empty() && restored.spawnShape == ParticleSpawnShape::Sphere && restored.emitterRadius == 0.75f);
}

void TestParticlePassInRecipe(test::TestContext& ctx)
{
    using namespace engine::renderer;
    StandardFrameRecipeBuilder::BuildParams params{};
    params.transparentEnabled = true;
    params.debugDrawEnabled = true;

    const FrameRecipe without = StandardFrameRecipeBuilder::BuildRecipe(params);
    for (const auto& pass : without.passes)
        CHECK(ctx, pass.name != "ParticlePass");

    params.particlesEnabled = true;
    const FrameRecipe recipe = StandardFrameRecipeBuilder::BuildRecipe(params);
    CHECK_EQ(ctx, recipe.passes.size(), without.passes.size() + 1u);
    int transparent = -1, particles = -1, debugDraw = -1;
    for (size_t i = 0; i < recipe.passes.size(); ++i)
    {
        const auto& pass = recipe.passes[i];
        if (pass.name == "TransparentPass") transparent = static_cast<int>(i);
        if (pass.name == "DebugDrawPass")   debugDraw = static_cast<int>(i);
        if (pass.name == "ParticlePass")
        {
            particles = static_cast<int>(i);
            CHECK_EQ(ctx, pass.executorName, std::string(kParticleFrameExecutor));
            CHECK_EQ(ctx, pass.renderPass.targetResourceName, std::string("HDRSceneColor"));
            CHECK(ctx, !pass.renderPass.clearColor && !pass.renderPass.clearDepth);
        }
    }
    CHECK(ctx, transparent >= 0 && transparent < particles && particles < debugDraw);
    CHECK_EQ(ctx, std::string(StandardFrameExecutors::Particles), std::string(kParticleFrameExecutor));
}

void TestShadersCompile(test::TestContext& ctx)
{
    std::string error;
#ifdef _WIN32
    // D3DCompiler gehoert zu Windows: DX11 muss immer kompilieren.
    CHECK(ctx, CompileParticleShaders(assets::ShaderTargetProfile::DirectX11_SM5, &error));
#endif
    error.clear();
    if (!CompileParticleShaders(assets::ShaderTargetProfile::Vulkan_SPIRV, &error))
    {
        // DXC fehlt auf dieser Maschine: nur protokollieren.
        CHECK(ctx, renderer::FindShaderTool(renderer::ShaderTool::Dxc).path.empty());
        Debug::LogWarning("Particle shader test: Vulkan nicht kompilierbar (%s), uebersprungen", error.c_str());
    }
}

EntityID AddChildEntity(ecs::World& world, const char* name, EntityID parent)
{
    const EntityID e = world.CreateEntity();
    world.Add<NameComponent>(e, NameComponent{name});
    world.Add<WorldTransformComponent>(e);
    if (parent.IsValid())
    {
        world.Add<ParentComponent>(e, ParentComponent{parent});
        if (auto* children = world.Get<ChildrenComponent>(parent))
            children->Add(e);
        else
            world.Add<ChildrenComponent>(parent).Add(e);
    }
    return e;
}

void TestEffectFinishedAndAutoDestroy(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    // Effekt: Wurzel ohne Emitter, zwei Kinder mit Einmal-Emittern.
    const EntityID root = AddChildEntity(world, "Explosion", NULL_ENTITY);
    ParticleEmitterComponent flash = MakeQuietEmitter();
    flash.looping = false;
    flash.duration = 0.f;
    flash.burstCount = 2u;
    flash.particleLifetime = 0.15f;
    const EntityID a = AddChildEntity(world, "Blitz", root);
    world.Add<ParticleEmitterComponent>(a, flash);
    ParticleEmitterComponent smoke = flash;
    smoke.particleLifetime = 0.35f;
    const EntityID b = AddChildEntity(world, "Rauch", root);
    world.Add<ParticleEmitterComponent>(b, smoke);
    world.Add<ParticleEffectAutoDestroyComponent>(root, ParticleEffectAutoDestroyComponent{});

    ParticleSystem system;
    std::vector<EntityID> finished;
    system.CollectFinishedEffects(world, finished);
    CHECK(ctx, finished.empty());                  // noch nicht simuliert
    CHECK(ctx, !system.IsFinished(a));

    system.Update(world, 0.f);
    CHECK_EQ(ctx, system.ParticleCount(), 4u);
    system.Update(world, 0.1f);
    system.Update(world, 0.1f);                    // Blitz fertig, Rauch lebt noch
    CHECK(ctx, system.IsFinished(a));
    CHECK(ctx, !system.IsFinished(b));
    system.CollectFinishedEffects(world, finished);
    CHECK(ctx, finished.empty());
    for (int i = 0; i < 3; ++i)
        system.Update(world, 0.1f);
    CHECK(ctx, system.IsFinished(b));
    system.CollectFinishedEffects(world, finished);
    CHECK(ctx, finished.size() == 1u && finished.front() == root);

    // Schleife endet nie; "Aktiv" aus ohne Partikel ist fertig.
    ParticleEmitterComponent looping = MakeQuietEmitter();
    looping.burstCount = 1u;
    looping.particleLifetime = 0.05f;
    const EntityID loop = AddChildEntity(world, "Dauerfeuer", NULL_ENTITY);
    world.Add<ParticleEmitterComponent>(loop, looping);
    ParticleEmitterComponent off = MakeQuietEmitter();
    off.playing = false;
    const EntityID idle = AddChildEntity(world, "Aus", NULL_ENTITY);
    world.Add<ParticleEmitterComponent>(idle, off);
    for (int i = 0; i < 5; ++i)
        system.Update(world, 0.1f);
    CHECK(ctx, !system.IsFinished(loop));
    CHECK(ctx, system.IsFinished(idle));
}

void TestScriptSpawnEffectAndFindChild(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleSystem system;
    ParticleScriptService service(system, world);

    // Ersatz fuer die Prefab-Instanziierung der Runtime: Wurzel "Staubwolke"
    // mit Kind "Seite" und Enkel "Steinchen".
    math::Vec3 spawnedAt{};
    engine::script::PrefabInstantiateFn instantiate =
        [&](std::string_view path, const math::Vec3& position, const math::Quat&, const math::Vec3&) -> EntityID
    {
        if (path != "Prefabs/Staubwolke.prefab")
            return NULL_ENTITY;
        spawnedAt = position;
        const EntityID r = AddChildEntity(world, "Staubwolke", NULL_ENTITY);
        const EntityID side = AddChildEntity(world, "Seite", r);
        AddChildEntity(world, "Steinchen", side);
        return r;
    };
    const EntityID self = world.CreateEntity();
    script::ScriptServices services{};
    services.world = &world;
    services.particles = &service;
    services.instantiatePrefab = &instantiate;
    EntityID spawnOwner = NULL_ENTITY;
    EntityID spawnedRoot = NULL_ENTITY;
    uint32_t spawnNotifications = 0u;
    const std::function<void(EntityID, EntityID)> onSpawn = [&](EntityID owner, EntityID root) {
        spawnOwner = owner;
        spawnedRoot = root;
        ++spawnNotifications;
        // Die Runtime muss die Szene zuordnen koennen, bevor SpawnEffect
        // weitere Dienste aufruft. Auch Scripts auf Kindern behalten ihre ID.
        CHECK(ctx, world.IsAlive(root));
        CHECK(ctx, !world.Has<ParticleEffectAutoDestroyComponent>(root));
    };
    services.prefabInstantiated = &onSpawn;
    script::ScriptFrameContext context(0.016f, self, services);

    const EntityID fx = context.SpawnEffect("Prefabs/Staubwolke.prefab", math::Vec3{1.f, 2.f, 3.f});
    CHECK(ctx, fx.IsValid());
    CHECK(ctx, std::fabs(spawnedAt.y - 2.f) < 1e-6f);
    CHECK(ctx, world.Has<ParticleEffectAutoDestroyComponent>(fx));   // raeumt sich selbst auf
    CHECK(ctx, spawnOwner == self && spawnedRoot == fx);
    CHECK_EQ(ctx, spawnNotifications, 1u);
    CHECK(ctx, !context.SpawnEffect("Prefabs/Fehlt.prefab", math::Vec3{}).IsValid());
    CHECK_EQ(ctx, spawnNotifications, 1u);  // fehlgeschlagene Spawns nicht registrieren

    // FindChild: Breitensuche unter dem Parent, nicht ausserhalb.
    const EntityID other = AddChildEntity(world, "Steinchen", NULL_ENTITY);
    const EntityID stones = context.FindChild("Steinchen", fx);
    CHECK(ctx, stones.IsValid() && stones != other);
    CHECK(ctx, context.FindChild("Seite", fx).IsValid());
    CHECK(ctx, !context.FindChild("Staubwolke", fx).IsValid());
    CHECK(ctx, !context.FindChild("Seite").IsValid());               // eigene Entity hat keine Kinder

    // Ohne Partikel-Dienst: Prefab trotzdem da, aber ohne Selbst-Aufraeumen.
    script::ScriptServices plain{};
    plain.world = &world;
    plain.instantiatePrefab = &instantiate;
    script::ScriptFrameContext without(0.016f, self, plain);
    const EntityID fx2 = without.SpawnEffect("Prefabs/Staubwolke.prefab", math::Vec3{});
    CHECK(ctx, fx2.IsValid() && !world.Has<ParticleEffectAutoDestroyComponent>(fx2));
}

void TestLoopRepeatsBurst(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.burstCount = 2u;
    emitter.particleLifetime = 100.f;
    emitter.looping = true;
    emitter.duration = 0.5f;
    const EntityID e = AddEmitter(world, emitter);

    ParticleSystem system;
    system.Update(world, 0.f);
    CHECK_EQ(ctx, system.ParticleCount(e), 2u);
    for (int i = 0; i < 3; ++i)
        system.Update(world, 0.1f);                 // 0.3 s: noch erster Durchgang
    CHECK_EQ(ctx, system.ParticleCount(e), 2u);
    for (int i = 0; i < 4; ++i)
        system.Update(world, 0.1f);                 // ueber 0.5 s: neuer Durchgang, Burst erneut
    CHECK_EQ(ctx, system.ParticleCount(e), 4u);

    // Ohne Schleife bleibt es bei einem Burst.
    world.Get<ParticleEmitterComponent>(e)->looping = false;
    system.Restart(e);
    for (int i = 0; i < 12; ++i)
        system.Update(world, 0.1f);
    CHECK_EQ(ctx, system.ParticleCount(e), 2u);
}

void TestSingleParticleHandles(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.playing = false;
    emitter.maxParticles = 2u;
    emitter.emitterRadius = 10.f;
    const auto entity = AddEmitter(world, emitter);
    ParticleSystem system;
    ParticleScriptService service(system, world);
    auto first = service.SpawnParticle(entity, {2.f, 3.f, 4.f});
    auto second = service.SpawnParticle(entity, {});
    CHECK_VALID(ctx, first);
    CHECK(ctx, system.Particles(entity)->front().position == math::Vec3(2.f, 3.f, 4.f));
    CHECK_INVALID(ctx, service.SpawnParticle(entity, {}));
    CHECK(ctx, service.RemoveParticle(first));
    CHECK(ctx, !service.IsParticleAlive(first));
    CHECK(ctx, service.SetParticlePosition(second, {1.f, 2.f, 3.f}));
    CHECK(ctx, system.Particles(entity)->front().position == math::Vec3(1.f, 2.f, 3.f));
    auto reused = service.SpawnParticle(entity, {});
    CHECK(ctx, reused.slot == first.slot && reused.generation != first.generation);
    auto retired = ParticleSystemTestAccess::ExhaustGeneration(system, reused);
    CHECK(ctx, service.RemoveParticle(retired));
    auto afterRetirement = service.SpawnParticle(entity, {});
    CHECK_NE(ctx, retired.slot, afterRetirement.slot);
    CHECK(ctx, !service.SetParticleFrame(retired, 0u));
    system.Restart(entity);
    CHECK(ctx, !service.IsParticleAlive(second) && !service.IsParticleAlive(afterRetirement));
    auto beforeClear = service.SpawnParticle(entity, {});
    system.Clear();
    auto afterClear = service.SpawnParticle(entity, {});
    CHECK(ctx, beforeClear != afterClear && !service.IsParticleAlive(beforeClear));
    ParticleSystem other;
    CHECK(ctx, !other.IsParticleAlive(afterClear));
    CHECK_NE(ctx, afterClear.system, other.SpawnParticle(world, entity, {}).system);
    std::unordered_set<EntityID> selection;
    system.Update(world, 0.f, &selection);
    CHECK(ctx, !service.IsParticleAlive(afterClear));
    auto removed = service.SpawnParticle(entity, {});
    world.Remove<ParticleEmitterComponent>(entity);
    CHECK(ctx, !service.IsParticleAlive(removed));
    system.Update(world, 0.f);
    CHECK(ctx, !system.IsParticleAlive(removed));
}

void TestSingleParticleAnimation(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.playing = false;
    emitter.flipbookColumns = 4u;
    emitter.particleLifetime = 4.f;
    const auto entity = AddEmitter(world, emitter);
    ParticleSystem system;
    ParticleScriptService service(system, world);
    auto particle = service.SpawnParticle(entity, {});
    CHECK(ctx, service.PlayParticleFrames(particle, 3u, 0u, 8.f, true));
    for (uint32_t frame : {2u, 1u, 0u, 3u})
    {
        system.Update(world, 0.0625f);
        system.Update(world, 0.0625f);
        CHECK_EQ(ctx, *service.GetParticleFrame(particle), frame);
    }
    CHECK(ctx, service.PlayParticleFrames(particle, 0u, 3u, 8.f));
    for (int i = 0; i < 12; ++i) system.Update(world, 0.0625f);
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 3u);
    CHECK(ctx, !service.PlayParticleFrames(particle, 0u, 4u, 8.f));
    CHECK(ctx, !service.PlayParticleFrames(particle, 0u, 3u, std::numeric_limits<float>::infinity()));
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 3u);
    CHECK(ctx, service.SetParticleFrameProgress(particle, 3u, 0u, 0.5f));
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 1u);
    CHECK(ctx, !service.SetParticleFrameProgress(particle, 0u, 3u, std::numeric_limits<float>::quiet_NaN()));
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 1u);
    CHECK(ctx, service.SetParticleFrameProgress(particle, 3u, 0u, -1.f));
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 3u);
    CHECK(ctx, service.SetParticleFrameProgress(particle, 3u, 0u, 2.f));
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 0u);
    CHECK(ctx, service.SetParticleFrame(particle, 2u));
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 2u);
    CHECK(ctx, service.PlayParticleFramesOverLifetime(particle, 0u, 3u));
    CHECK(ctx, service.SetParticleAnimationPaused(particle, true));
    for (int i = 0; i < 10; ++i) system.Update(world, 0.1f);
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 0u);
    CHECK(ctx, service.SetParticleAnimationPaused(particle, false));
    system.Update(world, 0.1f);
    CHECK_EQ(ctx, *service.GetParticleFrame(particle), 0u);
    for (int i = 0; i < 40; ++i) system.Update(world, 0.1f);
    CHECK(ctx, !service.IsParticleAlive(particle));
    CHECK(ctx, !service.GetParticleFrame(particle).has_value());
}

void TestParticleLookSizeAndMotion(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.playing = false;
    emitter.startSize = 1.f;
    emitter.sizeOverLifetime = {{0.f, 1.f}};
    emitter.gravity = {0.f, -10.f, 0.f};
    emitter.collideWithFloor = true;
    emitter.floorRelative = false;
    emitter.dieOnFloor = true;
    const auto entity = AddEmitter(world, emitter);
    ParticleSystem system;
    ParticleScriptService service(system, world);
    const std::vector<ParticleFrame> frames{{0u, 0u, 16u, 16u, .5f, 1.f}, {16u, 0u, 32u, 32u, .5f, .5f}};
    CHECK(ctx, service.SetEmitterFrames(entity, frames));
    CHECK_EQ(ctx, service.GetEmitterFrameCount(entity), 2u);
    const auto particle = service.SpawnParticle(entity, {});
    CHECK(ctx, service.SetParticleVelocity(particle, {}));
    CHECK(ctx, service.SetParticleFrame(particle, 1u));
    CHECK(ctx, service.IsParticleAlive(particle));
    CHECK(ctx, std::fabs(system.Particles(entity)->front().position.y - 1.f) < 1e-6f);
    CHECK(ctx, service.SetParticleSize(particle, {2.f, 3.f}));
    CHECK(ctx, std::fabs(system.Particles(entity)->front().position.y - 3.f) < 1e-6f);
    CHECK(ctx, service.SetParticleMotionEnabled(particle, false));
    CHECK(ctx, service.SetParticlePosition(particle, {0.f, -5.f, 0.f}));
    CHECK(ctx, service.SetParticleVelocity(particle, {1.f, 0.f, 0.f}));
    system.Update(world, 0.1f);
    CHECK(ctx, system.Particles(entity)->front().position == math::Vec3(0.f, -5.f, 0.f));
    CHECK(ctx, system.Particles(entity)->front().velocity == math::Vec3(1.f, 0.f, 0.f));
    std::vector<ParticleBillboard> alpha, additive;
    system.CollectBillboards({}, alpha, additive);
    CHECK_EQ(ctx, alpha.size(), size_t(1));
    CHECK(ctx, alpha.front().size.x == 4.f && alpha.front().size.y == 6.f);
    CHECK(ctx, service.SetEmitterTexture(entity, "Textures/new.png"));
    CHECK(ctx, service.SetEmitterAtlasGrid(entity, 2u, 2u));
    CHECK(ctx, !service.SetEmitterAtlasGrid(entity, UINT32_MAX, 2u));
    auto next = service.SpawnParticle(entity, {0.f, 10.f, 0.f});
    CHECK(ctx, service.SetParticleFrame(next, 3u));
    CHECK(ctx, !service.SetParticleFrame(particle, 3u));
    const auto* particles = system.Particles(entity);
    CHECK(ctx, particles->front().look->frames == frames && particles->front().look->texture.empty());
    CHECK_EQ(ctx, particles->back().look->texture, std::string("Textures/new.png"));
    CHECK(ctx, service.SetParticleMotionEnabled(particle, true));
    system.Update(world, 0.1f);
    CHECK(ctx, !service.IsParticleAlive(particle) && service.IsParticleAlive(next));
}

void TestAtlasClippingGeometry(test::TestContext& ctx)
{
    auto look = std::make_shared<ParticleLook>();
    look->frames = {{80u, 10u, 40u, 40u, .5f, 1.f}};
    ParticleBillboard billboard;
    billboard.look = look;
    billboard.size = {4.f, 4.f};
    billboard.pivot = {.5f, 1.f};
    std::array<ParticleVertex, 6> vertices;
    CHECK(ctx, BuildParticleQuad(billboard, 100u, 100u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, vertices));
    CHECK(ctx, vertices[0].position.x == -2.f && vertices[1].position.x == 0.f);
    CHECK(ctx, vertices[0].position.y == 0.f && vertices[2].position.y == 4.f);
    CHECK(ctx, std::fabs(vertices[0].u - .8f) < 1e-6f && vertices[1].u == 1.f);
    CHECK(ctx, !BuildParticleQuad(billboard, 50u, 100u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, vertices));
    CHECK(ctx, !BuildParticleQuad(billboard, 0u, 0u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, vertices));
    look->frames.clear();
    look->columns = look->rows = 1u;
    billboard.size = {1.f, 1.f};
    billboard.gridAspect = true;
    CHECK(ctx, BuildParticleQuad(billboard, 200u, 100u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, vertices));
    CHECK(ctx, vertices[1].position.x - vertices[0].position.x == 2.f);
    CHECK(ctx, vertices[2].position.y - vertices[1].position.y == 1.f);
}

void TestFrameSerializationAndContext(test::TestContext& ctx)
{
    ParticleEmitterComponent emitter;
    emitter.frames = {{3u, 7u, 16u, 32u, -0.2f, 1.2f}};
    serialization::JsonWriter writer;
    writer.BeginObject();
    WriteParticleEmitterFields(writer, emitter);
    writer.EndObject();
    std::string error;
    const auto json = serialization::JsonParser::Parse(writer.GetString(), error);
    ParticleEmitterComponent restored;
    ReadParticleEmitterFields(json, restored);
    CHECK(ctx, restored == emitter);
    const auto legacy = serialization::JsonParser::Parse("{\"flipbookColumns\":2,\"flipbookRows\":2}", error);
    ReadParticleEmitterFields(legacy, restored);
    CHECK(ctx, restored.frames.empty() && restored.flipbookColumns == 2u && restored.flipbookRows == 2u);
    const auto malformed = serialization::JsonParser::Parse("{\"frames\":[{\"x\":-1,\"y\":0,\"width\":32,\"height\":16}]}", error);
    ReadParticleEmitterFields(malformed, restored);
    CHECK(ctx, restored.frames.empty());
    script::ScriptFrameContext without(.016f, NULL_ENTITY);
    CHECK(ctx, !without.SetEmitterTexture(NULL_ENTITY, "x.png"));
    CHECK(ctx, !without.SetEmitterAtlasGrid(NULL_ENTITY, 2u, 2u));
    CHECK(ctx, !without.SetEmitterFrames(NULL_ENTITY, emitter.frames));
    CHECK_EQ(ctx, without.GetEmitterFrameCount(NULL_ENTITY), 0u);
    CHECK_INVALID(ctx, without.SpawnParticle(NULL_ENTITY, {}));
    CHECK(ctx, !without.SetParticlePosition(NULL_PARTICLE, {}));
    CHECK(ctx, !without.SetParticleVelocity(NULL_PARTICLE, {}));
    CHECK(ctx, !without.SetParticleMotionEnabled(NULL_PARTICLE, false));
    CHECK(ctx, !without.SetParticleSize(NULL_PARTICLE, {1.f, 1.f}));
    CHECK(ctx, !without.SetParticleFrame(NULL_PARTICLE, 0u));
    CHECK(ctx, !without.PlayParticleFrames(NULL_PARTICLE, 0u, 1u, 8.f));
    CHECK(ctx, !without.PlayParticleFramesOverLifetime(NULL_PARTICLE, 0u, 1u));
    CHECK(ctx, !without.SetParticleFrameProgress(NULL_PARTICLE, 0u, 1u, .5f));
    CHECK(ctx, !without.SetParticleAnimationPaused(NULL_PARTICLE, true));
    CHECK(ctx, !without.GetParticleFrame(NULL_PARTICLE).has_value());
    CHECK(ctx, !without.IsParticleAlive(NULL_PARTICLE));
    CHECK(ctx, !without.RemoveParticle(NULL_PARTICLE));

    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto params = MakeQuietEmitter();
    params.playing = false;
    const auto entity = AddEmitter(world, params);
    ParticleSystem system;
    ParticleScriptService service(system, world);
    script::ScriptServices services{};
    services.world = &world;
    services.particles = &service;
    script::ScriptFrameContext context(.016f, entity, services);
    CHECK(ctx, context.SetEmitterTexture(entity, "Textures/sheet.png"));
    CHECK(ctx, context.SetEmitterAtlasGrid(entity, 4u, 1u));
    CHECK_EQ(ctx, context.GetEmitterFrameCount(entity), 4u);
    const auto particle = context.SpawnParticle(entity, {});
    CHECK(ctx, context.IsParticleAlive(particle));
    CHECK(ctx, context.SetParticlePosition(particle, {1.f, 2.f, 3.f}));
    CHECK(ctx, context.SetParticleVelocity(particle, {}));
    CHECK(ctx, context.SetParticleMotionEnabled(particle, false));
    CHECK(ctx, context.SetParticleSize(particle, {2.f, 1.f}));
    CHECK(ctx, context.SetParticleFrame(particle, 2u));
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 2u);
    CHECK(ctx, context.PlayParticleFrames(particle, 3u, 0u, 8.f));
    CHECK(ctx, context.SetParticleAnimationPaused(particle, true));
    CHECK(ctx, context.PlayParticleFramesOverLifetime(particle, 3u, 0u));
    CHECK(ctx, context.SetParticleFrameProgress(particle, 3u, 0u, .5f));
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 1u);
    CHECK(ctx, context.SetEmitterFrames(entity, emitter.frames));
    CHECK_EQ(ctx, context.GetEmitterFrameCount(entity), 1u);
    CHECK(ctx, context.RemoveParticle(particle));
    CHECK(ctx, !context.IsParticleAlive(particle));
}

void TestEmitterAnimationMigration(test::TestContext& ctx)
{
    std::string error;
    const auto legacy = serialization::JsonParser::Parse("{\"flipbookRandomFrame\":true,\"flipbookColumns\":4}", error);
    ParticleEmitterComponent emitter;
    ReadParticleEmitterFields(legacy, emitter);
    CHECK_EQ(ctx, emitter.frameAnimation, ParticleFrameAnimation::Random);
    CHECK(ctx, !emitter.prewarm);
    const auto both = serialization::JsonParser::Parse("{\"flipbookRandomFrame\":true,\"frameAnimation\":\"fixed\",\"frameFirst\":2}", error);
    ReadParticleEmitterFields(both, emitter);
    CHECK(ctx, emitter.frameAnimation == ParticleFrameAnimation::Fixed && emitter.frameFirst == 2u);
    emitter.frameLast = kLastParticleFrame;
    emitter.frameAnimation = ParticleFrameAnimation::Rate;
    emitter.frameFps = 8.f;
    emitter.frameLoop = false;
    emitter.frameRandomStart = true;
    emitter.clips = {{"Rise", 3u, 0u, ParticleClipTiming::Rate, 16.f, true},
                     {"Fade", 1u, kLastParticleFrame, ParticleClipTiming::OverLifetime, 12.f, false}};
    serialization::JsonWriter writer;
    writer.BeginObject();
    WriteParticleEmitterFields(writer, emitter);
    writer.EndObject();
    CHECK(ctx, writer.GetString().find("flipbookRandomFrame") == std::string::npos);
    ParticleEmitterComponent restored;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(writer.GetString(), error), restored);
    CHECK(ctx, restored == emitter);
    CHECK(ctx, IsParticleClipNameValid("Aufwirbeln"));
    CHECK(ctx, !IsParticleClipNameValid("") && !IsParticleClipNameValid(std::string(65u, 'a')));
}

void TestEmitterAnimationModesAndSnapshots(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.playing = false;
    emitter.flipbookColumns = 4u;
    emitter.particleLifetime = 2.f;
    emitter.frameFirst = 3u;
    emitter.frameLast = 1u;
    const auto entity = AddEmitter(world, emitter);
    ParticleSystem system(77u);
    ParticleScriptService service(system, world);
    const auto overLifetime = service.SpawnParticle(entity, {});
    CHECK_EQ(ctx, *service.GetParticleFrame(overLifetime), 3u);
    for (int i = 0; i < 16; ++i) system.Update(world, .0625f);
    CHECK_EQ(ctx, *service.GetParticleFrame(overLifetime), 2u);
    auto* params = world.Get<ParticleEmitterComponent>(entity);
    params->frameAnimation = ParticleFrameAnimation::Fixed;
    params->frameFirst = kLastParticleFrame;
    const auto fixed = service.SpawnParticle(entity, {});
    CHECK_EQ(ctx, *service.GetParticleFrame(fixed), 3u);
    CHECK(ctx, service.SetEmitterAtlasGrid(entity, 2u, 1u));
    const auto smaller = service.SpawnParticle(entity, {});
    CHECK_EQ(ctx, *service.GetParticleFrame(smaller), 1u);
    CHECK_EQ(ctx, *service.GetParticleFrame(fixed), 3u);
    system.Update(world, .0625f);
    CHECK_EQ(ctx, *service.GetParticleFrame(overLifetime), 2u);
    CHECK_EQ(ctx, *service.GetParticleFrame(fixed), 3u);

    service.SetEmitterAtlasGrid(entity, 4u, 1u);
    params->frameAnimation = ParticleFrameAnimation::Rate;
    params->frameFirst = 3u;
    params->frameLast = 0u;
    params->frameFps = 8.f;
    params->frameLoop = true;
    const auto rate = service.SpawnParticle(entity, {});
    system.Update(world, .0625f);
    system.Update(world, .0625f);
    CHECK_EQ(ctx, *service.GetParticleFrame(rate), 2u);
    CHECK(ctx, service.SetParticleAnimationPaused(rate, true));
    system.Update(world, .0625f);
    system.Update(world, .0625f);
    CHECK_EQ(ctx, *service.GetParticleFrame(rate), 2u);
    params->frameAnimation = ParticleFrameAnimation::Random;
    params->frameFirst = 3u;
    params->frameLast = 1u;
    const auto random = service.SpawnParticle(entity, {});
    const auto held = *service.GetParticleFrame(random);
    CHECK(ctx, held >= 1u && held <= 3u);
    system.Update(world, .0625f);
    CHECK_EQ(ctx, *service.GetParticleFrame(random), held);

    params->frameAnimation = ParticleFrameAnimation::Rate;
    params->frameRandomStart = true;
    ParticleSystem first(123u), second(123u);
    bool varied = false;
    uint32_t initial = 0u;
    for (int i = 0; i < 16; ++i)
    {
        const auto a = first.SpawnParticle(world, entity, {});
        const auto b = second.SpawnParticle(world, entity, {});
        const uint32_t frame = *first.GetParticleFrame(a);
        CHECK_EQ(ctx, frame, *second.GetParticleFrame(b));
        if (i == 0) initial = frame;
        varied |= frame != initial;
    }
    CHECK(ctx, varied);
}

void TestNamedParticleClips(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.playing = false;
    emitter.flipbookColumns = 4u;
    emitter.particleLifetime = 1.f;
    emitter.clips = {{"Reverse", kLastParticleFrame, 0u, ParticleClipTiming::Rate, 8.f, true},
                     {"Fade", 1u, kLastParticleFrame, ParticleClipTiming::OverLifetime, 12.f, false},
                     {"Reverse", 0u, 0u, ParticleClipTiming::Rate, 12.f, false}};
    const auto entity = AddEmitter(world, emitter);
    ParticleSystem system;
    ParticleScriptService service(system, world);
    script::ScriptServices services{};
    services.world = &world;
    services.particles = &service;
    script::ScriptFrameContext context(.016f, entity, services);
    const auto particle = context.SpawnParticle(entity, {});
    CHECK(ctx, context.PlayParticleClip(particle, "Reverse"));
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 3u);
    system.Update(world, .0625f);
    system.Update(world, .0625f);
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 2u);
    CHECK(ctx, !context.PlayParticleClip(particle, "reverse"));
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 2u);
    auto clip = context.FindEmitterClip(entity, "Reverse");
    CHECK(ctx, clip && clip->first == 3u && clip->last == 0u);
    CHECK(ctx, !context.FindEmitterClip(entity, "missing"));
    world.Get<ParticleEmitterComponent>(entity)->clips.front().first = 0u;
    CHECK(ctx, context.FindEmitterClip(entity, "Reverse")->first == 0u);
    CHECK(ctx, context.PlayParticleClip(particle, "Reverse"));
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 3u);
    const auto newer = context.SpawnParticle(entity, {});
    CHECK(ctx, context.PlayParticleClip(newer, "Reverse"));
    CHECK_EQ(ctx, *context.GetParticleFrame(newer), 0u);
    CHECK(ctx, context.PlayParticleClip(particle, "Fade"));
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 1u);
    for (int i = 0; i < 8; ++i) system.Update(world, .0625f);
    CHECK_EQ(ctx, *context.GetParticleFrame(particle), 2u);
    script::ScriptFrameContext without(.016f, entity);
    CHECK(ctx, !without.PlayParticleClip(particle, "Reverse"));
    CHECK(ctx, !without.FindEmitterClip(entity, "Reverse"));
}

void TestSharedFrameMapping(test::TestContext& ctx)
{
    CHECK_EQ(ctx, ResolveParticleFrame(ParticleFrameAnimation::Rate, 3u, 0u, 8., true, .5, 1., 4u), 3u);
    CHECK_EQ(ctx, ResolveParticleFrame(ParticleFrameAnimation::Rate, 3u, 0u, 8., false, 1., 1., 4u), 0u);
    CHECK_EQ(ctx, ResolveParticleFrame(ParticleFrameAnimation::OverLifetime, 0u, 3u, 0., false, .5, 1., 4u), 2u);
    CHECK_EQ(ctx, ResolveParticleFrame(ParticleFrameAnimation::Fixed, kLastParticleFrame, 0u, 0., false, 0., 1., 4u), 3u);
    CHECK_EQ(ctx, ResolveParticleFrame(ParticleFrameAnimation::Random, 3u, 1u, 0., false, 0., 1., 4u, 1u), 2u);
    for (const auto mode : {ParticleFrameAnimation::OverLifetime, ParticleFrameAnimation::Rate, ParticleFrameAnimation::Fixed, ParticleFrameAnimation::Random})
    {
        auto registry = MakeParticleRegistry();
        ecs::World world(registry);
        auto emitter = MakeQuietEmitter();
        emitter.playing = false;
        emitter.flipbookColumns = 4u;
        emitter.particleLifetime = 2.f;
        emitter.frameAnimation = mode;
        emitter.frameFirst = 3u;
        emitter.frameLast = 0u;
        emitter.frameFps = 8.f;
        const auto entity = AddEmitter(world, emitter);
        ParticleSystem system(19u);
        const auto particle = system.SpawnParticle(world, entity, {});
        const auto random = system.Particles(entity)->front().randomFrameIndex;
        for (int i = 0; i < 16; ++i)
        {
            system.Update(world, .0625f);
            CHECK_EQ(ctx, *system.GetParticleFrame(particle), ResolveParticleFrame(mode, 3u, 0u, 8., true, (i + 1) * .0625, 2., 4u, random));
        }
    }
}

} // namespace

void TestCurvesOverLifetime(test::TestContext& ctx)
{
    // Evaluation: linear between points, held before the first and after the last.
    const std::vector<ParticleCurveKey> curve{{0.2f, 0.f}, {0.5f, 2.f}, {1.f, 1.f}};
    CHECK(ctx, std::fabs(EvaluateParticleCurve(curve, 0.f, 9.f)) < 1e-6f);
    CHECK(ctx, std::fabs(EvaluateParticleCurve(curve, 0.35f, 9.f) - 1.f) < 1e-5f);
    CHECK(ctx, std::fabs(EvaluateParticleCurve(curve, 0.75f, 9.f) - 1.5f) < 1e-5f);
    CHECK(ctx, std::fabs(EvaluateParticleCurve(curve, 2.f, 9.f) - 1.f) < 1e-6f);
    CHECK(ctx, std::fabs(EvaluateParticleCurve({}, 0.5f, 9.f) - 9.f) < 1e-6f);
    const std::vector<ParticleColorKey> jump{{0.5f, {1.f, 0.f, 0.f}}, {0.5f, {0.f, 0.f, 1.f}}};
    CHECK(ctx, EvaluateParticleColor(jump, 0.4f).x == 1.f && EvaluateParticleColor(jump, 0.6f).z == 1.f);

    // Older files: start and end values become two points, written back as curves.
    std::string error;
    ParticleEmitterComponent legacy;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(
        "{\"startSize\":0.5,\"endSize\":2,\"startColor\":[1,0,0],\"startAlpha\":0.8,\"endAlpha\":0}", error), legacy);
    CHECK(ctx, legacy.startSize == 0.5f);
    CHECK(ctx, (legacy.sizeOverLifetime == std::vector<ParticleCurveKey>{{0.f, 1.f}, {1.f, 4.f}}));
    CHECK_EQ(ctx, legacy.colorOverLifetime.size(), size_t(2));
    if (legacy.colorOverLifetime.size() == 2u)
    {
        CHECK(ctx, (legacy.colorOverLifetime[0].color == math::Vec3{1.f, 0.f, 0.f}));
        CHECK(ctx, (legacy.colorOverLifetime[1].color == math::Vec3{1.f, 1.f, 1.f}));   // end color kept
    }
    CHECK(ctx, (legacy.alphaOverLifetime == std::vector<ParticleCurveKey>{{0.f, 0.8f}, {1.f, 0.f}}));

    // A gradient that kept the opacity in its color points gets separate opacity points.
    ParticleEmitterComponent combined;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(
        "{\"colorOverLifetime\":[{\"time\":0,\"color\":[1,0,0],\"alpha\":0.5},{\"time\":1,\"color\":[0,0,1],\"alpha\":0}]}",
        error), combined);
    CHECK(ctx, (combined.colorOverLifetime == std::vector<ParticleColorKey>{{0.f, {1.f, 0.f, 0.f}}, {1.f, {0.f, 0.f, 1.f}}}));
    CHECK(ctx, (combined.alphaOverLifetime == std::vector<ParticleCurveKey>{{0.f, 0.5f}, {1.f, 0.f}}));
    CHECK(ctx, (legacy.speedOverLifetime == ParticleEmitterComponent{}.speedOverLifetime));

    // Unsorted points are sorted; a list without a usable point keeps the curve.
    ParticleEmitterComponent read;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(
        "{\"sizeOverLifetime\":[{\"time\":1,\"value\":3},{\"time\":0,\"value\":1},{\"time\":0.5}],"
        "\"speedOverLifetime\":[]}", error), read);
    CHECK(ctx, read.startSize == 1.f);
    CHECK(ctx, (read.sizeOverLifetime == std::vector<ParticleCurveKey>{{0.f, 1.f}, {1.f, 3.f}}));
    // A curve in meters that starts at nothing counts from its largest value.
    ParticleEmitterComponent growing;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(
        "{\"sizeOverLifetime\":[{\"time\":0,\"value\":0},{\"time\":1,\"value\":4}]}", error), growing);
    CHECK(ctx, growing.startSize == 4.f && growing.sizeOverLifetime.back().value == 1.f);
    CHECK(ctx, (read.speedOverLifetime == ParticleEmitterComponent{}.speedOverLifetime));

    ParticleEmitterComponent emitter;
    emitter.sizeOverLifetime = {{0.f, 0.1f}, {0.3f, 0.8f}, {1.f, 0.f}};
    emitter.colorOverLifetime = {{0.f, {1.f, 1.f, 1.f}}, {0.6f, {1.f, 0.5f, 0.f}}, {1.f, {0.2f, 0.2f, 0.2f}}};
    emitter.alphaOverLifetime = {{0.f, 0.f}, {0.1f, 1.f}, {1.f, 0.f}};
    emitter.speedOverLifetime = {{0.f, 2.f}, {1.f, 0.f}};
    serialization::JsonWriter writer;
    writer.BeginObject();
    WriteParticleEmitterFields(writer, emitter);
    writer.EndObject();
    CHECK(ctx, writer.GetString().find("startSize") != std::string::npos);
    CHECK(ctx, writer.GetString().find("endSize") == std::string::npos);
    ParticleEmitterComponent restored;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(writer.GetString(), error), restored);
    CHECK(ctx, restored == emitter);

    // Speed scales the distance flown; 0 holds the particle in place.
    auto registry = MakeParticleRegistry();
    for (const float factor : {0.f, 1.f, 2.f})
    {
        ecs::World world(registry);
        ParticleEmitterComponent moving = MakeQuietEmitter();
        moving.burstCount = 1u;
        moving.particleLifetime = 10.f;
        moving.initialVelocity = {1.f, 0.f, 0.f};
        moving.speedOverLifetime = {{0.f, factor}};
        AddEmitter(world, moving);
        ParticleSystem system;
        system.Update(world, 0.f);
        for (int i = 0; i < 5; ++i)
            system.Update(world, 0.1f);
        std::vector<ParticleBillboard> alpha, additive;
        system.CollectBillboards({}, alpha, additive);
        CHECK_EQ(ctx, alpha.size(), size_t(1));
        if (!alpha.empty())
            CHECK(ctx, std::fabs(alpha[0].position.x - 0.5f * factor) < 1e-4f);
    }
}

void TestSpawnOnRaisedFloorAndPrewarmAtLimit(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    // Floor 0.43 m above the emitter: new particles start on it, never below.
    auto dust = MakeQuietEmitter();
    dust.burstCount = 50u;
    dust.duration = 0.1f;
    dust.particleLifetime = 1.f;
    dust.initialVelocity = {0.f, 0.5f, 0.f};
    dust.sizeOverLifetime = {{0.f, 0.f}};
    dust.collideWithFloor = true;
    dust.floorRelative = true;
    dust.floorHeight = 0.43f;
    const auto raised = AddEmitter(world, dust);
    ParticleSystem system;
    for (int i = 0; i < 12; ++i)
    {
        system.Update(world, 1.f / 60.f);
        const auto* particles = system.Particles(raised);
        CHECK(ctx, particles && std::all_of(particles->begin(), particles->end(),
                                            [](const Particle& p) { return p.position.y >= 0.43f - 1e-5f; }));
    }

    // Prewarm at the particle limit (bursts need more than it allows): the count
    // stays near the limit afterwards.
    ecs::World limited(registry);
    auto capped = MakeQuietEmitter();
    capped.burstCount = 200u;
    capped.maxParticles = 2000u;
    capped.duration = 0.1f;
    capped.particleLifetime = 1.2f;
    capped.lifetimeRandom = 0.3f;
    capped.prewarm = true;
    const auto cloud = AddEmitter(limited, capped);
    ParticleSystem warm;
    warm.Update(limited, 0.f);
    size_t lowest = warm.ParticleCount(cloud), highest = lowest;
    for (int i = 0; i < 120; ++i)
    {
        warm.Update(limited, 1.f / 60.f);
        lowest = std::min<size_t>(lowest, warm.ParticleCount(cloud));
        highest = std::max<size_t>(highest, warm.ParticleCount(cloud));
    }
    CHECK(ctx, lowest >= 1750u);
    CHECK(ctx, highest <= 2000u);
}

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) < eps; }
bool Near(const math::Vec3& a, const math::Vec3& b, float eps = 1e-4f)
{
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
}
bool Near(const math::Vec4& a, const math::Vec4& b, float eps = 1e-3f)
{
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps) && Near(a.w, b.w, eps);
}

// Values that belong to one particle never change the simulation, and the
// defaults never change the picture.
void TestLookRandomness(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ParticleEmitterComponent plain{};
    plain.emitRate = 200.f;
    plain.emitterRadius = 0.5f;
    ParticleEmitterComponent varied = plain;
    varied.sizeRandom = 0.5f;
    varied.colorVariation = {0.5f, 1.f, 0.f};
    varied.startRotation = 90.f;
    varied.rotationRandom = 30.f;
    varied.rotationSpeed = 10.f;

    std::array<std::vector<ParticleBillboard>, 2> pictures;
    ecs::World worlds[2] = {ecs::World(reg), ecs::World(reg)};
    ParticleSystem systems[2] = {ParticleSystem(7u), ParticleSystem(7u)};
    for (size_t i = 0u; i < 2u; ++i)
    {
        AddEmitter(worlds[i], i == 0u ? plain : varied);
        for (int step = 0; step < 10; ++step)
            systems[i].Update(worlds[i], 0.05f);
        std::vector<ParticleBillboard> additive;
        systems[i].CollectBillboards({0.f, 0.f, 100.f}, pictures[i], additive);
    }
    CHECK(ctx, pictures[0].size() > 50u && pictures[0].size() == pictures[1].size());
    if (pictures[0].size() != pictures[1].size())
        return;
    bool samePlaces = true, neutral = true, inRange = true;
    float smallest = 10.f, largest = 0.f, lowTurn = 100.f, highTurn = -100.f;
    for (size_t i = 0u; i < pictures[0].size(); ++i)
    {
        const auto& a = pictures[0][i];
        const auto& b = pictures[1][i];
        samePlaces &= a.position == b.position && a.age == b.age;
        neutral &= a.rotation == 0.f && a.stretch == math::Vec3{} && a.softDistance == 0.f && !a.lit && !a.material &&
                   a.color.x == 1.f && a.color.y == 1.f && a.color.z == 1.f &&
                   Near(a.size.x, 0.1f * (1.f - a.age), 1e-6f);
        const float share = b.size.x / a.size.x;
        smallest = std::min(smallest, share);
        largest = std::max(largest, share);
        lowTurn = std::min(lowTurn, b.rotation);
        highTurn = std::max(highTurn, b.rotation);
        inRange &= b.color.x >= SrgbToLinear(0.5f) - 1e-5f && b.color.x <= 1.f && Near(b.color.y, 1.f) &&
                   b.color.z >= 0.f && b.color.z <= 1.f && b.random >= 0.f && b.random < 1.f;
    }
    CHECK(ctx, samePlaces && neutral && inRange);
    CHECK(ctx, smallest >= 0.5f - 1e-4f && smallest < 0.65f && largest <= 1.5f + 1e-4f && largest > 1.35f);
    constexpr float degree = math::TWO_PI / 360.f;
    // 90 +- 30 degrees, at most 0.5 s with 10 degrees per second.
    CHECK(ctx, lowTurn >= 60.f * degree - 1e-4f && highTurn <= 125.f * degree + 1e-4f && highTurn - lowTurn > 40.f * degree);
}

void TestTurnedAndStretchedQuads(test::TestContext& ctx)
{
    const math::Vec3 right{1.f, 0.f, 0.f}, up{0.f, 1.f, 0.f};
    std::array<ParticleVertex, 6> q{};   // v00 v10 v11 v00 v11 v01
    ParticleBillboard b{};
    b.size = {2.f, 4.f};
    CHECK(ctx, BuildParticleQuad(b, 64u, 64u, right, up, q));
    CHECK(ctx, Near(q[0].position, {-1.f, -2.f, 0.f}) && Near(q[2].position, {1.f, 2.f, 0.f}));

    b.rotation = math::TWO_PI / 4.f;   // counterclockwise: right becomes up
    CHECK(ctx, BuildParticleQuad(b, 64u, 64u, right, up, q));
    CHECK(ctx, Near(q[0].position, {2.f, -1.f, 0.f}) && Near(q[2].position, {-2.f, 1.f, 0.f}));

    // Along the flight; the part towards the camera does not count, the rotation neither.
    b.stretch = {3.f, 0.f, 5.f};
    CHECK(ctx, BuildParticleQuad(b, 64u, 64u, right, up, q));
    CHECK(ctx, Near(q[2].position.x, 3.5f) && Near(q[0].position.x, -3.5f) && Near(std::fabs(q[0].position.y), 1.f));
    CHECK(ctx, q[2].v == 0.f && q[0].v == 1.f);   // the top of the image is in front

    // Straight at the camera or broken: the image as it is, never NaN.
    for (const math::Vec3 stretch : {math::Vec3{0.f, 0.f, 5.f}, math::Vec3{std::numeric_limits<float>::quiet_NaN(), 0.f, 0.f}})
    {
        b.stretch = stretch;
        CHECK(ctx, BuildParticleQuad(b, 64u, 64u, right, up, q));
        CHECK(ctx, Near(q[0].position, {-1.f, -2.f, 0.f}) && Near(q[2].position, {1.f, 2.f, 0.f}));
    }
    for (const auto& vertex : q)
        CHECK(ctx, vertex.normal.z > 0.f);
}

// How images stand: along the flight as seen from the eye, upright, flat.
void TestImageAlignment(test::TestContext& ctx)
{
    using math::Vec3;
    ParticleCamera camera;   // looks straight up from the ground, as at rain
    camera.right = {1.f, 0.f, 0.f};
    camera.up = {0.f, 0.f, 1.f};
    camera.perspective = true;
    ParticleBillboard rain;
    rain.position = {3.f, 10.f, 2.f};
    rain.stretch = {0.f, -0.5f, 0.f};
    Vec3 right, up;
    ParticleImageAxes(rain, camera, right, up);
    const Vec3 view = rain.position.Normalized();
    // The streak lies in the plane through the eye and the drop's way: on the screen
    // it runs along that way. It faces the eye.
    CHECK(ctx, std::fabs(Vec3::Dot(Vec3::Cross(view, {0.f, -1.f, 0.f}), up)) < 1e-5f);
    CHECK(ctx, std::fabs(Vec3::Dot(up, view)) < 1e-5f && std::fabs(Vec3::Dot(right, view)) < 1e-5f);
    CHECK(ctx, Vec3::Dot(up, {0.f, -1.f, 0.f}) > 0.f && Vec3::Dot(Vec3::Cross(right, up), view) < -0.999f);
    // Exactly along the view there is no direction: the camera's axes stay.
    rain.position = {0.f, 10.f, 0.f};
    ParticleImageAxes(rain, camera, right, up);
    CHECK(ctx, right == camera.right && up == camera.up);

    ParticleBillboard image;
    image.position = {3.f, 10.f, 2.f};
    ParticleImageAxes(image, camera, right, up);
    CHECK(ctx, right == camera.right && up == camera.up);
    image.alignment = ParticleAlignment::Upright;
    ParticleImageAxes(image, camera, right, up);
    CHECK(ctx, (up == Vec3{0.f, 1.f, 0.f}) && right.y == 0.f);
    image.alignment = ParticleAlignment::Flat;
    ParticleImageAxes(image, camera, right, up);
    CHECK(ctx, (Vec3::Cross(right, up) == Vec3{0.f, 1.f, 0.f}));

    // Flight turns the image without making it longer.
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    auto emitter = MakeQuietEmitter();
    emitter.burstCount = 1u;
    emitter.particleLifetime = 10.f;
    emitter.initialVelocity = {2.f, 0.f, 0.f};
    emitter.startRotation = 40.f;
    emitter.alignment = ParticleAlignment::Flight;
    AddEmitter(world, emitter);
    ParticleSystem system;
    system.Update(world, 0.01f);
    std::vector<ParticleBillboard> alpha, additive;
    system.CollectBillboards({0.f, 0.f, 5.f}, alpha, additive);
    CHECK_EQ(ctx, alpha.size(), size_t(1));
    if (!alpha.empty())
        CHECK(ctx, alpha[0].stretch == Vec3{} && alpha[0].rotation == 0.f && std::fabs(alpha[0].flight.x - 2.f) < 1e-4f);
}

// Values between two ends: the burst's count and the tint.
void TestRandomBetweenTwoValues(test::TestContext& ctx)
{
    size_t fewest = SIZE_MAX, most = 0u;
    for (uint32_t run = 0u; run < 40u; ++run)
    {
        auto registry = MakeParticleRegistry();
        ecs::World world(registry);
        auto emitter = MakeQuietEmitter();
        emitter.burstCount = 5u;
        emitter.burstCountMax = 8u;
        emitter.particleLifetime = 10.f;
        emitter.duration = 0.05f;
        emitter.looping = true;
        emitter.tint = {1.f, 0.f, 0.f};
        emitter.colorVariation = {0.f, 0.f, 1.f};
        const EntityID entity = AddEmitter(world, emitter);
        ParticleSystem system;
        size_t before = 0u;
        for (uint32_t i = 0u; i < run + 1u; ++i)
        {
            before = system.ParticleCount(entity);
            system.Update(world, 0.06f);
        }
        const size_t count = system.ParticleCount(entity) - before;
        if (count > 0u)
        {
            fewest = std::min(fewest, count);
            most = std::max(most, count);
        }
        std::vector<ParticleBillboard> alpha, additive;
        system.CollectBillboards({0.f, 0.f, 5.f}, alpha, additive);
        for (const auto& billboard : alpha)
            CHECK(ctx, billboard.color.y == 0.f && std::fabs(billboard.color.x + billboard.color.z - 1.f) < 1e-4f);
    }
    CHECK(ctx, fewest == 5u && most == 8u);
}

// Numbers of a material's own shader with another value for one emitter.
void TestMaterialValues(test::TestContext& ctx)
{
    assets::MaterialAsset asset;
    assets::MaterialParam softness;
    softness.name = "edgeSoftness";
    softness.type = assets::MaterialParam::Type::Float;
    softness.value.f[0] = 0.8f;
    assets::MaterialParam unused = softness;
    unused.name = "notInShader";
    asset.params = {softness, unused};
    renderer::ReflectedConstantBuffer layout;
    layout.byteSize = 32u;
    layout.fields = {{"baseColorFactor", 0u, 16u}, {"edgeSoftness", 16u, 4u}};
    CHECK(ctx, (CollectParticleMaterialValues(asset, layout) == std::vector<ParticleMaterialValue>{{"edgeSoftness", 0.8f}}));
    std::vector<uint8_t> bytes = PackParticleMaterialConstants(asset, layout);
    const std::vector<ParticleMaterialValue> values{{"edgeSoftness", 0.25f}, {"baseColorFactor", 7.f}, {"unknown", 9.f}};
    SetParticleMaterialValues(bytes, layout, values);
    float softnessValue = 0.f, red = 0.f;
    std::memcpy(&softnessValue, bytes.data() + 16u, sizeof(float));
    std::memcpy(&red, bytes.data(), sizeof(float));
    CHECK(ctx, softnessValue == 0.25f && red == 1.f);

    // Another value needs a draw of its own.
    const std::string material = "Materials/Smoke.mat";
    ParticleBillboard plain;
    plain.material = &material;
    ParticleBillboard changed = plain;
    changed.materialValues = &values;
    ParticleRenderer renderer;
    renderer.Submit(std::array{plain, plain, changed, changed, plain}, {});
    const auto batches = renderer.PendingBatches();
    CHECK(ctx, batches.size() == 3u && batches[0].materialValues.empty() && batches[1].materialValues == values);
}

void TestBuiltinMeshes(test::TestContext& ctx)
{
    for (const assets::BuiltinMesh shape : assets::kBuiltinMeshes)
    {
        assets::MeshAsset asset;
        CHECK(ctx, assets::MakeBuiltinMesh(assets::BuiltinMeshPath(shape), asset));
        CHECK(ctx, asset.submeshes.size() == 1u && asset.state == assets::AssetState::Loaded);
        const assets::SubMeshData& mesh = asset.submeshes.front();
        const size_t count = mesh.positions.size() / 3u;
        CHECK(ctx, count > 0u && mesh.normals.size() == count * 3u && mesh.uvs.size() == count * 2u && mesh.tangents.size() == count * 4u);
        CHECK(ctx, assets::HasValidTangents(mesh));
        CHECK(ctx, std::all_of(mesh.uvs.begin(), mesh.uvs.end(), [](float uv) { return uv >= -1e-6f && uv <= 1.00001f; }));
        const auto point = [](const std::vector<float>& values, uint32_t i) {
            return math::Vec3{values[i * 3u], values[i * 3u + 1u], values[i * 3u + 2u]};
        };
        bool valid = !mesh.indices.empty() && mesh.indices.size() % 3u == 0u, facing = true, unmirrored = true;
        for (const uint32_t i : mesh.indices)
            valid &= i < count;
        for (size_t t = 0u; valid && t < mesh.indices.size(); t += 3u)
        {
            const uint32_t a = mesh.indices[t], b = mesh.indices[t + 1u], c = mesh.indices[t + 2u];
            const math::Vec3 face = math::Vec3::Cross(point(mesh.positions, b) - point(mesh.positions, a),
                                                      point(mesh.positions, c) - point(mesh.positions, a));
            for (const uint32_t i : {a, b, c})
                facing &= math::Vec3::Dot(face, point(mesh.normals, i)) > 0.f;
            // v runs down, so a readable image turns the other way round than the triangle.
            const float u0 = mesh.uvs[a * 2u], v0 = mesh.uvs[a * 2u + 1u];
            unmirrored &= (mesh.uvs[b * 2u] - u0) * (mesh.uvs[c * 2u + 1u] - v0) -
                          (mesh.uvs[c * 2u] - u0) * (mesh.uvs[b * 2u + 1u] - v0) < 0.f;
        }
        CHECK(ctx, valid);
        CHECK(ctx, facing);
        CHECK(ctx, unmirrored);
    }
    assets::MeshAsset none;
    CHECK(ctx, !assets::MakeBuiltinMesh("@builtin/teapot", none));
    CHECK(ctx, IsPortableAssetPath(assets::BuiltinMeshPath(assets::BuiltinMesh::Cube)));

    // Through the pipeline as every other mesh, made once.
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    const MeshHandle cube = pipeline.LoadMesh("@builtin/cube");
    const auto* loaded = registry.meshes.Get(cube);
    CHECK(ctx, loaded && loaded->state == assets::AssetState::Loaded && loaded->submeshes.size() == 1u);
    CHECK(ctx, pipeline.LoadMesh("@builtin/cube") == cube);
}

void TestLocalSpaceFollowsEmitter(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    for (const bool local : {false, true})
    {
        ecs::World world(reg);
        ParticleEmitterComponent emitter = MakeQuietEmitter();
        emitter.burstCount = 1u;
        emitter.particleLifetime = 100.f;
        emitter.initialVelocity = {1.f, 0.f, 0.f};
        emitter.localSpace = local;
        const EntityID id = AddEmitter(world, emitter, {5.f, 0.f, 0.f});
        ParticleSystem system;
        system.Update(world, 0.f);
        for (int i = 0; i < 10; ++i)
            system.Update(world, 0.1f);
        const auto* particles = system.Particles(id);
        CHECK(ctx, particles && particles->size() == 1u);
        if (!particles || particles->size() != 1u)
            return;
        CHECK(ctx, Near(particles->front().position, {6.f, 0.f, 0.f}, 1e-3f));
        // The emitter jumps and turns by 90 degrees around Y: +X becomes -Z.
        auto* transform = world.Get<WorldTransformComponent>(id);
        transform->position = {0.f, 2.f, 0.f};
        transform->rotation = math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f);
        system.Update(world, 0.f);
        CHECK(ctx, Near(system.Particles(id)->front().position,
                        local ? math::Vec3{0.f, 2.f, -1.f} : math::Vec3{6.f, 0.f, 0.f}, 1e-3f));
        for (int i = 0; i < 10; ++i)
            system.Update(world, 0.1f);
        CHECK(ctx, Near(system.Particles(id)->front().position,
                        local ? math::Vec3{0.f, 2.f, -2.f} : math::Vec3{7.f, 0.f, 0.f}, 1e-3f));
        // Restart and a jump in the same frame: new particles start at the emitter.
        transform->position = {3.f, 0.f, 0.f};
        system.Restart(id);
        system.Update(world, 0.f);
        CHECK(ctx, system.Particles(id)->size() == 1u && Near(system.Particles(id)->front().position, {3.f, 0.f, 0.f}));
    }
}

void TestLookSerialization(test::TestContext& ctx)
{
    ParticleEmitterComponent e{};
    e.startSize = 0.7f;
    e.burstCount = 5u;
    e.burstCountMax = 12u;
    e.tint = {0.9f, 0.5f, 0.4f};
    e.alignment = ParticleAlignment::Upright;
    e.materialValues = {{"edgeSoftness", 0.3f}};
    e.sizeRandom = 0.25f;
    e.colorVariation = {0.1f, 0.2f, 0.3f};
    e.spawnOffset = {1.f, -2.f, 0.5f};
    e.startRotation = -45.f;
    e.rotationRandom = 10.f;
    e.rotationSpeed = 90.f;
    e.rotationSpeedRandom = 5.f;
    e.velocityStretch = 0.05f;
    e.localSpace = true;
    e.softDistance = 0.4f;
    e.lit = true;
    e.renderMode = ParticleRenderMode::Model;
    e.models = {{"Models/Stein.glb#mesh/1", 6.f}, {"Models/Tuer.glb", 0.5f}};
    e.tumble = true;
    e.startDelay = 0.3f;
    e.frameBlend = true;
    e.noiseStrength = 1.5f;
    e.noiseFrequency = 2.f;
    e.noiseScroll = 0.25f;
    e.materialPath = "Materials/Rauch.mat";
    for (const auto blend : {ParticleBlendMode::Alpha, ParticleBlendMode::Additive, ParticleBlendMode::Premultiplied,
                             ParticleBlendMode::Multiply})
    {
        e.blendMode = blend;
        auto reg = MakeParticleRegistry();
        ecs::World world(reg), loaded(reg);
        world.Add<ParticleEmitterComponent>(world.CreateEntity(), e);
        serialization::SceneSerializer ser(world);
        ser.RegisterDefaultHandlers();
        RegisterParticleSerializationHandlers(ser);
        serialization::SceneDeserializer deser(loaded);
        deser.RegisterDefaultHandlers();
        RegisterParticleDeserializationHandlers(deser);
        CHECK(ctx, deser.DeserializeFromJson(ser.SerializeToJson("Look")).success);
        int found = 0;
        loaded.ForEachAlive([&](EntityID id) {
            if (const auto* c = loaded.Get<ParticleEmitterComponent>(id))
            {
                ++found;
                CHECK(ctx, *c == e);
            }
        });
        CHECK_EQ(ctx, found, 1);
    }

    // Files from before these fields: everything neutral. Broken values stay in range.
    std::string error;
    ParticleEmitterComponent old;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(R"({"emitRate":7,"blendMode":"additive"})", error), old);
    ParticleEmitterComponent expected;
    expected.emitRate = 7.f;
    expected.blendMode = ParticleBlendMode::Additive;
    CHECK(ctx, old == expected);
    // Files with one model, and broken entries of the list.
    ParticleEmitterComponent oneModel;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(R"({"modelPath":"Models/car.glb"})", error), oneModel);
    CHECK(ctx, (oneModel.models == std::vector<ParticleModel>{{"Models/car.glb", 1.f}}));
    ParticleEmitterComponent someModels;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(
        R"({"models":[{"path":"a.glb"},{"weight":2},5,{"path":"b.glb","weight":-4}]})", error), someModels);
    CHECK(ctx, (someModels.models == std::vector<ParticleModel>{{"a.glb", 1.f}, {"b.glb", 0.f}}));
    // The former mode "sphere": the ball as a model, others besides it stay but do not show.
    ParticleEmitterComponent ball;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(
        R"({"renderMode":"sphere","models":[{"path":"a.glb","weight":3}]})", error), ball);
    CHECK(ctx, ball.renderMode == ParticleRenderMode::Model &&
               (ball.models == std::vector<ParticleModel>{{kParticleSphereModel, 1.f}, {"a.glb", 0.f}}));
    ParticleEmitterComponent broken;
    ReadParticleEmitterFields(serialization::JsonParser::Parse(
        R"({"sizeRandom":5,"softDistance":-3,"velocityStretch":1e9,"blendMode":"unknown"})", error), broken);
    CHECK(ctx, broken.sizeRandom == 1.f && broken.softDistance == 0.f && broken.velocityStretch == 10.f &&
               broken.blendMode == ParticleBlendMode::Alpha);
}

void TestMaterialBatches(test::TestContext& ctx)
{
    const std::string smoke = "Materials/Smoke.mat", glass = "Materials/Glass.mat";
    std::vector<ParticleBillboard> sorted(5);
    sorted[1].material = &smoke;
    sorted[2].material = &glass;
    sorted[3].softDistance = 0.5f;
    sorted[4].softDistance = 0.5f;
    sorted[4].blendMode = ParticleBlendMode::Multiply;
    ParticleRenderer renderer;
    renderer.Submit(sorted, {});
    const auto batches = renderer.PendingBatches();
    CHECK_EQ(ctx, batches.size(), size_t(5));
    if (batches.size() != 5u)
        return;
    CHECK(ctx, batches[0].material.empty() && !batches[0].scene);
    CHECK(ctx, batches[1].material == smoke && batches[2].material == glass);
    CHECK(ctx, batches[3].scene && batches[3].blend == ParticleBlendMode::Alpha);
    CHECK(ctx, batches[4].scene && batches[4].blend == ParticleBlendMode::Multiply);
}

void TestMaterialDescription(test::TestContext& ctx)
{
    using Node = assets::MaterialNodeType;
    assets::MaterialAsset asset{};
    asset.templateName = "unlit";
    asset.baseColorFactor = {0.5f, 0.25f, 1.f, 0.75f};
    ParticleMaterialData data = DescribeParticleMaterial(asset);
    CHECK(ctx, !data.graph && !data.ownImage && data.constants.featureMask == 0 && data.constants.alphaCutoff < 0.f);
    CHECK(ctx, data.constants.baseColorFactor.y == 0.25f && data.constants.baseColorFactor.w == 0.75f);
    CHECK(ctx, !data.lit);   // the template decides about the light
    for (const char* name : {"lit", "pbr-lit"})
    {
        assets::MaterialAsset litAsset{};
        litAsset.templateName = name;
        CHECK(ctx, DescribeParticleMaterial(litAsset).lit);
    }
    asset.baseColorTexture.path = "Textures/a.png";
    CHECK(ctx, DescribeParticleMaterial(asset).ownImage);

    // Color of the particle in the graph: the emitter does not tint again.
    asset.graph.nodes = {{1, Node::ParticleColor}, {2, Node::ParticleAge}, {3, Node::Opacity, 1, 2}, {4, Node::ParticleRandom}};
    asset.graph.baseColor = 4;
    const int32_t without = DescribeParticleMaterial(asset).constants.featureMask;
    asset.graph.baseColor = 3;
    data = DescribeParticleMaterial(asset);
    CHECK(ctx, data.graph && !data.ownImage && data.constants.graphOutputs.x >= 0.f);
    CHECK_EQ(ctx, data.constants.featureMask, without | 4);

    // Values of an own shader by name, unknown ones 0, never beyond the block.
    renderer::ReflectedConstantBuffer layout{};
    layout.byteSize = 48u;
    const auto field = [&](const char* name, uint32_t offset, uint32_t size) {
        renderer::ReflectedCBField f{};
        f.name = name;
        f.byteOffset = offset;
        f.byteSize = size;
        layout.fields.push_back(f);
    };
    field("baseColorFactor", 0u, 16u);
    field("speed", 16u, 4u);
    field("unknown", 20u, 4u);
    field("tint", 40u, 16u);   // runs past the end
    assets::MaterialParam speed{};
    speed.name = "speed";
    speed.type = assets::MaterialParam::Type::Float;
    speed.value.f[0] = 3.f;
    assets::MaterialParam tint = speed;
    tint.name = "tint";
    tint.type = assets::MaterialParam::Type::Vec4;
    asset.params = {speed, tint};
    const std::vector<uint8_t> bytes = PackParticleMaterialConstants(asset, layout);
    CHECK_EQ(ctx, bytes.size(), size_t(48));
    std::array<float, 12> values{};
    std::memcpy(values.data(), bytes.data(), std::min(bytes.size(), sizeof(values)));
    CHECK(ctx, values[0] == 0.5f && values[3] == 0.75f && values[4] == 3.f && values[5] == 0.f && values[10] == 3.f);

    renderer::ReflectedTextureBindings bindings;
    bindings["tAlbedo"] = 0u;
    bindings["tParticleImage"] = renderer::TexSlots::PassSRV0;
    bindings["shadowMap"] = renderer::TexSlots::ShadowMap;
    std::vector<std::string> asked;
    const auto textures = CollectParticleMaterialTextures(asset, bindings, [&](const std::string& path, assets::TextureLoadRole) {
        asked.push_back(path);
        return TextureHandle::Make(1u, 1u);
    });
    CHECK(ctx, textures.size() == 1u && textures[0].slot == 0u && asked == std::vector<std::string>{"Textures/a.png"});
}

void TestFrameBlending(test::TestContext& ctx)
{
    using enum ParticleFrameAnimation;
    const auto is = [](const ParticleFramePosition& p, uint32_t frame, uint32_t next, float blend) {
        return p.frame == frame && p.next == next && Near(p.blend, blend);
    };
    CHECK(ctx, is(ResolveParticleFramePosition(OverLifetime, 0u, 3u, 0., false, 0.375, 1., 4u), 1u, 2u, 0.5f));
    CHECK(ctx, is(ResolveParticleFramePosition(OverLifetime, 0u, 3u, 0., false, 0.9, 1., 4u), 3u, 3u, 0.f));
    CHECK(ctx, is(ResolveParticleFramePosition(OverLifetime, 3u, 0u, 0., false, 0.375, 1., 4u), 2u, 1u, 0.5f));
    CHECK(ctx, is(ResolveParticleFramePosition(Rate, 0u, 3u, 10., true, 0.375, 1., 4u), 3u, 0u, 0.75f));
    CHECK(ctx, is(ResolveParticleFramePosition(Rate, 0u, 3u, 10., false, 0.375, 1., 4u), 3u, 3u, 0.f));
    CHECK(ctx, ResolveParticleFramePosition(Fixed, 2u, 3u, 10., true, 0.375, 1., 4u).blend == 0.f);
    CHECK(ctx, is(ResolveParticleFramePosition(Rate, 1u, 3u, 10., true, std::numeric_limits<double>::quiet_NaN(), 1., 4u), 1u, 1u, 0.f));

    // The quad carries the place in the next frame; without blending nothing changes.
    ParticleBillboard b{};
    b.size = {1.f, 1.f};
    b.uvRect = {0.f, 0.f, 0.5f, 1.f};
    b.nextUvRect = {0.5f, 0.f, 1.f, 1.f};
    std::array<ParticleVertex, 6> q{};
    CHECK(ctx, BuildParticleQuad(b, 64u, 64u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, q));
    CHECK(ctx, q[0].frameBlend == 0.f && Near(q[2].u, 0.5f));
    b.frameBlend = 0.5f;
    CHECK(ctx, BuildParticleQuad(b, 64u, 64u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, q));
    CHECK(ctx, q[0].frameBlend == 0.5f && Near(q[0].nextU, 0.5f) && Near(q[2].nextU, 1.f) && Near(q[2].nextV, 0.f));
}

void TestStartDelayAndSmoothPicture(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ecs::World world(reg);
    ParticleEmitterComponent emitter{};
    emitter.looping = false;
    emitter.duration = 0.1f;
    emitter.emitRate = 0.f;
    emitter.burstCount = 1u;
    emitter.emitterRadius = 0.f;
    emitter.particleLifetime = 1.f;
    emitter.lifetimeRandom = 0.f;
    emitter.initialVelocity = {6.f, 0.f, 0.f};
    emitter.velocityRandom = {};
    emitter.gravity = {0.f, -9.f, 0.f};
    emitter.drag = 0.5f;
    emitter.startDelay = 0.25f;
    const EntityID id = AddEmitter(world, emitter);
    constexpr float step = 1.f / 60.f;

    ParticleSystem system(1u);
    system.Update(world, 0.f);
    for (int i = 0; i < 14; ++i)
        system.Update(world, step);
    CHECK(ctx, system.ParticleCount(id) == 0u && !system.IsFinished(id));   // waiting is not finished
    system.Update(world, step);
    CHECK_EQ(ctx, system.ParticleCount(id), 1u);
    system.Restart(id);
    system.Update(world, step);
    CHECK_EQ(ctx, system.ParticleCount(id), 0u);   // waits again
    for (int i = 0; i < 20; ++i)
        system.Update(world, step);
    CHECK_EQ(ctx, system.ParticleCount(id), 1u);
    auto warm = emitter;
    warm.looping = warm.prewarm = true;
    CHECK(ctx, warm.EffectiveStartDelay() == 0.f && emitter.EffectiveStartDelay() == 0.25f);

    // Between two steps the picture moves evenly and arrives where the next step is.
    std::vector<ParticleBillboard> alpha, additive;
    const auto place = [&](float ahead) {
        system.SetPictureOffset(ahead, step);
        system.CollectBillboards({}, alpha, additive);
        const auto& all = alpha.empty() ? additive : alpha;
        return all.empty() ? math::Vec3{} : all[0].position;
    };
    const math::Vec3 from = place(0.f), half = place(step * 0.5f), to = place(step);
    CHECK(ctx, from.x < half.x && half.x < to.x && Near(half, (from + to) * 0.5f));
    CHECK(ctx, Near((*system.Particles(id))[0].position, from));   // the simulation stays where it is
    system.Update(world, step);
    CHECK(ctx, Near(place(0.f), to));
}

// Turbulence bends the flight softly, repeatably and within its strength.
void TestTurbulence(test::TestContext& ctx)
{
    auto reg = MakeParticleRegistry();
    ParticleEmitterComponent emitter{};
    emitter.looping = false;
    emitter.emitRate = 0.f;
    emitter.burstCount = 20u;
    emitter.particleLifetime = 10.f;
    emitter.lifetimeRandom = 0.f;
    emitter.gravity = {};
    constexpr float step = 1.f / 60.f;
    const auto fly = [&](float strength) {
        ecs::World world(reg);
        ParticleEmitterComponent e = emitter;
        e.noiseStrength = strength;
        const EntityID id = AddEmitter(world, e);
        ParticleSystem system(5u);
        std::vector<std::vector<math::Vec3>> path;
        for (int i = 0; i < 60; ++i)
        {
            system.Update(world, step);
            path.emplace_back();
            for (const Particle& particle : *system.Particles(id))
                path.back().push_back(particle.position);
        }
        return path;
    };
    const auto calm = fly(0.f), bent = fly(2.f), again = fly(2.f);
    bool same = true, bounded = true, soft = true, moved = true;
    for (size_t p = 0u; p < calm[0].size(); ++p)
    {
        math::Vec3 last{};
        for (size_t i = 0u; i < calm.size(); ++i)
        {
            same &= bent[i][p] == again[i][p];
            if (i == 0u)
                continue;
            // The part of the velocity that is not the calm flight.
            const math::Vec3 swerve = ((bent[i][p] - bent[i - 1u][p]) - (calm[i][p] - calm[i - 1u][p])) * (1.f / step);
            bounded &= std::fabs(swerve.x) <= 2.01f && std::fabs(swerve.y) <= 2.01f && std::fabs(swerve.z) <= 2.01f;
            if (i > 1u)
                soft &= (swerve - last).LengthSq() < 0.6f * 0.6f;
            last = swerve;
        }
        moved &= (bent.back()[p] - calm.back()[p]).LengthSq() > 1e-4f;
    }
    CHECK_EQ(ctx, calm[0].size(), size_t(20));
    CHECK(ctx, same && bounded && soft && moved);

    // The picture between steps follows the swerve too, and broken values do no harm.
    ecs::World world(reg);
    emitter.noiseStrength = 3.f;
    const EntityID id = AddEmitter(world, emitter);
    ParticleSystem system(5u);
    system.Update(world, step);
    system.Update(world, step);
    std::vector<ParticleBillboard> alpha, additive;
    system.SetPictureOffset(step, step);
    system.CollectBillboards({}, alpha, additive);
    system.Update(world, step);
    const auto& shown = alpha.empty() ? additive : alpha;
    bool meets = shown.size() == 20u;
    for (const Particle& particle : *system.Particles(id))
        meets &= std::any_of(shown.begin(), shown.end(), [&](const ParticleBillboard& b) { return Near(b.position, particle.position); });
    CHECK(ctx, meets);
    world.Get<ParticleEmitterComponent>(id)->noiseFrequency = 1e30f;
    world.Get<ParticleEmitterComponent>(id)->noiseScroll = std::numeric_limits<float>::quiet_NaN();
    system.Update(world, step);
    bool finite = true;
    for (const Particle& particle : *system.Particles(id))
        finite &= std::isfinite(particle.position.x) && std::isfinite(particle.position.y) && std::isfinite(particle.position.z);
    CHECK(ctx, finite);
}

void TestSpheresAndModels(test::TestContext& ctx)
{
    // The ball: outward, counterclockwise from outside, image middle on -Z.
    const ParticleMeshData sphere = MakeParticleSphere();
    CHECK(ctx, !sphere.indices.empty() && sphere.indices.size() % 3u == 0u);
    bool outward = true, valid = true;
    for (size_t i = 0u; i + 2u < sphere.indices.size(); i += 3u)
    {
        valid &= std::max({sphere.indices[i], sphere.indices[i + 1u], sphere.indices[i + 2u]}) < sphere.vertices.size();
        if (!valid)
            break;
        const math::Vec3 a = sphere.vertices[sphere.indices[i]].position, b = sphere.vertices[sphere.indices[i + 1u]].position,
                         c = sphere.vertices[sphere.indices[i + 2u]].position;
        outward &= math::Vec3::Dot(math::Vec3::Cross(b - a, c - a), a + b + c) > 0.f;
    }
    CHECK(ctx, valid && outward);
    for (const auto& vertex : sphere.vertices)
    {
        CHECK(ctx, Near(vertex.position.Length(), 0.5f, 1e-4f) && Near(vertex.position * 2.f, vertex.normal, 1e-4f));
        if (vertex.u == 0.5f && vertex.v == 0.5f)
            CHECK(ctx, Near(vertex.normal, {0.f, 0.f, -1.f}, 1e-4f));
    }

    // Parts of a model become one mesh; a broken part is left out.
    assets::MeshAsset asset{};
    assets::SubMeshData part{};
    part.positions = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    part.normals = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    part.uvs = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    part.indices = {0u, 1u, 2u};
    asset.submeshes = {part, part, part};
    asset.submeshes[1].indices = {0u, 1u, 7u};
    const ParticleMeshData model = MakeParticleMesh(asset);
    CHECK(ctx, model.vertices.size() == 6u && model.indices == std::vector<uint32_t>({0u, 1u, 2u, 3u, 4u, 5u}));
    CHECK(ctx, model.vertices.size() == 6u && model.vertices[4].u == 1.f && Near(model.vertices[4].normal, {0.f, 0.f, 1.f}));
    asset.submeshes.resize(2u);
    asset.submeshes.erase(asset.submeshes.begin());
    CHECK(ctx, MakeParticleMesh(asset).vertices.empty());

    // They stand as the emitter did at birth; with local space they turn with it.
    const math::Quat quarter = math::Quat::FromEulerDeg(0.f, 90.f, 0.f);
    const auto forward = [](const ParticleBillboard& b) { return b.orientation.Rotate({0.f, 0.f, -1.f}); };
    const auto collect = [](ParticleSystem& system) {
        std::vector<ParticleBillboard> alpha, additive;
        system.CollectBillboards({0.f, 0.f, 10.f}, alpha, additive);
        alpha.insert(alpha.end(), additive.begin(), additive.end());
        return alpha;
    };
    for (const bool local : {false, true})
    {
        auto reg = MakeParticleRegistry();
        ecs::World world(reg);
        ParticleEmitterComponent e = MakeQuietEmitter();
        e.burstCount = 1u;
        e.particleLifetime = 10.f;
        e.renderMode = ParticleRenderMode::Model;
        e.models = {{kParticleSphereModel}};
        e.localSpace = local;
        const EntityID id = AddEmitter(world, e);
        world.Get<WorldTransformComponent>(id)->rotation = quarter;
        ParticleSystem system;
        system.Update(world, 0.01f);
        auto shown = collect(system);
        CHECK_EQ(ctx, shown.size(), size_t(1));
        if (shown.empty())
            continue;
        CHECK(ctx, shown[0].mode == ParticleRenderMode::Model && Near(forward(shown[0]), quarter.Rotate({0.f, 0.f, -1.f}), 1e-3f));
        world.Get<WorldTransformComponent>(id)->rotation = quarter * quarter;
        system.Update(world, 0.01f);
        shown = collect(system);
        CHECK(ctx, !shown.empty() && Near(forward(shown[0]), (local ? quarter * quarter : quarter).Rotate({0.f, 0.f, -1.f}), 1e-3f));
    }

    // Stretched: forward along the flight, also straight backwards. Tumbling: own axes.
    for (const math::Vec3 flight : {math::Vec3{0.f, 3.f, 0.f}, math::Vec3{0.f, 0.f, 3.f}, math::Vec3{0.f, 0.f, -3.f}, math::Vec3{2.f, -1.f, 0.5f}})
    {
        auto reg = MakeParticleRegistry();
        ecs::World world(reg);
        ParticleEmitterComponent e = MakeQuietEmitter();
        e.burstCount = 1u;
        e.particleLifetime = 10.f;
        e.renderMode = ParticleRenderMode::Model;
        e.models = {{kParticleSphereModel}};
        e.initialVelocity = flight;
        e.velocityStretch = 0.5f;
        (void)AddEmitter(world, e);
        ParticleSystem system;
        system.Update(world, 0.01f);
        const auto shown = collect(system);
        CHECK(ctx, shown.size() == 1u && Near(forward(shown[0]), flight * (1.f / flight.Length()), 1e-3f));
    }
    {
        auto reg = MakeParticleRegistry();
        ecs::World world(reg);
        ParticleEmitterComponent e = MakeQuietEmitter();
        e.burstCount = 2u;
        e.particleLifetime = 10.f;
        e.renderMode = ParticleRenderMode::Model;
        e.models = {{kParticleSphereModel}};
        e.startRotation = 90.f;
        const EntityID id = AddEmitter(world, e);
        ParticleSystem system;
        system.Update(world, 0.01f);
        auto shown = collect(system);
        const math::Vec3 up{0.f, 1.f, 0.f};
        CHECK(ctx, shown.size() == 2u && Near(shown[0].orientation.Rotate(up), up, 1e-3f) && Near(forward(shown[0]), {-1.f, 0.f, 0.f}, 1e-3f));
        world.Get<ParticleEmitterComponent>(id)->tumble = true;
        system.Update(world, 0.01f);
        shown = collect(system);
        CHECK(ctx, shown.size() == 2u && !Near(shown[0].orientation.Rotate(up), shown[1].orientation.Rotate(up), 1e-2f));
    }

    // What the GPU gets, and draws only shared by equal looks.
    ParticleBillboard ball{};
    const std::string sphereModel = kParticleSphereModel;
    ball.mode = ParticleRenderMode::Model;
    ball.model = &sphereModel;
    ball.position = {1.f, 2.f, 3.f};
    ball.size = {2.f, 4.f};
    ball.orientation = quarter;
    ball.color = {1.f, 1.f, 1.f, 1.f};
    ball.uvRect = {0.5f, 0.f, 1.f, 0.5f};
    ParticleInstance instance;
    CHECK(ctx, BuildParticleInstance(ball, 0u, 0u, instance));
    const math::Vec3 x = quarter.Rotate({2.f, 0.f, 0.f});
    CHECK(ctx, Near(instance.axisX, {x.x, x.y, x.z, 1.f}) && Near(instance.axisY, {0.f, 4.f, 0.f, 2.f}) &&
               instance.axisZ.w == 3.f && Near(instance.uvRect, {0.5f, 0.f, 1.f, 0.5f}));
    ParticleRenderer renderer;
    const std::string stone = "Models/Stein.glb";
    ParticleBillboard image{};
    image.size = {1.f, 1.f};
    image.color = {1.f, 1.f, 1.f, 1.f};
    ParticleBillboard rock = ball;
    rock.model = nullptr;
    ParticleBillboard empty = rock;   // no model chosen: nothing to draw
    rock.model = &stone;
    const std::array list{ball, ball, image, rock, empty, ball};
    renderer.Submit(list, {});
    const auto batches = renderer.PendingBatches();
    CHECK_EQ(ctx, renderer.PendingParticleCount(), 5u);
    CHECK(ctx, batches.size() == 4u && batches[0].instanceCount == 2u && batches[1].vertexCount == 6u &&
               batches[2].model == stone && batches[2].firstInstance == 2u && batches[3].firstInstance == 3u);
}

// Several models in one emitter: each particle keeps one, as often as its weight says.
void TestSeveralModels(test::TestContext& ctx)
{
    const std::vector<ParticleModel> models{{"door", 6.f}, {"", 5.f}, {"never", 0.f}, {"wheel", 3.f}};
    const ParticleModelPicker picker(models);
    const auto name = [&](float value) {
        const ParticleModel* model = picker.Pick(value);
        return model ? model->path : std::string{};
    };
    CHECK(ctx, name(0.f) == "door" && name(0.66f) == "door" && name(0.67f) == "wheel" && name(0.99999994f) == "wheel");
    const std::vector<ParticleModel> none, never{{"never", 0.f}};
    CHECK(ctx, !ParticleModelPicker(none).Pick(0.5f) && !ParticleModelPicker(never).Pick(0.f));

    for (const ParticleBlendMode blend : {ParticleBlendMode::Alpha, ParticleBlendMode::Additive})
    {
        auto reg = MakeParticleRegistry();
        ecs::World world(reg);
        ParticleEmitterComponent e = MakeQuietEmitter();
        e.maxParticles = 3000u;
        e.burstCount = 3000u;
        e.particleLifetime = 10.f;
        e.renderMode = ParticleRenderMode::Model;
        e.blendMode = blend;
        e.models = models;
        (void)AddEmitter(world, e);
        ParticleSystem system;
        std::vector<ParticleBillboard> alpha, additive;
        const auto look = [&](size_t& doors, size_t& wheels, size_t& changes) {
            system.Update(world, 0.01f);
            system.CollectBillboards(math::Vec3{}, alpha, additive);
            const auto& shown = blend == ParticleBlendMode::Alpha ? alpha : additive;
            doors = wheels = changes = 0u;
            for (size_t i = 0; i < shown.size(); ++i)
            {
                doors += shown[i].model && *shown[i].model == "door";
                wheels += shown[i].model && *shown[i].model == "wheel";
                changes += i > 0u && shown[i].model != shown[i - 1u].model;
            }
        };
        size_t doors = 0u, wheels = 0u, changes = 0u, doorsLater = 0u, wheelsLater = 0u;
        look(doors, wheels, changes);
        CHECK_EQ(ctx, doors + wheels, 3000u);
        CHECK(ctx, doors > 1880u && doors < 2120u);   // 2 of 3, 26 is one standard deviation
        if (blend == ParticleBlendMode::Additive)
            CHECK_EQ(ctx, changes, 1u);               // grouped: one draw call per model
        look(doorsLater, wheelsLater, changes);
        CHECK(ctx, doorsLater == doors && wheelsLater == wheels);
    }
}

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
// Draws one pixel with a particle fragment shader on WARP.
class ParticlePixel
{
public:
    struct Input
    {
        math::Vec4 color{1.f, 1.f, 1.f, 1.f};
        math::Vec4 particle{};                    // age, random, soft distance, lit
        math::Vec4 image{1.f, 1.f, 1.f, 1.f};     // the emitter image: this frame ..
        math::Vec4 nextImage{1.f, 1.f, 1.f, 1.f}; // .. and the next one
        float frameBlend = 0.f;
        ParticleBlendMode blend = ParticleBlendMode::Alpha;
        uint32_t scene = 0u;
        float pixelDepth = 0.5f, sceneDepth = 0.f;
        math::Vec4 depthParams{0.f, 0.f, 0.f, 1.f};
        ParticleMaterialConstants material{};
        std::vector<float> frame;                 // PerFrame
    };

    bool Initialize()
    {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                     &m_device, nullptr, &m_context)))
            return false;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_target)) ||
            FAILED(m_device->CreateRenderTargetView(m_target.Get(), nullptr, &m_rtv)))
            return false;
        desc.BindFlags = 0u;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_readback)))
            return false;
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        return SUCCEEDED(m_device->CreateRasterizerState(&raster, &m_raster)) &&
               SUCCEEDED(m_device->CreateSamplerState(&sampler, &m_sampler));
    }

    bool Compile(const std::string& source, std::string& error)
    {
        assets::ShaderAsset vs{}, ps{};
        vs.debugName = "ParticlePixelVS";
        vs.stage = assets::ShaderStage::Vertex;
        ps.debugName = "ParticlePixelPS";
        ps.stage = assets::ShaderStage::Fragment;
        vs.sourceLanguage = ps.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        ps.sourceCode = source;
        // Outputs in the order of the vertex shader in ParticleRenderer.cpp.
        vs.sourceCode = R"(cbuffer C : register(b4) { float4 color; float4 particle; float4 depth; };
struct V { float4 p : SV_POSITION; float3 w : TEXCOORD1; float3 n : TEXCOORD2; float2 t : TEXCOORD0; float2 i : TEXCOORD4;
           float4 c : COLOR0; float4 d : TEXCOORD3; float3 e : TEXCOORD5; float3 f : TEXCOORD6; };
V main(uint id : SV_VertexID)
{
    V o; o.p = float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, depth.x, 1); o.w = float3(0, 0, 0); o.n = float3(0, 1, 0);
    o.t = float2(0.5, 0.5); o.i = float2(0.25, 0.5); o.e = float3(0.75, 0.5, depth.y); o.c = color; o.d = particle; o.f = float3(0, 0, 0); return o;
})";
        assets::CompiledShaderArtifact v{}, p{};
        m_vertex.Reset();
        m_pixel.Reset();
        return renderer::ShaderCompiler::CompileForTarget(vs, assets::ShaderTargetProfile::DirectX11_SM5, v, &error) &&
               renderer::ShaderCompiler::CompileForTarget(ps, assets::ShaderTargetProfile::DirectX11_SM5, p, &error) &&
               SUCCEEDED(m_device->CreateVertexShader(v.bytecode.data(), v.bytecode.size(), nullptr, &m_vertex)) &&
               SUCCEEDED(m_device->CreatePixelShader(p.bytecode.data(), p.bytecode.size(), nullptr, &m_pixel));
    }

    math::Vec4 Draw(const Input& in)
    {
        constexpr float bad = -12345.f;
        math::Vec4 result{bad, bad, bad, bad};
        const float vertex[12] = {in.color.x, in.color.y, in.color.z, in.color.w, in.particle.x, in.particle.y,
                                  in.particle.z, in.particle.w, in.pixelDepth, in.frameBlend};
        struct Pass { math::Mat4 viewProjection; math::Vec4 depth; uint32_t blend, scene; float pad[2]; } pass{};
        pass.depth = in.depthParams;
        pass.blend = static_cast<uint32_t>(in.blend);
        pass.scene = in.scene;
        std::vector<float> frame = in.frame;
        frame.resize(16384u, 0.f);
        const math::Vec4 frames[2] = {in.image, in.nextImage};
        const auto b0 = Buffer(frame.data(), frame.size() * sizeof(float));
        const auto b2 = Buffer(&in.material, sizeof(in.material));
        const auto b3 = Buffer(&pass, sizeof(pass));
        const auto b4 = Buffer(vertex, sizeof(vertex));
        const auto image = Texel(frames, DXGI_FORMAT_R32G32B32A32_FLOAT, 32u, 2u);
        const auto depth = Texel(&in.sceneDepth, DXGI_FORMAT_R32_FLOAT, 4u);
        if (!b0 || !b2 || !b3 || !b4 || !image || !depth || !m_pixel)
            return result;
        ID3D11Buffer* buffers[] = {b0.Get(), nullptr, b2.Get(), b3.Get()};
        m_context->PSSetConstantBuffers(0u, 4u, buffers);
        m_context->VSSetConstantBuffers(4u, 1u, b4.GetAddressOf());
        ID3D11SamplerState* samplers[] = {m_sampler.Get(), m_sampler.Get()};
        m_context->PSSetSamplers(0u, 2u, samplers);
        m_context->PSSetShaderResources(8u, 1u, image.GetAddressOf());
        m_context->PSSetShaderResources(22u, 1u, depth.GetAddressOf());
        m_context->VSSetShader(m_vertex.Get(), nullptr, 0u);
        m_context->PSSetShader(m_pixel.Get(), nullptr, 0u);
        m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_context->RSSetState(m_raster.Get());
        const D3D11_VIEWPORT viewport{0.f, 0.f, 1.f, 1.f, 0.f, 1.f};
        m_context->RSSetViewports(1u, &viewport);
        m_context->ClearRenderTargetView(m_rtv.Get(), &result.x);
        m_context->OMSetRenderTargets(1u, m_rtv.GetAddressOf(), nullptr);
        m_context->Draw(3u, 0u);
        m_context->OMSetRenderTargets(0u, nullptr, nullptr);
        m_context->CopyResource(m_readback.Get(), m_target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(m_context->Map(m_readback.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)))
        {
            std::memcpy(&result, mapped.pData, sizeof(result));
            m_context->Unmap(m_readback.Get(), 0u);
        }
        return result;
    }

private:
    template<typename T> using ComPtr = Microsoft::WRL::ComPtr<T>;

    ComPtr<ID3D11Buffer> Buffer(const void* data, size_t size)
    {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(size);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const D3D11_SUBRESOURCE_DATA init{data, 0u, 0u};
        ComPtr<ID3D11Buffer> buffer;
        (void)m_device->CreateBuffer(&desc, &init, &buffer);
        return buffer;
    }
    ComPtr<ID3D11ShaderResourceView> Texel(const void* data, DXGI_FORMAT format, UINT size, UINT width = 1u)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
        desc.Width = width;
        desc.Format = format;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{data, size, 0u};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (SUCCEEDED(m_device->CreateTexture2D(&desc, &init, &texture)))
            (void)m_device->CreateShaderResourceView(texture.Get(), nullptr, &view);
        return view;
    }

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<ID3D11Texture2D> m_target, m_readback;
    ComPtr<ID3D11RenderTargetView> m_rtv;
    ComPtr<ID3D11RasterizerState> m_raster;
    ComPtr<ID3D11SamplerState> m_sampler;
    ComPtr<ID3D11VertexShader> m_vertex;
    ComPtr<ID3D11PixelShader> m_pixel;
};

void TestShaderPixels(test::TestContext& ctx)
{
    ParticlePixel pixel;
    CHECK(ctx, pixel.Initialize());
    std::string error;
    const std::string include = "#include \"particle.ps.hlsl\"\n";
    const auto compile = [&](const std::string& source) {
        error.clear();
        const bool ok = pixel.Compile(source, error);
        if (!ok)
            std::fprintf(stderr, "Particle pixel: %s\n", error.c_str());
        CHECK(ctx, ok);
        return ok;
    };
    ParticlePixel::Input base;
    base.color = {2.f, 0.5f, 1.f, 0.5f};
    base.image = {0.5f, 1.f, 0.25f, 0.5f};

    // Image times color, as before materials existed.
    if (compile(include))
    {
        auto in = base;
        CHECK(ctx, Near(pixel.Draw(in), {1.f, 0.5f, 0.25f, 0.25f}));
        in.blend = ParticleBlendMode::Additive;
        CHECK(ctx, Near(pixel.Draw(in), {1.f, 0.5f, 0.25f, 0.25f}));
        in.blend = ParticleBlendMode::Premultiplied;   // the image brings its own opacity
        CHECK(ctx, Near(pixel.Draw(in), {0.5f, 0.25f, 0.125f, 0.25f}));
        in.blend = ParticleBlendMode::Multiply;        // white where nothing covers
        CHECK(ctx, Near(pixel.Draw(in), {1.f, 0.875f, 0.8125f, 1.f}));

        // Between two frames: the share counts, clear parts bring no color.
        auto between = base;
        between.color = {1.f, 1.f, 1.f, 1.f};
        between.image = {1.f, 0.f, 0.f, 1.f};
        between.nextImage = {0.f, 0.f, 1.f, 1.f};
        CHECK(ctx, Near(pixel.Draw(between), {1.f, 0.f, 0.f, 1.f}));
        between.frameBlend = 0.25f;
        CHECK(ctx, Near(pixel.Draw(between), {0.75f, 0.f, 0.25f, 1.f}));
        between.nextImage = {0.f, 1.f, 0.f, 0.f};
        CHECK(ctx, Near(pixel.Draw(between), {1.f, 0.f, 0.f, 0.75f}));
        between.blend = ParticleBlendMode::Premultiplied;
        CHECK(ctx, Near(pixel.Draw(between), {0.75f, 0.25f, 0.f, 0.75f}));
    }

    if (compile("#define KROM_PARTICLE_SCENE 1\n" + include))
    {
        // Reversed depth with the distances 0.1 .. 100, camera looks along -Z.
        const float n = 0.1f, f = 100.f;
        const auto depthAt = [&](float distance) { return n * (f - distance) / (distance * (f - n)); };
        auto in = base;
        in.color = in.image = {1.f, 1.f, 1.f, 1.f};
        in.depthParams = {n / (f - n), n * f / (f - n), -1.f, 0.f};
        in.pixelDepth = depthAt(5.f);
        in.particle.z = 0.5f;
        in.scene = 1u;
        for (const auto& [distance, fade] : {std::pair{5.f, 0.f}, {5.25f, 0.5f}, {5.5f, 1.f}, {9.f, 1.f}})
        {
            in.sceneDepth = depthAt(distance);
            CHECK(ctx, Near(pixel.Draw(in).w, fade, 5e-3f));
        }
        in.sceneDepth = 0.f;   // sky behind
        CHECK(ctx, Near(pixel.Draw(in).w, 1.f));
        in.sceneDepth = depthAt(5.25f);
        in.blend = ParticleBlendMode::Multiply;   // fades to white, not to black
        in.color = {0.f, 0.f, 0.f, 1.f};
        CHECK(ctx, Near(pixel.Draw(in), {0.5f, 0.5f, 0.5f, 1.f}, 5e-3f));
        in.scene = 0u;         // no depth in this pass: hard edge
        CHECK(ctx, Near(pixel.Draw(in), {0.f, 0.f, 0.f, 1.f}));

        // Light: ambient, then a sun from above on the normal (0, 1, 0).
        auto lit = base;
        lit.color = lit.image = {1.f, 1.f, 1.f, 1.f};
        lit.scene = 2u;
        lit.frame.resize(16384u, 0.f);
        const size_t ambient = 4u * 16u + 4u * 4u, counts = ambient + 4u, light = counts + 4u;
        lit.frame[ambient] = 0.5f;
        lit.frame[ambient + 1u] = 0.25f;
        lit.frame[ambient + 3u] = 0.5f;
        CHECK(ctx, Near(pixel.Draw(lit), {1.f, 1.f, 1.f, 1.f}));   // emitter without light
        lit.particle.w = 1.f;
        CHECK(ctx, Near(pixel.Draw(lit), {0.25f, 0.125f, 0.f, 1.f}));
        const uint32_t one = 1u;
        std::memcpy(&lit.frame[counts], &one, sizeof(one));
        lit.frame[light + 1u] = -1.f;                                 // direction of the sun
        lit.frame[light + 8u + 2u] = 1.f;                             // blue
        lit.frame[light + 8u + 3u] = 3.14159265f;
        CHECK(ctx, Near(pixel.Draw(lit), {0.25f, 0.125f, 1.f, 1.f}));
        lit.frame[light + 1u] = 1.f;                                  // from below: the far side
        CHECK(ctx, Near(pixel.Draw(lit), {0.25f, 0.125f, 0.f, 1.f}));
        auto standIn = lit;                                           // for a material not there yet
        standIn.particle.w = 2.f;
        CHECK(ctx, Near(pixel.Draw(standIn), {1.f, 1.f, 1.f, 1.f}));
        lit.scene = 0u;                                               // frame without scene data
        CHECK(ctx, Near(pixel.Draw(lit), {1.f, 1.f, 1.f, 1.f}));
    }

    assets::MaterialAsset asset{};
    asset.templateName = "unlit";
    asset.baseColorFactor = {0.5f, 1.f, 1.f, 0.5f};
    if (compile("#define KROM_PARTICLE_MATERIAL 1\n" + include))
    {
        auto in = base;
        in.material = DescribeParticleMaterial(asset).constants;
        CHECK(ctx, Near(pixel.Draw(in), {0.5f, 0.5f, 0.25f, 0.125f}));
        in.material.emissiveFactor = {1.f, 0.f, 0.f, 0.f};            // tinted by the particle
        CHECK(ctx, Near(pixel.Draw(in), {2.5f, 0.5f, 0.25f, 0.125f}));
    }
    if (compile("#define KROM_PARTICLE_SCENE 1\n#define KROM_PARTICLE_MATERIAL 1\n#define KROM_PARTICLE_SURFACE 1\n" + include))
    {
        // Sun and camera straight above the surface.
        auto in = base;
        in.color = in.image = {1.f, 1.f, 1.f, 1.f};
        in.scene = 2u;
        in.particle.w = 2.f;
        in.frame.resize(16384u, 0.f);
        const size_t camera = 4u * 16u, counts = camera + 5u * 4u, light = counts + 4u;
        const uint32_t one = 1u;
        std::memcpy(&in.frame[counts], &one, sizeof(one));
        in.frame[camera + 1u] = 5.f;
        in.frame[light + 1u] = -1.f;
        in.frame[light + 8u] = in.frame[light + 9u] = in.frame[light + 10u] = 1.f;
        in.frame[light + 11u] = 3.14159265f;
        assets::MaterialAsset look{};
        look.templateName = "pbr-lit";
        look.baseColorFactor = {0.5f, 0.25f, 1.f, 1.f};
        look.roughnessFactor = 1.f;
        // Facing: D = 1 / pi, V = 1 / 4, so the gloss is F0 / 4.
        look.metallicFactor = 0.f;
        in.material = DescribeParticleMaterial(look).constants;
        CHECK(ctx, Near(pixel.Draw(in), {0.51f, 0.26f, 1.01f, 1.f}, 3e-3f));
        look.metallicFactor = 1.f;
        in.material = DescribeParticleMaterial(look).constants;
        CHECK(ctx, Near(pixel.Draw(in), {0.125f, 0.0625f, 0.25f, 1.f}, 3e-3f));
        look.roughnessFactor = 0.5f;                                  // sixteen times as tight
        in.material = DescribeParticleMaterial(look).constants;
        CHECK(ctx, Near(pixel.Draw(in), {2.f, 1.f, 4.f, 1.f}, 3e-2f));
        in.frame[light + 1u] = 1.f;                                   // sun from below: dark
        CHECK(ctx, Near(pixel.Draw(in), {0.f, 0.f, 0.f, 1.f}));
    }
    if (compile("#define KROM_PARTICLE_MATERIAL 1\n#define KROM_MATERIAL_GRAPH 1\n" + include))
    {
        using Node = assets::MaterialNodeType;
        asset.graph.nodes = {{1, Node::ParticleColor}, {2, Node::ParticleAge}, {3, Node::ParticleRandom},
                             {4, Node::Opacity, 1, 2}, {5, Node::Opacity, 3, 2}};
        for (auto& node : asset.graph.nodes)
            node.value = {1.f, 1.f, 1.f};
        auto in = base;
        in.image = {1.f, 1.f, 1.f, 1.f};
        in.color.w = 1.f;
        in.particle = {0.25f, 0.75f, 0.f, 0.f};
        asset.graph.baseColor = 4u;                                    // own color: not tinted twice
        in.material = DescribeParticleMaterial(asset).constants;
        CHECK(ctx, Near(pixel.Draw(in), {2.f, 0.5f, 1.f, 0.125f}));   // age times the opacity of the material
        asset.graph.baseColor = 5u;                                    // random number, tinted by the emitter
        in.material = DescribeParticleMaterial(asset).constants;
        CHECK(ctx, Near(pixel.Draw(in), {1.5f, 0.375f, 0.75f, 0.125f}));
    }

    // The example of doc/PARTICLE_MATERIALS.md.
    if (compile(R"(#include "krom_particle.hlsl"
cbuffer PerMaterial : register(b2) { float4 baseColorFactor; };
float4 main(KromParticleInput IN) : SV_TARGET
{
    const float4 image = KromParticleImage(IN);
    const float3 rgb = IN.color.rgb * image.rgb * baseColorFactor.rgb * KromParticleLight(IN);
    return KromParticleOutput(IN, rgb, IN.color.a * image.a * KromParticleSoftEdge(IN));
})"))
    {
        auto in = base;
        in.material.baseColorFactor = {0.5f, 1.f, 1.f, 1.f};
        CHECK(ctx, Near(pixel.Draw(in), {0.5f, 0.5f, 0.25f, 0.25f}));
    }
}
#endif

// Sizes for the visibility test; the files are known unless a test says otherwise.
struct TestSizes final : ParticleSizeSource
{
    float aspect = 1.f, radius = 0.5f;
    bool known = true;
    std::optional<float> TextureAspect(const std::string&) const override { return known ? std::optional<float>(aspect) : std::nullopt; }
    std::optional<float> ModelRadius(const std::string&) const override { return known ? std::optional<float>(radius) : std::nullopt; }
};

// Camera at the origin that looks at the box from low to high.
ParticleFrustum BoxFrustum(const math::Vec3& low, const math::Vec3& high, const ParticleSizeSource& sizes)
{
    return {{math::Vec4{1.f, 0.f, 0.f, -low.x}, math::Vec4{-1.f, 0.f, 0.f, high.x}, math::Vec4{0.f, 1.f, 0.f, -low.y},
             math::Vec4{0.f, -1.f, 0.f, high.y}, math::Vec4{0.f, 0.f, 1.f, -low.z}, math::Vec4{0.f, 0.f, -1.f, high.z}}, &sizes};
}

// One frame of a game: a step, then the picture of each camera. Returns the pictures' particles.
size_t PlayFrame(ParticleSystem& system, ecs::World& world, std::initializer_list<ParticleFrustum> cameras, float dt = 0.05f)
{
    std::vector<ParticleBillboard> alpha, additive;
    size_t drawn = 0u;
    system.Update(world, dt);
    for (const ParticleFrustum& camera : cameras)
    {
        system.CollectBillboards({}, alpha, additive, &camera);
        drawn += alpha.size() + additive.size();
    }
    return drawn;
}

// Looping emitters nobody sees stand still; everything that has to go on does.
void TestPauseUnseenEmitters(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    const TestSizes sizes;
    const ParticleFrustum here = BoxFrustum({-5.f, -5.f, -5.f}, {5.f, 5.f, 5.f}, sizes);
    const ParticleFrustum there = BoxFrustum({95.f, -5.f, -5.f}, {105.f, 5.f, 5.f}, sizes);
    const math::Vec3 distant{100.f, 0.f, 0.f};

    ParticleEmitterComponent fire = MakeQuietEmitter();
    fire.emitRate = 40.f;
    fire.particleLifetime = 0.5f;
    const EntityID close = AddEmitter(world, fire), away = AddEmitter(world, fire, distant), moving = AddEmitter(world, fire, distant);
    const EntityID hidden = AddEmitter(world, fire), scripted = AddEmitter(world, fire, distant);
    ParticleEmitterComponent once = fire;
    once.looping = false;
    once.duration = 1.f;
    const EntityID shot = AddEmitter(world, once, distant);
    ParticleEmitterComponent off = fire;
    const EntityID stopped = AddEmitter(world, off, distant);
    world.Add<VisibilityComponent>(hidden, VisibilityComponent{});
    world.Get<VisibilityComponent>(hidden)->visible = false;

    ParticleSystem system;
    system.SetPauseUnseen(true);
    ParticleScriptService service(system, world);
    PlayFrame(system, world, {here});
    CHECK(ctx, !system.IsPaused(away));                  // first runs through a whole life
    CHECK(ctx, service.Stop(stopped, false));
    const ParticleID own = service.SpawnParticle(scripted, distant);
    CHECK(ctx, own.IsValid());
    const auto frame = [&](std::initializer_list<ParticleFrustum> cameras) {
        world.Get<WorldTransformComponent>(moving)->position.z += 0.01f;
        return PlayFrame(system, world, cameras);
    };
    for (int i = 0; i < 8; ++i)
        (void)frame({here});
    CHECK(ctx, !system.IsPaused(away) && !system.IsPaused(scripted) && system.IsParticleAlive(own));
    for (int i = 0; i < 30; ++i)
        (void)frame({here});
    CHECK(ctx, system.IsPaused(away) && system.IsPaused(hidden));
    CHECK(ctx, system.IsPaused(scripted) && !system.IsParticleAlive(own));   // its own particle ended first
    CHECK(ctx, !system.IsPaused(close) && !system.IsPaused(moving));
    CHECK(ctx, system.IsFinished(shot) && system.IsFinished(stopped));
    CHECK(ctx, system.ParticleCount(away) >= 18u);       // stands still fully grown

    // Nothing moves until a camera looks there; then all is there at once and goes on.
    const Particle still = system.Particles(away)->front();
    (void)frame({here});
    CHECK(ctx, system.Particles(away)->front().id == still.id && system.Particles(away)->front().age == still.age);
    CHECK(ctx, frame({there}) >= 18u);
    (void)frame({there});
    CHECK(ctx, !system.IsPaused(away) && system.IsPaused(close));

    // Two views: one of them is enough. No view at all: nothing is known, nothing changes.
    for (int i = 0; i < 20; ++i)
        (void)frame({here, there});
    CHECK(ctx, !system.IsPaused(away) && !system.IsPaused(close));
    for (int i = 0; i < 20; ++i)
        (void)frame({});
    CHECK(ctx, !system.IsPaused(away) && !system.IsPaused(close));

    // A script's burst, new settings and a restart wake an emitter until they are over.
    const auto sleep = [&] { for (int i = 0; i < 30; ++i) (void)frame({here}); return system.IsPaused(away); };
    CHECK(ctx, sleep());
    CHECK(ctx, service.Burst(away, 3u));
    (void)frame({here});
    CHECK(ctx, !system.IsPaused(away) && sleep());
    world.Get<ParticleEmitterComponent>(away)->emitRate = 20.f;
    (void)frame({here});
    CHECK(ctx, !system.IsPaused(away) && sleep());
    CHECK(ctx, service.Play(away));
    (void)frame({here});
    CHECK(ctx, !system.IsPaused(away) && sleep());
    const ParticleID late = service.SpawnParticle(away, distant);
    (void)frame({here});
    CHECK(ctx, late.IsValid() && !system.IsPaused(away));

    // Off by default: the particle window plays its effect wherever its camera looks.
    ParticleSystem always;
    for (int i = 0; i < 30; ++i)
        (void)PlayFrame(always, world, {here});
    CHECK(ctx, !always.IsPaused(away));
}

// Whoever pauses can not be seen: for many kinds of emitters every particle that
// comes into the picture belongs to one that runs, and none is left out of a picture.
void TestVisibilityHoldsEveryParticle(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    TestSizes sizes;
    sizes.aspect = 3.f;
    sizes.radius = 1.7f;
    uint32_t seed = 7u;
    const auto random = [&](float low, float high) {
        seed = seed * 1664525u + 1013904223u;
        return low + (high - low) * float(seed >> 8u) / 16777216.f;
    };
    size_t left = 0u, paused = 0u, wrong = 0u;
    for (int kind = 0; kind < 300; ++kind)
    {
        ecs::World world(registry);
        ParticleEmitterComponent e{};
        e.emitRate = random(5.f, 60.f);
        e.burstCount = kind % 5 == 0 ? 10u : 0u;
        e.duration = random(0.2f, 1.f);
        e.particleLifetime = random(0.2f, 1.2f);
        e.spawnShape = static_cast<ParticleSpawnShape>(kind % 4);
        e.emitterRadius = random(0.f, 2.f);
        e.boxSize = {random(0.f, 4.f), random(0.f, 4.f), random(0.f, 4.f)};
        e.torusRadius = random(0.f, 2.f);
        e.spawnOffset = {random(-1.f, 1.f), random(-1.f, 1.f), 0.f};
        e.initialVelocity = {random(-4.f, 4.f), random(-4.f, 4.f), random(-4.f, 4.f)};
        e.velocityRandom = {random(0.f, 2.f), random(0.f, 2.f), random(0.f, 2.f)};
        e.gravity = {random(-3.f, 3.f), random(-10.f, 10.f), 0.f};
        e.drag = kind % 3 == 0 ? random(0.f, 6.f) : 0.f;
        e.noiseStrength = kind % 4 == 0 ? random(0.f, 2.f) : 0.f;
        e.startSize = random(0.05f, 0.8f);
        e.sizeRandom = random(0.f, 1.f);
        e.sizeOverLifetime = {{0.f, 1.f}, {1.f, random(0.5f, 2.f)}};
        e.speedOverLifetime = {{0.f, random(0.f, 2.f)}, {1.f, random(0.f, 2.f)}};
        e.velocityStretch = kind % 3 == 1 ? random(0.f, 0.2f) : 0.f;
        e.collideWithFloor = kind % 2 == 0;
        e.floorHeight = random(-2.f, 1.f);
        e.bounce = random(0.f, 1.f);
        e.texturePath = "wide.png";
        if (kind % 7 == 0)
            e.frames = {{0u, 0u, 40u, 20u, 0.f, 1.5f}, {40u, 0u, 80u, 50u, 0.5f, 0.5f}};
        if (kind % 6 == 5)
        {
            e.renderMode = ParticleRenderMode::Model;
            e.models = {{"a.glb", 1.f}};
        }
        const EntityID id = AddEmitter(world, e);
        world.Get<WorldTransformComponent>(id)->rotation =
            math::Quat{random(-1.f, 1.f), random(-1.f, 1.f), random(-1.f, 1.f), 1.f}.Normalized();
        // A slab beside the emitter, sometimes just in reach.
        const float side = random(0.5f, 9.f);
        const ParticleFrustum camera = kind % 2 == 0
            ? BoxFrustum({side, -50.f, -50.f}, {side + 1.f, 50.f, 50.f}, sizes)
            : BoxFrustum({-50.f, side, -50.f}, {50.f, side + 1.f, 50.f}, sizes);

        // The same emitter with and without pausing. Up to the first pause both hold the
        // same particles; afterwards the one that never pauses shows what would be missed.
        ParticleSystem pausing(11u), running(11u);
        pausing.SetPauseUnseen(true);
        std::vector<ParticleBillboard> alpha, additive, all, none;
        for (int step = 0; step < 120; ++step)
        {
            const float dt = step % 10 == 0 ? 0.1f : 1.f / 60.f;
            pausing.Update(world, dt);
            running.Update(world, dt);
            pausing.CollectBillboards({}, alpha, additive, &camera);
            running.CollectBillboards({}, all, none);
            const bool isPaused = pausing.IsPaused(id);
            paused += isPaused ? 1u : 0u;
            if (!alpha.empty())
                continue;
            ++left;
            // Nothing was drawn: no corner of any picture may lie inside.
            for (const ParticleBillboard& b : all)
            {
                std::vector<math::Vec3> corners;
                if (b.mode == ParticleRenderMode::Model)
                {
                    ParticleInstance instance;
                    if (!BuildParticleInstance(b, 300u, 100u, instance))
                        continue;
                    for (const math::Vec3& v : {math::Vec3{1.7f, 0.f, 0.f}, math::Vec3{0.f, -1.7f, 0.f}, math::Vec3{0.f, 0.f, 1.7f},
                                                math::Vec3{0.f, 0.f, -1.7f}, math::Vec3{-0.98f, 0.98f, 0.98f}})
                        corners.push_back({b.position.x + instance.axisX.x * v.x + instance.axisY.x * v.y + instance.axisZ.x * v.z,
                                           b.position.y + instance.axisX.y * v.x + instance.axisY.y * v.y + instance.axisZ.y * v.z,
                                           b.position.z + instance.axisX.z * v.x + instance.axisY.z * v.y + instance.axisZ.z * v.z});
                }
                else
                {
                    std::array<ParticleVertex, 6> quad;
                    if (!BuildParticleQuad(b, 300u, 100u, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, quad))
                        continue;
                    for (const ParticleVertex& vertex : quad)
                        corners.push_back(vertex.position);
                }
                const bool inside = std::any_of(corners.begin(), corners.end(), [&](const math::Vec3& c) {
                    return std::all_of(camera.planes.begin(), camera.planes.end(), [&](const math::Vec4& plane) {
                        return plane.x * c.x + plane.y * c.y + plane.z * c.z + plane.w > 1e-3f;
                    });
                });
                wrong += inside ? 1u : 0u;
            }
        }
    }
    CHECK_EQ(ctx, wrong, size_t(0));
    CHECK(ctx, left > 1000u && paused > 1000u);   // the test sees both cases often
}

// A file that is not loaded yet has no size: its emitter is drawn, which loads it.
void TestVisibilityWithUnknownFiles(test::TestContext& ctx)
{
    auto registry = MakeParticleRegistry();
    ecs::World world(registry);
    ParticleEmitterComponent emitter = MakeQuietEmitter();
    emitter.emitRate = 40.f;
    emitter.particleLifetime = 0.3f;
    emitter.texturePath = "later.png";
    const EntityID id = AddEmitter(world, emitter, {100.f, 0.f, 0.f});
    TestSizes sizes;
    sizes.known = false;
    ParticleSystem system;
    system.SetPauseUnseen(true);
    size_t drawn = 0u;
    for (int i = 0; i < 20; ++i)
        drawn = PlayFrame(system, world, {BoxFrustum({-5.f, -5.f, -5.f}, {5.f, 5.f, 5.f}, sizes)});
    CHECK(ctx, drawn > 0u && !system.IsPaused(id));
    sizes.known = true;
    for (int i = 0; i < 20; ++i)
        drawn = PlayFrame(system, world, {BoxFrustum({-5.f, -5.f, -5.f}, {5.f, 5.f, 5.f}, sizes)});
    CHECK(ctx, drawn == 0u && system.IsPaused(id));

    // Planes of a real camera: at the origin, looking along -Z.
    const ParticleFrustum camera = ParticleFrustum::From(
        math::Mat4::PerspectiveFovRH(1.f, 1.f, 0.1f, 100.f) *
        math::Mat4::LookAtRH({0.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}), &sizes);
    const auto sees = [&](const math::Vec3& at) {
        ecs::World place(registry);
        ParticleEmitterComponent one = MakeQuietEmitter();
        one.burstCount = 1u;
        AddEmitter(place, one, at);
        ParticleSystem single;
        return PlayFrame(single, place, {camera}, 0.f) == 1u;
    };
    CHECK(ctx, sees({0.f, 0.f, -10.f}) && sees({4.f, -4.f, -10.f}));
    CHECK(ctx, !sees({0.f, 0.f, 10.f}) && !sees({20.f, 0.f, -10.f}) && !sees({0.f, 20.f, -10.f}) && !sees({0.f, 0.f, -110.f}));
}

int RunParticleTests()
{
    test::TestSuite suite("Particles");
    suite
        .Add("Emit rate accumulates",          TestEmitRateAccumulates)
        .Add("Prewarm starts with simulated particles", TestPrewarmStartsWithSimulatedParticles)
        .Add("Prewarm ages bursts before the first frame", TestPrewarmAgesBurstsBeforeFirstFrame)
        .Add("Burst, lifetime and movement",   TestBurstLifetimeAndMovement)
        .Add("Spawn shapes and explicit positions", TestSpawnShapes)
        .Add("Gravity and drag",               TestGravityAndDrag)
        .Add("Max particles and duration",     TestMaxParticlesAndDuration)
        .Add("Loop repeats burst",             TestLoopRepeatsBurst)
        .Add("Paused and removed emitters",    TestPausedAndRemovedEmitters)
        .Add("Selection filter",               TestSelectionFilter)
        .Add("Floor bounce and rest",          TestFloorBounceAndRest)
        .Add("Floor die and world height",     TestFloorDieAndWorldHeight)
        .Add("Script burst and EmitAt",        TestScriptBurstAndEmitAt)
        .Add("Script play and stop",           TestScriptPlayStop)
        .Add("Script context helpers",         TestScriptContextParticleHelpers)
        .Add("Effect finished and auto destroy", TestEffectFinishedAndAutoDestroy)
        .Add("Script SpawnEffect and FindChild", TestScriptSpawnEffectAndFindChild)
        .Add("Flipbook and texture",           TestFlipbookAndTexture)
        .Add("Renderer batches and soft disc", TestRendererBatchesAndSoftDisc)
        .Add("Billboards color and sort",      TestBillboardsColorAndSort)
        .Add("Renderer builds quads",          TestRendererQuads)
        .Add("Serialization round trip",       TestSerializationRoundTrip)
        .Add("Particle pass in recipe",        TestParticlePassInRecipe)
        .Add("Shaders compile",                TestShadersCompile);
    suite.Add("Single particle handles and lifetime", TestSingleParticleHandles)
        .Add("Single particle frame animation", TestSingleParticleAnimation)
        .Add("Look snapshots, size, floor and manual motion", TestParticleLookSizeAndMotion)
        .Add("Atlas clipping preserves geometry and aspect", TestAtlasClippingGeometry)
        .Add("Frames round trip and neutral script helpers", TestFrameSerializationAndContext);
    suite.Add("Emitter animation migration and clips round trip", TestEmitterAnimationMigration)
        .Add("Emitter animation modes, snapshots and random starts", TestEmitterAnimationModesAndSnapshots)
        .Add("Named clips through script helpers", TestNamedParticleClips)
        .Add("Preview and simulation share frame mapping", TestSharedFrameMapping)
        .Add("Curves over lifetime: evaluation, old files, speed", TestCurvesOverLifetime)
        .Add("Spawn on a raised floor, prewarm at the particle limit", TestSpawnOnRaisedFloorAndPrewarmAtLimit);
    suite.Add("Randomness of the look leaves the simulation alone", TestLookRandomness)
        .Add("Turned and stretched quads", TestTurnedAndStretchedQuads)
        .Add("Images along the flight, upright and flat", TestImageAlignment)
        .Add("Random between two values", TestRandomBetweenTwoValues)
        .Add("Material numbers per emitter", TestMaterialValues)
        .Add("Built-in shapes", TestBuiltinMeshes)
        .Add("Local space follows the emitter", TestLocalSpaceFollowsEmitter)
        .Add("Look, blend modes and material round trip", TestLookSerialization)
        .Add("Batches split by material, scene input and blend mode", TestMaterialBatches)
        .Add("Material constants, textures and particle nodes", TestMaterialDescription)
        .Add("Blending between frames", TestFrameBlending)
        .Add("Start delay and picture between steps", TestStartDelayAndSmoothPicture)
        .Add("Turbulence", TestTurbulence)
        .Add("Spheres and models", TestSpheresAndModels)
        .Add("Several models in one emitter", TestSeveralModels);
    suite.Add("Unseen looping emitters pause", TestPauseUnseenEmitters)
        .Add("Visibility holds every particle", TestVisibilityHoldsEveryParticle)
        .Add("Visibility with files not loaded yet", TestVisibilityWithUnknownFiles);
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    suite.Add("Particle shaders: blend modes, soft edge, light, graph", TestShaderPixels);
#endif
    return suite.Run();
}
