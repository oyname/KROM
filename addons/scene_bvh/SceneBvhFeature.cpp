#include "addons/scene_bvh/Bindings.hpp"
#include "SceneBvhFeature.hpp"
#include "PrepareWideBvh.hpp"
#include "core/Debug.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace engine::renderer::addons::scene_bvh {

namespace {

collision::SceneBvh::WideUpdate WidePolicy()
{
    using Policy = collision::SceneBvh::WideUpdate;
    static const Policy policy = [] {
        const char* value = std::getenv("KROM_EXPERIMENT_BVH4_REFIT");
        return value && std::string_view(value) == "1" ? Policy::AllowRefit : Policy::Rebuild;
    }();
    return policy;
}

void DestroyWorld(IDevice& device, SceneBvhWorld& state)
{
    for (BufferHandle handle : {state.gpu.tlasNodes, state.gpu.blasNodes, state.gpu.blasTriangles, state.gpu.instances,
                                state.gpu.alphaUvs, state.stationaryTlas})
        if (handle.IsValid())
            device.DestroyBuffer(handle);
    if (state.skinned)
        ReleaseSkinnedBvh(device, *state.skinned);
    state.gpu = {};
    state.ready = false;
}

class Extraction final : public ISceneExtractionStep
{
public:
    explicit Extraction(std::shared_ptr<SceneBvhResources> shared) : resources(std::move(shared)) {}
    std::string_view GetName() const noexcept override { return "scene_bvh.extract"; }
    void Extract(const SceneExtractionContext& ctx) const override
    {
        if (!device)
            return;
        if (auto world = resources->Update(*device, ctx))
            ctx.GetOrCreateFrameData<SceneBvhFrameData>(kFrameName).world = std::move(world);
    }
    std::shared_ptr<SceneBvhResources> resources;
    IDevice* device = nullptr;
};

class SceneBvhFeature final : public IEngineFeature
{
public:
    explicit SceneBvhFeature(std::shared_ptr<SceneBvhResources> shared)
        : m_step(std::make_shared<Extraction>(shared))
        , m_skinnedPass(std::make_shared<SkinnedBvhPass>(std::move(shared))) {}
    std::string_view GetName() const noexcept override { return "krom-scene-bvh"; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("krom-scene-bvh"); }
    void Register(FeatureRegistrationContext& context) override
    {
        using namespace engine::renderer;
        context.RegisterSceneBinding({DescriptorType::StorageBuffer, bindings::scene_bvh::kFirstBuffer, bindings::scene_bvh::kBufferCount});
        context.RegisterSceneBinding({DescriptorType::StorageBuffer, bindings::scene_bvh::kAlphaBuffer, 1u, ShaderStageMask::Fragment | ShaderStageMask::Compute});
        context.RegisterSceneBinding({DescriptorType::ShaderResource, bindings::scene_bvh::kOpacityTexture, 1u, ShaderStageMask::Fragment | ShaderStageMask::Compute});

        context.RegisterSceneExtractionStep(m_step);
        context.RegisterPassContributor(m_skinnedPass);
    }
    bool Initialize(const FeatureInitializationContext& context) override
    {
        m_step->device = &context.device;
        return true;
    }
    void Shutdown(const FeatureShutdownContext&) override
    {
        if (m_step->device)
            m_step->resources->Release(*m_step->device);
        m_step->device = nullptr;
    }
private:
    std::shared_ptr<Extraction> m_step;
    std::shared_ptr<SkinnedBvhPass> m_skinnedPass;
};

} // namespace

std::unique_ptr<IEngineFeature> CreateSceneBvhFeature(std::shared_ptr<SceneBvhResources> resources)
{
    return resources ? std::make_unique<SceneBvhFeature>(std::move(resources)) : nullptr;
}

void BindSceneBvh(ICommandList& cmd, const SceneBvhGpu& gpu, ShaderStageMask stage, uint32_t firstSlot)
{
    cmd.SetShaderResource(firstSlot + 0u, gpu.tlasNodes, stage);
    cmd.SetShaderResource(firstSlot + 1u, gpu.blasNodes, stage);
    cmd.SetShaderResource(firstSlot + 2u, gpu.blasTriangles, stage);
    cmd.SetShaderResource(firstSlot + 3u, gpu.instances, stage);
    cmd.SetShaderResource(engine::renderer::bindings::scene_bvh::kAlphaBuffer, gpu.alphaUvs, stage);
    cmd.SetShaderResource(engine::renderer::bindings::scene_bvh::kOpacityTexture, gpu.opacity, stage);
}

bool EnsureStructuredBuffer(IDevice& device, BufferHandle& buffer, uint64_t& capacity, uint64_t count,
                            uint32_t stride, bool unorderedAccess, const char* debugName)
{
    const uint64_t needed = std::max<uint64_t>(count, 1u);
    if (buffer.IsValid() && capacity >= needed)
        return true;
    // Bound whole (Vulkan: one storage buffer descriptor): the buffer stays
    // within the device limit. Over it, the upload fails and the users fall
    // back (ray-traced shadows take their shadow maps).
    const uint64_t maxElements = stride > 0u ? device.GetMaxShaderBufferBytes() / stride : 0u;
    if (needed > maxElements)
    {
        // Retried every update: report each size once.
        static std::atomic<uint64_t> lastReported{ 0u };
        if (lastReported.exchange(needed * stride, std::memory_order_relaxed) != needed * stride)
            Debug::LogError("SceneBvhFeature.cpp: buffer '%s' needs %llu bytes, over the device limit of %llu",
                            debugName, static_cast<unsigned long long>(needed * stride),
                            static_cast<unsigned long long>(device.GetMaxShaderBufferBytes()));
        if (buffer.IsValid())
            device.DestroyBuffer(buffer);
        buffer = BufferHandle::Invalid();
        capacity = 0u;
        return false;
    }
    if (buffer.IsValid())
        device.DestroyBuffer(buffer);
    // Room to grow, but not past the limit.
    const uint64_t grown = std::min<uint64_t>(std::max<uint64_t>(needed + needed / 2u, 64u), maxElements);
    BufferDesc desc{};
    desc.byteSize = grown * stride;
    desc.stride = stride;
    desc.type = BufferType::Structured;
    desc.usage = ResourceUsage::ShaderResource | ResourceUsage::CopyDest | ResourceUsage::CopySource;
    if (unorderedAccess)
        desc.usage = desc.usage | ResourceUsage::UnorderedAccess;
    desc.access = MemoryAccess::GpuOnly;
    desc.initialState = ResourceState::ShaderRead;
    desc.debugName = debugName;
    buffer = device.CreateBuffer(desc);
    capacity = buffer.IsValid() ? grown : 0u;
    if (!buffer.IsValid())
        Debug::LogError("SceneBvhFeature.cpp: buffer '%s' (%llu bytes) could not be created", debugName,
                        static_cast<unsigned long long>(desc.byteSize));
    return buffer.IsValid();
}

void SceneBvhResources::RegisterUser(User user, std::function<bool()> requested)
{
    m_users[user] = std::move(requested);
}

void SceneBvhResources::UnregisterUser(User user)
{
    m_users.erase(user);
}

uint32_t SceneBvhResources::Requests() const
{
    uint32_t mask = 0u;
    for (const auto& [user, requested] : m_users)
        if (requested && requested())
            mask |= static_cast<uint32_t>(user);
    return mask;
}

void SceneBvhResources::Release(IDevice& device)
{
    for (auto& [id, world] : m_worlds)
        DestroyWorld(device, *world);
    m_worlds.clear();
    m_alpha.Release(device);
    ReleaseSkinnedBvhPrograms(device, m_skinnedPrograms);
    {
        std::lock_guard<std::mutex> lock(m_alphaStatsMutex);
        m_alphaStats = {};
        m_skinnedStats = {};
    }
    m_indexById.clear();
    m_materialIds.clear();
    std::vector<collision::GpuBvhInstance>().swap(m_scratch);
}

std::shared_ptr<const SceneBvhWorld> SceneBvhResources::Update(IDevice& device, const SceneExtractionContext& ctx)
{
    const uint32_t requests = Requests();
    if (!requests)
    {
        if (!m_worlds.empty() || !m_materialIds.empty())
            Release(device);
        return {};
    }
    // Main views only. Different worlds may reuse an ECS address after a scene load.
    if (!ctx.view || !ctx.view->enableDepthPrepass || !ctx.assetRegistry)
        return {};
    constexpr uint64_t kIdleFrames = 300u;
    for (auto it = m_worlds.begin(); it != m_worlds.end();)
    {
        if (ctx.frameId > it->second->lastFrame && ctx.frameId - it->second->lastFrame > kIdleFrames)
        {
            DestroyWorld(device, *it->second);
            it = m_worlds.erase(it);
        }
        else
            ++it;
    }
    auto& world = m_worlds[ctx.world.InstanceId()];
    if (!world)
        world = std::make_shared<SceneBvhWorld>();
    if (world->updates == 0u || world->lastFrame != ctx.frameId)
    {
        world->lastFrame = ctx.frameId;
        ++world->updates;
        world->bvh.SetJobSystem(ctx.jobSystem);
        m_alpha.SetJobSystem(ctx.jobSystem);
        m_alpha.BeginUpdate(ctx.materials, ctx.assetRegistry, ctx.frameId, ctx.timeSeconds);
        const ComputeRuntimeDesc compute = device.GetComputeRuntime();
        const bool skinnedPossible = compute.computePipelinesSupported && compute.computeDispatchSupported &&
                                     !m_skinnedPrograms.failed;
        using mesh_renderer::SkinnedSupport;
        world->bvh.Update(ctx.world, *ctx.assetRegistry, ctx.materials, &m_alpha,
                          !skinnedPossible ? SkinnedSupport::None
                          : (m_skinnedPrograms.ready ? SkinnedSupport::Ready : SkinnedSupport::Pending));
        // Compiled for the first skinned caster; it joins with the next update,
        // when the frame graph has the pass too.
        if (skinnedPossible && world->bvh.SkinnedCastersSeen())
            EnsureSkinnedBvhPrograms(device, m_skinnedPrograms);
        const bool stationaryGi = (requests & static_cast<uint32_t>(User::StationaryGi)) != 0u;
        world->ready = m_alpha.Commit(device) && Upload(device, *world, stationaryGi, ctx.jobSystem);
        std::lock_guard<std::mutex> lock(m_alphaStatsMutex);
        m_alphaStats = m_alpha.GetStats();
        m_skinnedStats = { static_cast<uint32_t>(world->bvh.SkinnedInstances().size()), world->skinned->triangleCount,
                           static_cast<uint32_t>(world->bvh.Bones().size()), world->skinned->runs };
    }
    return world->ready ? world : nullptr;
}

bool SceneBvhResources::Upload(IDevice& device, SceneBvhWorld& world, bool stationaryGi, jobs::JobSystem* pool)
{
    const collision::SceneBvh& scene = world.bvh.Scene();
    SceneBvhGpu& g = world.gpu;
    // The compute pass moves skinned geometry in place.
    const bool compute = device.GetComputeRuntime().computeDispatchSupported;
    const auto upload = [&](BufferHandle& buffer, uint64_t& capacity, const auto& data, const char* name,
                            bool unorderedAccess = false)
    {
        const uint32_t stride = sizeof(data[0]);
        if (!EnsureStructuredBuffer(device, buffer, capacity, data.size(), stride, unorderedAccess, name))
            return false;
        return data.empty() || device.UploadBufferData(buffer, data.data(), data.size() * stride);
    };
    const auto materialIndex = [&](uint32_t id)
    {
        const auto [it, added] = m_indexById.try_emplace(id, static_cast<uint32_t>(m_materialIds.size()));
        if (added)
            m_materialIds.push_back(id);
        return it->second;
    };
    // Match BvhAlphaMode in scene_bvh_trace.hlsl. Invisible instances also
    // require the general shader, even if they have no opacity texture.
    const auto opaque = [](const collision::GpuBvhInstance& instance) {
        return ((instance.flags >> collision::kSceneBvhAlphaModeShift) & 3u) == 0u;
    };
    // Only the instance job touches the material map and staging vector.
    // Keep insertion order identical to the serial path and join before upload.
    bool allOpaque = true;
    const auto prepareInstances = [&](const auto& instances)
    {
        m_scratch = instances;
        for (auto& instance : m_scratch)
        {
            instance.materialId = materialIndex(instance.materialId);
            allOpaque &= opaque(instance);
        }
    };
    static const bool parallelPrep = [] {
        const char* value = std::getenv("KROM_OPT_BVH_PREPARE");
        return value && std::string_view(value) == "1";
    }();
    const bool updateInstances = scene.Version() != g.uploadedVersion ||
                                 scene.BlasPoolVersion() != g.uploadedInstanceBlasVersion;
    const bool parallel = parallelPrep && updateInstances && scene.InstanceCount() >= 512u &&
                          scene.GeometryVersion() != g.uploadedGeometryVersion &&
                          pool && pool->WorkerCount() >= 2u && !pool->IsWorkerThread();
    if (parallel && !PrepareWideBvh(scene, WidePolicy(), *pool, prepareInstances))
        return false;
    if (scene.BlasPoolVersion() != g.uploadedBlasVersion)
    {
        if (!upload(g.blasNodes, g.blasNodeCapacity, scene.WideBlasNodes(), "SceneBvh_BlasNodes", compute) ||
            !upload(g.blasTriangles, g.blasTriangleCapacity, scene.BlasTriangles(), "SceneBvh_BlasTriangles", compute))
            return false;
        g.uploadedBlasVersion = scene.BlasPoolVersion();
        ++g.blasUploads;
    }
    if (scene.AlphaUvVersion() != g.uploadedAlphaUvVersion)
    {
        if (!upload(g.alphaUvs, g.alphaUvCapacity, scene.AlphaUvs(), "SceneBvh_AlphaUvs"))
            return false;
        g.uploadedAlphaUvVersion = scene.AlphaUvVersion();
    }
    g.opacity = m_alpha.Texture();
    if (scene.GeometryVersion() != g.uploadedGeometryVersion)
    {
        const auto& nodes = scene.WideTlasNodes(WidePolicy());
        if (!upload(g.tlasNodes, g.tlasCapacity, nodes, "SceneBvh_TlasNodes"))
            return false;
        g.uploadedGeometryVersion = scene.GeometryVersion();
        g.tlasNodeCount = static_cast<uint32_t>(nodes.size());
        g.triangleCount = scene.InstancedTriangleCount();
        ++g.tlasUploads;
    }
    // Reuse the full tree in a stationary scene. A continuously rotating object
    // invalidates the full TLAS every frame, but the filtered one only once.
    if (!stationaryGi || scene.MovingCount() == 0u)
    {
        if (world.stationaryTlas.IsValid())
            device.DestroyBuffer(world.stationaryTlas);
        world.stationaryTlas = {};
        world.stationaryCapacity = 0u;
        world.stationaryVersion = UINT64_MAX;
    }
    else if (scene.StationaryVersion() != world.stationaryVersion)
    {
        const auto nodes = scene.BuildStationaryTlas();
        // On allocation/upload failure GiGpu falls back to the full tree. Other
        // consumers must remain available, and we retry on the next update.
        if (upload(world.stationaryTlas, world.stationaryCapacity, nodes, "SceneBvh_StationaryTlas"))
        {
            world.stationaryVersion = scene.StationaryVersion();
            world.stationaryNodes = static_cast<uint32_t>(nodes.size());
        }
    }
    if (updateInstances)
    {
        if (!parallel)
            prepareInstances(scene.WideInstances());
        if (!upload(g.instances, g.instanceCapacity, m_scratch, "SceneBvh_Instances"))
            return false;
        g.opaqueOnly = allOpaque;
        g.uploadedVersion = scene.Version();
        g.uploadedInstanceBlasVersion = scene.BlasPoolVersion();
        g.uploadedAlphaMotion = scene.AlphaMotionVersion();
        g.instanceCount = scene.InstanceCount();
        ++g.uploads;
    }
    else if (scene.AlphaMotionVersion() != g.uploadedAlphaMotion)
    {
        // Only holes moved: the instances between the first and the last of them.
        // After a missed step the range does not say what moved in it: all.
        const auto& instances = scene.WideInstances();
        const bool next = scene.AlphaMotionVersion() == g.uploadedAlphaMotion + 1u;
        const size_t begin = next ? scene.AlphaMotionBegin() : 0u;
        const size_t end = next ? scene.AlphaMotionEnd() : instances.size();
        m_scratch.assign(instances.begin() + static_cast<std::ptrdiff_t>(begin),
                         instances.begin() + static_cast<std::ptrdiff_t>(end));
        for (auto& instance : m_scratch)
            instance.materialId = materialIndex(instance.materialId);
        if (!m_scratch.empty() &&
            !device.UploadBufferData(g.instances, m_scratch.data(), m_scratch.size() * sizeof(m_scratch[0]),
                                     begin * sizeof(m_scratch[0])))
            return false;
        g.uploadedAlphaMotion = scene.AlphaMotionVersion();
        // A partial upload can disqualify the fast path, never enable it.
        g.opaqueOnly = g.opaqueOnly && std::all_of(m_scratch.begin(), m_scratch.end(), opaque);
        ++g.alphaMotionUploads;
    }
    return !world.skinned || PrepareSkinnedBvh(device, *world.skinned, world.bvh, g.blasUploads);
}

} // namespace engine::renderer::addons::scene_bvh
