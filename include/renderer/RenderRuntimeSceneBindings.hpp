#pragma once

#include "renderer/RenderFeatureDataViews.hpp"
#include "renderer/RenderWorldViews.hpp"

namespace engine::renderer {

struct FrameGraphSceneBindings
{
    const RenderQueue* renderQueue = nullptr;
    RenderFrameDataView frameData{};
    const FrameConstants* perFrameConstantsData = nullptr;
    // Camera matrices without the sub-pixel offset of temporal AA (FrameConstantsResult::overlayFrameConstants).
    const FrameConstants* overlayFrameConstantsData = nullptr;
};

} // namespace engine::renderer
