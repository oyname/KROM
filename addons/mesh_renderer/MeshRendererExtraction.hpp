#pragma once

#include "ecs/World.hpp"
#include "renderer/RenderExtractionContext.hpp"

namespace engine::jobs { class JobSystem; }
namespace engine::assets { class AssetRegistry; }

namespace engine::addons::mesh_renderer {

void ExtractRenderables(const ecs::World& world, renderer::RenderExtractionView extraction);
void ExtractRenderables(const renderer::SceneExtractionContext& context);
void ExtractRenderables(const ecs::World& world,
                        renderer::RenderExtractionView extraction,
                        jobs::JobSystem* jobSystem);

// The proxies of a full walk over the world, without the static cache
// (MeshSceneCache): the reference the cache must match (tests, checks).
[[nodiscard]] std::vector<renderer::RenderProxy> CollectRenderablesUncached(const ecs::World& world,
                                                                             const assets::AssetRegistry* registry);

} // namespace engine::addons::mesh_renderer
