#pragma once
// =============================================================================
// KROM Engine - addons/particles/ParticleComponents.hpp
// Partikel-Emitter des Partikel-Addons (nur Daten). Simulation: ParticleSystem,
// Darstellung: ParticleRenderer.
//
// Partikel entstehen in einer Spawn-Form um den Weltursprung der Entity und
// fliegen danach unabhaengig vom Emitter im Weltraum. Farben in sRGB wie im
// Inspector, Alpha linear; intensity > 1 macht sie HDR-hell (Bloom).
// Ein nicht spielender Emitter (playing = false) eignet sich als Vorlage fuer
// Script-Effekte an beliebiger Position (IScriptContext::EmitParticlesAt).
// =============================================================================

#include "core/Math.hpp"
#include "ecs/ComponentMeta.hpp"
#include "addons/particles/ParticleTypes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace engine {

// What a particle shows.
enum class ParticleRenderMode : uint8_t
{
    Image = 0,   // flat image that always faces the camera
    Model = 1,   // 3D model (models), its size times the particle size
};

enum class ParticleBlendMode : uint8_t
{
    Alpha    = 0,   // Rauch, Staub: nach Tiefe sortiert, ueberdeckend
    Additive = 1,   // Feuer, Funken, Magie: addiert Licht, keine Sortierung
    // Bilder, deren Farbe schon mit Alpha multipliziert ist: Alpha 0 mit Farbe
    // leuchtet, Alpha 1 deckt - Feuer und Rauch in einem Emitter.
    Premultiplied = 2,
    Multiply = 3,   // dunkelt ab bzw. toent, was dahinter liegt (Weiss = nichts)
};

// Everything but Additive depends on the order and is sorted by depth.
[[nodiscard]] constexpr bool IsParticleBlendSorted(ParticleBlendMode mode) noexcept
{
    return mode != ParticleBlendMode::Additive;
}

// How a flat image stands in the world.
enum class ParticleAlignment : uint8_t
{
    Camera = 0,   // faces the camera
    Flight = 1,   // its up axis points along the flight
    Upright = 2,  // stands upright, turns to the camera about the vertical
    Flat = 3,     // lies flat on the ground
};

enum class ParticleSpawnShape : uint8_t
{
    Sphere,
    Box,
    Torus,
    Plane,
};

// One of the 3D models of an emitter. A particle picks one at birth: weight is
// how often, relative to the other models (6 and 3: twice as often). 0 = never.
struct ParticleModel
{
    std::string path;       // .glb/.gltf/.kmesh, "#mesh/N" picks a mesh of the file
    float       weight = 1.f;
    bool operator==(const ParticleModel&) const = default;
};

inline constexpr float kMaxParticleModelWeight = 1000.f;
// Path of the ball that effects saved with the former render mode "sphere" show.
inline constexpr const char* kParticleSphereModel = "sphere";

// Picks the model of a particle; made once for all particles of an emitter, so a
// long list costs little. Models without a file or with weight 0 are left out.
class ParticleModelPicker
{
public:
    explicit ParticleModelPicker(const std::vector<ParticleModel>& models)
    {
        float sum = 0.f;
        for (const ParticleModel& model : models)
            if (!model.path.empty() && model.weight > 0.f)
                m_ends.push_back({sum += model.weight, &model});
    }
    // value: [0, 1), fixed per particle. Null without a usable model.
    [[nodiscard]] const ParticleModel* Pick(float value) const noexcept
    {
        if (m_ends.empty())
            return nullptr;
        const float at = value * m_ends.back().first;
        const auto it = std::upper_bound(m_ends.begin(), m_ends.end(), at,
                                         [](float x, const auto& end) { return x < end.first; });
        return it == m_ends.end() ? m_ends.back().second : it->second;
    }

private:
    std::vector<std::pair<float, const ParticleModel*>> m_ends;   // running sum of the weights
};

// A point of a curve over the particle's life: time 0 = born, 1 = dies.
// Values between points are interpolated linearly; before the first and after
// the last point the curve keeps that point's value. Points are sorted by time.
struct ParticleCurveKey
{
    float time  = 0.f;
    float value = 0.f;
    bool operator==(const ParticleCurveKey&) const = default;
};

// A color point of the gradient (sRGB). The opacity has its own points
// (alphaOverLifetime), as in Unity's gradient.
struct ParticleColorKey
{
    float      time  = 0.f;
    math::Vec3 color { 1.f, 1.f, 1.f };
    bool operator==(const ParticleColorKey&) const = default;
};

// Index of the segment [keys[i], keys[i+1]] that holds t, and t's share in it.
// With one key (or t outside) both ends are the same key.
template<typename Key>
inline void FindParticleCurveSegment(const std::vector<Key>& keys, float t, size_t& a, size_t& b, float& f) noexcept
{
    f = 0.f;
    if (keys.size() < 2u || !(t > keys.front().time))
    {
        a = b = 0u;
        return;
    }
    if (t >= keys.back().time)
    {
        a = b = keys.size() - 1u;
        return;
    }
    b = 1u;
    while (b + 1u < keys.size() && keys[b].time < t)
        ++b;
    a = b - 1u;
    const float span = keys[b].time - keys[a].time;
    f = span > 0.f ? std::clamp((t - keys[a].time) / span, 0.f, 1.f) : 1.f;
}

[[nodiscard]] inline float EvaluateParticleCurve(const std::vector<ParticleCurveKey>& keys, float t, float fallback) noexcept
{
    if (keys.empty())
        return fallback;
    size_t a = 0u, b = 0u;
    float f = 0.f;
    FindParticleCurveSegment(keys, t, a, b, f);
    return keys[a].value + (keys[b].value - keys[a].value) * f;
}

[[nodiscard]] inline math::Vec3 EvaluateParticleColor(const std::vector<ParticleColorKey>& keys, float t) noexcept
{
    if (keys.empty())
        return {1.f, 1.f, 1.f};
    size_t a = 0u, b = 0u;
    float f = 0.f;
    FindParticleCurveSegment(keys, t, a, b, f);
    const math::Vec3& x = keys[a].color;
    const math::Vec3& y = keys[b].color;
    return {x.x + (y.x - x.x) * f, x.y + (y.y - x.y) * f, x.z + (y.z - x.z) * f};
}

// Sorted by time, times in [0, 1]; keeps the order of equal times (a jump).
template<typename Key>
inline void SortParticleCurve(std::vector<Key>& keys)
{
    for (auto& key : keys)
        key.time = std::isfinite(key.time) ? std::clamp(key.time, 0.f, 1.f) : 0.f;
    std::stable_sort(keys.begin(), keys.end(), [](const Key& l, const Key& r) { return l.time < r.time; });
}

// A number of the emitter's material (.mat "float") with another value for this emitter.
struct ParticleMaterialValue
{
    std::string name;
    float       value = 0.f;
    bool operator==(const ParticleMaterialValue&) const = default;
};

struct ParticleEmitterComponent
{
    uint32_t      maxParticles     = 1000u;
    float         emitRate         = 50.f;     // Partikel pro Sekunde
    uint32_t      burstCount       = 0u;       // einmalig beim Start
    uint32_t      burstCountMax    = 0u;       // above burstCount: each burst has a random count between both
    float         particleLifetime = 2.f;      // Sekunden
    float         lifetimeRandom   = 0.2f;     // ± Anteil der Lebensdauer (0..1)
    float         emitterRadius    = 0.f;      // Startpunkt zufaellig in dieser Kugel
    // Middle of the spawn shape in the axes of the emitter. Unlike the position of the
    // object it belongs to the effect and stays when the effect is placed in a scene.
    math::Vec3    spawnOffset      { 0.f, 0.f, 0.f };
    ParticleSpawnShape spawnShape = ParticleSpawnShape::Sphere;
    math::Vec3    boxSize          { 1.f, 1.f, 1.f }; // volle Kantenlaengen
    float         torusRadius      = 1.f;      // Abstand zur Mitte des Rohrs
    float         torusTubeRadius  = 0.25f;
    float         planeWidth       = 1.f;      // lokale X-Achse
    float         planeDepth       = 1.f;      // lokale Z-Achse
    math::Vec3    initialVelocity  { 0.f, 1.f, 0.f };     // in Emitter-Ausrichtung
    math::Vec3    velocityRandom   { 0.5f, 0.5f, 0.5f };  // ± je Achse
    math::Vec3    gravity          { 0.f, -9.81f, 0.f };  // Weltraum
    float         drag             = 0.f;      // Luftwiderstand pro Sekunde
    // Turbulence: soft random swerves on top of the flight. Strength in meters per
    // second (0 = off), frequency = swerves per meter, scroll = how fast they change.
    float         noiseStrength    = 0.f;
    float         noiseFrequency   = 0.5f;
    float         noiseScroll      = 0.5f;
    // Over the particle's life (0 = born, 1 = dies):
    // size = factor on startSize, color = sRGB + alpha, speed = factor on the
    // distance flown per second (1 = as the velocity says; gravity and drag keep acting).
    float         startSize        = 0.1f;     // meters
    std::vector<ParticleCurveKey> sizeOverLifetime  { {0.f, 1.f}, {1.f, 0.f} };
    std::vector<ParticleColorKey> colorOverLifetime { {0.f, {1.f, 1.f, 1.f}}, {1.f, {1.f, 1.f, 1.f}} };
    std::vector<ParticleCurveKey> alphaOverLifetime { {0.f, 1.f}, {1.f, 0.f} };   // linear opacity
    std::vector<ParticleCurveKey> speedOverLifetime { {0.f, 1.f}, {1.f, 1.f} };
    float         intensity        = 1.f;
    // Per particle, fixed at birth. The defaults change nothing.
    float         sizeRandom       = 0.f;      // ± share of the size (0..1)
    // sRGB; each particle is tinted with a random color between these two.
    math::Vec3    tint             { 1.f, 1.f, 1.f };
    math::Vec3    colorVariation   { 1.f, 1.f, 1.f };
    // Images only; a stretched image facing the camera points along its flight too.
    ParticleAlignment alignment    = ParticleAlignment::Camera;
    // Rotation of the image in its plane, in degrees (positive = counterclockwise).
    float         startRotation    = 0.f;
    float         rotationRandom   = 0.f;      // ± degrees
    float         rotationSpeed    = 0.f;      // degrees per second
    float         rotationSpeedRandom = 0.f;   // ± degrees per second
    // Stretches the image along the flight: seconds of flight added to its length
    // (rain, sparks). 0 = off; a stretched particle points along its velocity
    // and ignores the rotation.
    float         velocityStretch  = 0.f;
    // Particles follow the emitter (shield, aura) instead of staying in the world.
    bool          localSpace       = false;
    // Fades out where the image cuts into the scene, over this distance in meters. 0 = hard edge.
    float         softDistance     = 0.f;
    // Without a material: lit by the lights of the scene with their shadows; off = shines
    // by itself. With a material its template or shader decides.
    bool          lit              = false;
    // Models are real geometry: they stand in the scene with the rotation
    // of the emitter at birth, startRotation and rotationSpeed turn them about their
    // own up axis, or with tumble about a random axis per particle.
    ParticleRenderMode renderMode  = ParticleRenderMode::Image;
    std::vector<ParticleModel> models;   // Model only: each particle shows one of them
    bool          tumble           = false;
    // Material (.mat, relative to the asset root); empty = image times color.
    // Its graph or its own fragment shader decides the look, the emitter keeps
    // color, image, blending, soft edges and light (doc/PARTICLE_MATERIALS.md).
    std::string   materialPath;
    std::vector<ParticleMaterialValue> materialValues;
    ParticleBlendMode blendMode    = ParticleBlendMode::Alpha;
    // Bild relativ zum Asset-Root; leer = weiche Scheibe. Farbe multipliziert.
    std::string   texturePath;
    // Flipbook: Bild in Spalten x Zeilen Einzelbilder (Zeile fuer Zeile).
    uint32_t      flipbookColumns  = 1u;
    uint32_t      flipbookRows     = 1u;
    // Empty uses the regular grid. Otherwise indices address these pixel rectangles.
    std::vector<ParticleFrame> frames;
    ParticleFrameAnimation frameAnimation = ParticleFrameAnimation::OverLifetime;
    uint32_t frameFirst = 0u, frameLast = kLastParticleFrame;
    float frameFps = 12.f;
    bool frameLoop = true, frameRandomStart = false;
    // Fades each frame into the next one instead of switching (over lifetime and rate).
    bool frameBlend = false;
    std::vector<ParticleClip> clips;
    // Bodenkollision mit einer waagrechten Ebene (billig, wie Unity "Planes").
    // floorRelative: floorHeight ist der Abstand zur Emitter-Hoehe, sonst Welt-Y.
    bool          collideWithFloor = false;
    float         floorHeight      = 0.f;
    bool          floorRelative    = true;
    float         bounce           = 0.4f;   // 0 = liegen bleiben, 1 = voll zurueck
    float         floorFriction    = 0.2f;   // Anteil seitlicher Geschwindigkeit, der je Aufprall verloren geht
    bool          dieOnFloor       = false;  // beim Aufprall verschwinden (z. B. Regen)
    bool          looping          = true;
    float         duration         = 1.f;      // Emissionsdauer; mit looping Laenge eines Durchgangs (Burst wiederholt sich)
    // Seconds from the start until the first particle; once, not per loop.
    // An emitter with prewarm starts at once.
    float         startDelay       = 0.f;
    bool          playing          = true;
    bool          prewarm          = false;    // Partikel vor dem ersten Frame vorab simulieren (mit looping)
    [[nodiscard]] ParticleFrameSettings FrameSettings() const noexcept
    {
        return {frameAnimation, frameFirst, frameLast, frameFps, frameLoop, frameRandomStart};
    }
    [[nodiscard]] float EffectiveStartDelay() const noexcept
    {
        return (looping && prewarm) || !std::isfinite(startDelay) ? 0.f : std::max(startDelay, 0.f);
    }
    bool operator==(const ParticleEmitterComponent&) const = default;
};

// Splits a size curve in meters into the size at birth and factors on it, without
// changing how the particles look. A curve that starts (almost) at zero takes its largest value.
inline void NormalizeParticleSize(ParticleEmitterComponent& emitter)
{
    float largest = 0.f;
    for (const ParticleCurveKey& key : emitter.sizeOverLifetime)
        largest = std::max(largest, key.value);
    if (emitter.sizeOverLifetime.empty() || !std::isfinite(largest) || largest <= 0.f)
        return;
    const float first = emitter.sizeOverLifetime.front().value;
    const float unit = first >= largest * 0.05f ? first : largest;
    for (ParticleCurveKey& key : emitter.sizeOverLifetime)
        key.value /= unit;
    emitter.startSize *= unit;
}

// Wurzel eines per Script gestarteten Effekts (IScriptContext::SpawnEffect):
// wird samt Kindern entfernt, sobald alle Emitter darunter fertig sind (wie
// Unitys "Stop Action: Destroy"). Emitter mit Schleife enden nie.
struct ParticleEffectAutoDestroyComponent
{
    bool operator==(const ParticleEffectAutoDestroyComponent&) const = default;
};

inline void RegisterParticleComponents(ecs::ComponentMetaRegistry& registry)
{
    using namespace ecs;
    RegisterComponent<ParticleEmitterComponent>(registry, "ParticleEmitterComponent");
    RegisterComponent<ParticleEffectAutoDestroyComponent>(registry, "ParticleEffectAutoDestroyComponent");
}

} // namespace engine
