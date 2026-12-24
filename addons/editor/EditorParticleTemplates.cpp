#include "addons/editor/EditorParticleTemplates.hpp"

#include "addons/editor/EditorLocalization.hpp"

namespace engine::renderer::addons::editor {

namespace prefab = engine::addons::prefab;

namespace {

prefab::PrefabEntityRecord Emitter(const char* nameKey, const ParticleEmitterComponent& values,
                                   const math::Vec3& position = {0.f, 0.f, 0.f})
{
    prefab::PrefabEntityRecord record;
    record.name = Translate(nameKey);
    record.localPosition = position;
    record.particleEmitter = values;
    return record;
}

ParticleEmitterComponent Flames()
{
    ParticleEmitterComponent e;
    e.maxParticles = 400u;
    e.emitRate = 80.f;
    e.particleLifetime = 0.9f;
    e.lifetimeRandom = 0.3f;
    e.emitterRadius = 0.25f;
    e.initialVelocity = {0.f, 1.6f, 0.f};
    e.velocityRandom = {0.25f, 0.4f, 0.25f};
    e.gravity = {0.f, 0.8f, 0.f};   // hot air rises
    e.drag = 0.5f;
    e.startSize = 0.3f;
    e.sizeOverLifetime = {{0.f, 1.f}, {0.25f, 1.667f}, {1.f, 0.3333f}};
    e.colorOverLifetime = {{0.f, {1.f, 0.3f, 0.03f}}, {1.f, {0.6f, 0.04f, 0.f}}};   // many overlap: each adds little
    e.alphaOverLifetime = {{0.f, 0.45f}, {1.f, 0.f}};
    e.intensity = 1.2f;
    e.blendMode = ParticleBlendMode::Additive;
    e.sizeRandom = 0.25f;
    e.rotationRandom = 180.f;
    e.rotationSpeedRandom = 60.f;
    e.softDistance = 0.2f;
    return e;
}

ParticleEmitterComponent Embers()
{
    ParticleEmitterComponent e;
    e.maxParticles = 100u;
    e.emitRate = 12.f;
    e.particleLifetime = 1.5f;
    e.lifetimeRandom = 0.4f;
    e.emitterRadius = 0.2f;
    e.initialVelocity = {0.f, 2.f, 0.f};
    e.velocityRandom = {0.5f, 0.8f, 0.5f};
    e.gravity = {0.f, 0.5f, 0.f};
    e.drag = 0.3f;
    e.startSize = 0.04f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 0.f}};
    e.colorOverLifetime = {{0.f, {1.f, 0.7f, 0.3f}}, {1.f, {1.f, 0.3f, 0.05f}}};
    e.alphaOverLifetime = {{0.f, 1.f}, {1.f, 0.f}};
    e.intensity = 4.f;
    e.blendMode = ParticleBlendMode::Additive;
    e.sizeRandom = 0.5f;
    e.velocityStretch = 0.02f;
    return e;
}

ParticleEmitterComponent Smoke()
{
    ParticleEmitterComponent e;
    e.maxParticles = 300u;
    e.emitRate = 20.f;
    e.particleLifetime = 4.f;
    e.lifetimeRandom = 0.25f;
    e.emitterRadius = 0.3f;
    e.initialVelocity = {0.f, 0.9f, 0.f};
    e.velocityRandom = {0.2f, 0.2f, 0.2f};
    e.gravity = {0.f, 0.15f, 0.f};
    e.drag = 0.3f;
    e.startSize = 0.6f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 3.333f}};
    e.colorOverLifetime = {{0.f, {0.16f, 0.16f, 0.17f}}, {0.15f, {0.18f, 0.18f, 0.19f}}, {1.f, {0.32f, 0.32f, 0.34f}}};
    e.alphaOverLifetime = {{0.f, 0.f}, {0.15f, 0.7f}, {1.f, 0.f}};
    e.blendMode = ParticleBlendMode::Alpha;
    e.sizeRandom = 0.25f;
    e.rotationRandom = 180.f;
    e.rotationSpeedRandom = 25.f;
    e.colorVariation = {0.75f, 0.75f, 0.75f};
    e.softDistance = 0.5f;
    e.lit = true;
    return e;
}

ParticleEmitterComponent Sparks()
{
    ParticleEmitterComponent e;
    e.maxParticles = 500u;
    e.emitRate = 120.f;
    e.particleLifetime = 0.8f;
    e.lifetimeRandom = 0.3f;
    e.emitterRadius = 0.05f;
    e.initialVelocity = {0.f, 3.5f, 0.f};
    e.velocityRandom = {2.f, 1.2f, 2.f};
    e.drag = 0.2f;
    e.startSize = 0.05f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 0.2f}};
    e.colorOverLifetime = {{0.f, {1.f, 0.85f, 0.5f}}, {1.f, {1.f, 0.35f, 0.05f}}};
    e.alphaOverLifetime = {{0.f, 1.f}, {1.f, 0.f}};
    e.intensity = 5.f;
    e.blendMode = ParticleBlendMode::Additive;
    e.sizeRandom = 0.4f;
    e.velocityStretch = 0.04f;
    e.collideWithFloor = true;
    e.bounce = 0.35f;
    return e;
}

// One explosion: everything comes out at the start (burst), nothing repeats.
ParticleEmitterComponent Burst(uint32_t count, float lifetime)
{
    ParticleEmitterComponent e;
    e.maxParticles = count;
    e.emitRate = 0.f;
    e.burstCount = count;
    e.particleLifetime = lifetime;
    e.lifetimeRandom = 0.3f;
    e.looping = false;
    e.duration = 0.1f;
    return e;
}

ParticleEmitterComponent ExplosionFlash()
{
    ParticleEmitterComponent e = Burst(40u, 0.25f);
    e.emitterRadius = 0.3f;
    e.initialVelocity = {0.f, 0.f, 0.f};
    e.velocityRandom = {1.f, 1.f, 1.f};
    e.gravity = {0.f, 0.f, 0.f};
    e.startSize = 1.2f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 2.083f}};
    e.colorOverLifetime = {{0.f, {1.f, 0.9f, 0.6f}}, {1.f, {1.f, 0.5f, 0.1f}}};
    e.alphaOverLifetime = {{0.f, 1.f}, {1.f, 0.f}};
    e.intensity = 6.f;
    e.blendMode = ParticleBlendMode::Additive;
    e.rotationRandom = 180.f;
    e.softDistance = 0.5f;
    return e;
}

ParticleEmitterComponent ExplosionFireball()
{
    ParticleEmitterComponent e = Burst(120u, 0.9f);
    e.emitterRadius = 0.4f;
    e.initialVelocity = {0.f, 1.f, 0.f};
    e.velocityRandom = {3.f, 3.f, 3.f};
    e.gravity = {0.f, 1.f, 0.f};
    e.drag = 2.5f;
    e.startSize = 0.7f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 2.f}};
    e.colorOverLifetime = {{0.f, {1.f, 0.32f, 0.04f}}, {1.f, {0.5f, 0.05f, 0.f}}};
    e.alphaOverLifetime = {{0.f, 0.5f}, {1.f, 0.f}};
    e.intensity = 1.5f;
    e.blendMode = ParticleBlendMode::Additive;
    e.sizeRandom = 0.25f;
    e.rotationRandom = 180.f;
    e.rotationSpeedRandom = 90.f;
    e.softDistance = 0.3f;
    return e;
}

ParticleEmitterComponent ExplosionSmoke()
{
    ParticleEmitterComponent e = Burst(60u, 3.f);
    e.emitterRadius = 0.5f;
    e.initialVelocity = {0.f, 1.2f, 0.f};
    e.velocityRandom = {1.5f, 1.f, 1.5f};
    e.gravity = {0.f, 0.4f, 0.f};
    e.drag = 1.2f;
    e.startSize = 1.f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 3.f}};
    e.colorOverLifetime = {{0.f, {0.2f, 0.2f, 0.2f}}, {0.1f, {0.2f, 0.2f, 0.2f}}, {1.f, {0.4f, 0.4f, 0.4f}}};
    e.alphaOverLifetime = {{0.f, 0.f}, {0.1f, 0.6f}, {1.f, 0.f}};
    e.blendMode = ParticleBlendMode::Alpha;
    e.sizeRandom = 0.25f;
    e.rotationRandom = 180.f;
    e.rotationSpeedRandom = 30.f;
    e.colorVariation = {0.7f, 0.7f, 0.7f};
    e.softDistance = 0.6f;
    e.lit = true;
    return e;
}

ParticleEmitterComponent ExplosionSparks()
{
    ParticleEmitterComponent e = Burst(80u, 1.2f);
    e.emitterRadius = 0.2f;
    e.initialVelocity = {0.f, 0.f, 0.f};
    e.velocityRandom = {7.f, 7.f, 7.f};
    e.drag = 0.5f;
    e.startSize = 0.06f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 0.f}};
    e.colorOverLifetime = {{0.f, {1.f, 0.8f, 0.4f}}, {1.f, {1.f, 0.3f, 0.f}}};
    e.alphaOverLifetime = {{0.f, 1.f}, {1.f, 0.f}};
    e.intensity = 5.f;
    e.blendMode = ParticleBlendMode::Additive;
    e.sizeRandom = 0.4f;
    e.velocityStretch = 0.03f;
    e.collideWithFloor = true;
    e.floorHeight = -0.5f;   // the ground below the emitter
    e.bounce = 0.3f;
    return e;
}

ParticleEmitterComponent Rain()
{
    ParticleEmitterComponent e;
    e.maxParticles = 1500u;
    e.emitRate = 600.f;
    e.particleLifetime = 1.2f;
    e.lifetimeRandom = 0.f;
    e.spawnShape = ParticleSpawnShape::Plane;
    e.planeWidth = 10.f;
    e.planeDepth = 10.f;
    e.initialVelocity = {0.f, -8.f, 0.f};
    e.velocityRandom = {0.1f, 1.f, 0.1f};
    e.startSize = 0.02f;
    e.sizeOverLifetime = {{0.f, 1.f}, {1.f, 1.f}};
    e.colorOverLifetime = {{0.f, {0.85f, 0.9f, 1.f}}, {1.f, {0.85f, 0.9f, 1.f}}};
    e.alphaOverLifetime = {{0.f, 0.85f}, {1.f, 0.7f}};
    e.blendMode = ParticleBlendMode::Alpha;
    e.velocityStretch = 0.05f;   // drops as streaks
    e.collideWithFloor = true;
    e.floorRelative = false;   // the ground of the world, not the height of the clouds
    e.floorHeight = 0.f;
    e.dieOnFloor = true;
    return e;
}

} // namespace

const char* ParticleTemplateKey(ParticleTemplate kind)
{
    switch (kind)
    {
    case ParticleTemplate::Fire:      return "particle_editor.template_fire";
    case ParticleTemplate::Smoke:     return "particle_editor.template_smoke";
    case ParticleTemplate::Sparks:    return "particle_editor.template_sparks";
    case ParticleTemplate::Explosion: return "particle_editor.template_explosion";
    case ParticleTemplate::Rain:      return "particle_editor.template_rain";
    case ParticleTemplate::Empty:     break;
    }
    return "particle_editor.template_empty";
}

const char* ParticleTemplateFallback(ParticleTemplate kind)
{
    switch (kind)
    {
    case ParticleTemplate::Fire:      return "Fire";
    case ParticleTemplate::Smoke:     return "Smoke";
    case ParticleTemplate::Sparks:    return "Sparks";
    case ParticleTemplate::Explosion: return "Explosion";
    case ParticleTemplate::Rain:      return "Rain";
    case ParticleTemplate::Empty:     break;
    }
    return "Emitter";
}

std::vector<prefab::PrefabEntityRecord> ParticleTemplateRecords(ParticleTemplate kind)
{
    switch (kind)
    {
    case ParticleTemplate::Fire:
        return {Emitter("particle_editor.part_flames", Flames()), Emitter("particle_editor.part_embers", Embers(), {0.f, 0.2f, 0.f})};
    case ParticleTemplate::Smoke:
        return {Emitter("particle_editor.part_smoke", Smoke())};
    case ParticleTemplate::Sparks:
        return {Emitter("particle_editor.part_sparks", Sparks())};
    case ParticleTemplate::Explosion:
        return {Emitter("particle_editor.part_flash", ExplosionFlash(), {0.f, 0.5f, 0.f}),
                Emitter("particle_editor.part_fireball", ExplosionFireball(), {0.f, 0.5f, 0.f}),
                Emitter("particle_editor.part_smoke", ExplosionSmoke(), {0.f, 0.5f, 0.f}),
                Emitter("particle_editor.part_sparks", ExplosionSparks(), {0.f, 0.5f, 0.f})};
    case ParticleTemplate::Rain:
        return {Emitter("particle_editor.part_rain", Rain(), {0.f, 8.f, 0.f})};
    case ParticleTemplate::Empty:
        break;
    }
    return {Emitter("particle_editor.part_emitter", ParticleEmitterComponent{})};
}

} // namespace engine::renderer::addons::editor
