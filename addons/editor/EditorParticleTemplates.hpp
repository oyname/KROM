#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorParticleTemplates.hpp
// Starting points for particle effects: the emitters of a fire, smoke, sparks,
// an explosion and rain. A new effect gets them below its root; the particle
// window can add them to an open effect. They are ordinary emitter values: the
// user changes them in the inspector like any other.
// =============================================================================
#include "addons/prefab/Prefab.hpp"

#include <array>
#include <vector>

namespace engine::renderer::addons::editor {

enum class ParticleTemplate : uint8_t
{
    Empty,       // one emitter with the default values
    Fire,
    Smoke,
    Sparks,
    Explosion,
    Rain,
};

inline constexpr std::array<ParticleTemplate, 5> kParticleTemplates{
    ParticleTemplate::Fire, ParticleTemplate::Smoke, ParticleTemplate::Sparks,
    ParticleTemplate::Explosion, ParticleTemplate::Rain};

// Locale key of the template's name (also the name of a new effect file).
[[nodiscard]] const char* ParticleTemplateKey(ParticleTemplate kind);
// English fallback for the name.
[[nodiscard]] const char* ParticleTemplateFallback(ParticleTemplate kind);
// The emitter records of the template, all without a parent (they go below the
// effect's root) and without ids.
[[nodiscard]] std::vector<engine::addons::prefab::PrefabEntityRecord> ParticleTemplateRecords(ParticleTemplate kind);

} // namespace engine::renderer::addons::editor
