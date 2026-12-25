#include "addons/particles/ParticleSystem.hpp"
#include "ecs/HierarchyState.hpp"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <limits>
#include <utility>

namespace engine::particles {
namespace {

// Laengere Frames (Haltepunkt, Ladezeit) nicht als einen Riesenschritt simulieren.
constexpr float kMaxStep = 0.1f;

// Kuerzester Durchgang bei Schleife (sonst Burst in jedem Frame).
constexpr float kMinLoopDuration = 0.05f;
constexpr double kMaxPrewarmDuration = 600.;


// Unterhalb davon gilt ein Aufprall als Ruhe (kein endloses Mini-Huepfen).
constexpr float kRestSpeed = 0.15f;

// xorshift32: schnell, reproduzierbar, fuer Optik ausreichend.
float NextRandom01(uint32_t& state) noexcept
{
    state ^= state << 13u;
    state ^= state >> 17u;
    state ^= state << 5u;
    return static_cast<float>(state >> 8u) * (1.f / 16777216.f);
}

// Finite value or 0 (files and scripts can hold anything).
float FiniteOrZero(float value) noexcept
{
    return std::isfinite(value) ? value : 0.f;
}

// Smooth noise in about -1..1: a random value per whole coordinate, blended.
float SmoothNoise(float x, float y, float z, uint32_t channel) noexcept
{
    const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const auto ix = static_cast<int32_t>(fx), iy = static_cast<int32_t>(fy), iz = static_cast<int32_t>(fz);
    const auto value = [&](int32_t dx, int32_t dy, int32_t dz) {
        uint32_t h = static_cast<uint32_t>(ix + dx) * 0x8DA6B343u ^ static_cast<uint32_t>(iy + dy) * 0xD8163841u ^
                     static_cast<uint32_t>(iz + dz) * 0xCB1AB31Fu ^ channel * 0x9E3779B9u;
        h = (h ^ (h >> 15u)) * 0x2C1B3C6Du;
        h = (h ^ (h >> 12u)) * 0x297A2D39u;
        h ^= h >> 15u;
        return static_cast<float>(h >> 8u) * (2.f / 16777216.f) - 1.f;
    };
    const auto ease = [](float t) { return t * t * t * (t * (t * 6.f - 15.f) + 10.f); };
    const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
    const float u = ease(x - fx), v = ease(y - fy), w = ease(z - fz);
    return mix(mix(mix(value(0, 0, 0), value(1, 0, 0), u), mix(value(0, 1, 0), value(1, 1, 0), u), v),
               mix(mix(value(0, 0, 1), value(1, 0, 1), u), mix(value(0, 1, 1), value(1, 1, 1), u), v), w);
}

// The swerve of a particle at this place and age, meters per second.
math::Vec3 ParticleNoise(const ParticleEmitterComponent& p, const math::Vec3& position, float age) noexcept
{
    const float strength = FiniteOrZero(p.noiseStrength);
    if (strength <= 0.f)
        return {};
    const math::Vec3 at = position * std::max(FiniteOrZero(p.noiseFrequency), 0.f);
    const float flow = age * FiniteOrZero(p.noiseScroll);
    constexpr float kLimit = 1e6f;   // whole numbers beyond have no steps in between
    if (!(std::fabs(at.x) < kLimit && std::fabs(at.y) < kLimit && std::fabs(at.z) < kLimit && std::fabs(flow) < kLimit))
        return {};
    return math::Vec3{SmoothNoise(at.x, at.y + flow, at.z, 1u), SmoothNoise(at.x, at.y, at.z + flow, 2u),
                      SmoothNoise(at.x + flow, at.y, at.z, 3u)} * strength;
}

uint32_t NextSystemID() noexcept
{
    static std::atomic<uint64_t> next{1u};
    const uint64_t id = next.fetch_add(1u);
    if (id > std::numeric_limits<uint32_t>::max())
        std::abort();
    return static_cast<uint32_t>(id);
}

bool Finite(const math::Vec3& value) noexcept
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] float FloorHeight(const ParticleEmitterComponent& p, const math::Vec3& emitterPosition) noexcept
{
    return p.floorRelative ? emitterPosition.y + p.floorHeight : p.floorHeight;
}

float LargestValue(const std::vector<ParticleCurveKey>& keys, float fallback) noexcept
{
    float largest = keys.empty() ? fallback : 0.f;
    for (const ParticleCurveKey& key : keys)
        largest = std::max(largest, std::fabs(key.value));
    return largest;
}

float LongestLife(const ParticleEmitterComponent& p) noexcept
{
    return std::max(0.01f, p.particleLifetime * (1.f + std::clamp(p.lifetimeRandom, 0.f, 1.f)));
}

// How long an emitter runs before it looks as it always will.
float RunInTime(const ParticleEmitterComponent& p) noexcept
{
    return p.EffectiveStartDelay() + LongestLife(p);
}

// Sizes the visibility test adds around the positions of an emitter's particles.
struct ParticleExtent
{
    float size = 0.f;       // times the size of the particle (ParticleLook::maxSize not included)
    float width = 1.f;      // aspect of the images
    float stretch = 0.f;    // times the length added along the flight
    bool  model = false;
};

// nullopt: a file is not loaded yet, so nobody knows how large the particles are.
std::optional<ParticleExtent> ExtentOf(const ParticleEmitterComponent& p, const ParticleLook& look,
                                       const ParticleSizeSource* sizes)
{
    ParticleExtent extent{};
    if (p.renderMode == ParticleRenderMode::Model)
    {
        extent.model = true;
        for (const ParticleModel& model : p.models)
        {
            if (model.path.empty() || !(model.weight > 0.f))
                continue;
            const std::optional<float> radius = sizes ? sizes->ModelRadius(model.path) : std::nullopt;
            if (!radius)
                return std::nullopt;
            extent.size = std::max(extent.size, *radius);
        }
        extent.stretch = extent.size;
        return extent;
    }
    extent.size = 1.f;
    extent.stretch = look.maxPivot.y;
    if (look.frames.empty())
    {
        const std::optional<float> aspect = sizes ? sizes->TextureAspect(look.texture) : std::nullopt;
        if (!aspect)
            return std::nullopt;
        extent.width = std::max(*aspect * float(look.rows) / float(look.columns), 1.f);   // 1: the file is broken
    }
    return extent;
}

// Radius around the position of a particle that holds its picture. edges: width and height.
float RadiusOf(const ParticleExtent& extent, const ParticleLook& look, const math::Vec2& edges, bool ownSize) noexcept
{
    if (extent.model)
        return extent.size * std::max(edges.x, edges.y);
    const float x = edges.x * look.maxPivot.x * (ownSize ? 1.f : extent.width), y = edges.y * look.maxPivot.y;
    return std::sqrt(x * x + y * y);
}

// margin: how far outside still counts as inside.
bool TouchesFrustum(const math::Vec3& low, const math::Vec3& high, float margin, const ParticleFrustum& frustum) noexcept
{
    const math::Vec3 center = (low + high) * 0.5f, half = (high - low) * 0.5f;
    if (!Finite(center) || !Finite(half) || !std::isfinite(margin))
        return true;
    for (const math::Vec4& plane : frustum.planes)
        if (plane.x * center.x + plane.y * center.y + plane.z * center.z + plane.w +
            std::fabs(plane.x) * half.x + std::fabs(plane.y) * half.y + std::fabs(plane.z) * half.z + margin < 0.f)
            return false;
    return true;
}

// Half edges of the box around a turned box.
math::Vec3 TurnedHalf(const math::Quat& rotation, const math::Vec3& half) noexcept
{
    const math::Vec3 x = rotation.Rotate({1.f, 0.f, 0.f}), y = rotation.Rotate({0.f, 1.f, 0.f}), z = rotation.Rotate({0.f, 0.f, 1.f});
    const float a = std::fabs(half.x), b = std::fabs(half.y), c = std::fabs(half.z);
    return {std::fabs(x.x) * a + std::fabs(y.x) * b + std::fabs(z.x) * c,
            std::fabs(x.y) * a + std::fabs(y.y) * b + std::fabs(z.y) * c,
            std::fabs(x.z) * a + std::fabs(y.z) * b + std::fabs(z.z) * c};
}

} // namespace

float SrgbToLinear(float c) noexcept
{
    if (c <= 0.04045f)
        return std::max(c, 0.f) / 12.92f;
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

ParticleFrustum ParticleFrustum::From(const math::Mat4& vp, const ParticleSizeSource* sizes) noexcept
{
    const auto row = [&](int r) { return math::Vec4{vp.m[0][r], vp.m[1][r], vp.m[2][r], vp.m[3][r]}; };
    const math::Vec4 x = row(0), y = row(1), z = row(2), w = row(3);
    ParticleFrustum frustum{{w + x, w + x * -1.f, w + y, w + y * -1.f, z, w + z * -1.f}, sizes};
    for (math::Vec4& plane : frustum.planes)
        if (const float length = std::sqrt(plane.x * plane.x + plane.y * plane.y + plane.z * plane.z); length > 1e-6f)
            plane = plane * (1.f / length);
    return frustum;
}

ParticleSystem::ParticleSystem(uint32_t seed) noexcept
    : m_system(NextSystemID()), m_rng(seed != 0u ? seed : 1u), m_lookRng((m_rng ^ 0x9E3779B9u) | 1u)
{}

uint32_t ParticleLook::FrameCount() const noexcept
{
    if (!frames.empty())
        return static_cast<uint32_t>(frames.size());
    return static_cast<uint32_t>(std::min(uint64_t(std::max(columns, 1u)) * std::max(rows, 1u),
        uint64_t(std::numeric_limits<uint32_t>::max())));
}

const ParticleSystem::Slot* ParticleSystem::FindSlot(ParticleID id) const
{
    if (id.system != m_system || id.generation == 0u || id.slot >= m_slots.size())
        return nullptr;
    const Slot& slot = m_slots[id.slot];
    return slot.pool && slot.generation == id.generation ? &slot : nullptr;
}

ParticleSystem::Slot* ParticleSystem::FindSlot(ParticleID id)
{
    return const_cast<Slot*>(std::as_const(*this).FindSlot(id));
}

void ParticleSystem::RemoveAt(EmitterState& state, size_t index)
{
    const ParticleID id = state.particles[index].id;
    Slot& slot = m_slots[id.slot];
    slot.pool = nullptr;
    if (slot.generation < std::numeric_limits<uint32_t>::max())
    {
        ++slot.generation;
        m_freeSlots.push_back(id.slot);
    }
    if (index + 1u != state.particles.size())
    {
        state.particles[index] = std::move(state.particles.back());
        m_slots[state.particles[index].id.slot].index = index;
    }
    state.particles.pop_back();
}

void ParticleSystem::ClearPool(EmitterState& state)
{
    while (!state.particles.empty())
        RemoveAt(state, state.particles.size() - 1u);
}

void ParticleSystem::RefreshLook(EmitterState& state)
{
    const auto& p = state.params;
    if (state.look && state.look->texture == p.texturePath && state.look->columns == p.flipbookColumns &&
        state.look->rows == p.flipbookRows && state.look->frames == p.frames &&
        state.look->animation == p.FrameSettings() && state.look->clips == p.clips)
        return;
    auto look = std::make_shared<ParticleLook>();
    look->texture = p.texturePath;
    look->columns = std::max(p.flipbookColumns, 1u);
    look->rows = std::max(p.flipbookRows, 1u);
    look->animation = p.FrameSettings();
    look->clips = p.clips;
    if (std::all_of(p.frames.begin(), p.frames.end(), [](const ParticleFrame& frame) { return frame.IsValid(); }))
        look->frames = p.frames;
    if (!look->frames.empty())
    {
        const ParticleFrame& ref = look->frames.front();
        look->maxSize = look->maxOverride = look->maxPivot = {};
        for (const ParticleFrame& frame : look->frames)
        {
            const float w = float(frame.width), h = float(frame.height);
            look->maxSize = {std::max(look->maxSize.x, w / float(ref.height)), std::max(look->maxSize.y, h / float(ref.height))};
            look->maxOverride = {std::max(look->maxOverride.x, w / float(ref.width)), std::max(look->maxOverride.y, h / float(ref.height))};
            look->maxPivot = {std::max({look->maxPivot.x, std::fabs(frame.pivotX), std::fabs(1.f - frame.pivotX)}),
                              std::max({look->maxPivot.y, std::fabs(frame.pivotY), std::fabs(1.f - frame.pivotY)})};
        }
    }
    state.look = std::move(look);
}

ParticleID ParticleSystem::SpawnParticle(const ecs::World& world, EntityID emitter, const math::Vec3& position)
{
    if (!Finite(position) || !world.IsAlive(emitter))
        return NULL_PARTICLE;
    const auto* params = std::as_const(world).Get<ParticleEmitterComponent>(emitter);
    if (!params || params->maxParticles == 0u)
        return NULL_PARTICLE;
    if (const auto existing = m_emitters.find(emitter); existing != m_emitters.end() &&
        existing->second.particles.size() >= params->maxParticles)
        return NULL_PARTICLE;
    auto& state = m_emitters[emitter];
    state.entity = emitter;
    state.params = *params;
    RefreshLook(state);
    WorldTransformComponent transform{};
    if (const auto* source = std::as_const(world).Get<WorldTransformComponent>(emitter))
        transform = *source;
    state.floorY = FloorHeight(*params, transform.position);
    // Existing particles first: else the next update would carry the new one along
    // with a movement that happened before it was born.
    if (FollowEmitter(state, transform))
        state.runIn = std::max(state.runIn, RunInTime(*params));
    transform.position = position;
    const ParticleID id = Spawn(state, transform, true);
    if (id.IsValid())
        state.particles.back().byScript = true;
    return id;
}

bool ParticleSystem::IsParticleAlive(ParticleID id) const { return FindSlot(id) != nullptr; }

EntityID ParticleSystem::ParticleEmitter(ParticleID id) const
{
    const auto* slot = FindSlot(id);
    return slot ? slot->pool->entity : NULL_ENTITY;
}

bool ParticleSystem::RemoveParticle(ParticleID id)
{
    auto* slot = FindSlot(id);
    if (!slot) return false;
    RemoveAt(*slot->pool, slot->index);
    return true;
}

bool ParticleSystem::SetParticlePosition(ParticleID id, const math::Vec3& position)
{
    auto* slot = FindSlot(id);
    if (!slot || !Finite(position)) return false;
    slot->pool->particles[slot->index].position = position;
    return true;
}

bool ParticleSystem::SetParticleVelocity(ParticleID id, const math::Vec3& velocity)
{
    auto* slot = FindSlot(id);
    if (!slot || !Finite(velocity)) return false;
    slot->pool->particles[slot->index].velocity = velocity;
    return true;
}

bool ParticleSystem::SetParticleMotionEnabled(ParticleID id, bool enabled)
{
    auto* slot = FindSlot(id);
    if (!slot) return false;
    slot->pool->particles[slot->index].motion = enabled;
    return true;
}

void ParticleSystem::LiftFromFloor(Slot& slot)
{
    auto& p = slot.pool->particles[slot.index];
    if (p.motion && slot.pool->params.collideWithFloor)
        p.position.y = std::max(p.position.y, slot.pool->floorY + FloorOffset(p, slot.pool->params));
}

bool ParticleSystem::SetParticleSize(ParticleID id, const math::Vec2& size)
{
    auto* slot = FindSlot(id);
    if (!slot || !std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0.f || size.y <= 0.f)
        return false;
    slot->pool->particles[slot->index].sizeOverride = size;
    LiftFromFloor(*slot);
    return true;
}

bool ParticleSystem::SetParticleFrame(ParticleID id, uint32_t frame)
{
    auto* slot = FindSlot(id);
    if (!slot || frame >= slot->pool->particles[slot->index].look->FrameCount()) return false;
    auto& p = slot->pool->particles[slot->index];
    p.frame = frame;
    p.frameMode = FrameMode::Fixed;
    LiftFromFloor(*slot);
    return true;
}

bool ParticleSystem::PlayParticleFrames(ParticleID id, uint32_t first, uint32_t last, float fps, bool loop)
{
    auto* slot = FindSlot(id);
    if (!slot || !std::isfinite(fps) || fps <= 0.f) return false;
    auto& p = slot->pool->particles[slot->index];
    if (first >= p.look->FrameCount() || last >= p.look->FrameCount()) return false;
    p.firstFrame = first;
    p.lastFrame = last;
    p.fps = fps;
    p.loop = loop;
    p.animTime = 0.;
    p.paused = false;
    p.frameMode = FrameMode::Rate;
    p.frame = first;
    LiftFromFloor(*slot);
    return true;
}

bool ParticleSystem::PlayParticleFramesOverLifetime(ParticleID id, uint32_t first, uint32_t last)
{
    if (!PlayParticleFrames(id, first, last, 1.f, false)) return false;
    auto* slot = FindSlot(id);
    auto& p = slot->pool->particles[slot->index];
    p.animLength = double(p.lifetime) - p.age;
    p.frameMode = FrameMode::OverLifetime;
    return true;
}

bool ParticleSystem::PlayParticleClip(ParticleID id, std::string_view name)
{
    const auto* slot = FindSlot(id);
    if (!slot || !IsParticleClipNameValid(name)) return false;
    const auto& particle = slot->pool->particles[slot->index];
    const auto& clips = particle.look->clips;
    const auto clip = std::find_if(clips.begin(), clips.end(), [&](const ParticleClip& value) { return value.name == name; });
    if (clip == clips.end()) return false;
    const auto range = ResolveParticleFrameRange(clip->first, clip->last, particle.look->FrameCount());
    if (clip->timing == ParticleClipTiming::OverLifetime)
        return PlayParticleFramesOverLifetime(id, range.first, range.last);
    if (clip->timing == ParticleClipTiming::Rate)
        return PlayParticleFrames(id, range.first, range.last, clip->fps, clip->loop);
    return false;
}

bool ParticleSystem::SetParticleFrameProgress(ParticleID id, uint32_t first, uint32_t last, float progress)
{
    if (std::isnan(progress)) return false;
    auto* slot = FindSlot(id);
    if (!slot) return false;
    auto& p = slot->pool->particles[slot->index];
    if (first >= p.look->FrameCount() || last >= p.look->FrameCount()) return false;
    p.frame = ResolveParticleFrame(ParticleFrameAnimation::OverLifetime, first, last, 0., false,
        progress, 1., p.look->FrameCount());
    p.frameMode = FrameMode::Manual;
    LiftFromFloor(*slot);
    return true;
}

bool ParticleSystem::SetParticleAnimationPaused(ParticleID id, bool paused)
{
    auto* slot = FindSlot(id);
    if (!slot) return false;
    slot->pool->particles[slot->index].paused = paused;
    return true;
}

std::optional<uint32_t> ParticleSystem::GetParticleFrame(ParticleID id) const
{
    const auto* slot = FindSlot(id);
    return slot ? std::optional<uint32_t>(slot->pool->particles[slot->index].frame) : std::nullopt;
}

ParticleFramePosition ParticleSystem::FramePosition(const Particle& p)
{
    switch (p.frameMode)
    {
    case FrameMode::Emitter:
    {
        const auto& settings = p.look->animation;
        return ResolveParticleFramePosition(settings.mode, settings.first, settings.last, settings.fps,
            settings.loop, p.animTime, p.lifetime, p.look->FrameCount(), p.randomFrameIndex);
    }
    case FrameMode::Rate:
        return ResolveParticleFramePosition(ParticleFrameAnimation::Rate, p.firstFrame, p.lastFrame, p.fps,
            p.loop, p.animTime, p.animLength, p.look->FrameCount());
    case FrameMode::OverLifetime:
        return ResolveParticleFramePosition(ParticleFrameAnimation::OverLifetime, p.firstFrame, p.lastFrame, 0.,
            false, p.animTime, p.animLength, p.look->FrameCount());
    default: break;
    }
    return {p.frame, p.frame, 0.f};
}

void ParticleSystem::UpdateFrame(Particle& p)
{
    p.frame = FramePosition(p).frame;
}

namespace {

math::Quat TurnAbout(const math::Vec3& axis, float angle) noexcept
{
    const float s = std::sin(angle * 0.5f);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(angle * 0.5f)};
}

// How a sphere or model stands: as the emitter at birth, turned by angle
// (radians), or with its forward axis (-Z) along the flight when it is stretched.
math::Quat GeometryOrientation(const Particle& particle, bool tumble, float angle, const math::Vec3& stretch) noexcept
{
    if (const float length = stretch.Length(); std::isfinite(length) && length > 1e-6f)
    {
        const math::Vec3 flight = stretch * (1.f / length);
        const math::Vec3 forward = particle.orientation.Rotate({0.f, 0.f, -1.f});
        const float cosine = math::Vec3::Dot(forward, flight);
        if (cosine < -0.9999f)   // opposite: half a turn about the up axis
            return (particle.orientation * TurnAbout({0.f, 1.f, 0.f}, math::PI)).Normalized();
        const math::Vec3 axis = math::Vec3::Cross(forward, flight);
        return (math::Quat{axis.x, axis.y, axis.z, 1.f + cosine}.Normalized() * particle.orientation).Normalized();
    }
    if (angle == 0.f)
        return particle.orientation;
    math::Vec3 axis{0.f, 1.f, 0.f};
    if (tumble)
    {
        // Even over all directions; own numbers, as the angle uses the others.
        const float z = particle.random[4] * 2.f - 1.f;
        const float around = std::fmod(particle.random[1] * 7.f + particle.random[0], 1.f) * math::TWO_PI;
        const float r = std::sqrt(std::max(0.f, 1.f - z * z));
        axis = {r * std::cos(around), z, r * std::sin(around)};
    }
    return (particle.orientation * TurnAbout(axis, angle)).Normalized();
}

} // namespace

math::Vec2 ParticleSystem::ParticleSize(const Particle& particle, const ParticleEmitterComponent& params)
{
    const float s = params.startSize *
        EvaluateParticleCurve(params.sizeOverLifetime, std::clamp(particle.age / particle.lifetime, 0.f, 1.f), 0.f);
    math::Vec2 size = particle.sizeOverride.x > 0.f ? particle.sizeOverride : math::Vec2{s, s};
    if (particle.sizeOverride.x <= 0.f && params.sizeRandom > 0.f)
    {
        const float factor = 1.f + std::min(params.sizeRandom, 1.f) * (particle.random[0] * 2.f - 1.f);
        size.x *= factor;
        size.y *= factor;
    }
    if (!particle.look->frames.empty())
    {
        const auto& ref = particle.look->frames.front();
        const auto& frame = particle.look->frames[particle.frame];
        if (particle.sizeOverride.x <= 0.f)
            size.x *= float(ref.width) / float(ref.height);
        size.x *= float(frame.width) / float(ref.width);
        size.y *= float(frame.height) / float(ref.height);
    }
    return size;
}

float ParticleSystem::FloorOffset(const Particle& particle, const ParticleEmitterComponent& params)
{
    const float pivotY = particle.look->frames.empty() ? 0.5f : particle.look->frames[particle.frame].pivotY;
    return ParticleSize(particle, params).y * (1.f - pivotY);
}

float ParticleSystem::Random01() noexcept
{
    return NextRandom01(m_rng);
}

float ParticleSystem::RandomSigned() noexcept
{
    return Random01() * 2.f - 1.f;
}

void ParticleSystem::Clear() noexcept
{
    for (auto& [id, state] : m_emitters) ClearPool(state);
    for (auto& state : m_detached) ClearPool(*state);
    m_emitters.clear();
    m_pendingBursts.clear();
    m_detached.clear();
}

void ParticleSystem::Restart(EntityID entity)
{
    const auto it = m_emitters.find(entity);
    if (it == m_emitters.end())
        return;
    EmitterState& state = it->second;
    ClearPool(state);
    state.emitAccumulator = 0.f;
    state.time = 0.f;
    state.waited = 0.f;
    state.burstDone = false;
    state.runIn = RunInTime(state.params);
    state.paused = false;
}

void ParticleSystem::ClearParticles(EntityID entity)
{
    if (const auto it = m_emitters.find(entity); it != m_emitters.end())
        ClearPool(it->second);
}

void ParticleSystem::Burst(EntityID entity, uint32_t count)
{
    if (entity.IsValid() && count > 0u)
        m_pendingBursts[entity] += count;
}

void ParticleSystem::EmitAt(const ParticleEmitterComponent& params, const math::Vec3& position,
                            uint32_t count, const math::Quat& rotation)
{
    if (count == 0u)
        return;
    auto state = std::make_unique<EmitterState>();
    state->params = params;
    state->seen = true;
    state->floorY = FloorHeight(params, position);
    RefreshLook(*state);
    WorldTransformComponent transform{};
    transform.position = position;
    transform.rotation = rotation;
    SpawnMany(*state, transform, count);
    if (!state->particles.empty())
        m_detached.push_back(std::move(state));
}

bool ParticleSystem::IsFinished(EntityID entity) const noexcept
{
    const auto it = m_emitters.find(entity);
    if (it == m_emitters.end())
        return false;
    const EmitterState& state = it->second;
    if (!state.particles.empty())
        return false;
    const ParticleEmitterComponent& p = state.params;
    return !p.playing || (!p.looping && state.burstDone && state.time >= p.duration);
}

void ParticleSystem::CollectFinishedEffects(const ecs::World& world, std::vector<EntityID>& out) const
{
    world.View<ParticleEffectAutoDestroyComponent>(
        [&](EntityID root, const ParticleEffectAutoDestroyComponent&)
    {
        bool finished = true;
        std::vector<EntityID> pending{root};
        for (size_t i = 0u; i < pending.size() && finished; ++i)
        {
            const EntityID id = pending[i];
            if (world.Has<ParticleEmitterComponent>(id) && !IsFinished(id))
                finished = false;
            if (const auto* children = std::as_const(world).Get<ChildrenComponent>(id))
                pending.insert(pending.end(), children->children.begin(), children->children.end());
        }
        if (finished)
            out.push_back(root);
    });
}

uint32_t ParticleSystem::ParticleCount() const noexcept
{
    size_t count = 0u;
    for (const auto& [id, state] : m_emitters)
        count += state.particles.size();
    for (const auto& state : m_detached)
        count += state->particles.size();
    return static_cast<uint32_t>(count);
}

uint32_t ParticleSystem::ParticleCount(EntityID entity) const noexcept
{
    const auto it = m_emitters.find(entity);
    return it != m_emitters.end() ? static_cast<uint32_t>(it->second.particles.size()) : 0u;
}

const std::vector<Particle>* ParticleSystem::Particles(EntityID entity) const noexcept
{
    const auto it = m_emitters.find(entity);
    return it != m_emitters.end() ? &it->second.particles : nullptr;
}

math::Vec3 ParticleSystem::SampleSpawnOffset(const ParticleEmitterComponent& p) noexcept
{
    switch (p.spawnShape)
    {
    case ParticleSpawnShape::Sphere:
        if (p.emitterRadius > 0.f)
        {
            for (int attempt = 0; attempt < 8; ++attempt)
            {
                const math::Vec3 point{RandomSigned(), RandomSigned(), RandomSigned()};
                if (point.LengthSq() <= 1.f)
                    return point * p.emitterRadius;
            }
        }
        return {};
    case ParticleSpawnShape::Box:
        return {RandomSigned() * p.boxSize.x * 0.5f,
                RandomSigned() * p.boxSize.y * 0.5f,
                RandomSigned() * p.boxSize.z * 0.5f};
    case ParticleSpawnShape::Torus:
    {
        const float ringRadius = std::max(p.torusRadius, 0.f);
        const float tubeRadius = std::clamp(p.torusTubeRadius, 0.f, ringRadius);
        const float angle = Random01() * math::TWO_PI;
        const math::Vec3 radial{std::cos(angle), 0.f, std::sin(angle)};
        if (tubeRadius > 0.f)
        {
            for (int attempt = 0; attempt < 32; ++attempt)
            {
                const math::Vec2 section{RandomSigned(), RandomSigned()};
                if (section.LengthSq() > 1.f)
                    continue;
                const float distance = ringRadius + section.x * tubeRadius;
                // Outer portions of the tube cover more volume around the ring.
                if (Random01() * (ringRadius + tubeRadius) < distance)
                    return radial * distance + math::Vec3{0.f, section.y * tubeRadius, 0.f};
            }
        }
        return radial * ringRadius;
    }
    case ParticleSpawnShape::Plane:
        return {RandomSigned() * p.planeWidth * 0.5f, 0.f,
                RandomSigned() * p.planeDepth * 0.5f};
    }
    return {};
}

ParticleID ParticleSystem::Spawn(EmitterState& state, const WorldTransformComponent& transform, bool exactPosition)
{
    const ParticleEmitterComponent& p = state.params;
    if (state.particles.size() >= p.maxParticles)
        return NULL_PARTICLE;

    Particle particle{};
    particle.lifetime = std::max(0.01f,
        p.particleLifetime * (1.f + std::clamp(p.lifetimeRandom, 0.f, 1.f) * RandomSigned()));

    particle.position = transform.position;
    if (!exactPosition)
    {
        const math::Vec3 offset = SampleSpawnOffset(p);
        particle.position += transform.rotation.Rotate(p.spawnOffset);
        particle.position += p.spawnShape == ParticleSpawnShape::Sphere ? offset : transform.rotation.Rotate(offset);
    }

    const math::Vec3 localVelocity{
        p.initialVelocity.x + p.velocityRandom.x * RandomSigned(),
        p.initialVelocity.y + p.velocityRandom.y * RandomSigned(),
        p.initialVelocity.z + p.velocityRandom.z * RandomSigned(),
    };
    particle.velocity = transform.rotation.Rotate(localVelocity);
    particle.orientation = transform.rotation;

    particle.look = state.look;
    const uint32_t frames = particle.look->FrameCount();
    const auto& animation = particle.look->animation;
    const auto range = ResolveParticleFrameRange(animation.first, animation.last, frames);
    const double random = Random01();
    particle.randomFrameIndex = static_cast<uint32_t>(random * range.Count());
    if (animation.mode == ParticleFrameAnimation::Rate && animation.randomStart &&
        std::isfinite(animation.fps) && animation.fps > 0.f)
        particle.animTime = random * range.Count() / animation.fps;
    UpdateFrame(particle);
    for (float& value : particle.random)
        value = NextRandom01(m_lookRng);
    // Born below the floor (a floor raised above the emitter): start on it, as the
    // simulation would put it there one step later. Else it shows below for a frame.
    if (p.collideWithFloor)
        particle.position.y = std::max(particle.position.y, state.floorY + FloorOffset(particle, p));
    uint32_t slotIndex;
    if (m_freeSlots.empty())
    {
        if (m_slots.size() >= std::numeric_limits<uint32_t>::max()) return NULL_PARTICLE;
        slotIndex = static_cast<uint32_t>(m_slots.size());
        m_slots.emplace_back();
    }
    else
    {
        slotIndex = m_freeSlots.back();
        m_freeSlots.pop_back();
    }
    auto& slot = m_slots[slotIndex];
    slot.pool = &state;
    slot.index = state.particles.size();
    particle.id = {m_system, slotIndex, slot.generation};
    state.particles.push_back(particle);
    return particle.id;
}

void ParticleSystem::SpawnMany(EmitterState& state, const WorldTransformComponent& transform, uint32_t count)
{
    for (uint32_t i = 0u; i < count; ++i)
        if (!Spawn(state, transform).IsValid())
            break;
}

void ParticleSystem::EmitParticles(EmitterState& state, const WorldTransformComponent& transform, float dt)
{
    const auto& emitter = state.params;
    if (!state.burstDone)
    {
        uint32_t count = emitter.burstCount;
        if (emitter.burstCountMax > count)
            count += static_cast<uint32_t>(double(Random01()) * (double(emitter.burstCountMax - count) + 1.));
        SpawnMany(state, transform, count);
        state.burstDone = true;
    }

    const bool emitting = emitter.looping || state.time < emitter.duration;
    if (emitting && std::isfinite(emitter.emitRate) && emitter.emitRate > 0.f)
    {
        state.emitAccumulator += emitter.emitRate * dt;
        const float count = std::floor(state.emitAccumulator);
        state.emitAccumulator -= count;
        SpawnMany(state, transform, static_cast<uint32_t>(std::min<double>(count, emitter.maxParticles)));
    }
}

void ParticleSystem::Emit(EmitterState& state, const WorldTransformComponent& transform, float dt)
{
    if (state.params.looping)
    {
        const float cycle = std::max(state.params.duration, kMinLoopDuration);
        if (state.time >= cycle)
        {
            state.time = std::fmod(state.time, cycle);
            state.burstDone = false;
        }
    }
    EmitParticles(state, transform, dt);
    state.time += dt;
}

void ParticleSystem::Prewarm(EmitterState& state, const WorldTransformComponent& transform)
{
    const auto& emitter = state.params;
    const double cycle = std::max(emitter.duration, kMinLoopDuration);
    const double lifetime = std::max(0.01, double(emitter.particleLifetime));
    const double randomness = std::clamp(std::isfinite(emitter.lifetimeRandom) ? emitter.lifetimeRandom : 0.f, 0.f, 1.f);
    double remaining = std::min(lifetime * (1. + randomness), kMaxPrewarmDuration);
    const double stepLimit = std::min(1. / 60., lifetime / 4.);
    // Genug Emissionsgeschichte fuer die lebenden Partikel. Mitten im Durchgang
    // enden, damit der letzte Burst bereits sichtbar ist und der naechste warten kann.
    const double startPhase = std::min(cycle, lifetime) / 2.;
    double phase = startPhase - std::fmod(remaining, cycle);
    if (phase < 0.)
        phase += cycle;
    state.burstDone = phase > 0.;
    const size_t firstParticle = state.particles.size();
    while (remaining > 0.)
    {
        const double untilBurst = cycle - phase;
        const double step = std::min({remaining, stepLimit, untilBurst});
        EmitParticles(state, transform, static_cast<float>(step));
        Simulate(state, static_cast<float>(step), firstParticle);
        remaining -= step;
        if (step == untilBurst)
        {
            phase = 0.;
            state.burstDone = false;
        }
        else
            phase += step;
    }
    state.time = static_cast<float>(startPhase);
    state.burstDone = true;
}

bool ParticleSystem::FollowEmitter(EmitterState& state, const WorldTransformComponent& transform)
{
    const bool isNew = !state.placed;
    const bool moved = state.placed && (!(state.lastPosition == transform.position) ||
        state.lastRotation.x != transform.rotation.x || state.lastRotation.y != transform.rotation.y ||
        state.lastRotation.z != transform.rotation.z || state.lastRotation.w != transform.rotation.w);
    if (moved && state.params.localSpace)
    {
        const math::Quat turn = transform.rotation * state.lastRotation.Conjugate();
        for (Particle& particle : state.particles)
        {
            particle.position = transform.position + turn.Rotate(particle.position - state.lastPosition);
            particle.velocity = turn.Rotate(particle.velocity);
            particle.orientation = (turn * particle.orientation).Normalized();
        }
    }
    state.placed = true;
    state.lastPosition = transform.position;
    state.lastRotation = transform.rotation;
    return isNew || moved;
}

bool ParticleSystem::MayPause(const EmitterState& state) noexcept
{
    const ParticleEmitterComponent& p = state.params;
    return p.playing && p.looping && state.runIn <= 0.f &&
        std::none_of(state.particles.begin(), state.particles.end(), [](const Particle& particle) { return particle.byScript; });
}

bool ParticleSystem::IsPaused(EntityID entity) const noexcept
{
    const auto it = m_emitters.find(entity);
    return it != m_emitters.end() && it->second.paused;
}

bool ParticleSystem::SeesParticles(const EmitterState& state, const ParticleFrustum& frustum)
{
    if (state.particles.empty())
        return false;
    const ParticleEmitterComponent& p = state.params;
    const float size = std::fabs(p.startSize) * LargestValue(p.sizeOverLifetime, 0.f) *
        (1.f + std::clamp(p.sizeRandom, 0.f, 1.f));
    const float stretch = std::max(FiniteOrZero(p.velocityStretch), 0.f);
    math::Vec3 low = state.particles.front().position, high = low;
    float fastest = 0.f, radius = 0.f, lengthened = 0.f;
    const ParticleLook* look = nullptr;      // older particles keep the look they were born with
    ParticleExtent extent{};
    for (const Particle& particle : state.particles)
    {
        if (!Finite(particle.position))
            return true;
        low = {std::min(low.x, particle.position.x), std::min(low.y, particle.position.y), std::min(low.z, particle.position.z)};
        high = {std::max(high.x, particle.position.x), std::max(high.y, particle.position.y), std::max(high.z, particle.position.z)};
        if (particle.look.get() != look)
        {
            look = particle.look.get();
            const std::optional<ParticleExtent> known = ExtentOf(p, *look, frustum.sizes);
            if (!known)
                return true;
            extent = *known;
            lengthened = std::max(lengthened, extent.stretch);
            radius = std::max(radius, RadiusOf(extent, *look, look->maxSize * size, false));
        }
        if (particle.sizeOverride.x > 0.f)
            radius = std::max(radius, RadiusOf(extent, *look, {particle.sizeOverride.x * look->maxOverride.x,
                                                               particle.sizeOverride.y * look->maxOverride.y}, true));
        if (stretch > 0.f)
            fastest = std::max(fastest, particle.velocity.LengthSq());
    }
    if (stretch > 0.f)
        radius += stretch * lengthened * (std::sqrt(fastest) * LargestValue(p.speedOverLifetime, 1.f) +
                                              2.f * std::max(FiniteOrZero(p.noiseStrength), 0.f));
    return TouchesFrustum(low, high, radius, frustum);
}

bool ParticleSystem::SeesReach(const EmitterState& state, const ParticleFrustum& frustum)
{
    const ParticleEmitterComponent& p = state.params;
    const std::optional<ParticleExtent> extent = ExtentOf(p, *state.look, frustum.sizes);
    if (!extent || !(p.drag >= 0.f))
        return true;

    math::Vec3 half{};
    switch (p.spawnShape)
    {
    case ParticleSpawnShape::Sphere:
        half = math::Vec3{1.f, 1.f, 1.f} * std::max(p.emitterRadius, 0.f);
        break;
    case ParticleSpawnShape::Box:
        half = TurnedHalf(state.lastRotation, p.boxSize * 0.5f);
        break;
    case ParticleSpawnShape::Torus:
    {
        const float ring = std::max(p.torusRadius, 0.f), tube = std::clamp(p.torusTubeRadius, 0.f, ring);
        half = TurnedHalf(state.lastRotation, {ring + tube, tube, ring + tube});
        break;
    }
    case ParticleSpawnShape::Plane:
        half = TurnedHalf(state.lastRotation, {p.planeWidth * 0.5f, 0.f, p.planeDepth * 0.5f});
        break;
    }

    // The farthest a particle gets in its life. Drag ends a flight after velocity / drag
    // and limits falling to gravity / drag; without it a fall is half g t squared, here
    // with the longest time step on top.
    const float life = LongestLife(p) + kMaxStep;
    const float faster = LargestValue(p.speedOverLifetime, 1.f);
    const float flightTime = (p.drag > 0.f ? std::min(life, 1.f / p.drag) : life) * faster;
    const float fallTime = (p.drag > 0.f ? std::min(0.5f * life * (life + kMaxStep), life / p.drag)
                                         : 0.5f * life * (life + kMaxStep)) * faster;
    const float swerve = std::max(FiniteOrZero(p.noiseStrength), 0.f);
    const math::Vec3 velocity = state.lastRotation.Rotate(p.initialVelocity) * flightTime;
    const math::Vec3 spread = TurnedHalf(state.lastRotation, p.velocityRandom) * flightTime;
    const math::Vec3 fall = p.gravity * fallTime;
    const math::Vec3 start = state.lastPosition + state.lastRotation.Rotate(p.spawnOffset);
    const float side = swerve * life;
    const auto down = [&](float v, float s, float g) { return std::min(v - s, 0.f) + std::min(g, 0.f) - side; };
    const auto up = [&](float v, float s, float g) { return std::max(v + s, 0.f) + std::max(g, 0.f) + side; };
    math::Vec3 low = start - half + math::Vec3{down(velocity.x, spread.x, fall.x), down(velocity.y, spread.y, fall.y),
                                              down(velocity.z, spread.z, fall.z)};
    math::Vec3 high = start + half + math::Vec3{up(velocity.x, spread.x, fall.x), up(velocity.y, spread.y, fall.y),
                                               up(velocity.z, spread.z, fall.z)};

    const float size = std::fabs(p.startSize) * LargestValue(p.sizeOverLifetime, 0.f) *
        (1.f + std::clamp(p.sizeRandom, 0.f, 1.f));
    float margin = RadiusOf(*extent, *state.look, state.look->maxSize * size, false);
    if (p.collideWithFloor)
    {
        // Lifted onto the floor and thrown back up, at most as far as it could fly down.
        const float bounced = start.y + half.y - low.y;
        low.y = std::max(low.y, std::min(state.floorY, high.y));
        high.y = std::max(high.y, state.floorY + 2.f * margin) + (p.dieOnFloor ? 0.f : bounced);
    }
    if (const float stretch = std::max(FiniteOrZero(p.velocityStretch), 0.f); stretch > 0.f)
        margin += stretch * extent->stretch * faster *
            (p.initialVelocity.Length() + p.velocityRandom.Length() + p.gravity.Length() * life) +
            stretch * extent->stretch * 2.f * swerve;
    // Wakes up a little before it comes into the picture.
    constexpr float kAhead = 0.5f;
    return TouchesFrustum(low, high, margin * 1.1f + kAhead, frustum);
}

void ParticleSystem::Simulate(EmitterState& state, float dt, size_t firstParticle)
{
    const ParticleEmitterComponent& p = state.params;
    const float dragFactor = std::max(0.f, 1.f - p.drag * dt);
    // A curve that is 1 everywhere changes nothing: skip it per particle.
    const bool speedCurve = std::any_of(p.speedOverLifetime.begin(), p.speedOverLifetime.end(),
                                        [](const ParticleCurveKey& key) { return key.value != 1.f; });
    auto& particles = state.particles;
    for (size_t i = firstParticle; i < particles.size();)
    {
        Particle& particle = particles[i];
        const float oldContact = state.floorY + FloorOffset(particle, p);
        particle.age += dt;
        if (particle.age >= particle.lifetime)
        {
            RemoveAt(state, i);
            continue;
        }
        if (!particle.paused)
            particle.animTime += dt;
        UpdateFrame(particle);
        if (!particle.motion)
        {
            ++i;
            continue;
        }
        particle.velocity = (particle.velocity + p.gravity * dt) * dragFactor;
        const float speed = speedCurve
            ? std::max(0.f, EvaluateParticleCurve(p.speedOverLifetime, std::clamp(particle.age / particle.lifetime, 0.f, 1.f), 1.f))
            : 1.f;
        const math::Vec3 swerve = ParticleNoise(p, particle.position, particle.age);
        particle.position = particle.position + particle.velocity * (dt * speed) + swerve * dt;

        if (p.collideWithFloor)
        {
            const float floor = state.floorY + FloorOffset(particle, p);
            if (particle.position.y < floor)
            {
                const bool impact = particle.velocity.y < 0.f && particle.position.y < oldContact;
                if (impact && p.dieOnFloor)
                {
                    RemoveAt(state, i);
                    continue;
                }
                particle.position.y = floor;
                if (impact)
                {
                    const float keep = std::clamp(1.f - p.floorFriction, 0.f, 1.f);
                    particle.velocity.x *= keep;
                    particle.velocity.z *= keep;
                    particle.velocity.y = -particle.velocity.y * std::clamp(p.bounce, 0.f, 1.f);
                    if (particle.velocity.y < kRestSpeed)
                        particle.velocity.y = 0.f;
                }
            }
        }
        ++i;
    }
}

void ParticleSystem::Update(const ecs::World& world, float dt,
                            const std::unordered_set<EntityID>* only)
{
    dt = std::isfinite(dt) ? std::clamp(dt, 0.f, kMaxStep) : 0.f;

    for (auto& [id, state] : m_emitters)
        state.seen = false;

    world.View<ParticleEmitterComponent, WorldTransformComponent>(
        [&](EntityID id, const ParticleEmitterComponent& emitter, const WorldTransformComponent& transform)
    {
        if (only && only->count(id) == 0u)
            return;
        EmitterState& state = m_emitters[id];
        // What the last picture was: without a new one the answer stays.
        if (state.tested)
            state.unseen = !state.shown;
        state.tested = state.shown = false;
        if (!(state.params == emitter))
        {
            // Particles of the old settings live on for a while.
            if (state.placed)
                state.runIn = std::max({state.runIn, RunInTime(state.params), RunInTime(emitter)});
            state.params = emitter;
        }
        state.entity = id;
        RefreshLook(state);
        state.seen = true;
        if (FollowEmitter(state, transform))
            state.runIn = std::max(state.runIn, RunInTime(emitter));
        const bool active = IsEntityActiveInHierarchy(world, id);
        state.renderVisible = active && IsEntityVisibleInHierarchy(world, id);
        if (!active) return;
        state.floorY = FloorHeight(emitter, transform.position);

        if (m_pendingBursts.count(id) != 0u)
            state.runIn = std::max(state.runIn, RunInTime(emitter));
        state.paused = m_pauseUnseen && state.unseen && MayPause(state);
        if (state.paused)
            return;
        state.runIn = std::max(state.runIn - dt, 0.f);

        // Bestehende Partikel altern lassen und bewegen.
        Simulate(state, dt);

        const bool prewarm = emitter.playing && emitter.looping && emitter.prewarm &&
            !state.burstDone && std::isfinite(emitter.duration);
        if (prewarm)
            Prewarm(state, transform);

        // Script-Burst: auch bei pausiertem Emitter.
        if (const auto burst = m_pendingBursts.find(id); burst != m_pendingBursts.end())
        {
            SpawnMany(state, transform, burst->second);
            m_pendingBursts.erase(burst);
        }

        if (!emitter.playing)
        {
            state.emitAccumulator = 0.f;
            return;
        }

        if (!prewarm)
        {
            float step = dt;
            if (const float delay = emitter.EffectiveStartDelay(); state.waited < delay)
            {
                constexpr float kTolerance = 1e-4f;   // sums of time steps
                state.waited += dt;
                if (state.waited + kTolerance < delay)
                    return;
                step = std::clamp(state.waited - delay, 0.f, dt);
                state.waited = delay;
            }
            Emit(state, transform, step);
        }
    });

    for (auto it = m_emitters.begin(); it != m_emitters.end();)
    {
        if (!it->second.seen)
        {
            ClearPool(it->second);
            it = m_emitters.erase(it);
        }
        else
            ++it;
    }
    // Bursts fuer Entities ohne (simulierten) Emitter verfallen.
    m_pendingBursts.clear();

    for (auto& state : m_detached)
        Simulate(*state, dt);
    m_detached.erase(std::remove_if(m_detached.begin(), m_detached.end(),
                                    [](const auto& state) { return state->particles.empty(); }),
                     m_detached.end());
}

// Where Simulate(step) takes the particle, `ahead` seconds of it. false = it has died.
bool ParticleSystem::MoveIntoStep(Particle& particle, const EmitterState& state, float ahead, float step)
{
    const ParticleEmitterComponent& p = state.params;
    if (particle.age + ahead >= particle.lifetime)
        return false;
    if (particle.motion)
    {
        const math::Vec3 velocity = (particle.velocity + p.gravity * step) * std::max(0.f, 1.f - p.drag * step);
        const float speed = std::max(0.f, EvaluateParticleCurve(p.speedOverLifetime,
            std::clamp((particle.age + step) / particle.lifetime, 0.f, 1.f), 1.f));
        particle.position += (velocity * speed + ParticleNoise(p, particle.position, particle.age + step)) * ahead;
    }
    particle.age += ahead;
    if (!particle.paused)
        particle.animTime += ahead;
    UpdateFrame(particle);
    if (particle.motion && p.collideWithFloor)
        particle.position.y = std::max(particle.position.y, state.floorY + FloorOffset(particle, p));
    return true;
}

// Value in [0, 1) that picks the model of a particle. Mixed from its fixed random
// values instead of drawing one more, which would change the look of every effect.
static float ModelChoice(const Particle& particle) noexcept
{
    uint32_t h = 0x9E3779B9u;
    for (const float value : particle.random)
    {
        h ^= std::bit_cast<uint32_t>(value);
        h ^= h >> 16;
        h *= 0x85EBCA6Bu;
        h ^= h >> 13;
        h *= 0xC2B2AE35u;
        h ^= h >> 16;
    }
    return static_cast<float>(h >> 8) * (1.f / 16777216.f);
}

void ParticleSystem::CollectBillboards(const math::Vec3& cameraPosition,
                                       std::vector<ParticleBillboard>& alpha,
                                       std::vector<ParticleBillboard>& additive,
                                       const ParticleFrustum* frustum) const
{
    alpha.clear();
    additive.clear();

    std::vector<ParticleColorKey> linearColors;
    const auto collect = [&](const EmitterState& state)
    {
        if (frustum)
            state.tested = true;
        if (!state.renderVisible) return;
        const ParticleEmitterComponent& p = state.params;
        // Between two steps the particles are ahead of the places tested here.
        if (frustum && m_pictureAhead <= 0.f)
        {
            const bool seen = SeesParticles(state, *frustum);
            // Only matters where the emitter could pause.
            if (seen || !m_pauseUnseen || !p.looping || !p.playing || SeesReach(state, *frustum))
                state.shown = true;
            if (!seen) return;
        }
        else
            state.shown = true;
        // The gradient is blended in linear space, as the renderer adds light.
        linearColors.clear();
        for (const ParticleColorKey& key : p.colorOverLifetime)
            linearColors.push_back({key.time, {SrgbToLinear(key.color.x), SrgbToLinear(key.color.y), SrgbToLinear(key.color.z)}});
        auto& target = IsParticleBlendSorted(p.blendMode) ? alpha : additive;
        const math::Vec3 variation{SrgbToLinear(p.colorVariation.x), SrgbToLinear(p.colorVariation.y),
                                   SrgbToLinear(p.colorVariation.z)};
        const math::Vec3 tint{SrgbToLinear(p.tint.x), SrgbToLinear(p.tint.y), SrgbToLinear(p.tint.z)};
        const bool varied = !(p.colorVariation == math::Vec3{1.f, 1.f, 1.f} && p.tint == p.colorVariation);
        constexpr float kRadians = math::TWO_PI / 360.f;
        const float startRotation = FiniteOrZero(p.startRotation) * kRadians;
        const float rotationRandom = FiniteOrZero(p.rotationRandom) * kRadians;
        const float rotationSpeed = FiniteOrZero(p.rotationSpeed) * kRadians;
        const float rotationSpeedRandom = FiniteOrZero(p.rotationSpeedRandom) * kRadians;
        const float stretch = std::max(FiniteOrZero(p.velocityStretch), 0.f);
        const float softDistance = std::max(FiniteOrZero(p.softDistance), 0.f);
        const size_t firstOfEmitter = target.size();
        const ParticleModelPicker models(p.models);
        for (const Particle& simulated : state.particles)
        {
            Particle moved;
            if (m_pictureAhead > 0.f)
            {
                moved = simulated;
                if (!MoveIntoStep(moved, state, m_pictureAhead, m_pictureStep))
                    continue;
            }
            const Particle& particle = m_pictureAhead > 0.f ? moved : simulated;
            const float t = std::clamp(particle.age / particle.lifetime, 0.f, 1.f);
            ParticleBillboard billboard{};
            billboard.position = particle.position;
            billboard.size = ParticleSize(particle, p);
            math::Vec3 color = EvaluateParticleColor(linearColors, t);
            if (varied)
            {
                const float share = particle.random[1];
                color.x *= tint.x + (variation.x - tint.x) * share;
                color.y *= tint.y + (variation.y - tint.y) * share;
                color.z *= tint.z + (variation.z - tint.z) * share;
            }
            billboard.color = math::Vec4{
                color.x * p.intensity,
                color.y * p.intensity,
                color.z * p.intensity,
                std::clamp(EvaluateParticleCurve(p.alphaOverLifetime, t, 1.f), 0.f, 1.f),
            };
            if (billboard.size.x <= 0.f || billboard.size.y <= 0.f || billboard.color.w <= 0.f)
                continue;
            billboard.look = particle.look;
            billboard.blendMode = p.blendMode;
            billboard.material = p.materialPath.empty() ? nullptr : &p.materialPath;
            billboard.materialValues = p.materialPath.empty() || p.materialValues.empty() ? nullptr : &p.materialValues;
            billboard.age = t;
            billboard.random = particle.random[4];
            billboard.softDistance = softDistance;
            billboard.lit = p.lit;
            billboard.mode = p.renderMode;
            if (p.renderMode == ParticleRenderMode::Model)
                if (const ParticleModel* model = models.Pick(ModelChoice(particle)))
                    billboard.model = &model->path;
            billboard.rotation = startRotation + rotationRandom * (particle.random[2] * 2.f - 1.f) +
                (rotationSpeed + rotationSpeedRandom * (particle.random[3] * 2.f - 1.f)) * particle.age;
            const bool alongFlight = p.renderMode == ParticleRenderMode::Image && p.alignment == ParticleAlignment::Flight;
            if (p.renderMode == ParticleRenderMode::Image)
                billboard.alignment = p.alignment;
            if ((stretch > 0.f || alongFlight) && particle.motion)
            {
                // The way flown per second, as Simulate moves the particle.
                const float speed = std::max(0.f, EvaluateParticleCurve(p.speedOverLifetime, t, 1.f));
                const math::Vec3 flight = particle.velocity * speed + ParticleNoise(p, particle.position, particle.age);
                billboard.stretch = flight * stretch;
                if (alongFlight)
                {
                    billboard.flight = flight;
                    billboard.rotation = 0.f;
                }
            }
            if (p.renderMode != ParticleRenderMode::Image)
                billboard.orientation = GeometryOrientation(particle, p.tumble, billboard.rotation, billboard.stretch);
            billboard.frame = particle.frame;
            if (p.frameBlend)
                if (const ParticleFramePosition position = FramePosition(particle); position.frame == particle.frame)
                {
                    billboard.nextFrame = position.next;
                    billboard.frameBlend = position.blend;
                }
            billboard.texture = particle.look->texture.empty() ? nullptr : &particle.look->texture;
            if (particle.look->frames.empty())
            {
                const uint32_t columns = particle.look->columns;
                const float frameW = 1.f / float(columns);
                const float frameH = 1.f / float(particle.look->rows);
                const auto cell = [&](uint32_t frame) {
                    const float u0 = float(frame % columns) * frameW;
                    const float v0 = float(frame / columns) * frameH;
                    return math::Vec4{u0, v0, u0 + frameW, v0 + frameH};
                };
                billboard.uvRect = cell(particle.frame);
                billboard.nextUvRect = cell(billboard.nextFrame);
                billboard.gridAspect = particle.sizeOverride.x <= 0.f;
            }
            else
            {
                const auto& frame = particle.look->frames[particle.frame];
                billboard.pivot = {frame.pivotX, frame.pivotY};
            }
            target.push_back(billboard);
        }
        // Blending that needs no order: equal models together, one draw call each.
        if (&target == &additive && p.renderMode == ParticleRenderMode::Model && p.models.size() > 1u)
            std::stable_sort(target.begin() + static_cast<std::ptrdiff_t>(firstOfEmitter), target.end(),
                             [](const ParticleBillboard& a, const ParticleBillboard& b) { return std::less<>{}(a.model, b.model); });
    };

    for (const auto& [id, state] : m_emitters)
        collect(state);
    for (const auto& state : m_detached)
        collect(*state);

    std::sort(alpha.begin(), alpha.end(),
        [&](const ParticleBillboard& a, const ParticleBillboard& b) {
            return (a.position - cameraPosition).LengthSq() > (b.position - cameraPosition).LengthSq();
        });
}

} // namespace engine::particles
