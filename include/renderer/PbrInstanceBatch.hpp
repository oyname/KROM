#pragma once

#include "renderer/RenderWorldViews.hpp"

namespace engine::assets { class AssetRegistry; }

namespace engine::renderer {

// Run once on GPU-bound draws before constructing the structured instance stream.
void BatchPbrMaterialInstances(RenderQueue& queue, const MaterialSystem& materials,
                               const assets::AssetRegistry& assets, const RenderPassRegistry& passes);

} // namespace engine::renderer
