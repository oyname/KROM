#pragma once
#include "renderer/IDevice.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/RendererTypes.hpp"
#include <array>
#include <memory>
#include <string_view>
#include <vector>

namespace engine::renderer::addons::scene_bvh { class SceneBvhResources; }

namespace engine::renderer::addons::contact_shadow {

// How the contact shadow ray finds its occluder.
//   ScreenSpace: ray march through the depth buffer (all backends).
//   Hybrid:      the depth march first; where it cannot decide (the ray leaves
//                the screen or passes behind the visible surface) a ray through
//                the scene BVH. Catches occluders outside the view or hidden
//                behind other geometry.
//   Ray:         only the scene BVH ray (reference for comparisons). Misses what
//                the BVH lacks (skinned meshes until phase 4).
// Hybrid and Ray need the scene BVH (compute-capable backend); without it the
// pass falls back to ScreenSpace.
enum class ContactShadowMode : uint32_t { ScreenSpace = 0u, Hybrid = 1u, Ray = 2u };
inline constexpr uint32_t kContactShadowModeCount = 3u;

// Screen-space contact shadows for the main directional light (doc/PLAN_KONTAKTSCHATTEN.md).
struct ContactShadowSettings
{
    bool     enabled   = true;
    ContactShadowMode mode = ContactShadowMode::ScreenSpace;
    float    length    = 0.30f;  // ray length towards the light, world units
    float    thickness = 0.05f;  // assumed depth of occluders, world units
    float    intensity = 1.0f;   // 0 = no contact shadow
    uint32_t steps     = 12u;    // ray steps (4..32)
};

inline constexpr float    kContactShadowLengthMin    = 0.02f;
inline constexpr float    kContactShadowLengthMax    = 2.0f;
inline constexpr float    kContactShadowThicknessMin = 0.005f;
inline constexpr float    kContactShadowThicknessMax = 0.5f;
inline constexpr uint32_t kContactShadowStepsMin     = 4u;
inline constexpr uint32_t kContactShadowStepsMax     = 32u;

// Parameter block in FrameConstants::featureParams, slots 3 and 4. Read by the trace
// shader (ContactShadowPass.cpp) and the PBR shaders (pbr_lit.ps.hlsl,
// pbr_forward_plus.ps.hlsl); keep the slots in sync with them.
struct ContactShadowFrameParams
{
    float    lightDirWS[3] = {0.f, 0.f, 0.f}; // direction to the main light, world space
    uint32_t lightIndexPlusOne = 0u;          // index in lights[] + 1; 0 = no contact shadow
    float    length    = 0.f;
    float    thickness = 0.f;
    float    intensity = 0.f;
    uint32_t steps     = 0u;
};
static_assert(sizeof(ContactShadowFrameParams) == 32u, "ContactShadowFrameParams must fill two slots");
inline constexpr FrameParameterBlockDesc kContactShadowFrameParameterBlock{"krom-contact-shadow", 3u, 2u};

// Constants of the BVH trace variants (register b3, CBSlots::PerPass).
struct ContactShadowPassConstants
{
    uint32_t mode = 0u;            // ContactShadowMode
    uint32_t tlasNodeCount = 0u;   // 0 = empty scene
    uint32_t pad[2] = {};
};
static_assert(sizeof(ContactShadowPassConstants) == 16u, "ContactShadowPassConstants is one float4");

struct ContactShadowGpuResources
{
    ShaderHandle          vsFullscreen;
    ShaderHandle          psTrace;
    ShaderHandle          psTraceMS;
    ShaderHandle          psBlur;
    PipelineHandle        pipelineTrace;
    PipelineHandle        pipelineTraceMS;
    PipelineHandle        pipelineBlur;
    // Hybrid / Ray: the trace with the scene BVH ([0] depth, [1] MSAA depth).
    // Invalid on backends without compute or when they failed to compile.
    std::array<ShaderHandle, 2>   psTraceBvh{};
    std::array<PipelineHandle, 2> pipelineTraceBvh{};
    // Round robin of per-pass constant buffers (one per trace draw).
    std::vector<BufferHandle> passConstants;
    uint32_t                  passConstantIndex = 0u;
    // Shared scene BVH (may be null: no Hybrid / Ray).
    std::shared_ptr<scene_bvh::SceneBvhResources> sceneBvh;
    ContactShadowSettings settings;
    bool                  initialized = false;
    bool                  bvhReady = false;   // pipelineTraceBvh valid
    // Diagnostics: traces drawn with the BVH variant / with the depth-only one.
    uint64_t              bvhTraces = 0u;
    uint64_t              screenTraces = 0u;
};

// The mode the trace actually runs in: Hybrid / Ray only with BVH pipelines and a
// non-empty scene BVH, ScreenSpace otherwise.
[[nodiscard]] ContactShadowMode EffectiveContactShadowMode(const ContactShadowSettings& settings, bool bvhReady,
                                                           uint32_t tlasNodeCount) noexcept;
// Whether the feature asks the shared scene BVH to be built (User::Contacts).
[[nodiscard]] bool ContactShadowWantsSceneBvh(const ContactShadowGpuResources& res) noexcept;
// Names for settings files and MCP ("screen", "hybrid", "ray"); nullptr when out of range.
[[nodiscard]] const char* ContactShadowModeName(ContactShadowMode mode) noexcept;
[[nodiscard]] bool ParseContactShadowMode(std::string_view name, ContactShadowMode& out) noexcept;

// HLSL of the passes (the tests compile them for every target and run them on WARP).
// Trace: bvh = with the scene BVH ray (t0..t3, constants on b3), msaa = MSAA depth.
[[nodiscard]] std::string ContactShadowTraceSource(bool bvh, bool msaa);
[[nodiscard]] const char* ContactShadowFullscreenVsSource() noexcept;
[[nodiscard]] const char* ContactShadowBlurSource() noexcept;

bool InitializeContactShadowResources(IDevice& device, ContactShadowGpuResources& res);
void DestroyContactShadowResources(IDevice& device, ContactShadowGpuResources& res);

class ContactShadowPass final : public IFramePass
{
public:
    ContactShadowPass(uint32_t id, std::shared_ptr<ContactShadowGpuResources> resources);
    ~ContactShadowPass() override = default;

    uint32_t  GetContributorId()  const noexcept override { return m_id; }
    PassPhase GetPhase()          const noexcept override { return PassPhase::AfterDepthPrepass; }
    bool      DeclaresResource(std::string_view name) const noexcept override;
    uint64_t  GetStructureRevision() const noexcept override;
    void      BuildPass(const PassBuildContext& ctx) const override;

private:
    bool Active() const noexcept;

    uint32_t m_id;
    std::shared_ptr<ContactShadowGpuResources> m_resources;
};

} // namespace engine::renderer::addons::contact_shadow
