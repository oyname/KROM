#pragma once
// Hi-Z pyramid: nearest and farthest depth per screen area, in mip levels.
// Built from any depth texture by compute; users read it through the convention
// in shaders/hiz_common.hlsl (one StructuredBuffer<float2>, x = nearest, y =
// farthest raw depth, reversed depth: nearest = MAX, farthest = MIN).
//
// Why a buffer, not a texture with mips: the Vulkan backend has no storage images
// and no view per mip (package 0 of the Hi-Z series); buffer UAVs work on DX11 and
// Vulkan alike, and Vulkan puts a barrier after every dispatch. Users only load
// texels (no filtering), which a buffer does as well.
//
// The standard build (HiZFeature) makes one pyramid per view from the final depth
// of the view, once per frame, only while a user asks for it (RequestHiZ) or the
// debug view is on. RecordHiZBuild builds further pyramids from other depth
// (e.g. the intermediate depth of two-phase culling) into their own HiZPyramid.

#include "renderer/FrameRingBuffer.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RendererTypes.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine::renderer::addons::hiz {

inline constexpr uint32_t kHiZMaxMips = 16u;
inline constexpr uint32_t kHiZGroupSize = 8u;   // 8x8 threads per group, one texel each

// Graph resource the standard build writes for the view (a 1x1 token: the
// pyramid itself is HiZResources::FindPyramid(viewKey)). Users read it to run after it.
inline constexpr std::string_view kResHiZ = "HiZ";

struct HiZMip
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t firstElement = 0u;
};

struct HiZLayout
{
    uint32_t depthWidth = 0u;
    uint32_t depthHeight = 0u;
    uint32_t mipCount = 0u;
    uint32_t elementCount = 0u;   // float2 elements of all mips
    std::array<HiZMip, kHiZMaxMips> mips{};
};

// Mip 0 = half the depth size rounded up, each further mip half the one before
// rounded up, down to 1x1 (shaders/hiz_common.hlsl). An empty size gives no mips.
[[nodiscard]] HiZLayout ComputeHiZLayout(uint32_t depthWidth, uint32_t depthHeight) noexcept;

// HiZLayout in the shader form (cbuffer: uint4 size, uint4 mips[kHiZMaxMips]).
struct alignas(16) HiZLayoutConstants
{
    uint32_t size[4]{};
    uint32_t mips[kHiZMaxMips][4]{};
};
static_assert(sizeof(HiZLayoutConstants) == 16u * (1u + kHiZMaxMips), "HiZLayoutConstants must match HiZLayout in hiz_common.hlsl");
[[nodiscard]] HiZLayoutConstants MakeHiZLayoutConstants(const HiZLayout& layout) noexcept;

// CPU reference of the reduction (tests): depth[sample][y * width + x] with
// sampleCount samples per pixel (1 without MSAA). Returns x = nearest, y =
// farthest per texel, all mips in layout order.
struct HiZTexel
{
    float nearDepth = 0.0f;
    float farDepth = 0.0f;
};
[[nodiscard]] std::vector<HiZTexel> BuildHiZCpu(const float* depth, uint32_t width, uint32_t height,
                                                uint32_t sampleCount = 1u);

// One pyramid: its buffer and per-mip constants (made once per size).
struct HiZPyramid
{
    HiZLayout layout;
    BufferHandle buffer;
    uint32_t capacityElements = 0u;
    std::array<BufferHandle, kHiZMaxMips> mipConstants{};   // HiZBuildConstants per mip
    BufferHandle layoutConstants;                            // HiZLayoutConstants, for users
    uint64_t lastBuildFrame = 0u;
    uint64_t builds = 0u;
    bool valid = false;                                      // built at least once with this layout
};

enum class HiZChannel : uint32_t { Near = 0u, Far = 1u };

struct HiZSettings
{
    bool       debugView = false;   // show a mip over the view (editor)
    uint32_t   debugMip = 0u;
    HiZChannel debugChannel = HiZChannel::Near;
};

// Users of the standard pyramid. A user sets its bit while it needs the pyramid
// (the frame graph is rebuilt when the set changes).
enum HiZRequest : uint32_t
{
    kHiZRequestSsr = 1u << 0u,
    kHiZRequestCulling = 1u << 1u,
    kHiZRequestTest = 1u << 31u,
};

struct HiZGpuResources
{
    ShaderHandle   csFromDepth;
    ShaderHandle   csFromDepthMS;
    ShaderHandle   csDownsample;
    PipelineHandle pipeFromDepth;
    PipelineHandle pipeFromDepthMS;
    PipelineHandle pipeDownsample;
    ShaderHandle   vsFullscreen;
    ShaderHandle   psDebug;
    std::unordered_map<uint32_t, PipelineHandle> debugPipelines;   // per output format
    FrameRingBuffer debugConstants;
    bool attempted = false;
    bool ready = false;
};

struct HiZResources
{
    HiZSettings settings;
    std::atomic<uint32_t> requests{0u};
    HiZGpuResources gpu;

    // Standard pyramids per view (PassFrameView::viewKey); views not built for a
    // while are freed (ReleaseUnusedPyramids).
    std::mutex pyramidsMutex;
    std::unordered_map<uint64_t, std::shared_ptr<HiZPyramid>> pyramids;
    std::atomic<uint64_t> frame{0u};

    void Request(uint32_t bits) noexcept { requests.fetch_or(bits, std::memory_order_relaxed); }
    void Release(uint32_t bits) noexcept { requests.fetch_and(~bits, std::memory_order_relaxed); }
    [[nodiscard]] bool Wanted() const noexcept
    {
        return requests.load(std::memory_order_relaxed) != 0u || settings.debugView;
    }
    // The standard pyramid of a view, nullptr before its first build.
    [[nodiscard]] std::shared_ptr<HiZPyramid> FindPyramid(uint64_t viewKey);
    [[nodiscard]] std::shared_ptr<HiZPyramid> PyramidFor(uint64_t viewKey);
};

// Shaders and pipelines (once). False without compute; the pass then does nothing.
bool EnsureHiZGpuResources(IDevice& device, HiZGpuResources& gpu);
void DestroyHiZGpuResources(IDevice& device, HiZResources& res);
// Frees pyramids not built in the last `frames` builds of other views.
void ReleaseUnusedPyramids(IDevice& device, HiZResources& res, uint64_t frames);
void DestroyHiZPyramid(IDevice& device, HiZPyramid& pyramid);

// Makes sure the pyramid fits a depth of this size (new buffer and constants when
// it changed). False if a buffer could not be made.
bool EnsureHiZPyramid(IDevice& device, HiZPyramid& pyramid, uint32_t depthWidth, uint32_t depthHeight);

// Records the build: mip 0 from depth (sampleCount > 1: Texture2DMS, every sample),
// then mip by mip. depth must be readable (ShaderRead). The pyramid buffer ends in
// ShaderRead. Outside a render pass.
bool RecordHiZBuild(IDevice& device, ICommandList& cmd, HiZGpuResources& gpu, HiZPyramid& pyramid,
                    TextureHandle depth, uint32_t width, uint32_t height, uint32_t sampleCount);

// Shader sources (tests compile them).
extern const char* const kHiZFromDepthCsHlsl;   // define KROM_HIZ_MSAA for Texture2DMS
extern const char* const kHiZDownsampleCsHlsl;
extern const char* const kHiZDebugPsHlsl;

// Constants of one build dispatch (cbuffer HiZBuild : register(b3)).
struct alignas(16) HiZBuildConstants
{
    uint32_t srcWidth = 0u;
    uint32_t srcHeight = 0u;
    uint32_t dstWidth = 0u;
    uint32_t dstHeight = 0u;
    uint32_t srcFirst = 0u;   // first element of the source mip (downsample)
    uint32_t dstFirst = 0u;
    uint32_t pad0 = 0u;
    uint32_t pad1 = 0u;
};
static_assert(sizeof(HiZBuildConstants) == 32u, "HiZBuildConstants must match HiZBuild in the Hi-Z shaders");

} // namespace engine::renderer::addons::hiz
