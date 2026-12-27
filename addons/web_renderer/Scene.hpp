#pragma once
#include "renderer/MaterialSystem.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/IDevice.hpp"
#include "assets/AssetPipeline.hpp"
#include "addons/sprite2d/SpriteView.hpp"
#include "addons/ui/UiSystem.hpp"
#include "addons/text/TextRenderer.hpp"

#include "renderer/RenderFeatureInterfaces.hpp"
#include "addons/forward/ForwardTonemap.hpp"
#include "core/ProjectSettings.hpp"

namespace kromgpu
{
struct SceneInputs
{
    engine::renderer::IDevice &device;
    engine::renderer::ISwapchain &swapchain;
    engine::ecs::World &world;
    engine::assets::AssetPipeline &assets;
    engine::assets::AssetRegistry &registry;
    engine::sprite2d::SpriteView &sprites;
    engine::addons::ui::UiSystem &ui;
    engine::addons::text::TextRenderer &text;
    const std::string &environment;
    uint64_t revision;
    const engine::renderer::addons::forward::TonemapSettings &tonemap;
    const engine::ProjectRenderSettings &settings;
};
std::unique_ptr<engine::renderer::IEngineFeature> CreateWebRenderer(std::function<SceneInputs()> inputs);
}
