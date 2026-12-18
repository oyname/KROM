#pragma once
// =============================================================================
// What a material graph does to the cut-out shape of an alpha-tested material.
//
// The shadow pass and the rays through the scene BVH only need a graph where it
// decides which pixels exist: graphs for color, normals or emission alone must
// not cost them shader variants. The answer comes from the graph values of the
// instance (SetMaterialGraph), because the editor changes graphs in place.
// =============================================================================
#include "renderer/MaterialInstance.hpp"

namespace engine::renderer {

class MaterialSystem;

struct MaterialGraphCutout
{
    bool active = false;         // the graph changes the opacity, or the coordinates it is sampled at
    bool constantAlpha = false;  // the graph's alpha is 1 everywhere: only the factors decide
    bool animated = false;       // the shape depends on the time
};

// For a material with the graph feature; the alpha test is up to the caller.
[[nodiscard]] MaterialGraphCutout EvaluateMaterialGraphCutout(const MaterialInstance& instance) noexcept;

// As above, inactive for materials without alpha test or graph.
[[nodiscard]] MaterialGraphCutout GetMaterialGraphCutout(const MaterialSystem& materials, MaterialHandle material) noexcept;

} // namespace engine::renderer
