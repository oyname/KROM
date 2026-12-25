#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorParticleCurves.hpp
// Inspector widgets for the particle curves over a particle's life (size,
// speed) and its color gradient, after Unity: a curve can also be one constant
// value (the arrow at the row's end). A click sets a point or picks one to
// drag, a right click removes it; the picked point's values follow below.
// They change the list in place; the inspector's undo scope records the edit.
// =============================================================================

#include "addons/particles/ParticleComponents.hpp"

#include <vector>

namespace engine::renderer::addons::editor {

// 'label': the row's visible text; 'id' keeps the picked point apart from
// other curves. Values stay at or above 'minValue'; the graph shows at least
// up to 'minTop'. Returns true when a point was added or removed.
bool DrawParticleCurve(const char* label, const char* id, std::vector<ParticleCurveKey>& keys,
                       float minValue, float minTop, const char* format, const char* tip = nullptr);

// Value of a particle at its birth: one fixed value or a random one between two.
// 'random' is kept as distance from 'value' (relative: as its share, 0..1);
// components 3 = X/Y/Z. The row reads the two ends out of it.
struct ParticleRangeRow
{
    int         components = 1;
    float       speed = 0.01f;
    float       min = 0.f;
    float       max = 0.f;
    const char* format = "%.2f";
    bool        relative = false;
};
// Returns true when the choice (not a value) changed. The label is the last
// grid row afterwards, so value_ui::RowHint can follow.
bool DrawParticleRangeRow(const char* label, const char* id, float* value, float* random, const ParticleRangeRow& row);
// The same for a count: 'most' above 'count' = random between both.
bool DrawParticleCountRow(const char* label, const char* id, uint32_t& count, uint32_t& most, int max);
// One color, or random between two (sRGB).
bool DrawParticleTintRow(const char* label, const char* id, math::Vec3& first, math::Vec3& second);

// Color points below the bar, opacity points above it (Unity's gradient).
bool DrawParticleGradient(const char* label, const char* id, std::vector<ParticleColorKey>& colors,
                          std::vector<ParticleCurveKey>& alphas);

} // namespace engine::renderer::addons::editor
