#pragma once
#include "renderer/ShaderBindingModel.hpp"

namespace engine::renderer::bindings::scene_bvh {
inline constexpr uint32_t kOpacityTexture = TexSlots::FeatureArray;
inline constexpr uint32_t kFirstBuffer = BufSRVSlots::FeatureBase;
inline constexpr uint32_t kBufferCount = BufSRVSlots::FeatureCount;
inline constexpr uint32_t kAlphaBuffer = BufSRVSlots::FeatureShared;
} // namespace engine::renderer::bindings::scene_bvh
