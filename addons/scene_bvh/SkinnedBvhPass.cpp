#include "addons/scene_bvh/SkinnedBvhPass.hpp"

#include "addons/scene_bvh/SceneBvhFeature.hpp"
#include "core/Debug.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace engine::renderer::addons::scene_bvh {

namespace {

constexpr uint32_t kMaxGroups = 65535u;   // per dimension of a dispatch (DX11, Vulkan minimum)
constexpr uint32_t kRefitGroup = 64u;

struct DispatchConstants
{
    uint32_t first = 0u;
    uint32_t count = 0u;
    uint32_t pad[2] = {};
};

ShaderHandle CompileKernel(IDevice& device, const char* source, const char* debugName)
{
    assets::ShaderAsset asset{};
    asset.debugName = debugName;
    asset.stage = assets::ShaderStage::Compute;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint = "main";
    asset.sourceCode = source;
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(asset, ShaderCompiler::ResolveTargetProfile(device), compiled, &error))
    {
        Debug::LogError("SkinnedBvhPass.cpp: shader '%s' failed to compile: %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(),
                                               ShaderStageMask::Compute, debugName);
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? source : compiled.sourceText,
                                         ShaderStageMask::Compute,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(), debugName);
}

PipelineHandle MakePipeline(IDevice& device, ShaderHandle shader, const char* debugName)
{
    if (!shader.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.pipelineClass = PipelineClass::Compute;
    desc.debugName = debugName;
    desc.shaderStages.push_back(ShaderStageDesc{ shader, ShaderStageMask::Compute, "main" });
    return device.CreatePipeline(desc);
}

void ReleaseDispatches(IDevice& device, SkinnedBvhGpu& gpu)
{
    for (const SkinnedBvhGpu::Dispatch& d : gpu.dispatches)
        if (d.constants.IsValid())
            device.DestroyBuffer(d.constants);
    gpu.dispatches.clear();
}

// jobs first..first + count, jobsPerGroup in each group; split where one
// dispatch may not hold them.
bool AddDispatches(IDevice& device, SkinnedBvhGpu& gpu, uint32_t first, uint32_t count, uint32_t jobsPerGroup, bool refit)
{
    while (count > 0u)
    {
        const uint32_t now = std::min(count, kMaxGroups * jobsPerGroup);
        const DispatchConstants constants{ first, now, {} };
        BufferDesc desc{};
        desc.byteSize = kConstantBufferAlignment;
        desc.type = BufferType::Constant;
        desc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
        desc.access = MemoryAccess::CpuWrite;
        desc.initialState = ResourceState::ConstantBuffer;
        desc.debugName = "SceneBvh_SkinDispatch";
        const BufferHandle cb = device.CreateBuffer(desc);
        if (!cb.IsValid())
            return false;
        if (!device.UploadBufferData(cb, &constants, sizeof(constants)))
        {
            device.DestroyBuffer(cb);
            return false;
        }
        gpu.dispatches.push_back({ cb, (now + jobsPerGroup - 1u) / jobsPerGroup, refit });
        first += now;
        count -= now;
    }
    return true;
}

template <typename T>
bool UploadArray(IDevice& device, BufferHandle& buffer, uint64_t& capacity, const std::vector<T>& data, const char* name)
{
    if (!EnsureStructuredBuffer(device, buffer, capacity, data.size(), sizeof(T), false, name))
        return false;
    return data.empty() || device.UploadBufferData(buffer, data.data(), data.size() * sizeof(T));
}

// New set of instances, or the BLAS pool was packed anew: where everything goes.
bool RebuildJobs(IDevice& device, SkinnedBvhGpu& gpu, const mesh_renderer::MeshSceneBvh& bvh)
{
    const collision::SceneBvh& scene = bvh.Scene();
    const auto& wide = scene.WideInstances();
    std::vector<collision::GpuSkinVertex> vertices;
    std::vector<collision::GpuSkinTriangle> triangles;
    std::vector<collision::GpuSkinJob> skinJobs;
    std::vector<std::vector<collision::GpuRefitJob>> levels;
    struct Offsets { uint32_t vertex, triangle; };
    std::unordered_map<const collision::SkinnedBvhSource*, Offsets> packed;

    gpu.triangleCount = 0u;
    for (const auto& instance : bvh.SkinnedInstances())
    {
        const uint32_t index = scene.FindInstance(instance.key);
        if (index >= wide.size())
            continue;
        const collision::SkinnedBvhSource& source = *instance.source;
        const auto [it, added] = packed.try_emplace(&source, Offsets{ static_cast<uint32_t>(vertices.size()),
                                                                      static_cast<uint32_t>(triangles.size()) });
        if (added)
        {
            vertices.insert(vertices.end(), source.vertices.begin(), source.vertices.end());
            triangles.insert(triangles.end(), source.triangles.begin(), source.triangles.end());
        }
        const uint32_t count = static_cast<uint32_t>(source.triangles.size());
        collision::AppendSkinJobs(wide[index].blasTriangleOffset, it->second.triangle, count, it->second.vertex,
                                  instance.firstBone, instance.boneCount, skinJobs);
        collision::AppendRefitJobs(scene.WideBlasNodes(), wide[index].blasNodeOffset, wide[index].blasTriangleOffset, levels);
        gpu.triangleCount += count;
    }

    ReleaseDispatches(device, gpu);
    if (!UploadArray(device, gpu.vertices, gpu.vertexCapacity, vertices, "SceneBvh_SkinVertices") ||
        !UploadArray(device, gpu.triangles, gpu.triangleCapacity, triangles, "SceneBvh_SkinTriangles") ||
        !UploadArray(device, gpu.skinJobs, gpu.skinJobCapacity, skinJobs, "SceneBvh_SkinJobs") ||
        !AddDispatches(device, gpu, 0u, static_cast<uint32_t>(skinJobs.size()), 1u, false))
        return false;
    std::vector<collision::GpuRefitJob> refitJobs;
    for (auto level = levels.rbegin(); level != levels.rend(); ++level)
    {
        if (!AddDispatches(device, gpu, static_cast<uint32_t>(refitJobs.size()), static_cast<uint32_t>(level->size()),
                           kRefitGroup, true))
            return false;
        refitJobs.insert(refitJobs.end(), level->begin(), level->end());
    }
    return UploadArray(device, gpu.refitJobs, gpu.refitJobCapacity, refitJobs, "SceneBvh_RefitJobs");
}

} // namespace

bool EnsureSkinnedBvhPrograms(IDevice& device, SkinnedBvhPrograms& p)
{
    if (p.ready || p.failed)
        return p.ready;
    p.skinShader = CompileKernel(device, kSkinnedBvhSkinCs, "scene_bvh_skin.cs");
    p.refitShader = CompileKernel(device, kSkinnedBvhRefitCs, "scene_bvh_refit.cs");
    p.skin = MakePipeline(device, p.skinShader, "SceneBvhSkin_Pipeline");
    p.refit = MakePipeline(device, p.refitShader, "SceneBvhRefit_Pipeline");
    p.ready = p.skin.IsValid() && p.refit.IsValid();
    if (!p.ready)
    {
        ReleaseSkinnedBvhPrograms(device, p);
        p.failed = true;   // not again every frame: skinned meshes stay out of the BVH
        Debug::LogError("SkinnedBvhPass.cpp: skinned meshes cast no ray-traced shadows, the compute kernels are missing");
    }
    return p.ready;
}

void ReleaseSkinnedBvhPrograms(IDevice& device, SkinnedBvhPrograms& p)
{
    for (const PipelineHandle pipeline : { p.skin, p.refit })
        if (pipeline.IsValid())
            device.DestroyPipeline(pipeline);
    for (const ShaderHandle shader : { p.skinShader, p.refitShader })
        if (shader.IsValid())
            device.DestroyShader(shader);
    p = {};
}

void ReleaseSkinnedBvh(IDevice& device, SkinnedBvhGpu& gpu)
{
    ReleaseDispatches(device, gpu);
    for (const BufferHandle buffer : { gpu.vertices, gpu.triangles, gpu.skinJobs, gpu.refitJobs })
        if (buffer.IsValid())
            device.DestroyBuffer(buffer);
    gpu.bones.Release(&device);
    gpu = {};
}

bool PrepareSkinnedBvh(IDevice& device, SkinnedBvhGpu& gpu, const mesh_renderer::MeshSceneBvh& bvh, uint64_t blasUploads)
{
    const auto& instances = bvh.SkinnedInstances();
    if (instances.empty())
    {
        if (gpu.vertices.IsValid() || !gpu.entries.empty())
            ReleaseSkinnedBvh(device, gpu);
        return true;
    }

    std::vector<SkinnedBvhGpu::Entry> entries;
    entries.reserve(instances.size());
    for (const auto& i : instances)
        entries.push_back({ i.key, i.blas.get(), i.source.get(), i.firstBone, i.boneCount });
    if (gpu.blasUploads != blasUploads || entries != gpu.entries)
    {
        gpu.entries.clear();   // tried again next time when it fails
        gpu.keepAlive.clear();
        gpu.pending = false;
        if (!RebuildJobs(device, gpu, bvh))
            return false;
        gpu.entries = std::move(entries);
        for (const auto& i : instances)
        {
            gpu.keepAlive.push_back(i.blas);
            gpu.keepAlive.push_back(i.source);
        }
        gpu.blasUploads = blasUploads;
        gpu.uploadedBones.clear();
    }

    const auto& bones = bvh.Bones();
    const size_t bytes = bones.size() * sizeof(collision::GpuBoneMatrix);
    if (gpu.uploadedBones.size() == bones.size() && std::memcmp(gpu.uploadedBones.data(), bones.data(), bytes) == 0)
        return true;
    BufferDesc desc{};
    desc.byteSize = bytes;
    desc.stride = sizeof(collision::GpuBoneMatrix);
    desc.type = BufferType::Structured;
    desc.usage = ResourceUsage::ShaderResource;
    // DX11 updates structured buffers through UpdateSubresource.
    desc.access = device.GetShaderTargetProfile() == assets::ShaderTargetProfile::DirectX11_SM5
        ? MemoryAccess::GpuOnly : MemoryAccess::CpuWrite;
    desc.initialState = ResourceState::ShaderRead;
    desc.debugName = "SceneBvh_SkinBones";
    const BufferHandle buffer = gpu.bones.Next(device, desc);
    if (!buffer.IsValid() || !device.UploadBufferData(buffer, bones.data(), bytes))
    {
        // Next advanced the ring. Even the previous pose needs another upload now.
        gpu.pending = false;
        gpu.uploadedBones.clear();
        return false;
    }
    gpu.uploadedBones = bones;
    gpu.pending = true;
    return true;
}

void DispatchSkinnedBvh(ICommandList& cmd, const SkinnedBvhPrograms& programs, SkinnedBvhGpu& gpu,
                        BufferHandle blasTriangles, BufferHandle blasNodes)
{
    if (!gpu.pending || !programs.ready || gpu.dispatches.empty() || !blasTriangles.IsValid() || !blasNodes.IsValid())
        return;
    gpu.pending = false;
    ++gpu.runs;
    constexpr auto cs = ShaderStageMask::Compute;
    cmd.TransitionResource(blasTriangles, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    cmd.TransitionResource(blasNodes, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    // The backends put a UAV barrier after every dispatch: a level reads what
    // the deeper one wrote.
    int bound = -1;
    for (const SkinnedBvhGpu::Dispatch& d : gpu.dispatches)
    {
        if (bound != (d.refit ? 1 : 0))
        {
            bound = d.refit ? 1 : 0;
            cmd.SetPipeline(d.refit ? programs.refit : programs.skin);
            cmd.SetShaderResource(0u, d.refit ? BufferHandle::Invalid() : gpu.vertices, cs);
            cmd.SetShaderResource(1u, d.refit ? BufferHandle::Invalid() : gpu.triangles, cs);
            cmd.SetShaderResource(2u, d.refit ? BufferHandle::Invalid() : gpu.bones.Current(), cs);
            cmd.SetShaderResource(3u, d.refit ? gpu.refitJobs : gpu.skinJobs, cs);
            cmd.SetUnorderedAccess(0u, blasTriangles, cs);
            cmd.SetUnorderedAccess(1u, d.refit ? blasNodes : BufferHandle::Invalid(), cs);
        }
        cmd.SetConstantBuffer(CBSlots::PerPass, d.constants, cs);
        cmd.Dispatch(d.groups, 1u, 1u);
    }
    for (uint32_t i = 0u; i < 2u; ++i)
        cmd.SetUnorderedAccess(i, BufferHandle::Invalid(), cs);
    for (uint32_t i = 0u; i < 4u; ++i)
        cmd.SetShaderResource(i, BufferHandle::Invalid(), cs);
    cmd.TransitionResource(blasTriangles, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    cmd.TransitionResource(blasNodes, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
}

bool SkinnedBvhPass::DeclaresResource(std::string_view name) const noexcept
{
    return name == kToken && GetStructureRevision() != 0u;
}

uint64_t SkinnedBvhPass::GetStructureRevision() const noexcept
{
    return m_resources && m_resources->SkinnedPassNeeded() ? 1u : 0u;
}

void SkinnedBvhPass::BuildPass(const PassBuildContext& ctx) const
{
    if (GetStructureRevision() == 0u || !ctx.frame.enableDepthPrepass || !ctx.frame.runtimeBindings)
        return;
    // Buffers are not graph resources: the pass has no dependency and comes
    // first (BeforeOpaque, sorted by order of declaration). The token keeps it
    // from being culled.
    FrameRecipeResourceDesc token{ std::string(kToken), false, 1u, 1u, Format::R8_UNORM,
                                   rendergraph::RGResourceKind::ColorTexture };
    token.externalOutput = true;
    ctx.recipe.resources.push_back(std::move(token));
    FrameRecipePassDesc pass{};
    pass.name = "SceneBvhSkin";
    pass.executorName = "frame.scene_bvh_skin";
    pass.accesses.push_back({ std::string(kToken), FrameRecipeAccessKind::WriteRenderTarget });
    pass.renderPass.enabled = false;   // compute only
    ctx.recipe.passes.push_back(std::move(pass));

    ctx.callbacks.Register("frame.scene_bvh_skin",
        [resources = m_resources, bindings = ctx.frame.runtimeBindings](const rendergraph::RGExecContext& ec)
        {
            if (!ec.cmd)
                return;
            const auto* frame = bindings->scene.frameData.GetFrameData<SceneBvhFrameData>();
            if (!frame || !frame->world || !frame->world->ready || !frame->world->skinned)
                return;
            DispatchSkinnedBvh(*ec.cmd, resources->SkinnedPrograms(), *frame->world->skinned,
                               frame->world->gpu.blasTriangles, frame->world->gpu.blasNodes);
        });
}

} // namespace engine::renderer::addons::scene_bvh
