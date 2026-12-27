#pragma once
// =============================================================================
// KROM Engine - addons/ssr/SsrPass.hpp
//
// Screen-space reflections for the forward renderer.
//
// The opaque pass writes the SSR inputs as extra colour targets (MRT,
// FrameRecipe::sceneOutputs; the PBR shaders' KROM_SSR_OUTPUT variant, see
// shaders/pbr_ssr_output.hlsl):
//   SsrNormalRoughness  octahedral shading normal, roughness, valid flag
//   SsrSpecularWeight   factor the shader applied to the prefiltered radiance
//   SsrSpecularLight    specular probe/IBL light it added to the colour
// After the opaque stage (with MSAA after resolving those inputs):
//   SsrTrace      marches the reflected view ray against the scene depth and
//                 reads the scene colour at the hit -> SsrReflection (rgb =
//                 compressed colour * confidence, a = confidence)
//   SsrFilter     filters the hits by roughness along x
//   SsrComposite  filters them along y and adds
//                 confidence * (hit * weight - specular light) to the scene
//                 colour buffer the overlays and tonemap use, so the hit
//                 replaces the probe/IBL reflection; misses keep it.
// =============================================================================
#include "addons/hiz/HiZ.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/RendererTypes.hpp"
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace engine::renderer::addons::scene_bvh { class SceneBvhResources; struct SceneBvhWorld; }
namespace engine::renderer::addons::surface_cache { struct SurfaceCacheGpuResources; }

namespace engine::renderer::addons::ssr {

// How SsrTrace walks the ray. Linear: 48 steps growing with distance, each one
// a depth fetch. HiZ: 96 steps of the same kind, but runs of steps in front of
// every surface are skipped with one look at the view's Hi-Z pyramid (addons/hiz;
// the hit search itself is unchanged). Finer, but slower than Linear in the
// scenes measured (see kTracePsHlsl); experimental. Falls back to Linear while
// no pyramid of the view's size exists.
enum class SsrTraceMode : uint8_t { Linear = 0, HiZ = 1, RayTraced = 2 };

struct SsrSettings
{
    bool  enabled      = true;
    SsrTraceMode traceMode = SsrTraceMode::Linear;
    float intensity    = 1.0f;   // 0 = probe/IBL reflection only
    float maxRoughness = 0.6f;   // rougher surfaces keep the probe/IBL reflection
    float maxDistance  = 30.0f;  // world units a ray travels at most
    float thickness    = 0.3f;   // depth range (world units) behind a surface that counts as a hit
};

// SSR's block in FrameConstants::featureParams (slot 7); the SSR shaders read it
// as featureParams[7].
struct SsrFrameParams
{
    float maxDistance  = 0.f;
    float thickness    = 0.f;
    float maxRoughness = 0.f;
    float intensity    = 0.f;
};
static_assert(sizeof(SsrFrameParams) == 16u, "SsrFrameParams must fill exactly one slot");
inline constexpr FrameParameterBlockDesc kSsrFrameParameterBlock{"krom-ssr", 7u, 1u};

// The post-opaque scene colour buffer: a copy of HDRSceneColor that overlays
// (outline, editor gizmos) draw onto and tonemap reads. GTAO creates it; when
// GTAO is off, SSR creates it.
inline constexpr std::string_view kSceneCompositeResource = "GTAOComposite";

#if defined(KROM_EXPERIMENT_MIRROR_MOTION)
[[nodiscard]] bool SsrMirrorCameraContinuous(const FrameConstants& last, const FrameConstants& now) noexcept;
#endif

struct SsrGpuResources
{
    ShaderHandle   vsFullscreen;
    ShaderHandle   psResolve;
    ShaderHandle   psTrace;
    ShaderHandle   psTraceHiZ;
    // A verified opaque BVH can skip the traversal's UV and alpha tests.
    enum RayVariant : uint32_t { MaterialOnly, Cached, CachedOpaque, RayVariantCount };
    ShaderHandle   psRay[RayVariantCount]{};
    PipelineHandle pipelineRay[RayVariantCount]{};
    bool           rayFragmentCreated = false;   // tried once, valid or not
    // Compute path of the ray mode (Vulkan): RayReset clears the list and its dispatch
    // arguments, RayList lists the pixels that need a ray, RayTrace traces them in
    // full groups, and a fullscreen pass copies the results to SsrReflection. The same
    // rays and results as the fragment shaders, which take over for a view the buffers
    // cannot hold (SsrRayComputeFits) and are then compiled on first use. The buffers
    // take 12 bytes per pixel, made when the mode is first used.
    enum RayKernel : uint32_t { RayReset, RayList, RayTrace };
    bool           rayCompute = false;
    ShaderHandle   csRayTrace[RayVariantCount]{};
    PipelineHandle pipelineRayTrace[RayVariantCount]{};
    ShaderHandle   csRayReset;
    ShaderHandle   csRayList;
    ShaderHandle   psRayOutput;
    PipelineHandle pipelineRayReset;
    PipelineHandle pipelineRayList;
    PipelineHandle pipelineRayOutput;
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
    ShaderHandle   psPackedFilter;
    PipelineHandle pipelinePackedFilter;
#endif
#if defined(KROM_EXPERIMENT_MIRROR_MOTION)
    // Only reuse consecutive, same-view frames. Interleaved views keep tracing
    // normally without borrowing each other's reflected objects.
    struct MirrorHistory
    {
        BufferHandle previous{}, current{};
        uint64_t capacity = 0, failedBytes = UINT64_MAX;
        std::weak_ptr<const scene_bvh::SceneBvhWorld> scene;
        uint64_t frame = 0, viewKey = 0, pool = 0;
        uint32_t width = 0, height = 0, instances = 0;
        FrameConstants camera{};
        PipelineHandle pipeline{};
    } mirror;
#endif
    BufferHandle   rayResult;
    BufferHandle   rayList;
    BufferHandle   rayArgs;
    uint64_t       rayPixels = 0u;
    uint64_t       rayPixelsFailed = UINT64_MAX;   // from this size on the allocation failed
    std::vector<BufferHandle> rayRetired;          // outgrown while commands using them were recorded
    uint64_t       rayRetiredFence = 0u;           // the command list's last submit at that time
    std::shared_ptr<scene_bvh::SceneBvhResources> scene;
    std::shared_ptr<surface_cache::SurfaceCacheGpuResources> cache;
    std::shared_ptr<surface_cache::SurfaceCacheGpuResources> materialOnly;
    ShaderHandle   psFilter;
    ShaderHandle   psComposite;
    ShaderHandle   psCopy;
    PipelineHandle pipelineResolve;    // MRT: 3 colour targets
    PipelineHandle pipelineTrace;
    PipelineHandle pipelineTraceHiZ;   // invalid: Hi-Z mode traces linearly
    PipelineHandle pipelineFilter;
    PipelineHandle pipelineComposite;  // additive into the scene composite
    PipelineHandle pipelineCopy;       // HDRSceneColor -> scene composite
    SsrSettings    settings;
    // Hi-Z pyramids of the views (set by the owner; null: Linear only).
    std::shared_ptr<hiz::HiZResources> hiz;
    bool           initialized = false;
};

bool InitializeSsrResources(IDevice& device, SsrGpuResources& res);
void DestroySsrResources(IDevice& device, SsrGpuResources& res);
// Source of the SsrTrace fragment shader of a mode (tests compile all).
[[nodiscard]] const std::string& SsrTraceShaderSource(
    SsrTraceMode mode, SsrGpuResources::RayVariant variant = SsrGpuResources::Cached);
// Source of SsrFilter or SsrComposite.
[[nodiscard]] const std::string& SsrFilterShaderSource(bool composite);
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
[[nodiscard]] const std::string& SsrPackedFilterShaderSource();
#endif
// Whether SSR needs the scene BVH: the ray mode is on and any of its shaders, compute
// or fragment, can trace. On Vulkan the fragment ones only exist once a view needs them.
[[nodiscard]] bool SsrRaysWanted(const SsrGpuResources& res) noexcept;
// The variant for a view with (cached) or without the light cells of the GI; invalid if it failed to build.
[[nodiscard]] PipelineHandle SelectSsrRayPipeline(const PipelineHandle (&pipelines)[SsrGpuResources::RayVariantCount],
                                                  bool cached, bool opaqueOnly) noexcept;
// Groups of 64 rays per row of the ray list's dispatch; below the 65535 groups per
// dimension every Vulkan device allows.
inline constexpr uint32_t kSsrRayGroupsPerRow = 4096u;
// Whether the compute path can hold a view: 8 bytes per pixel in one shader buffer
// (IDevice::GetMaxShaderBufferBytes) and pixel coordinates of 16 bits.
[[nodiscard]] bool SsrRayComputeFits(uint32_t width, uint32_t height, uint64_t maxBufferBytes) noexcept;
// Source of a compute shader of the ray mode (variant: RayTrace only).
[[nodiscard]] std::string SsrRayComputeSource(SsrGpuResources::RayKernel kernel, SsrGpuResources::RayVariant variant);

class SsrPass final : public IFramePass
{
public:
    SsrPass(uint32_t id, std::shared_ptr<SsrGpuResources> resources);

    uint32_t  GetContributorId() const noexcept override { return m_id; }
    PipelineCapabilities RequiredInputs() const noexcept override { return {.sceneColor = true, .extraColorTargets = true}; }
    PassPhase GetPhase() const noexcept override { return PassPhase::BeforeTransparent; }
    bool      DeclaresResource(std::string_view name) const noexcept override;
    uint64_t  GetStructureRevision() const noexcept override;
    void      BuildPass(const PassBuildContext& ctx) const override;

private:
    [[nodiscard]] bool Active() const noexcept;
    [[nodiscard]] bool HiZWanted() const noexcept;

    uint32_t m_id;
    std::shared_ptr<SsrGpuResources> m_resources;
};

} // namespace engine::renderer::addons::ssr
