#pragma once
#include "renderer/MaterialSystem.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/IDevice.hpp"
#include "assets/AssetPipeline.hpp"
#include "addons/sprite2d/SpriteView.hpp"
#include "addons/ui/UiSystem.hpp"
#include "addons/text/TextRenderer.hpp"

namespace kromgpu
{
bool DrawScene(engine::renderer::IDevice &, engine::renderer::ISwapchain &, engine::ecs::World &,
               engine::assets::AssetPipeline &, engine::assets::AssetRegistry &, engine::renderer::MaterialSystem &,
               const engine::renderer::RenderView &, engine::sprite2d::SpriteView &, float,
               engine::addons::ui::UiSystem &, engine::addons::text::TextRenderer &);
}
