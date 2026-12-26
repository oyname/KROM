#pragma once
#include "Scene.hpp"

namespace kromgpu
{
void SetWebEnvironment(const std::string &path, float exposure, bool farShadows);
// Returns true after writing the canvas. Sprites and UI load it as their background.
bool DrawQuality(engine::renderer::IDevice &, engine::renderer::ISwapchain &, engine::ecs::World &,
                 engine::assets::AssetPipeline &, engine::assets::AssetRegistry &, const engine::renderer::RenderView &);
}
