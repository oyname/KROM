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

// Color points below the bar, opacity points above it (Unity's gradient).
bool DrawParticleGradient(const char* label, const char* id, std::vector<ParticleColorKey>& colors,
                          std::vector<ParticleCurveKey>& alphas);

} // namespace engine::renderer::addons::editor
