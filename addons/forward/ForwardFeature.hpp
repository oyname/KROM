#pragma once

#include "renderer/RenderFeatureInterfaces.hpp"
#include "addons/forward/ForwardTonemap.hpp"
#include "addons/forward/ForwardAntiAliasing.hpp"
#include "addons/forward/ForwardShading.hpp"
#include "addons/forward/GpuDrawSettings.hpp"
#include "addons/hiz/HiZ.hpp"
#include <array>
#include <cstdint>
#include <memory>

namespace engine::renderer::addons::forward {

enum class ForwardRendererMode : uint8_t
{
    Forward = 0,
    ForwardPlus,
};

enum class ForwardPlusCullingMode : uint8_t
{
    CPU = 0,    // CPU-seitiges Tile-Culling (aktuell implementiert)
    Compute,    // GPU Compute Shader Culling (vorbereitet, noch nicht implementiert)
};

struct ForwardFeatureConfig
{
    std::array<float, 4>    clearColorValue          = { 0.3f, 0.3f, 0.3f, 1.f };
    bool                    enableEnvironmentBackground = false;
    bool                    enableBloom              = false;
    float                   bloomThreshold           = 1.0f;
    float                   bloomIntensity           = 0.08f;
    float                   bloomBlurRadius          = 1.0f;
    ForwardRendererMode     mode                     = ForwardRendererMode::Forward;
    ForwardPlusCullingMode  cullingMode              = ForwardPlusCullingMode::CPU;
    // Tonemap operator and exposure. Shared so the owner (app, editor, game) can
    // change them at any time; read every frame by the tonemap pass. Null: the
    // feature keeps its own default settings.
    std::shared_ptr<TonemapSettings> tonemapSettings;
    // Measured automatic exposure for display, and the reset request on scene loads
    // (ExposureMode::Auto). Null: nothing is read back.
    std::shared_ptr<AutoExposureStatus> autoExposureStatus;
    // MSAA for the scene passes (Sky, Opaque, Transparent). Shared like the tonemap
    // settings; a change rebuilds targets and graph on the next frame.
    // Null: the feature keeps its own setting (off).
    std::shared_ptr<MsaaSettings> msaaSettings;
    // Post-process AA after the tonemap pass (FXAA or SMAA 1x). Shared like MSAA; a change
    // rebuilds the graph. Null: the feature keeps its own (off).
    std::shared_ptr<PostAASettings> postAASettings;
    // BRDF options of the PBR shaders. Shared like the tonemap settings and read
    // every frame. Null: the feature keeps its own settings (all options off).
    std::shared_ptr<ShadingSettings> shadingSettings;
    // Switches of the GPU-driven draw path (GpuDrawSettings.hpp). Null: the
    // feature keeps its own (all off).
    std::shared_ptr<GpuDrawSettings> gpuDrawSettings;
    // Hi-Z pyramids of the views (addons/hiz). Needed for GPU occlusion culling
    // (GpuDrawSettings::occlusionCulling); null: no culling.
    std::shared_ptr<hiz::HiZResources> hizResources;
};

std::unique_ptr<IEngineFeature> CreateForwardFeature(ForwardFeatureConfig config = {});

} // namespace engine::renderer::addons::forward
