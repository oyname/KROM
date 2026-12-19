#pragma once
#include "renderer/ShaderBindingModel.hpp"

namespace engine::renderer::bindings::surface_cache {
inline constexpr uint32_t kIrradianceTexture = TexSlots::Feature2DBase + 1u;
inline constexpr uint32_t kFarShadowTexture = TexSlots::Feature2DBase + 2u;
} // namespace engine::renderer::bindings::surface_cache
