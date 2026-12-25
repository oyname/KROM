#include "renderer/ShaderRuntime.hpp"
#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/PipelineStateBuilder.hpp"
#include "renderer/RenderPassRegistry.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <array>

namespace engine::renderer {

namespace {

const ShaderStageMask kGraphicsStages = ShaderStageMask::Vertex | ShaderStageMask::Fragment;
const ShaderStageMask kVulkanPerObjectPushStages = ShaderStageMask::Vertex;

ShaderStageMask ToShaderStageMask(MaterialShaderStageMask mask) noexcept
{
    ShaderStageMask stages = ShaderStageMask::None;
    if (HasFlag(mask, MaterialShaderStageMask::Vertex)) stages = stages | ShaderStageMask::Vertex;
    if (HasFlag(mask, MaterialShaderStageMask::Fragment)) stages = stages | ShaderStageMask::Fragment;
    if (HasFlag(mask, MaterialShaderStageMask::Compute)) stages = stages | ShaderStageMask::Compute;
    if (HasFlag(mask, MaterialShaderStageMask::Geometry)) stages = stages | ShaderStageMask::Geometry;
    if (HasFlag(mask, MaterialShaderStageMask::Hull)) stages = stages | ShaderStageMask::Hull;
    if (HasFlag(mask, MaterialShaderStageMask::Domain)) stages = stages | ShaderStageMask::Domain;
    return stages;
}

[[nodiscard]] bool IsConstantBufferBindingAligned(const BufferBinding& binding) noexcept
{
    return (binding.offset % kConstantBufferAlignment) == 0u
        && (binding.size % 16u) == 0u;
}

[[nodiscard]] bool ShouldUseVulkanPerObjectPushConstants(const ShaderRuntime& runtime,
                                                         const PerObjectConstants* perObjectConstants) noexcept
{
    return perObjectConstants != nullptr
        && runtime.GetDevice() != nullptr
        && runtime.GetDevice()->GetShaderTargetProfile() == assets::ShaderTargetProfile::Vulkan_SPIRV;
}

[[nodiscard]] VulkanPerObjectPushConstants PackVulkanPerObjectPushConstants(const PerObjectConstants& source) noexcept
{
    VulkanPerObjectPushConstants packed{};
    // PerObjectConstants stores Mat4::Data() in column-major order:
    // [m00,m01,m02,m03, m10,m11,m12,m13, ...].
    // The Vulkan push-constant shader helpers evaluate dot(row, p), so we
    // must repack matrix rows explicitly.
    packed.worldRow0[0] = source.worldMatrix[0u];
    packed.worldRow0[1] = source.worldMatrix[4u];
    packed.worldRow0[2] = source.worldMatrix[8u];
    packed.worldRow0[3] = source.worldMatrix[12u];

    packed.worldRow1[0] = source.worldMatrix[1u];
    packed.worldRow1[1] = source.worldMatrix[5u];
    packed.worldRow1[2] = source.worldMatrix[9u];
    packed.worldRow1[3] = source.worldMatrix[13u];

    packed.worldRow2[0] = source.worldMatrix[2u];
    packed.worldRow2[1] = source.worldMatrix[6u];
    packed.worldRow2[2] = source.worldMatrix[10u];
    packed.worldRow2[3] = source.worldMatrix[14u];

    packed.worldInvTRow0[0] = source.worldMatrixInvT[0u];
    packed.worldInvTRow0[1] = source.worldMatrixInvT[4u];
    packed.worldInvTRow0[2] = source.worldMatrixInvT[8u];
    packed.worldInvTRow0[3] = source.worldMatrixInvT[12u];

    packed.worldInvTRow1[0] = source.worldMatrixInvT[1u];
    packed.worldInvTRow1[1] = source.worldMatrixInvT[5u];
    packed.worldInvTRow1[2] = source.worldMatrixInvT[9u];
    packed.worldInvTRow1[3] = source.worldMatrixInvT[13u];

    packed.worldInvTRow2[0] = source.worldMatrixInvT[2u];
    packed.worldInvTRow2[1] = source.worldMatrixInvT[6u];
    packed.worldInvTRow2[2] = source.worldMatrixInvT[10u];
    packed.worldInvTRow2[3] = source.worldMatrixInvT[14u];

    for (uint32_t i = 0u; i < 4u; ++i)
        packed.entityId[i] = source.entityId[i];
    return packed;
}

VertexLayout BuildShadowVertexLayout(const VertexLayout& source, bool needsTexCoord) noexcept
{
    VertexLayout filtered{};

    for (const auto& attr : source.attributes)
    {
        const bool keepPosition = attr.semantic == VertexSemantic::Position;
        const bool keepTexCoord = needsTexCoord && attr.semantic == VertexSemantic::TexCoord0;
        // Skinned shadow shaders (skinned_shadow_pbr.vs.hlsl) read the bone streams;
        // Vulkan rejects a pipeline whose shader inputs have no attribute.
        const bool keepSkinning = attr.semantic == VertexSemantic::BoneWeight ||
                                  attr.semantic == VertexSemantic::BoneIndex;
        if (!keepPosition && !keepTexCoord && !keepSkinning)
            continue;
        filtered.attributes.push_back(attr);
    }

    for (const auto& binding : source.bindings)
    {
        const bool used = std::any_of(filtered.attributes.begin(), filtered.attributes.end(),
            [&](const VertexAttribute& attr) { return attr.binding == binding.binding; });
        if (used)
            filtered.bindings.push_back(binding);
    }

    return filtered;
}

bool HasErrors(const std::vector<ShaderValidationIssue>& issues) noexcept
{
    return std::any_of(issues.begin(), issues.end(), [](const ShaderValidationIssue& issue) {
        return issue.severity == ShaderValidationIssue::Severity::Error;
    });
}

uint32_t ResolveRuntimeSamplerIndex(uint32_t slot,
                                    uint32_t linearWrap,
                                    uint32_t linearClamp,
                                    uint32_t pointClamp,
                                    uint32_t shadowPCF) noexcept
{
    switch (slot)
    {
    case SamplerSlots::LinearWrap:  return linearWrap;
    case SamplerSlots::LinearClamp: return linearClamp;
    case SamplerSlots::PointClamp:  return pointClamp;
    case SamplerSlots::ShadowPCF:   return shadowPCF;
    default:                        return linearWrap;
    }
}

ShaderVariantFlag ResolveNormalEncodingVariantFlag(const ShaderRuntime& runtime,
                                                   const IShaderMaterialSource& materials,
                                                   MaterialHandle material) noexcept
{
    const assets::AssetRegistry* registry = runtime.GetAssetRegistry();
    const MaterialInstance* inst = materials.GetInstance(material);
    const MaterialParameterLayout* layout = materials.GetParameterLayout(material);
    if (!registry || !inst || !layout)
        return ShaderVariantFlag::None;

    for (uint32_t i = 0u; i < layout->slotCount; ++i)
    {
        const ParameterSlot& slot = layout->slots[i];
        if (slot.type != ParameterType::Texture2D && slot.type != ParameterType::TextureCube)
            continue;
        if (slot.binding != TexSlots::Normal)
            continue;

        const TextureHandle texture = inst->parameters.GetTexture(i);
        if (!texture.IsValid())
            return ShaderVariantFlag::None;

        const assets::TextureAsset* textureAsset = registry->textures.Get(texture);
        if (!textureAsset)
            return ShaderVariantFlag::None;

        return textureAsset->metadata.normalEncoding == assets::NormalEncoding::BC5_XY
            ? ShaderVariantFlag::NormalMapBC5
            : ShaderVariantFlag::None;
    }

    return ShaderVariantFlag::None;
}

ShaderHandle ResolveRuntimeShaderVariant(ShaderRuntime& runtime,
                                         ShaderHandle baseShader,
                                         ShaderPassType pass,
                                         ShaderVariantFlag flags,
                                         bool& outPending)
{
    if (!baseShader.IsValid())
        return ShaderHandle::Invalid();

    if (runtime.GetAssetRegistry())
    {
        bool pending = false;
        const ShaderHandle variant = runtime.GetOrCreateVariant(baseShader, pass, flags, &pending);
        if (variant.IsValid())
            return variant;
        // Still compiling in the background: wait for it instead of drawing
        // with the base shader, which lacks the material's features.
        if (pending)
        {
            outPending = true;
            return ShaderHandle::Invalid();
        }
    }

    const ShaderHandle base = runtime.PrepareShaderAsset(baseShader);
    if (!base.IsValid() && runtime.IsShaderCompilePending(baseShader))
        outPending = true;
    return base;
}

} // namespace

std::vector<ResolvedMaterialBinding> ShaderRuntime::ResolveBindings(const IShaderMaterialSource& materials,
                                                                   MaterialHandle material) const
{
    std::vector<ResolvedMaterialBinding> resolved;
    const MaterialInstance* inst = materials.GetInstance(material);
    const MaterialDesc* desc = materials.GetDesc(material);
    const MaterialParameterLayout* layout = materials.GetParameterLayout(material);
    const auto& cbData = materials.GetCBData(material);
    if (!inst || !desc || !layout)
        return resolved;

    if (!cbData.empty())
    {
        ResolvedMaterialBinding materialCB{};
        materialCB.kind = ResolvedMaterialBinding::Kind::ConstantBuffer;
        materialCB.name = "PerMaterial";
        materialCB.slot = CBSlots::PerMaterial;
        materialCB.stages = kGraphicsStages;
        resolved.push_back(materialCB);
    }

    for (uint32_t i = 0u; i < layout->slotCount; ++i)
    {
        const ParameterSlot& slot = layout->slots[i];
        switch (slot.type)
        {
        case ParameterType::Texture2D:
        case ParameterType::TextureCube:
        {
            TextureHandle texture = inst->parameters.GetTexture(i);
            if (!texture.IsValid())
            {
                switch (slot.binding)
                {
                case TexSlots::Albedo:   texture = m_fallbackTextures.white; break;
                case TexSlots::Normal:   texture = m_fallbackTextures.neutralNormal; break;
                case TexSlots::ORM:      texture = m_fallbackTextures.ormNeutral; break;
                case TexSlots::Emissive: texture = m_fallbackTextures.black; break;
                default:
                    if (slot.Name().starts_with("graphTexture"))
                        texture = m_fallbackTextures.white;
                    break;
                }
            }
            if (!texture.IsValid())
                continue;
            ResolvedMaterialBinding binding{};
            binding.kind = ResolvedMaterialBinding::Kind::Texture;
            binding.name = std::string(slot.Name());
            binding.slot = slot.binding;
            binding.stages = slot.stageFlags == MaterialShaderStageMask::None ? ShaderStageMask::Fragment : ToShaderStageMask(slot.stageFlags);
            binding.texture = texture;
            resolved.push_back(std::move(binding));
            break;
        }
        case ParameterType::Sampler:
        {
            ResolvedMaterialBinding binding{};
            binding.kind = ResolvedMaterialBinding::Kind::Sampler;
            binding.name = std::string(slot.Name());
            binding.slot = slot.binding;
            binding.stages = slot.stageFlags == MaterialShaderStageMask::None ? ShaderStageMask::Fragment : ToShaderStageMask(slot.stageFlags);
            binding.samplerIndex = ResolveRuntimeSamplerIndex(inst->parameters.GetSampler(i),
                                                        m_samplers.linearWrap,
                                                        m_samplers.linearClamp,
                                                        m_samplers.pointClamp,
                                                        m_samplers.shadowPCF);
            resolved.push_back(std::move(binding));
            break;
        }
        case ParameterType::StructuredBuffer:
        {
            BufferHandle buffer = inst->parameters.GetBuffer(i);
            if (!buffer.IsValid())
                continue;
            ResolvedMaterialBinding binding{};
            binding.kind = ResolvedMaterialBinding::Kind::Buffer;
            binding.name = std::string(slot.Name());
            binding.slot = slot.binding;
            binding.stages = slot.stageFlags == MaterialShaderStageMask::None ? kGraphicsStages : ToShaderStageMask(slot.stageFlags);
            binding.buffer = buffer;
            resolved.push_back(std::move(binding));
            break;
        }
        default:
            break;
        }
    }

    for (const auto& textureSlot : desc->textureSlots)
    {
        if (textureSlot.defaultSampler == 0u)
            continue;

        const bool alreadyResolved = std::any_of(resolved.begin(), resolved.end(),
            [&](const ResolvedMaterialBinding& binding)
            {
                return binding.kind == ResolvedMaterialBinding::Kind::Sampler
                    && binding.slot == textureSlot.defaultSampler;
            });
        if (alreadyResolved)
            continue;

        ResolvedMaterialBinding binding{};
        binding.kind = ResolvedMaterialBinding::Kind::Sampler;
        binding.name = textureSlot.name;
        binding.slot = textureSlot.defaultSampler;
        binding.stages = ShaderStageMask::Fragment;
        binding.samplerIndex = ResolveRuntimeSamplerIndex(textureSlot.defaultSampler,
                                                         m_samplers.linearWrap,
                                                         m_samplers.linearClamp,
                                                         m_samplers.pointClamp,
                                                         m_samplers.shadowPCF);
        resolved.push_back(std::move(binding));
    }

    if (m_environment.active)
    {
        const std::array<std::pair<const char*, uint32_t>, 3> envSlots{{
            {"IBLIrradiance", TexSlots::IBLIrradiance},
            {"IBLPrefiltered", TexSlots::IBLPrefiltered},
            {"BRDFLUT", TexSlots::BRDFLUT}
        }};
        const std::array<TextureHandle, 3> envTextures{{
            m_environment.irradiance.IsValid() ? m_environment.irradiance : m_fallbackTextures.iblIrradiance,
            m_environment.prefiltered.IsValid() ? m_environment.prefiltered : m_fallbackTextures.iblPrefiltered,
            m_environment.brdfLut.IsValid() ? m_environment.brdfLut : m_fallbackTextures.brdfLut
        }};

        for (size_t i = 0; i < envSlots.size(); ++i)
        {
            if (!envTextures[i].IsValid())
                continue;
            ResolvedMaterialBinding binding{};
            binding.kind = ResolvedMaterialBinding::Kind::Texture;
            binding.name = envSlots[i].first;
            binding.slot = envSlots[i].second;
            binding.stages = ShaderStageMask::Fragment;
            binding.texture = envTextures[i];
            resolved.push_back(std::move(binding));
        }

        ResolvedMaterialBinding envSampler{};
        envSampler.kind = ResolvedMaterialBinding::Kind::Sampler;
        envSampler.name = "IBLLinearClamp";
        envSampler.slot = SamplerSlots::LinearClamp;
        envSampler.stages = ShaderStageMask::Fragment;
        envSampler.samplerIndex = m_samplers.linearClamp;
        resolved.push_back(std::move(envSampler));
    }

    return resolved;
}

PipelineDesc ShaderRuntime::BuildPipelineDesc(const IShaderMaterialSource& materials,
                                              MaterialHandle material,
                                              ShaderHandle gpuVS,
                                              ShaderHandle gpuPS) const
{
    const MaterialDesc* desc = materials.GetDesc(material);
    const MaterialRuntimeDesc* runtime = materials.GetRuntimeDesc(material);
    PipelineDesc pd{};
    if (!desc || !runtime)
        return pd;

    if (gpuVS.IsValid())
        pd.shaderStages.push_back({ gpuVS, ShaderStageMask::Vertex });
    if (gpuPS.IsValid())
        pd.shaderStages.push_back({ gpuPS, ShaderStageMask::Fragment });
    pd.rasterizer = runtime->rasterizer;
    pd.depthStencil = runtime->depthStencil;
    pd.blendStates[0] = runtime->blend;
    pd.topology = runtime->topology;
    pd.vertexLayout = runtime->vertexLayout;
    pd.colorFormat = runtime->colorFormat;
    pd.depthFormat = runtime->depthFormat;
    pd.sampleCount = 1u;
    if (const MaterialParameterLayout* layout = materials.GetParameterLayout(material))
    {
        pd.shaderContractHash = layout->layoutHash;
        pd.pipelineLayoutHash = layout->layoutHash;
    }
    pd.debugName = desc->name + "_Pipeline";
    return pd;
}


PipelineDesc ShaderRuntime::BuildPipelineDescForPass(const IShaderMaterialSource& materials,
                                                     MaterialHandle material,
                                                     ShaderHandle gpuVS,
                                                     ShaderHandle gpuPS,
                                                     RenderPassID pass) const
{
    PipelineDesc pd = BuildPipelineDesc(materials, material, gpuVS, gpuPS);

    if (pass == StandardRenderPasses::Shadow())
    {
        // Nur ein eigener Shadow-VS liest ausschliesslich Position (+UV bei Alpha-Test).
        // Faellt der Shadow-Pass auf den Haupt-VS des Materials zurueck (siehe
        // shadowBase in ResolvePipelineForPass), braucht dieser das volle Layout
        // (sonst Vulkan VUID-...-Input-07904, DX11 InputLayout-Fehler).
        const MaterialRuntimeDesc* runtime = materials.GetRuntimeDesc(material);
        if (runtime && runtime->shadowShader.IsValid())
        {
            if (const MaterialDesc* desc = materials.GetDesc(material))
                pd.vertexLayout = BuildShadowVertexLayout(runtime->vertexLayout, desc->renderPolicy.alphaTest);
        }
        pd.colorFormat = Format::Unknown;
        pd.depthFormat = Format::D32_FLOAT;
        pd.depthStencil.reversedZ = false; // shadow maps keep normal depth
        pd.rasterizer.depthBias       = m_shadowDepthBias;
        pd.rasterizer.slopeScaledBias = m_shadowSlopeBias;
        // Depth clamping ("pancaking"): casters in front of the shadow view's near
        // plane are clamped to depth 0 instead of being clipped. Stable CSM places
        // the light eye at a fixed distance per cascade, so tall or distant casters
        // between the light and the cascade would otherwise lose their shadow.
        pd.rasterizer.depthClip = false;
    }

    // PipelineStateBuilder: Material-States werden als MaterialPolicy geladen,
    // dann Pass-Locks als PassLock drübergelegt (höchste Priorität, unüberschreibbar).
    PipelineStateBuilder stateBuilder{};
    stateBuilder.depthEnable.Set(pd.depthStencil.depthEnable,   StatePriority::MaterialPolicy, "material");
    stateBuilder.depthWrite.Set(pd.depthStencil.depthWrite,     StatePriority::MaterialPolicy, "material");
    stateBuilder.depthFunc.Set(pd.depthStencil.depthFunc,       StatePriority::MaterialPolicy, "material");
    stateBuilder.cullMode.Set(pd.rasterizer.cullMode,           StatePriority::MaterialPolicy, "material");
    stateBuilder.blendEnable.Set(pd.blendStates[0].blendEnable, StatePriority::MaterialPolicy, "material");
    stateBuilder.srcBlend.Set(pd.blendStates[0].srcBlend,       StatePriority::MaterialPolicy, "material");
    stateBuilder.dstBlend.Set(pd.blendStates[0].dstBlend,       StatePriority::MaterialPolicy, "material");

    // Pass-Locks: registry-basiert wenn verfügbar, sonst hardcodierter Fallback.
    const PassLocks* locks = m_passRegistry ? m_passRegistry->GetLocks(pass) : nullptr;
    if (locks)
    {
        stateBuilder.ApplyPassLocks(*locks);
    }
    else
    {
        // Fallback-Locks für Standard-Passes ohne Registry
        if (pass == StandardRenderPasses::Postprocess() || pass == StandardRenderPasses::UI())
        {
            PassLocks fallback{};
            fallback.depthTestLocked  = true; fallback.depthTestValue  = false;
            fallback.depthWriteLocked = true; fallback.depthWriteValue = false;
            fallback.cullModeLocked   = true; fallback.cullModeValue   = CullMode::None;
            stateBuilder.ApplyPassLocks(fallback);
        }
        else if (pass == StandardRenderPasses::Shadow())
        {
            PassLocks fallback{};
            fallback.depthTestLocked  = true; fallback.depthTestValue  = true;
            fallback.depthWriteLocked = true; fallback.depthWriteValue = true;
            stateBuilder.ApplyPassLocks(fallback);
        }
    }

#if defined(KROM_DEBUG) || defined(_DEBUG) || !defined(NDEBUG)
    // Debug: Warnung wenn Pass-Locks Material-States überschrieben haben.
    const bool quietExpectedPassLock =
        pass == StandardRenderPasses::UI() ||
        pass == StandardRenderPasses::Postprocess();
    const bool depthEnableCorrected = stateBuilder.depthEnable.IsLockedBy(StatePriority::PassLock)
        && stateBuilder.depthEnable.Get() != pd.depthStencil.depthEnable;
    const bool depthWriteCorrected  = stateBuilder.depthWrite.IsLockedBy(StatePriority::PassLock)
        && stateBuilder.depthWrite.Get() != pd.depthStencil.depthWrite;
    const bool cullCorrected        = stateBuilder.cullMode.IsLockedBy(StatePriority::PassLock)
        && stateBuilder.cullMode.Get() != pd.rasterizer.cullMode;
    if (!quietExpectedPassLock && (depthEnableCorrected || depthWriteCorrected || cullCorrected))
    {
        const MaterialDesc* desc = materials.GetDesc(material);
        Debug::LogWarning("PassLock: Material '%s' hatte falsche Render-States für Pass %u — "
                          "automatisch korrigiert. Renderlogik prüfen (renderPolicy.depth/cull).",
                          desc ? desc->name.c_str() : "<unknown>",
                          static_cast<unsigned>(pass.value));
    }
#endif

    stateBuilder.ApplyToDesc(pd);
    return pd;
}

PipelineHandle ShaderRuntime::ResolvePipelineForPass(const IShaderMaterialSource& materials,
                                                     MaterialHandle material,
                                                     MaterialGpuState& state,
                                                     RenderPassID pass,
                                                     SceneDepthMode depthMode,
                                                     const MeshShaderPair* mesh,
                                                     bool wireframe,
                                                     bool flipFrontFace)
{
    // Per-Pass-Cache: verhindert BuildPipelineDescForPass + heap-alloc pro Draw.
    const bool shadowPassKey = pass == StandardRenderPasses::Shadow();
    const uint32_t sampleCount = shadowPassKey ? 1u : m_targetSampleCount;
    const bool prepass = depthMode == SceneDepthMode::Prepass;
    // Prepass with the TAA motion target bound (SetPrepassMotion).
    const bool prepassMotion = prepass && m_prepassMotionPs.IsValid() && !shadowPassKey;
    const uint32_t extraColorCount = shadowPassKey || prepass ? 0u : m_targetExtraColorCount;
    const bool opaquePass = pass == StandardRenderPasses::Opaque() && !prepass;
    const bool transparentPass = pass == StandardRenderPasses::Transparent() && !prepass;
    wireframe = wireframe && (opaquePass || transparentPass || (prepass && pass == StandardRenderPasses::Opaque()));
    const auto variantPass = opaquePass ? SceneVariantPass::Opaque :
        transparentPass ? SceneVariantPass::Transparent : SceneVariantPass::Other;
    const auto* variants = shadowPassKey || prepass ? nullptr : m_variants.get();
    const size_t useIndex = MaterialGpuState::ForwardUseIndex(transparentPass, extraColorCount > 0u);
    if (opaquePass || transparentPass)
        state.forwardUse[useIndex].commit = m_commitCounter;
    const uint64_t passKey = (static_cast<uint64_t>(variants ? variants->Key(variantPass) : 0u) << 32u) |
        static_cast<uint32_t>(pass.value) | (sampleCount << 16u) |
        (extraColorCount << 24u) | (static_cast<uint32_t>(depthMode) << 28u) |
        (wireframe ? 1u << 31u : 0u) | (flipFrontFace ? 1u << 30u : 0u) |
        (prepassMotion ? 1ull << 63u : 0ull) | (prepassMotion && m_prepassOtherPs.IsValid() ? 1ull << 62u : 0ull) |
        (pass == StandardRenderPasses::EditorGizmo() ? static_cast<uint32_t>(m_editorGizmoColorFormat) << 8u : 0u);
    MaterialGpuState::MeshPipeline* meshEntry = nullptr;
    if (mesh)
    {
        if (!mesh->task.IsValid() || !mesh->mesh.IsValid() || !m_device || !m_device->MaxMeshTaskGroups())
            return PipelineHandle::Invalid();
        for (auto& entry : state.resolvedMeshPipelines)
        {
            if (entry.passKey != passKey)
                continue;
            if (entry.shaders.task == mesh->task && entry.shaders.mesh == mesh->mesh &&
                (extraColorCount == 0u || entry.formats == m_targetExtraColorFormats))
                return entry.pipeline;
            meshEntry = &entry;
            break;
        }
    }
    else if (const auto it = state.resolvedPipelines.find(passKey); it != state.resolvedPipelines.end())
        return it->second;

    const MaterialDesc* desc = materials.GetDesc(material);
    const MaterialRuntimeDesc* runtime = materials.GetRuntimeDesc(material);
    if (!desc || !runtime || !m_device)
        return PipelineHandle::Invalid();

    const bool shadowPass = pass == StandardRenderPasses::Shadow();
    const ShaderVariantFlag baseFlags = materials.BuildShaderVariantFlags(material) |
                                        ResolveNormalEncodingVariantFlag(*this, materials, material);
    const ShaderVariantFlag runtimeFlags = m_environment.active ? (baseFlags | ShaderVariantFlag::IBLMap) : baseFlags;

    ShaderHandle vs = state.vertexShader;
    ShaderHandle ps = state.fragmentShader;
    // A variant still compiling in the background gives Invalid here; the pass
    // result is not cached then, so the next draw asks again.
    bool shadersPending = false;
    ShaderVariantCandidates candidates;
    // A shader with the SSR outputs gets its variant further down.
    const bool ssrOutput = extraColorCount > 0u && !shadowPass && runtime->fragmentShader.IsValid() &&
                           SupportsSsrOutput(runtime->fragmentShader);
    bool cacheResult = true;
    bool writesMotion = false;

    if (shadowPass)
    {
        const ShaderHandle shadowBase = runtime->shadowShader.IsValid() ? runtime->shadowShader : runtime->vertexShader;
        const ShaderVariantFlag passFlags = ShaderVariantFlag::ShadowPass |
            static_cast<ShaderVariantFlag>(static_cast<uint64_t>(baseFlags) &
                                           ~static_cast<uint64_t>(ShaderVariantFlag::MaterialGraph));
        vs = ResolveRuntimeShaderVariant(*this, shadowBase, ShaderPassType::Shadow, passFlags, shadersPending);

        // Alpha-Test-Materialien (Cutout/Mask) brauchen einen Shadow-PS der
        // Fragmente mit Opacity < alphaCutoff per discard() verwirft.
        // Sonst wirft der Schatten den kompletten undurchsichtigen Umriss.
        const bool needsShadowPs = runtime->shadowFragmentShader.IsValid() &&
                                   (baseFlags & ShaderVariantFlag::AlphaTest) != ShaderVariantFlag::None;
        // The material graph only where it decides which pixels exist: other
        // graphs get no shadow variant of their own.
        const MaterialInstance* instance = materials.GetInstance(material);
        const bool graphCuts = needsShadowPs && instance && HasFlag(baseFlags, ShaderVariantFlag::MaterialGraph) &&
                               EvaluateMaterialGraphCutout(*instance).active;
        ps = needsShadowPs
            ? ResolveRuntimeShaderVariant(*this, runtime->shadowFragmentShader, ShaderPassType::Shadow,
                                          graphCuts ? passFlags | ShaderVariantFlag::MaterialGraph : passFlags,
                                          shadersPending)
            : ShaderHandle::Invalid();
    }
    else
    {
        if (!vs.IsValid())
            vs = ResolveRuntimeShaderVariant(*this, runtime->vertexShader, ShaderPassType::Main, runtimeFlags, shadersPending);
        if (runtime->fragmentShader.IsValid() && !ps.IsValid())
            ps = ResolveRuntimeShaderVariant(*this, runtime->fragmentShader, ShaderPassType::Main, runtimeFlags, shadersPending);
        if (runtime->fragmentShader.IsValid())
        {
            const ShaderVariantFlag none = ShaderVariantFlag::None;
            if (variants)
            {
                candidates = variants->Candidates(m_assets, runtime->fragmentShader, variantPass);
                // Keep one entry for the base fallback even with a custom policy.
                if (candidates.count >= candidates.flags.size())
                    return PipelineHandle::Invalid();
            }
            if (opaquePass || transparentPass)
            {
                MaterialGpuState::ForwardUse& use = state.forwardUse[useIndex];
                use.fragmentShader = runtime->fragmentShader;
                use.flags = runtimeFlags | (ssrOutput ? ShaderVariantFlag::SsrOutput : none);
            }
        }
        if (candidates.count > 0u && !ssrOutput && !shadersPending && m_assets)
        {
            // While the variant compiles, the best one already there draws (in
            // the end the material's main variant: a PCSS light then filters as
            // Poisson) and the result is not cached. If none can be built the
            // main variant stays, cached: never the bare base shader, which
            // lacks the material's own variant flags.
            bool variantPending = false;
            candidates.flags[candidates.count++] = ShaderVariantFlag::None;
            const ShaderHandle variantPs = ResolveForwardVariant(runtime->fragmentShader, runtimeFlags,
                                                                 candidates.flags.data(), candidates.count, variantPending);
            if (variantPs.IsValid())
                ps = variantPs;
            cacheResult = !variantPending;
        }
    }

    if (shadersPending)
        return PipelineHandle::Invalid();
    if (!vs.IsValid() || (!shadowPass && runtime->fragmentShader.IsValid() && !ps.IsValid()))
        return PipelineHandle::Invalid();

    if (prepass)
    {
        // Only opt-in shaders can omit non-position outputs. While the variant
        // compiles, draw with the original VS and retry on the next frame.
        // Masked built-in shaders keep their graph/UV/opacity evaluation and clip.
        if (!HasFlag(baseFlags, ShaderVariantFlag::AlphaTest))
        {
            ps = ShaderHandle::Invalid();
            if (!mesh && !HasFlag(baseFlags, ShaderVariantFlag::Skinned) && m_assets &&
                m_device->GetShaderTargetProfile() == assets::ShaderTargetProfile::Vulkan_SPIRV)
            {
                const auto* vertex = m_assets->shaders.Get(runtime->vertexShader);
                if (vertex && std::string_view(vertex->sourceCode).substr(0, 128).find("// KROM_POSITION_ONLY_DEPTH")
                                  != std::string_view::npos)
                {
                    bool pending = false;
                    // Instanced draws index the previous world matrices through their
                    // per-object data; the others keep the motion to TAA's own pass.
                    if (prepassMotion && HasFlag(baseFlags, ShaderVariantFlag::Instanced))
                    {
                        const auto motionVS = GetOrCreateVariant(runtime->vertexShader, ShaderPassType::Main,
                            baseFlags | ShaderVariantFlag::DepthPrepass | ShaderVariantFlag::MotionVectors, &pending);
                        if (motionVS.IsValid())
                        {
                            vs = motionVS;
                            ps = m_prepassMotionPs;
                            writesMotion = true;
                        }
                    }
                    if (!writesMotion)
                    {
                        const auto depthVS = GetOrCreateVariant(runtime->vertexShader, ShaderPassType::Main,
                            baseFlags | ShaderVariantFlag::DepthPrepass, &pending);
                        if (depthVS.IsValid())
                            vs = depthVS;
                    }
                    if (pending)
                        cacheResult = false;
                }
            }
        }
        else if (const auto* asset = m_assets ? m_assets->shaders.Get(runtime->fragmentShader) : nullptr;
                 asset && asset->sourceLanguage == assets::ShaderSourceLanguage::HLSL &&
                 asset->sourceCode.find("KROM_DEPTH_PREPASS") != std::string::npos)
        {
            ps = GetOrCreateVariant(runtime->fragmentShader, ShaderPassType::Main,
                runtimeFlags | ShaderVariantFlag::DepthPrepass, &shadersPending);
            if (shadersPending || !ps.IsValid())
                return PipelineHandle::Invalid();
        }
        // Custom alpha-test shaders keep their authored coverage calculation.
    }

    // Pass with extra colour targets (MRT, the SSR inputs): shaders that write
    // them use their KROM_SSR_OUTPUT variant; the others keep their outputs
    // and the pipeline masks the extra targets. Order: shadow + SSR, SSR alone,
    // then the main variant, which writes no SSR inputs (targets masked).
    bool writesExtraColors = false;
    if (ssrOutput && m_assets)
    {
        bool ssrPending = false;
        candidates.flags[candidates.count++] = ShaderVariantFlag::None;
        const ShaderHandle ssrPs = ResolveForwardVariant(runtime->fragmentShader,
                                                         runtimeFlags | ShaderVariantFlag::SsrOutput,
                                                         candidates.flags.data(), candidates.count, ssrPending);
        if (ssrPs.IsValid())
        {
            ps = ssrPs;
            writesExtraColors = true;
        }
        // Only a final answer is cached: the next draw asks again.
        cacheResult = !ssrPending;
    }

    PipelineDesc pd = BuildPipelineDescForPass(materials, material, vs, ps, pass);
    if (wireframe)
        pd.rasterizer.fillMode = FillMode::Wireframe;
    if (flipFrontFace)
        pd.rasterizer.frontFace = Opposite(pd.rasterizer.frontFace);
    if (mesh)
    {
        for (auto& stage : pd.shaderStages)
            if (stage.stage == ShaderStageMask::Vertex)
                stage = { mesh->mesh, ShaderStageMask::Mesh, "main" };
        pd.shaderStages.push_back({ mesh->task, ShaderStageMask::Task, "main" });
        pd.vertexLayout = {};
    }
    pd.sampleCount = sampleCount;
    if (pass == StandardRenderPasses::EditorGizmo() && m_editorGizmoColorFormat != Format::Unknown)
        pd.colorFormat = m_editorGizmoColorFormat;
    if (depthMode != SceneDepthMode::Material)
    {
        pd.depthStencil.depthEnable = true;
        pd.depthStencil.depthWrite = prepass;
        pd.depthStencil.depthFunc = DepthFunc::LessEqual;
        if (prepass)
        {
            pd.colorFormat = prepassMotion ? Format::RG16_FLOAT : Format::Unknown;
            // Late prepass: draws without motion write "none" where they cover
            // (shaders of their own, alpha test, keep their outputs).
            bool marksNoMotion = false;
            if (prepassMotion && !writesMotion && m_prepassOtherPs.IsValid() && !ps.IsValid())
            {
                ps = m_prepassOtherPs;
                for (auto& stage : pd.shaderStages)
                    if (stage.stage == ShaderStageMask::Fragment)
                        stage.handle = ps;
                if (std::none_of(pd.shaderStages.begin(), pd.shaderStages.end(),
                                 [](const auto& s) { return s.stage == ShaderStageMask::Fragment; }))
                    pd.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
                marksNoMotion = true;
            }
            pd.blendStates[0].writeMask = writesMotion || marksNoMotion ? 0xFu : 0u;
        }
    }
    if (extraColorCount > 0u && pd.colorFormat != Format::Unknown)
    {
        pd.extraColorCount = extraColorCount;
        for (uint32_t i = 0u; i < extraColorCount; ++i)
            pd.extraColorFormats[i] = m_targetExtraColorFormats[i];
        pd.extraColorWriteMask = writesExtraColors ? 0xFu : 0u;
    }
    const PipelineKey key = PipelineKey::From(pd, pass);
    const PipelineHandle handle = m_pipelineCache.GetOrCreate(key, [this, &pd](const PipelineKey&) { return m_device->CreatePipeline(pd); });
    if (writesMotion && handle.IsValid())
        m_motionPipelines.insert(handle);
    if (cacheResult && mesh && handle.IsValid())
    {
        const MaterialGpuState::MeshPipeline entry{passKey, *mesh, m_targetExtraColorFormats, handle};
        if (meshEntry)
            *meshEntry = entry;
        else
            state.resolvedMeshPipelines.push_back(entry);
    }
    else if (cacheResult && !mesh)
        state.resolvedPipelines.emplace(passKey, handle);
    return handle;
}

bool ShaderRuntime::ValidateMaterial(const IShaderMaterialSource& materials,
                                     MaterialHandle material,
                                     std::vector<ShaderValidationIssue>& outIssues) const
{
    outIssues.clear();
    const MaterialDesc* desc = materials.GetDesc(material);
    const MaterialRuntimeDesc* runtime = materials.GetRuntimeDesc(material);
    const MaterialInstance* inst = materials.GetInstance(material);
    const MaterialParameterLayout* layout = materials.GetParameterLayout(material);
    if (!desc || !runtime || !inst || !layout)
    {
        outIssues.push_back({ ShaderValidationIssue::Severity::Error, "material handle invalid" });
        return false;
    }

    if (!runtime->vertexShader.IsValid())
        outIssues.push_back({ ShaderValidationIssue::Severity::Error, "vertex shader missing" });
    if (!runtime->fragmentShader.IsValid() && runtime->renderPass != StandardRenderPasses::Shadow())
        outIssues.push_back({ ShaderValidationIssue::Severity::Error, "fragment shader missing" });
    const bool expectsParameterLayout = !desc->parameters.empty() || !desc->textureSlots.empty();
    if (expectsParameterLayout && !layout->IsValid())
        outIssues.push_back({ ShaderValidationIssue::Severity::Error, "shader parameter layout invalid" });

    std::array<bool, TexSlots::COUNT> usedTextureSlots{};
    std::array<bool, SamplerSlots::COUNT> usedSamplerSlots{};
    for (uint32_t i = 0u; i < layout->slotCount; ++i)
    {
        const ParameterSlot& slot = layout->slots[i];
        switch (slot.type)
        {
        case ParameterType::Texture2D:
        case ParameterType::TextureCube:
            if (slot.binding >= TexSlots::LowCount)
            {
                outIssues.push_back({ ShaderValidationIssue::Severity::Error,
                    "texture slot out of range: " + std::string(slot.Name()) });
                break;
            }
            if (usedTextureSlots[slot.binding])
            {
                outIssues.push_back({ ShaderValidationIssue::Severity::Error,
                    "duplicate texture slot: t" + std::to_string(slot.binding) + " (" + std::string(slot.Name()) + ")" });
            }
            usedTextureSlots[slot.binding] = true;
            break;
        case ParameterType::Sampler:
            if (slot.binding >= SamplerSlots::COUNT)
            {
                outIssues.push_back({ ShaderValidationIssue::Severity::Error,
                    "sampler slot out of range: " + std::string(slot.Name()) });
                break;
            }
            if (usedSamplerSlots[slot.binding])
            {
                outIssues.push_back({ ShaderValidationIssue::Severity::Error,
                    "duplicate sampler slot: s" + std::to_string(slot.binding) + " (" + std::string(slot.Name()) + ")" });
            }
            usedSamplerSlots[slot.binding] = true;
            break;
        default:
            break;
        }
    }

    return !HasErrors(outIssues);
}

bool ShaderRuntime::PrepareMaterial(const IShaderMaterialSource& materials, MaterialHandle material)
{
    if (!RequireRenderThread("PrepareMaterial"))
        return false;
    if (!m_device)
        return false;

    auto existingIt = m_materialStates.find(material);
    if (existingIt != m_materialStates.end()
        && !NeedsMaterialRebuild(materials, material, existingIt->second))
    {
        return existingIt->second.valid;
    }

    const MaterialDesc* desc = materials.GetDesc(material);
    const MaterialRuntimeDesc* runtime = materials.GetRuntimeDesc(material);
    if (!desc || !runtime)
        return false;

    MaterialGpuState next{};
    next.material = material;
    if (existingIt != m_materialStates.end())
        next.forwardUse = existingIt->second.forwardUse;
    next.environmentRevision = m_environmentRevision;
    next.materialRevision = materials.GetRevision(material);
    next.issues.clear();

    const ShaderVariantFlag baseFlags = materials.BuildShaderVariantFlags(material) |
                                        ResolveNormalEncodingVariantFlag(*this, materials, material);
    const ShaderVariantFlag runtimeFlags = m_environment.active ? (baseFlags | ShaderVariantFlag::IBLMap) : baseFlags;

    bool shadersPending = false;
    next.vertexShader = ResolveRuntimeShaderVariant(*this, runtime->vertexShader, ShaderPassType::Main, runtimeFlags,
                                                    shadersPending);
    next.fragmentShader = runtime->fragmentShader.IsValid()
        ? ResolveRuntimeShaderVariant(*this, runtime->fragmentShader, ShaderPassType::Main, runtimeFlags,
                                      shadersPending)
        : ShaderHandle::Invalid();
    if (shadersPending)
    {
        // Not drawn until the background compile is done; NeedsMaterialRebuild
        // brings it back here after the next finished compile.
        next.waitingForShaders = true;
        next.shaderCompileRevision = m_asyncCompileRevision;
        auto it = m_materialStates.find(material);
        if (it != m_materialStates.end())
            RetireMaterialState(it->second);
        m_materialStates[material] = std::move(next);
        return false;
    }

    const auto& cbData = materials.GetCBData(material);
    next.bindings = ResolveBindings(materials, material);

    const bool validationOk = ValidateMaterial(materials, material, next.issues);
    if (!validationOk)
    {
        auto it = m_materialStates.find(material);
        if (it != m_materialStates.end())
            RetireMaterialState(it->second);
        m_materialStates[material] = std::move(next);
        return false;
    }

    next.contentHash = HashMaterialState(cbData, next.bindings);

    if (cbData.empty())
    {
        const CbLayout& dbgLayout = materials.GetCBLayout(material);
        const MaterialParameterLayout* dbgParameterLayout = materials.GetParameterLayout(material);
        if (dbgLayout.totalSize > 0u && dbgParameterLayout)
            Debug::LogWarning("ShaderRuntime: material '%s' has empty cbData despite totalSize=%u (slotCount=%u) — no PerMaterial CB created",
                              desc->name.c_str(),
                              dbgLayout.totalSize,
                              dbgParameterLayout->slotCount);
    }
    if (!cbData.empty())
    {
        BufferDesc cbDesc{};
        cbDesc.byteSize = cbData.size();
        cbDesc.type = BufferType::Constant;
        cbDesc.usage = ResourceUsage::ConstantBuffer;
        cbDesc.access = MemoryAccess::CpuWrite;
        cbDesc.debugName = desc->name + "_PerMaterialCB";
        next.perMaterialCB = m_device->CreateBuffer(cbDesc);
        if (!next.perMaterialCB.IsValid())
        {
            next.issues.push_back({ ShaderValidationIssue::Severity::Error, "failed to create per-material constant buffer" });
        }
        else
        {
            m_device->UploadBufferData(next.perMaterialCB, cbData.data(), cbData.size());
            next.perMaterialCBSize = static_cast<uint32_t>(cbData.size());
        }
    }

    next.pipeline = ResolvePipelineForPass(materials, material, next, runtime->renderPass);
    next.valid = !HasErrors(next.issues)
              && next.vertexShader.IsValid()
              && (!runtime->fragmentShader.IsValid() || next.fragmentShader.IsValid())
              && next.pipeline.IsValid();

    auto it = m_materialStates.find(material);
    if (it != m_materialStates.end())
        RetireMaterialState(it->second);
    m_materialStates[material] = std::move(next);
    return m_materialStates[material].valid;
}

bool ShaderRuntime::CommitMaterialRequests(const IShaderMaterialSource& materials,
                                           const std::vector<MaterialHandle>& requests)
{
    for (MaterialHandle material : requests)
    {
        if (PrepareMaterial(materials, material))
        {
            m_skippedMaterialWarnings.erase(material);
            continue;
        }
        // Waiting for a background shader compile is not an error.
        if (const auto stateIt = m_materialStates.find(material);
            stateIt != m_materialStates.end() && stateIt->second.waitingForShaders)
        {
            continue;
        }
        // Nur einmal je Material-Revision warnen, nicht in jedem Frame.
        const uint64_t revision = materials.GetRevision(material);
        const auto [it, inserted] = m_skippedMaterialWarnings.try_emplace(material, revision);
        if (inserted || it->second != revision)
        {
            it->second = revision;
            const MaterialDesc* desc = materials.GetDesc(material);
            Debug::LogWarning("ShaderRuntime: material '%s' (%u) kann nicht vorbereitet werden und wird nicht gezeichnet",
                              desc ? desc->name.c_str() : "?", material.value);
        }
    }
    return true;
}

bool ShaderRuntime::PrepareAllMaterials(const IShaderMaterialSource& materials)
{
    std::vector<MaterialHandle> requests;
    if (!CollectMaterialRequests(materials, requests))
        return false;
    return CommitMaterialRequests(materials, requests);
}

const MaterialGpuState* ShaderRuntime::GetMaterialState(MaterialHandle material) const noexcept
{
    auto it = m_materialStates.find(material);
    return it != m_materialStates.end() ? &it->second : nullptr;
}

bool ShaderRuntime::BindMaterial(ICommandList& cmd,
                                 const IShaderMaterialSource& materials,
                                 MaterialHandle material,
                                 BufferHandle perFrameCB,
                                 BufferHandle perObjectCB,
                                 BufferHandle perPassCB,
                                 RenderPassID passOverride)
{
    BufferBinding perObjectBinding{};
    if (perObjectCB.IsValid())
        perObjectBinding = BufferBinding{ perObjectCB, 0u, kConstantBufferAlignment };
    BufferBinding perPassBinding{};
    if (perPassCB.IsValid())
        perPassBinding = BufferBinding{ perPassCB, 0u, kConstantBufferAlignment };
    return BindMaterialWithRange(cmd, materials, material, perFrameCB, {}, perObjectBinding, perPassBinding, nullptr, passOverride);
}

bool ShaderRuntime::BindMaterialWithRange(ICommandList& cmd,
                                          const IShaderMaterialSource& materials,
                                          MaterialHandle material,
                                          BufferHandle perFrameCB,
                                          BufferBinding perFrameBinding,
                                          BufferBinding perObjectBinding,
                                          BufferBinding perPassBinding,
                                          const PerObjectConstants* perObjectConstants,
                                          RenderPassID passOverride,
                                          SceneDepthMode depthMode,
                                          const MeshShaderPair* mesh,
                                          bool wireframe,
                                          bool flipFrontFace)
{
    if (!m_device)
        return false;
    if (perFrameBinding.IsValid() && !IsConstantBufferBindingAligned(perFrameBinding))
        return false;
    if (perObjectBinding.IsValid() && !IsConstantBufferBindingAligned(perObjectBinding))
        return false;
    if (perPassBinding.IsValid() && !IsConstantBufferBindingAligned(perPassBinding))
        return false;

    auto it = m_materialStates.find(material);
    if (it == m_materialStates.end() || NeedsMaterialRebuild(materials, material, it->second))
    {
        if (!PrepareMaterial(materials, material))
            return false;
        it = m_materialStates.find(material);
        if (it == m_materialStates.end() || !it->second.valid)
            return false;
    }

    MaterialGpuState& state = it->second;
    const PipelineHandle pipeline = ResolvePipelineForPass(materials, material, state, passOverride, depthMode, mesh, wireframe,
                                                           flipFrontFace);
    if (!pipeline.IsValid())
        return false;
    m_lastBindWroteMotion = depthMode == SceneDepthMode::Prepass && m_motionPipelines.count(pipeline) != 0u;
    if (depthMode != SceneDepthMode::Material)
    {
        const SceneDepthMode pairedMode = depthMode == SceneDepthMode::Prepass
            ? SceneDepthMode::ReadOnly : SceneDepthMode::Prepass;
        // Async shader compilation can leave either pipeline pending. Draw both
        // passes together so an unshaded depth writer cannot hide other draws.
        if (!ResolvePipelineForPass(materials, material, state, passOverride, pairedMode, mesh, wireframe, flipFrontFace).IsValid())
            return false;
    }

    cmd.SetPipeline(pipeline);
    if (perFrameBinding.IsValid())
        cmd.SetConstantBufferRange(CBSlots::PerFrame, perFrameBinding, kGraphicsStages);
    else if (perFrameCB.IsValid())
        cmd.SetConstantBuffer(CBSlots::PerFrame, perFrameCB, kGraphicsStages);
    if (ShouldUseVulkanPerObjectPushConstants(*this, perObjectConstants))
    {
        const VulkanPerObjectPushConstants packed = PackVulkanPerObjectPushConstants(*perObjectConstants);
        cmd.SetPushConstants(0u, &packed, static_cast<uint32_t>(sizeof(packed)), kVulkanPerObjectPushStages);
    }
    else if (perObjectBinding.IsValid())
        cmd.SetConstantBufferRange(CBSlots::PerObject, perObjectBinding, kGraphicsStages);
    if (state.perMaterialCB.IsValid())
        cmd.SetConstantBuffer(CBSlots::PerMaterial, state.perMaterialCB, kGraphicsStages);
    if (perPassBinding.IsValid())
        cmd.SetConstantBufferRange(CBSlots::PerPass, perPassBinding, kGraphicsStages);

    for (const auto& binding : state.bindings)
    {
        switch (binding.kind)
        {
        case ResolvedMaterialBinding::Kind::Texture:
            cmd.SetShaderResource(binding.slot, binding.texture, binding.stages);
            break;
        case ResolvedMaterialBinding::Kind::Sampler:
            cmd.SetSampler(binding.slot, binding.samplerIndex, binding.stages);
            break;
        case ResolvedMaterialBinding::Kind::Buffer:
            cmd.SetShaderResource(binding.slot, binding.buffer, binding.stages);
            break;
        case ResolvedMaterialBinding::Kind::ConstantBuffer:
            break;
        }
    }

    return true;
}

void ShaderRuntime::UpdatePerObjectBinding(ICommandList& cmd,
                                            BufferBinding perObjectBinding,
                                            const PerObjectConstants* perObjectConstants)
{
    if (ShouldUseVulkanPerObjectPushConstants(*this, perObjectConstants))
    {
        const VulkanPerObjectPushConstants packed = PackVulkanPerObjectPushConstants(*perObjectConstants);
        cmd.SetPushConstants(0u, &packed, static_cast<uint32_t>(sizeof(packed)), kVulkanPerObjectPushStages);
    }
    else if (perObjectBinding.IsValid())
    {
        cmd.SetConstantBufferRange(CBSlots::PerObject, perObjectBinding, kGraphicsStages);
    }
}

void ShaderRuntime::RetireMaterialState(MaterialGpuState& state)
{
    if (!m_device)
    {
        state = {};
        return;
    }

    if (state.perMaterialCB.IsValid())
    {
        if (m_gpuRuntime)
        {
            const uint64_t retirementFence = m_gpuRuntime->GetRetirementFenceForCurrentFrame();
            m_gpuRuntime->ScheduleDestroy(state.perMaterialCB, retirementFence);
        }
        else
        {
            m_device->DestroyBuffer(state.perMaterialCB);
        }
    }
    state = {};
}

void ShaderRuntime::DestroyMaterialState(MaterialGpuState& state)
{
    if (!m_device)
        return;
    if (state.perMaterialCB.IsValid())
        m_device->DestroyBuffer(state.perMaterialCB);
    state = {};
}

} // namespace engine::renderer
