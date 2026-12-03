#pragma once
// =============================================================================
// KROM Engine - assets/AnimationClip.hpp
// CPU-seitige Animations-Keyframe-Daten — format-agnostisch.
//
// Design-Prinzipien:
//   • Jede animierte Eigenschaft ist ein eigener Channel (T/R/S getrennt).
//     Das erlaubt unterschiedliche Keyframe-Abstände pro Eigenschaft und
//     ist die direkte Abbildung aller gängigen Formate (glTF, FBX, USD).
//   • Kein "merged keyframe" — kein Informationsverlust bei CUBICSPLINE.
//   • targetIndex + targetName ermöglichen sowohl Node-Animation (ECS-Entity
//     per NameComponent) als auch Skelett-Animation (Bone-Index-Lookup).
//
// CubicSpline-Wertelayout pro Keyframe i (N Keyframes gesamt):
//   vec3Values[3*i+0] = in-tangent     (skaliert mit Zeitdelta durch Sampler)
//   vec3Values[3*i+1] = Wert
//   vec3Values[3*i+2] = out-tangent    (skaliert mit Zeitdelta durch Sampler)
//   quatValues analog, je 3 Einträge pro Keyframe.
// =============================================================================
#include "assets/AssetBase.hpp"
#include "core/Math.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace engine::assets {

// -----------------------------------------------------------------------------
// Interpolationsmodus
// -----------------------------------------------------------------------------
enum class AnimationInterpolation : uint8_t
{
    Linear,       // Vec3: LERP  |  Quat: SLERP
    Step,         // Nächster linker Keyframe, keine Interpolation
    CubicSpline,  // Kubische Hermite-Spline mit In/Out-Tangenten (glTF CUBICSPLINE)
};

// -----------------------------------------------------------------------------
// Animierte Eigenschaft — ein Channel trägt genau eine davon
// -----------------------------------------------------------------------------
enum class AnimationTargetProperty : uint8_t
{
    Translation,
    Rotation,
    Scale,
};

// -----------------------------------------------------------------------------
// AnimationChannel
//
// Speicherlayout der Wert-Arrays:
//   Linear / Step:   values.size() == times.size()
//   CubicSpline:     values.size() == times.size() * 3
// Nur eines der beiden Arrays (vec3Values / quatValues) ist befüllt,
// je nach `property`.
// -----------------------------------------------------------------------------
struct AnimationChannel
{
    std::string              targetName;        // NameComponent-Lookup (Node-Animation)
    int32_t                  targetIndex = -1;  // Node-Index oder Bone-Index (vom Importer)

    AnimationTargetProperty  property      = AnimationTargetProperty::Translation;
    AnimationInterpolation   interpolation = AnimationInterpolation::Linear;

    std::vector<float>       times;       // Keyframe-Zeitpunkte (aufsteigend, Sekunden)
    std::vector<math::Vec3>  vec3Values;  // Translation oder Scale
    std::vector<math::Quat>  quatValues;  // Rotation
};

// -----------------------------------------------------------------------------
// AnimationEvent: a named moment in a clip. When playback passes it, the
// scripts of the animated object get it as OnEvent(name, value, text).
// -----------------------------------------------------------------------------
struct AnimationEvent
{
    float       time = 0.f;      // seconds from the clip start
    std::string name;            // one word (no spaces), e.g. "Footstep"
    float       value = 0.f;
    std::string text;

    bool operator==(const AnimationEvent&) const = default;
};

// -----------------------------------------------------------------------------
// RootMotionSettings: the motion of one bone moves the animated object instead
// of the pose. Each extracted part is removed from the pose; a part that is not
// extracted stays in the pose ("bake into pose"). Axes are those of the
// animator object (Y up).
// -----------------------------------------------------------------------------
struct RootMotionSettings
{
    bool        enabled    = false;
    std::string bone;               // empty: the skeleton root with a translation channel
    bool        horizontal = true;  // X/Z
    bool        vertical   = false; // Y
    bool        yaw        = true;  // rotation about Y

    [[nodiscard]] bool IsDefault() const noexcept
    {
        return !enabled && bone.empty() && horizontal && !vertical && yaw;
    }
    bool operator==(const RootMotionSettings&) const = default;
};

// -----------------------------------------------------------------------------
// AnimationClip
// -----------------------------------------------------------------------------
struct AnimationClip : AssetBase
{
    std::string                   name;
    float                         duration = 0.f;   // Gesamtlänge in Sekunden
    std::vector<AnimationChannel> channels;
    bool                          looping  = false;
    // Root bone motion drives the entity instead of the pose (model clip settings).
    RootMotionSettings            rootMotion;
    std::vector<AnimationEvent>   events;           // sorted by time
};

} // namespace engine::assets
