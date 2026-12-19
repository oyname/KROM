#include "OutlinePass.hpp"

#include "renderer/StandardFrameResources.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/RenderWorldViews.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace engine::renderer::addons::outline {

static constexpr std::string_view kResOutlineMask  = "OutlineMask";
static constexpr std::string_view kExecMask        = "frame.outline_mask";
static constexpr std::string_view kExecDilate      = "frame.outline_dilate";

// ─── HLSL Shaders ─────────────────────────────────────────────────────────────

static constexpr const char* kMaskVsHlsl = R"(
struct GpuLightData { float4 positionWS; float4 directionWS; float4 colorIntensity; float4 params; };
cbuffer PerFrame : register(b0)
{
    float4x4 viewMatrix;
    float4x4 projMatrix;
    float4x4 viewProjMatrix;
    float4x4 invViewProjMatrix;
    float4   cameraPositionWS;
    float4   cameraForwardWS;
    float4   screenSize;
    float4   timeData;
    float4   ambientColor;
    uint     lightCount;
    uint     shadowCascadeCount;
    float    nearPlane;
    float    farPlane;
    GpuLightData lights[7];
    float4x4 shadowViewProj;
    float    iblPrefilterLevels;
    float    shadowBias;
    float    shadowNormalBias;
    float    shadowStrength;
    float    shadowTexelSize;
    uint     debugFlags;
    float2   _shadowPad;
};

#include "per_object_binding.hlsl"

#ifdef KROM_SKINNED
// Same palette and rules as skinned_shadow.vs.hlsl, so the mask follows the drawn pose.
KROM_BUFFER_SRV(StructuredBuffer<float4x4>, g_bonePalette, 13);

float3 SkinPosition(float3 pos, uint4 idx, float4 w)
{
    uint count = 0u;
    uint stride = 0u;
    g_bonePalette.GetDimensions(count, stride);
    if (!all(idx < uint4(count, count, count, count)))
        return pos;
    const float4 p = float4(pos, 1.0f);
    return (w.x * mul(g_bonePalette[idx.x], p)
          + w.y * mul(g_bonePalette[idx.y], p)
          + w.z * mul(g_bonePalette[idx.z], p)
          + w.w * mul(g_bonePalette[idx.w], p)).xyz;
}

float4 main(VK_LOC(0) float3 pos : POSITION,
            VK_LOC(7) float4 boneWeight : BLENDWEIGHT,
            VK_LOC(8) uint4  boneIndex  : BLENDINDICES) : SV_POSITION
{
    return mul(viewProjMatrix, KromObjectPositionWS(SkinPosition(pos, boneIndex, boneWeight)));
}
#else
float4 main(VK_LOC(0) float3 pos : POSITION) : SV_POSITION
{
    return mul(viewProjMatrix, KromObjectPositionWS(pos));
}
#endif
)";

// Skinned meshes are uploaded in the canonical vertex order, which ends with
// BoneWeight (RGBA32F) and BoneIndex (RGBA32U): 32 bytes at the end of the vertex.
static constexpr uint32_t kSkinStreamBytes = 32u;

static constexpr const char* kMaskPsHlsl = R"(
float main() : SV_TARGET
{
    return 1.0f;
}
)";

static constexpr const char* kFullscreenVsHlsl = R"(
struct VSOutput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VSOutput main(uint id : SV_VertexID)
{
    VSOutput o;
    if      (id == 0u) { o.pos = float4(-1.0f,  1.0f, 0.0f, 1.0f); o.uv = float2(0.0f, 0.0f); }
    else if (id == 1u) { o.pos = float4(-1.0f, -3.0f, 0.0f, 1.0f); o.uv = float2(0.0f, 2.0f); }
    else               { o.pos = float4( 3.0f,  1.0f, 0.0f, 1.0f); o.uv = float2(2.0f, 0.0f); }
    return o;
}
)";

static constexpr const char* kDilatePsHlsl = R"(
Texture2D<float> uMask    : register(t8);
SamplerState     uSampler : register(s2);

// PerFrame is bound automatically by the engine for every pass.
// screenSize.zw = (1/viewportWidth, 1/viewportHeight).
struct GpuLightData { float4 positionWS; float4 directionWS; float4 colorIntensity; float4 params; };
cbuffer PerFrame : register(b0)
{
    float4x4 viewMatrix;
    float4x4 projMatrix;
    float4x4 viewProjMatrix;
    float4x4 invViewProjMatrix;
    float4   cameraPositionWS;
    float4   cameraForwardWS;
    float4   screenSize;
    float4   timeData;
    float4   ambientColor;
    uint     lightCount;
    uint     shadowCascadeCount;
    float    nearPlane;
    float    farPlane;
    GpuLightData lights[7];
    float4x4 shadowViewProj;
    float    iblPrefilterLevels;
    float    shadowBias;
    float    shadowNormalBias;
    float    shadowStrength;
    float    shadowTexelSize;
    uint     debugFlags;
    float2   _shadowPad;
};

static const float4 kOutlineColor = float4(1.0f, 0.55f, 0.0f, 1.0f);
static const float  kThickness    = 2.5f;

struct PSInput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

float4 main(PSInput IN) : SV_TARGET
{
    float2 texelSize = screenSize.zw;
    float center = uMask.SampleLevel(uSampler, IN.uv, 0).r;

    float maxNeighbor = 0.0f;
    for (int dy = -1; dy <= 1; ++dy)
    for (int dx = -1; dx <= 1; ++dx)
    {
        if (dx == 0 && dy == 0) continue;
        float2 off = float2(float(dx), float(dy)) * texelSize * kThickness;
        maxNeighbor = max(maxNeighbor, uMask.SampleLevel(uSampler, IN.uv + off, 0).r);
    }

    float outline = maxNeighbor * (1.0f - center);
    return float4(kOutlineColor.rgb, kOutlineColor.a * outline);
}
)";

// ─── Helpers ──────────────────────────────────────────────────────────────────

static rendergraph::RGResourceID FindResourceId(
    const std::vector<rendergraph::CompiledResourceSnapshot>& snaps,
    std::string_view name)
{
    for (const auto& s : snaps)
        if (s.debugName == name)
            return s.id;
    return rendergraph::RG_INVALID_RESOURCE;
}

static ShaderHandle CompileOutlineShader(IDevice& device,
    assets::ShaderTargetProfile target,
    assets::ShaderStage stage,
    const char* hlslSource,
    const char* debugName,
    const char* define = nullptr)
{
    const ShaderStageMask stageMask = (stage == assets::ShaderStage::Vertex)
        ? ShaderStageMask::Vertex
        : ShaderStageMask::Fragment;

    assets::ShaderAsset asset{};
    asset.debugName      = debugName;
    asset.stage          = stage;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint     = "main";
    asset.sourceCode     = define ? std::string("#define ") + define + "\n" + hlslSource
                                  : std::string(hlslSource);

    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(asset, target, compiled, &error))
    {
        Debug::LogError("OutlinePass: failed to compile shader '%s': %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }

    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), stageMask, debugName);

    return device.CreateShaderFromSource(
        compiled.sourceText.empty() ? asset.sourceCode : compiled.sourceText,
        stageMask,
        compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(),
        debugName);
}

static PipelineHandle MakeMaskPipeline(IDevice& device,
    ShaderHandle vs,
    ShaderHandle ps,
    uint32_t vertexStride,
    bool skinned)
{
    PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
    desc.vertexLayout.bindings.push_back(VertexBinding{ 0u, vertexStride, VertexInputRate::PerVertex });
    desc.vertexLayout.attributes.push_back(VertexAttribute{
        VertexSemantic::Position, Format::RGB32_FLOAT, 0u, 0u });
    if (skinned)
    {
        desc.vertexLayout.attributes.push_back(VertexAttribute{
            VertexSemantic::BoneWeight, Format::RGBA32_FLOAT, 0u, vertexStride - kSkinStreamBytes });
        desc.vertexLayout.attributes.push_back(VertexAttribute{
            VertexSemantic::BoneIndex, Format::RGBA32_UINT, 0u, vertexStride - kSkinStreamBytes + 16u });
    }
    desc.topology                 = PrimitiveTopology::TriangleList;
    desc.colorFormat              = Format::R8_UNORM;
    desc.depthFormat              = Format::Unknown;
    desc.sampleCount              = 1u;
    desc.rasterizer.cullMode      = CullMode::None;
    desc.depthStencil.depthEnable = false;
    desc.depthStencil.depthWrite  = false;
    char name[64];
    std::snprintf(name, sizeof(name), skinned ? "OutlineMaskSkinnedPipeline_s%u" : "OutlineMaskPipeline_s%u", vertexStride);
    desc.debugName = name;
    return device.CreatePipeline(desc);
}

static PipelineHandle MakeDilatePipeline(IDevice& device, ShaderHandle vs, ShaderHandle ps)
{
    PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
    desc.topology                      = PrimitiveTopology::TriangleList;
    desc.colorFormat                   = Format::RGBA16_FLOAT;
    // Ziel ist GTAOComposite bzw. HDRSceneColor (RGResourceKind::RenderTarget) samt
    // impliziter D24S8-Tiefe; das Format muss zur Pipeline passen (Vulkan Dynamic
    // Rendering, VUID-08914), auch ohne Tiefentest.
    desc.depthFormat                   = kSceneDepthFormat;
    desc.sampleCount                   = 1u;
    desc.rasterizer.cullMode           = CullMode::None;
    desc.depthStencil.depthEnable      = false;
    desc.depthStencil.depthWrite       = false;
    desc.blendStates[0].blendEnable    = true;
    desc.blendStates[0].srcBlend       = BlendFactor::SrcAlpha;
    desc.blendStates[0].dstBlend       = BlendFactor::InvSrcAlpha;
    desc.blendStates[0].blendOp        = BlendOp::Add;
    desc.blendStates[0].srcBlendAlpha  = BlendFactor::One;
    desc.blendStates[0].dstBlendAlpha  = BlendFactor::InvSrcAlpha;
    desc.blendStates[0].blendOpAlpha   = BlendOp::Add;
    desc.debugName                     = "OutlineDilatePipeline";
    return device.CreatePipeline(desc);
}

// ─── Init / Destroy ───────────────────────────────────────────────────────────

bool InitializeOutlineResources(IDevice& device, OutlineGpuResources& res)
{
    const assets::ShaderTargetProfile target = ShaderCompiler::ResolveTargetProfile(device);

    res.vsMask       = CompileOutlineShader(device, target, assets::ShaderStage::Vertex,   kMaskVsHlsl,       "outline_mask.vs");
    res.vsMaskSkinned = CompileOutlineShader(device, target, assets::ShaderStage::Vertex,  kMaskVsHlsl,       "outline_mask_skinned.vs", "KROM_SKINNED");
    res.psMask       = CompileOutlineShader(device, target, assets::ShaderStage::Fragment, kMaskPsHlsl,       "outline_mask.ps");
    res.vsFullscreen = CompileOutlineShader(device, target, assets::ShaderStage::Vertex,   kFullscreenVsHlsl, "outline_fullscreen.vs");
    res.psDilate     = CompileOutlineShader(device, target, assets::ShaderStage::Fragment, kDilatePsHlsl,     "outline_dilate.ps");

    if (!res.vsMask.IsValid() || !res.vsMaskSkinned.IsValid() || !res.psMask.IsValid() ||
        !res.vsFullscreen.IsValid() || !res.psDilate.IsValid())
    {
        Debug::LogError("OutlinePass: shader compilation failed");
        return false;
    }

    res.pipelineDilate = MakeDilatePipeline(device, res.vsFullscreen, res.psDilate);
    if (!res.pipelineDilate.IsValid())
    {
        Debug::LogError("OutlinePass: dilate pipeline creation failed");
        return false;
    }

    // One 256-byte CB for per-object data — uploaded per-draw for backends (Vulkan)
    // that use Push Constants and leave perObjectArena empty.
    {
        BufferDesc cbd{};
        cbd.byteSize   = kConstantBufferAlignment;  // 256 bytes >= sizeof(PerObjectConstants)
        cbd.type       = BufferType::Constant;
        cbd.usage      = ResourceUsage::ConstantBuffer;
        cbd.access     = MemoryAccess::CpuWrite;
        cbd.lifetime   = ResourceLifetimeClass::Persistent;
        cbd.debugName  = "OutlinePerObjectCB";
        res.perObjectCB = device.CreateBuffer(cbd);
        if (!res.perObjectCB.IsValid())
        {
            Debug::LogError("OutlinePass: per-object CB creation failed");
            return false;
        }
    }

    res.initialized = true;
    Debug::LogVerbose("OutlinePass: initialized");
    return true;
}

void DestroyOutlineResources(IDevice& device, OutlineGpuResources& res)
{
    for (auto& [stride, pipeline] : res.maskPipelines)
        if (pipeline.IsValid()) device.DestroyPipeline(pipeline);
    res.maskPipelines.clear();

    if (res.pipelineDilate.IsValid()) { device.DestroyPipeline(res.pipelineDilate); res.pipelineDilate = {}; }
    if (res.perObjectCB.IsValid())    { device.DestroyBuffer(res.perObjectCB);      res.perObjectCB    = {}; }
    if (res.psDilate.IsValid())       { device.DestroyShader(res.psDilate);         res.psDilate       = {}; }
    if (res.vsFullscreen.IsValid())   { device.DestroyShader(res.vsFullscreen);     res.vsFullscreen   = {}; }
    if (res.psMask.IsValid())         { device.DestroyShader(res.psMask);           res.psMask         = {}; }
    if (res.vsMask.IsValid())         { device.DestroyShader(res.vsMask);           res.vsMask         = {}; }
    if (res.vsMaskSkinned.IsValid())  { device.DestroyShader(res.vsMaskSkinned);    res.vsMaskSkinned  = {}; }
    res.initialized = false;
}

// ─── OutlinePass ──────────────────────────────────────────────────────────────

OutlinePass::OutlinePass(uint32_t id,
                         std::shared_ptr<OutlineGpuResources> resources,
                         std::function<EntityID()> getSelected,
                         std::function<bool(EntityID)> shouldOutlineEntity)
    : m_id(id)
    , m_resources(std::move(resources))
    , m_getSelected(std::move(getSelected))
    , m_shouldOutlineEntity(std::move(shouldOutlineEntity))
{}

bool OutlinePass::DeclaresResource(std::string_view name) const noexcept
{
    if (!m_resources || !m_resources->initialized)
        return false;
    return name == kResOutlineMask;
}

void OutlinePass::BuildPass(const PassBuildContext& ctx) const
{
    if (!ctx.frame.enableSelectionOutline)
        return;
    if (!m_resources || !m_resources->initialized)
        return;

    if (!m_shouldOutlineEntity)
        return;

    const uint32_t w = ctx.frame.viewportWidth;
    const uint32_t h = ctx.frame.viewportHeight;

    // ── Transient OutlineMask resource ────────────────────────────────────────
    ctx.recipe.resources.push_back(FrameRecipeResourceDesc{
        std::string(kResOutlineMask), false, w, h,
        Format::R8_UNORM, RGResourceKind::ColorTexture
    });

    // ── Pass 1: Render selected mesh(es) into R8 mask ─────────────────────────
    {
        FrameRecipePassDesc pass{};
        pass.name         = "OutlineMaskPass";
        pass.executorName = std::string(kExecMask);
        // No HDRSceneColor read here — that would create a WAR hazard because
        // OutlineDilatePass writes HDRSceneColor later in the same contributor.
        // Ordering after Opaque is guaranteed by recipe position (postPasses slot).
        pass.accesses.push_back({ std::string(kResOutlineMask),
                                   FrameRecipeAccessKind::WriteRenderTarget });
        // Manual Begin/EndRenderPass so the mask RT is cleared to 0 before drawing
        pass.renderPass.enabled = false;
        ctx.recipe.passes.push_back(std::move(pass));
    }

    // ── Pass 2: Dilate mask and alpha-blend orange outline onto scene color ──
    // When GTAO is active, GTAOComposite is the final scene color that Tonemap reads.
    // Writing back to HDRSceneColor after GtaoComposite read it would be a WAR hazard.
    // We detect GTAO presence by checking if GTAOComposite is already declared in the
    // accumulated recipe (GTAO registers before Outline and calls BuildPass first).
    const bool hasGtao = std::any_of(ctx.recipe.resources.begin(), ctx.recipe.resources.end(),
        [](const FrameRecipeResourceDesc& r) { return r.name == "GTAOComposite"; });
    const std::string dilateTarget = hasGtao
        ? "GTAOComposite"
        : std::string(StandardFrameResources::HDRSceneColor);

    {
        FrameRecipePassDesc pass{};
        pass.name         = "OutlineDilatePass";
        pass.executorName = std::string(kExecDilate);
        pass.accesses.push_back({ std::string(kResOutlineMask),
                                   FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ dilateTarget,
                                   FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled            = true;
        pass.renderPass.targetResourceName = dilateTarget;
        pass.renderPass.viewportWidth      = w;
        pass.renderPass.viewportHeight     = h;
        pass.renderPass.clearColor         = false;  // alpha blend, preserve scene
        pass.renderPass.clearDepth         = false;
        ctx.recipe.passes.push_back(std::move(pass));
    }

    // ── Executors ─────────────────────────────────────────────────────────────
    auto res      = m_resources;
    auto bindings = ctx.frame.runtimeBindings;

    // Mask executor: render each DrawItem belonging to the selected entity.
    // Pro Draw wird die World-Matrix in perObjectCB geladen.
    // DX11 Immediate Context garantiert sequentielle Ausführung → kein Overwrite-Problem.
    ctx.callbacks.Register(kExecMask,
        [res, bindings, getSelected = m_getSelected, shouldOutlineEntity = m_shouldOutlineEntity, w, h](const rendergraph::RGExecContext& ec)
        {
            if (!getSelected || !getSelected().IsValid()) return;
            const RenderQueue* renderQueue = bindings ? bindings->scene.renderQueue : nullptr;
            if (!ec.cmd || !ec.device || !res || !res->initialized) return;
            if (!ec.resources) return;

            const rendergraph::RGResourceID maskId =
                FindResourceId(*ec.resources, kResOutlineMask);
            if (maskId == rendergraph::RG_INVALID_RESOURCE) return;

            const RenderTargetHandle maskRt = ec.GetRenderTarget(maskId);
            if (!maskRt.IsValid()) return;

            // Nicht nur die Opaque-Liste verwenden. Parent-/Gruppen-Selektion
            // muss alle sichtbaren DrawItems der Hierarchie markieren, auch wenn
            // einzelne Submeshes durch Material-State in einer anderen DrawList
            // landen.

            // Begin render pass with black clear (no entity drawn = no mask)
            ICommandList::RenderPassBeginInfo rp{};
            rp.renderTarget        = maskRt;
            rp.clearColor          = true;
            rp.colorClear.color[0] = 0.f;
            rp.colorClear.color[1] = 0.f;
            rp.colorClear.color[2] = 0.f;
            rp.colorClear.color[3] = 0.f;
            rp.clearDepth          = false;
            ec.cmd->BeginRenderPass(rp);
            ec.cmd->SetViewport(0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f);
            ec.cmd->SetScissor(0, 0, w, h);

            if (renderQueue && bindings && bindings->resources.perFrameCB.IsValid() &&
                res->perObjectCB.IsValid())
            {
                // Bind PerFrame CB once (contains viewProjMatrix)
                ec.cmd->SetConstantBufferRange(CBSlots::PerFrame,
                    BufferBinding{ bindings->resources.perFrameCB, 0u,
                                   static_cast<uint32_t>(sizeof(float) * 16u * 4u + sizeof(float) * 4u * 8u) },
                    ShaderStageMask::Vertex);

                for (const DrawList& list : renderQueue->GetLists())
                {
                    if (list.passId == StandardRenderPasses::Shadow())
                        continue;

                    for (const DrawItem& item : list.items)
                    {
                        if (!item.hasGpuData()) continue;

                        // Lazy pipeline creation per stride and skinning
                        const uint32_t stride = item.gpuVertexStride;
                        const bool skinned = item.boneBuffer.IsValid() &&
                                             stride >= 12u + kSkinStreamBytes;
                        const uint64_t key = (static_cast<uint64_t>(skinned) << 32u) | stride;
                        auto it = res->maskPipelines.find(key);
                        if (it == res->maskPipelines.end())
                        {
                            PipelineHandle pipe = MakeMaskPipeline(*ec.device,
                                skinned ? res->vsMaskSkinned : res->vsMask, res->psMask, stride, skinned);
                            if (!pipe.IsValid()) continue;
                            it = res->maskPipelines.emplace(key, pipe).first;
                        }

                        ec.cmd->SetPipeline(it->second);
                        if (skinned)
                            ec.cmd->SetShaderResource(BufSRVSlots::BonePalette, item.boneBuffer,
                                                      ShaderStageMask::Vertex);

                        // Instanced scene draws retain only the first entity on DrawItem.
                        // Draw selected instances separately in the mask pass, using the
                        // CPU-side per-instance constants and exact entity handles.
                        const bool hasInstanceRange = item.instanceCount > 1u &&
                            item.firstInstance <= renderQueue->instanceObjectConstants.size() &&
                            item.instanceCount <= renderQueue->instanceObjectConstants.size() - item.firstInstance &&
                            item.firstInstance <= renderQueue->instanceEntities.size() &&
                            item.instanceCount <= renderQueue->instanceEntities.size() - item.firstInstance;
                        const uint32_t candidateCount = hasInstanceRange ? item.instanceCount : 1u;

                        for (uint32_t candidate = 0u; candidate < candidateCount; ++candidate)
                        {
                            const EntityID candidateEntity = hasInstanceRange
                                ? renderQueue->instanceEntities[item.firstInstance + candidate]
                                : item.entity;
                            // shouldOutlineEntity liest selectedEntity zum Ausfuehrungs-Zeitpunkt.
                            if (!shouldOutlineEntity(candidateEntity))
                                continue;

                            const PerObjectConstants* poc = nullptr;
                            if (hasInstanceRange)
                                poc = &renderQueue->instanceObjectConstants[item.firstInstance + candidate];
                            else if (item.cbOffset < static_cast<uint32_t>(renderQueue->objectConstants.size()))
                                poc = &renderQueue->objectConstants[item.cbOffset];
                            if (!poc)
                                continue;

                            const bool isVulkan = ec.device &&
                                ec.device->GetShaderTargetProfile() ==
                                    assets::ShaderTargetProfile::Vulkan_SPIRV;

                            if (isVulkan)
                            {
                                VulkanPerObjectPushConstants packed{};
                                packed.worldRow0[0] = poc->worldMatrix[0u];
                                packed.worldRow0[1] = poc->worldMatrix[4u];
                                packed.worldRow0[2] = poc->worldMatrix[8u];
                                packed.worldRow0[3] = poc->worldMatrix[12u];
                                packed.worldRow1[0] = poc->worldMatrix[1u];
                                packed.worldRow1[1] = poc->worldMatrix[5u];
                                packed.worldRow1[2] = poc->worldMatrix[9u];
                                packed.worldRow1[3] = poc->worldMatrix[13u];
                                packed.worldRow2[0] = poc->worldMatrix[2u];
                                packed.worldRow2[1] = poc->worldMatrix[6u];
                                packed.worldRow2[2] = poc->worldMatrix[10u];
                                packed.worldRow2[3] = poc->worldMatrix[14u];
                                packed.entityId[0]  = poc->entityId[0];
                                packed.entityId[1]  = poc->entityId[1];
                                packed.entityId[2]  = poc->entityId[2];
                                packed.entityId[3]  = poc->entityId[3];
                                ec.cmd->SetPushConstants(0u, &packed,
                                    static_cast<uint32_t>(sizeof(packed)),
                                    ShaderStageMask::Vertex);
                            }
                            else
                            {
                                ec.device->UploadBufferData(res->perObjectCB, poc,
                                    sizeof(PerObjectConstants), 0u);
                                ec.cmd->SetConstantBufferRange(CBSlots::PerObject,
                                    BufferBinding{ res->perObjectCB, 0u, kConstantBufferAlignment },
                                    ShaderStageMask::Vertex);
                            }
                            ec.cmd->SetVertexBuffer(0u, item.gpuVertexBuffer, 0u);
                            ec.cmd->SetIndexBuffer(item.gpuIndexBuffer, true, 0u);
                            ec.cmd->DrawIndexed(item.gpuIndexCount, 1u, 0u, 0, 0u);
                        }
                    }
                }
            }

            ec.cmd->EndRenderPass();
        });

    // Dilate executor: fullscreen alpha-blended orange outline.
    // screenSize.zw (texelSize) is read from PerFrame CB (b0) which the engine binds
    // automatically for every pass — no explicit CB upload needed here.
    ctx.callbacks.Register(kExecDilate,
        [res, getSelected = m_getSelected](const rendergraph::RGExecContext& ec)
        {
            if (!getSelected || !getSelected().IsValid()) return;
            if (!ec.cmd || !res || !res->initialized) return;
            if (!res->pipelineDilate.IsValid()) return;
            if (!ec.resources) return;

            const rendergraph::RGResourceID maskId =
                FindResourceId(*ec.resources, kResOutlineMask);
            if (maskId == rendergraph::RG_INVALID_RESOURCE) return;

            const TextureHandle maskTex = ec.GetTexture(maskId);
            if (!maskTex.IsValid()) return;

            ec.cmd->SetPipeline(res->pipelineDilate);
            ec.cmd->SetShaderResource(TexSlots::PassSRV0, maskTex, ShaderStageMask::Fragment);
            ec.cmd->SetSampler(SamplerSlots::PointClamp, SamplerSlots::PointClamp,
                ShaderStageMask::Fragment);
            ec.cmd->Draw(3u, 1u, 0u, 0u);
        });
}

} // namespace engine::renderer::addons::outline
