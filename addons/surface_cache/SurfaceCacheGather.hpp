#pragma once
// =============================================================================
// KROM Engine - addons/surface_cache/SurfaceCacheGather.hpp
//
// Lets another add-on deliver the GI texture of the PBR shaders in place of the
// final gather of this one. It registers with SurfaceCacheGpuResources::RegisterGather;
// while that is active, the surface cache still keeps the scene BVH and the
// radiance cache and calls BuildGather where its own gather would be built.
// =============================================================================
#include "SurfaceCacheTypes.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "rendergraph/RenderGraph.hpp"
#include <functional>
#include <string>
#include <string_view>

namespace engine::renderer::addons::surface_cache {

// A provider may supply a cache for ray hits while retaining the native
// screen probe placement, tracing, filtering and temporal reconstruction.
// The callback updates its buffer before the trace pass. An invalid pair
// falls back to the standard ray shader for this frame.
struct ScreenProbeRayCache
{
    PipelineHandle pipeline{};
    BufferHandle field{}; // structured buffer t4 in the ray shader
    bool Valid() const { return pipeline.IsValid() && field.IsValid(); }
};
using PrepareRayCache = std::function<ScreenProbeRayCache(const rendergraph::RGExecContext&)>;
void BuildScreenProbeGather(const PassBuildContext& ctx, const std::string& resolveToken,
                            std::shared_ptr<SurfaceCacheGpuResources> res, PrepareRayCache prepare = {});

class ISurfaceCacheGather
{
public:
    virtual ~ISurfaceCacheGather() = default;
    // Programs and buffers are there and it is switched on. Changes only between frames.
    [[nodiscard]] virtual bool IsActive() const noexcept = 0;
    // Between frames. Allocate lazily when selected, release on deselection.
    virtual void SetEnabled(bool) {}
    virtual void ResetHistory() {}
    // Average primary rays spent by a supplementary cache per steady-state frame.
    [[nodiscard]] virtual uint32_t AuxiliaryCacheRays() const noexcept { return 0u; }
    // Extent of the last probe level. Zero leaves the bounded cache unchanged.
    [[nodiscard]] virtual float ProbeReach() const noexcept { return 0.0f; }
    // Positive only when a smoothed gather can reuse stable world-space data.
    [[nodiscard]] virtual float ReuseSmoothing() const noexcept { return 0.f; }
    [[nodiscard]] virtual float ReuseRadius() const noexcept { return 0.f; }
    // Adds the pass that writes kSurfaceCacheGiResource. It has to read resolveToken
    // (the radiance cache of this frame is done).
    virtual void BuildGather(const PassBuildContext& ctx, const std::string& resolveToken) const = 0;
};

[[nodiscard]] bool ExternalGatherActive(const SurfaceCacheGpuResources& res) noexcept;

// Binds what shaders/scene_bvh_trace.hlsl and surface_cache_common.hlsl read:
// PerFrame, the dispatch constants, the scene BVH, the materials and the cells;
// withFarField also the sky and the local probes (not inside a render pass).
enum class TracePurpose { IndirectLight, Reflections };
bool BindSurfaceCacheForTracing(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                                const FrameGraphRuntimeBindings& bindings, const SurfaceCacheWorldState& world,
                                ShaderStageMask stage, uint32_t width, uint32_t height, bool withFarField,
                                TracePurpose purpose = TracePurpose::IndirectLight,
                                const FrameConstants* previousMirror = nullptr);
// The shader resources of the call above again, without transitions or uploads.
// For a pass that opens its render pass after it: DX11 clears every shader
// resource in BeginRenderPass, constants and samplers stay.
void RebindSurfaceCacheForTracing(const rendergraph::RGExecContext& ec, const SurfaceCacheGpuResources& res,
                                  const FrameGraphRuntimeBindings& bindings, const SurfaceCacheWorldState& world,
                                  ShaderStageMask stage, bool withFarField,
                                  TracePurpose purpose = TracePurpose::IndirectLight);
void UnbindSurfaceCacheForTracing(const rendergraph::RGExecContext& ec, ShaderStageMask stage, bool withFarField);

// Separate resources for consumers tracing without GI. Only the material
// kernel runs, no grid is created. Release with ReleaseSurfaceCacheGpu.
bool PrepareTraceMaterials(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                           const FrameGraphRuntimeBindings& bindings, const std::vector<uint32_t>& ids);

// Shader and pipeline helpers of this add-on.
[[nodiscard]] ShaderHandle CompileSurfaceCacheShader(IDevice& device, assets::ShaderStage stage,
                                                     const char* source, const char* debugName);
[[nodiscard]] PipelineHandle CreateSurfaceCacheCompute(IDevice& device, ShaderHandle shader, const char* debugName);
[[nodiscard]] PipelineHandle CreateSurfaceCacheFullscreen(IDevice& device, ShaderHandle vs, ShaderHandle ps,
                                                          const char* debugName, Format format);
// A texture of the frame recipe by name; the pass has to declare that it reads it.
[[nodiscard]] TextureHandle SurfaceCacheFrameTexture(const rendergraph::RGExecContext& ec, std::string_view name);

} // namespace engine::renderer::addons::surface_cache
