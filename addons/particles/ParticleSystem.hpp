#pragma once
// =============================================================================
// KROM Engine - addons/particles/ParticleSystem.hpp
// CPU-Simulation des Partikel-Addons, ohne GPU testbar.
//
// Pro Frame nach dem TransformSystem: Update(world, dt) liest Emitter und
// WorldTransform (die World wird nicht veraendert), erzeugt, bewegt und
// entfernt Partikel. Der Zustand haengt an der EntityID; entfernte Emitter
// verschwinden samt Partikeln. CollectBillboards liefert die Partikel des
// Frames fuer den ParticleRenderer.
// =============================================================================

#include "addons/particles/ParticleComponents.hpp"
#include "addons/particles/ParticleAnimation.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace engine::particles {

struct ParticleLook
{
    std::string texture;
    uint32_t columns = 1u, rows = 1u;
    std::vector<ParticleFrame> frames;
    ParticleFrameSettings animation;
    std::vector<ParticleClip> clips;
    // Largest picture of all frames, for the visibility test: edges of a particle of
    // size 1 (by the emitter, or set by a script) and the pivot's share of them.
    math::Vec2 maxSize{1.f, 1.f}, maxOverride{1.f, 1.f}, maxPivot{0.5f, 0.5f};
    [[nodiscard]] uint32_t FrameCount() const noexcept;
};

enum class FrameMode : uint8_t { Emitter, Fixed, Rate, OverLifetime, Manual };

struct Particle
{
    math::Vec3 position{};
    math::Vec3 velocity{};
    float age      = 0.f;
    float lifetime = 1.f;
    uint32_t frame = 0u;
    ParticleID id{};
    std::shared_ptr<const ParticleLook> look;
    math::Vec2 sizeOverride{};
    uint32_t firstFrame = 0u, lastFrame = 0u;
    double fps = 0., animTime = 0., animLength = 0.;
    FrameMode frameMode = FrameMode::Emitter;
    bool loop = false, paused = false, motion = true;
    bool byScript = false;   // made by SpawnParticle, a script may hold its ID
    uint32_t randomFrameIndex = 0u;
    // Fixed random values of this particle in [0, 1): size, color, start angle,
    // turning speed, and the random number for materials.
    std::array<float, 5> random{};
    math::Quat orientation = math::Quat::Identity();   // of the emitter at birth, for spheres and models
};

// Ein Partikel fuer den Renderer: Weltposition, Kantenlaenge, lineare Farbe
// (bereits mit intensity multipliziert), Textur und Bildausschnitt.
struct ParticleBillboard
{
    math::Vec3 position{};
    math::Vec2 size{};
    math::Vec2 pivot{0.5f, 0.5f};
    math::Vec4 color{};
    // Asset-Pfad der Textur (zeigt in die Emitter-Daten, gueltig bis zum
    // naechsten Update); nullptr = weiche Scheibe.
    const std::string* texture = nullptr;
    math::Vec4 uvRect{0.f, 0.f, 1.f, 1.f};   // u0, v0, u1, v1
    std::shared_ptr<const ParticleLook> look;
    uint32_t frame = 0u;
    // The frame the image fades into: 0 = shows frame only.
    uint32_t nextFrame = 0u;
    float frameBlend = 0.f;
    math::Vec4 nextUvRect{0.f, 0.f, 1.f, 1.f};   // as uvRect
    bool gridAspect = false;
    ParticleBlendMode blendMode = ParticleBlendMode::Alpha;
    // Material path, lives as long as texture; nullptr = none.
    const std::string* material = nullptr;
    const std::vector<ParticleMaterialValue>* materialValues = nullptr;   // nullptr = as the material says
    float rotation = 0.f;        // radians, counterclockwise in the image plane
    math::Vec3 stretch{};        // added length along the flight (world); zero = off
    ParticleAlignment alignment = ParticleAlignment::Camera;   // images
    math::Vec3 flight{};         // way flown per second (world), for ParticleAlignment::Flight
    float age = 0.f;             // 0 = born, 1 = dies
    float random = 0.f;          // [0, 1), fixed per particle
    float softDistance = 0.f;    // meters, 0 = hard edge
    bool lit = false;
    ParticleRenderMode mode = ParticleRenderMode::Image;
    const std::string* model = nullptr;   // path, lives as long as texture; Model only
    math::Quat orientation = math::Quat::Identity();   // Sphere and Model, rotation included
};

// Sizes of files the simulation does not read. nullopt = not loaded yet.
class ParticleSizeSource
{
public:
    virtual ~ParticleSizeSource() = default;
    // Width divided by height of the texture; empty path = the soft disc.
    [[nodiscard]] virtual std::optional<float> TextureAspect(const std::string& path) const = 0;
    // Distance of the farthest vertex from the origin of the model.
    [[nodiscard]] virtual std::optional<float> ModelRadius(const std::string& path) const = 0;
};

// What one camera sees. planes point inwards: xyz * position + w >= 0 is inside.
struct ParticleFrustum
{
    std::array<math::Vec4, 6> planes{};
    const ParticleSizeSource* sizes = nullptr;
    // viewProjection in engine clip space (depth 0..1).
    [[nodiscard]] static ParticleFrustum From(const math::Mat4& viewProjection, const ParticleSizeSource* sizes = nullptr) noexcept;
};

class ParticleSystem
{
public:
    explicit ParticleSystem(uint32_t seed = 0x2545F491u) noexcept;
    ParticleSystem(const ParticleSystem&) = delete;
    ParticleSystem& operator=(const ParticleSystem&) = delete;

    ParticleID SpawnParticle(const ecs::World& world, EntityID emitter, const math::Vec3& position);
    bool SetParticlePosition(ParticleID id, const math::Vec3& position);
    bool SetParticleVelocity(ParticleID id, const math::Vec3& velocity);
    bool SetParticleMotionEnabled(ParticleID id, bool enabled);
    bool SetParticleSize(ParticleID id, const math::Vec2& size);
    bool SetParticleFrame(ParticleID id, uint32_t frame);
    bool PlayParticleFrames(ParticleID id, uint32_t first, uint32_t last, float fps, bool loop = false);
    bool PlayParticleFramesOverLifetime(ParticleID id, uint32_t first, uint32_t last);
    bool PlayParticleClip(ParticleID id, std::string_view name);
    bool SetParticleFrameProgress(ParticleID id, uint32_t first, uint32_t last, float progress);
    bool SetParticleAnimationPaused(ParticleID id, bool paused);
    [[nodiscard]] std::optional<uint32_t> GetParticleFrame(ParticleID id) const;
    [[nodiscard]] bool IsParticleAlive(ParticleID id) const;
    [[nodiscard]] EntityID ParticleEmitter(ParticleID id) const;
    bool RemoveParticle(ParticleID id);

    // only != nullptr: nur diese Emitter simulieren; alle anderen werden samt
    // Partikeln verworfen und starten neu, sobald sie wieder dabei sind
    // (Editor: nur die Auswahl spielt ab).
    void Update(const ecs::World& world, float dt,
                const std::unordered_set<EntityID>* only = nullptr);

    // Vergisst alle Emitter und Partikel (z.B. bei Szenenwechsel).
    void Clear() noexcept;
    // Startet einen Emitter neu: Partikel weg, Zeit 0, Prewarm und Burst erneut.
    void Restart(EntityID entity);
    // Entfernt die vorhandenen Partikel eines Emitters (z.B. beim harten Stopp).
    void ClearParticles(EntityID entity);
    // count Partikel beim naechsten Update am Emitter erzeugen, auch wenn er
    // nicht spielt (maxParticles gilt weiter).
    void Burst(EntityID entity, uint32_t count);
    // Einmaliger Effekt ohne Entity: count Partikel mit den Einstellungen von
    // params an position (Ausrichtung rotation). Lebt, bis alle Partikel weg sind.
    // Ein relativer Boden bezieht sich auf position.
    void EmitAt(const ParticleEmitterComponent& params, const math::Vec3& position,
                uint32_t count, const math::Quat& rotation = math::Quat::Identity());

    // Emitter fertig: keine Partikel mehr und es kommen keine neuen (aus oder
    // Emissionsdauer ohne Schleife vorbei). false, solange er noch nicht simuliert wurde.
    [[nodiscard]] bool IsFinished(EntityID entity) const noexcept;
    // Wurzeln mit ParticleEffectAutoDestroyComponent, deren Emitter (samt Kindern)
    // alle fertig sind - zum Entfernen durch die Runtime.
    void CollectFinishedEffects(const ecs::World& world, std::vector<EntityID>& out) const;

    [[nodiscard]] size_t   EmitterCount() const noexcept { return m_emitters.size(); }
    [[nodiscard]] size_t   DetachedEffectCount() const noexcept { return m_detached.size(); }
    [[nodiscard]] uint32_t ParticleCount() const noexcept;
    [[nodiscard]] uint32_t ParticleCount(EntityID entity) const noexcept;
    [[nodiscard]] const std::vector<Particle>* Particles(EntityID entity) const noexcept;

    // For callers with a fixed time step: the pictures show the particles `ahead`
    // seconds into the step that comes next (0..step), without simulating it.
    // Else motion stutters on screens that are faster than the steps.
    void SetPictureOffset(float ahead, float step) noexcept
    {
        m_pictureStep = std::isfinite(step) ? std::max(step, 0.f) : 0.f;
        m_pictureAhead = std::isfinite(ahead) ? std::clamp(ahead, 0.f, m_pictureStep) : 0.f;
    }

    // alpha: alle Blend-Modes ausser Additiv, von hinten nach vorn sortiert
    // (Abstand zu cameraPosition).
    // additive: unsortiert. Beide Listen werden vorher geleert.
    // frustum: emitters whose particles are all outside of it are left out. Update
    // learns from it which emitters no camera shows (SetPauseUnseen).
    void CollectBillboards(const math::Vec3& cameraPosition,
                           std::vector<ParticleBillboard>& alpha,
                           std::vector<ParticleBillboard>& additive,
                           const ParticleFrustum* frustum = nullptr) const;

    // Like Unity's culling mode "Automatic": looping emitters stand still while no
    // camera that collected with a frustum since the last update can see them. Others
    // go on: one-shot effects (they have to end), moving emitters, stopped ones and
    // those with particles a script made. An emitter runs once through the life of its
    // particles before it may pause, so it is never seen half built up.
    void SetPauseUnseen(bool enabled) noexcept { m_pauseUnseen = enabled; }
    [[nodiscard]] bool IsPaused(EntityID entity) const noexcept;

private:
    struct EmitterState
    {
        ParticleEmitterComponent params{};
        std::vector<Particle> particles;
        float emitAccumulator = 0.f;
        float time            = 0.f;     // seit Start, fuer duration
        float waited          = 0.f;     // since the start, for startDelay
        bool  burstDone       = false;
        float floorY          = 0.f;     // Welt-Hoehe der Bodenebene (collideWithFloor)
        bool  renderVisible   = true;
        bool  seen            = false;   // in diesem Update noch vorhanden
        EntityID entity = NULL_ENTITY;
        std::shared_ptr<const ParticleLook> look;
        // Emitter placement of the last update (localSpace carries particles along).
        bool       placed = false;
        math::Vec3 lastPosition{};
        math::Quat lastRotation = math::Quat::Identity();
        float runIn  = 0.f;      // seconds until the emitter may pause
        bool  paused = false;
        bool  unseen = false;    // no camera saw it in the last frame that was drawn
        // Written by CollectBillboards: what the cameras found since the last update.
        mutable bool tested = false, shown = false;
    };

    struct Slot
    {
        EmitterState* pool = nullptr;
        size_t index = 0u;
        uint32_t generation = 1u;
    };
    friend struct ParticleSystemTestAccess;
    [[nodiscard]] Slot* FindSlot(ParticleID id);
    [[nodiscard]] const Slot* FindSlot(ParticleID id) const;
    void RemoveAt(EmitterState& state, size_t index);
    void ClearPool(EmitterState& state);
    static void RefreshLook(EmitterState& state);
    ParticleID Spawn(EmitterState& state, const WorldTransformComponent& transform, bool exactPosition = false);
    void SpawnMany(EmitterState& state, const WorldTransformComponent& transform, uint32_t count);
    void EmitParticles(EmitterState& state, const WorldTransformComponent& transform, float dt);
    void Emit(EmitterState& state, const WorldTransformComponent& transform, float dt);
    void Prewarm(EmitterState& state, const WorldTransformComponent& transform);
    // true: the emitter is new or has moved.
    static bool FollowEmitter(EmitterState& state, const WorldTransformComponent& transform);
    [[nodiscard]] static bool MayPause(const EmitterState& state) noexcept;
    // Can the particles there are be seen / any the emitter makes at its place?
    [[nodiscard]] static bool SeesParticles(const EmitterState& state, const ParticleFrustum& frustum);
    [[nodiscard]] static bool SeesReach(const EmitterState& state, const ParticleFrustum& frustum);
    bool m_pauseUnseen = false;
    void Simulate(EmitterState& state, float dt, size_t firstParticle = 0u);
    [[nodiscard]] static bool MoveIntoStep(Particle& particle, const EmitterState& state, float ahead, float step);
    float m_pictureAhead = 0.f, m_pictureStep = 0.f;
    [[nodiscard]] static ParticleFramePosition FramePosition(const Particle& particle);
    static void UpdateFrame(Particle& particle);
    static math::Vec2 ParticleSize(const Particle& particle, const ParticleEmitterComponent& params);
    static float FloorOffset(const Particle& particle, const ParticleEmitterComponent& params);
    void LiftFromFloor(Slot& slot);
    float Random01() noexcept;           // [0, 1)
    float RandomSigned() noexcept;       // [-1, 1)
    math::Vec3 SampleSpawnOffset(const ParticleEmitterComponent& params) noexcept;

    std::unordered_map<EntityID, EmitterState> m_emitters;
    std::unordered_map<EntityID, uint32_t> m_pendingBursts;
    std::vector<std::unique_ptr<EmitterState>> m_detached;
    std::vector<Slot> m_slots;
    std::vector<uint32_t> m_freeSlots;
    uint32_t m_system;
    uint32_t m_rng;
    // Own sequence for the look of the particles, so that it never shifts the
    // sequence that places them.
    uint32_t m_lookRng;
};

// sRGB → linear fuer eine Farbkomponente (Alpha bleibt linear).
[[nodiscard]] float SrgbToLinear(float c) noexcept;

} // namespace engine::particles
