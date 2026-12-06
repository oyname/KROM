#pragma once
// =============================================================================
// KROM Engine - addons/surface_cache/SurfaceCachePass.hpp
//
// Passes of the surface cache add-on:
//   SurfaceCacheComputePass  (AfterDepthPrepass) the radiance cache (register,
//                            ray trace, resolve; shaders/surface_cache_update.hlsl,
//                            package 3), then the trace of the debug view, the
//                            measuring dispatches and the GPU/CPU check
//                            (shaders/surface_cache_trace.hlsl, package 2), and
//                            the resolve for shading into kSurfaceCacheGiResource
//                            (half resolution, opaque input on
//                            TexSlots::GlobalIllumination, package 4)
//   SurfaceCacheOverlayPass  (AfterPostProcess) shows the debug view over the
//                            finished image, blended by SurfaceCacheSettings::overlay
//
// Results go to structured buffers, not textures: the Vulkan backend has no
// storage images (doc/PLAN_GI.md, finding 2). The compute passes write 1x1
// placeholder targets in a chain the overlay reads, so the frame graph keeps them.
// =============================================================================
#include "SurfaceCacheTypes.hpp"
#include "addons/lighting/LightingFrameData.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace engine::renderer::addons::surface_cache {

// Shader sources (also compiled by the tests).
extern const char* const kTraceCsHlsl;
extern const char* const kOverlayPsHlsl;
extern const char* const kFullscreenVsHlsl;
// Resolve for shading (shaders/surface_cache_apply.hlsl): [0] depth, [1] MSAA depth.
extern const char* const kApplyPsHlsl[2];
// Final gather (shaders/surface_cache_gather.hlsl), GatherPass * 2 + (MSAA depth ? 1 : 0).
extern const char* const kGatherPsHlsl[SurfaceCacheGpuResources::kGatherPassCount * 2u];
extern const char* const kGatherNames[SurfaceCacheGpuResources::kGatherPassCount * 2u];
extern const char* const kGatherGenerateHlsl[2];   // compute: ray generation of the final gather
extern const char* const kGatherGenerateNames[2];
extern const char* const kGatherPlaceHlsl[2];      // compute: adaptive probes of the final gather
extern const char* const kGatherPlaceNames[2];
// Render-graph resource of the GI texture the PBR shaders read (RGBA32F).
inline constexpr std::string_view kSurfaceCacheGiResource = "SurfaceCacheGI";
// Far shadows of the sun (shaders/surface_cache_far_shadow.hlsl), read by the
// opaque pass on TexSlots::FarShadow.
inline constexpr std::string_view kSurfaceCacheFarShadowResource = "SurfaceCacheFarShadow";

// The light the far shadows belong to: the first directional light with
// shadows among the first 7 (the far shadow pass reads its direction from
// PerFrame lights[]). -1 without one.
[[nodiscard]] inline int SelectFarShadowLight(const std::vector<engine::addons::lighting::ExtractedLight>& lights) noexcept
{
    const size_t count = lights.size() < 7u ? lights.size() : 7u;
    for (size_t i = 0u; i < count; ++i)
        if (lights[i].type == engine::addons::lighting::ExtractedLightType::Directional && lights[i].castShadows &&
            lights[i].shadowStrength > 0.0f && lights[i].shadowMaxDistance > 0.0f)
            return static_cast<int>(i);
    return -1;
}
// Radiance cache kernels (shaders/surface_cache_update.hlsl), CacheKernel order.
extern const char* const kCacheKernelHlsl[SurfaceCacheGpuResources::kCacheKernelCount];
extern const char* const kCacheKernelNames[SurfaceCacheGpuResources::kCacheKernelCount];

// GPU layout of the per-dispatch constants (b3, kTraceCsHlsl).
struct TraceDispatchConstants
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t tlasNodeCount = 0u;
    uint32_t mode = 0u;          // SurfaceCacheRayKind
    float    tMax = 0.0f;        // 0 = unbounded
    uint32_t frame = 0u;
    uint32_t primaryBase = 0u;   // first element in the primary result buffer
    uint32_t statsSlot = 0u;     // hit and dispatch counters: stats[2 + 2 * slot], stats[3 + 2 * slot]
};
static_assert(sizeof(TraceDispatchConstants) == 32u, "TraceDispatchConstants layout");

// The measuring passes: primary, diffuse and occlusion rays at 1920x1080 and
// 960x540, the secondary ones unbounded, 15 m and 5 m.
std::vector<SurfaceCacheBenchPass> MakeBenchPasses();

// Creates shaders and pipelines (once, lazily). False if the backend cannot.
bool EnsureSurfaceCachePrograms(IDevice& device, SurfaceCacheGpuResources& res);
// Destroys the radiance cache buffers of one world.
void ReleaseSurfaceCacheGrid(IDevice& device, SurfaceCacheGrid& grid);
// Destroys the final gather targets of one view.
void ReleaseSurfaceCacheView(IDevice& device, SurfaceCacheViewState& view);
// Destroys programs, buffers and the per-world BVH data.
void ReleaseSurfaceCacheGpu(IDevice& device, SurfaceCacheGpuResources& res);
// Makes sure a structured buffer holds `count` elements; grows with reserve.
bool EnsureStructuredBuffer(IDevice& device, BufferHandle& buffer, uint64_t& capacity, uint64_t count,
                            uint32_t stride, bool unorderedAccess, const char* debugName);

class SurfaceCacheComputePass final : public IFramePass
{
public:
    explicit SurfaceCacheComputePass(std::shared_ptr<SurfaceCacheGpuResources> resources)
        : m_resources(std::move(resources)) {}

    uint32_t  GetContributorId() const noexcept override { return 0x5CAC0001u; }
    PassPhase GetPhase()         const noexcept override { return PassPhase::AfterDepthPrepass; }
    bool      DeclaresResource(std::string_view name) const noexcept override;
    uint64_t  GetStructureRevision() const noexcept override;
    void      BuildPass(const PassBuildContext& ctx) const override;

private:
    void BuildApplyPass(const PassBuildContext& ctx, const std::string& resolveToken) const;
    void BuildGatherPass(const PassBuildContext& ctx, const std::string& resolveToken) const;
    void BuildFarShadowPass(const PassBuildContext& ctx) const;

    std::shared_ptr<SurfaceCacheGpuResources> m_resources;
};

class SurfaceCacheOverlayPass final : public IFramePass
{
public:
    explicit SurfaceCacheOverlayPass(std::shared_ptr<SurfaceCacheGpuResources> resources)
        : m_resources(std::move(resources)) {}

    uint32_t  GetContributorId() const noexcept override { return 0x5CAC0002u; }
    PassPhase GetPhase()         const noexcept override { return PassPhase::AfterPostProcess; }
    uint64_t  GetStructureRevision() const noexcept override;
    void      BuildPass(const PassBuildContext& ctx) const override;

private:
    std::shared_ptr<SurfaceCacheGpuResources> m_resources;
};

// Structure revision shared by both passes (enabled, measuring, check).
[[nodiscard]] uint64_t SurfaceCacheStructureRevision(const SurfaceCacheGpuResources& res) noexcept;

} // namespace engine::renderer::addons::surface_cache
