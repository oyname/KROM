#pragma once
#include "Scene.hpp"

namespace kromgpu
{
struct WebLightingSettings
{
    bool farShadows{}, autoExposure{};
    engine::math::Vec4 ssr{1.f, .6f, 30.f, .3f};
    engine::math::Vec4 adaptation{};
};
void SetWebEnvironment(const std::string &path, float exposure, const WebLightingSettings &settings);
// Returns true after writing the canvas. Sprites and UI load it as their background.
bool DrawQuality(engine::renderer::IDevice &, engine::renderer::ISwapchain &, engine::ecs::World &,
                 engine::assets::AssetPipeline &, engine::assets::AssetRegistry &, const engine::renderer::RenderView &);
}
