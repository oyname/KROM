#include "addons/surface_cache/Bindings.hpp"
#include "SurfaceCacheFeature.hpp"
#include "SurfaceCachePass.hpp"
#include "SurfaceCacheGather.hpp"
#include "addons/lighting/LightingFrameData.hpp"

#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace engine::renderer::addons::surface_cache {

namespace {

constexpr uint32_t kWorldIdleTicks = 300u;   // a world not traced this long loses its GPU data
constexpr const char* kFrameDataName = "surface_cache.frame";

bool AnythingAllocated(const SurfaceCacheGpuResources& res) noexcept
{
    return res.programsReady || res.programsFailed || !res.worlds.empty() || !res.views.empty() ||
           res.primary.IsValid() || res.materials.buffer.IsValid();
}

// Regions the radiance cache should settle again in: old and new bounds of
// every instance that moved, came or went (SceneBvh change list), grown a
// little. More boxes than the GPU takes are merged into one.
// The fourth value of a box's first corner is how far the instance moved this
// frame in metres (the largest shift of a side of its bounds; huge when it
// came or went). The age kernel keeps the more history the smaller that is
// against a cell: a slowly turning mesh or a bobbing pickup leaves the light
// around it almost as it was, a running character does not.
// A box is three float4 (kDirtyBoxFloats): min and that shift, max and 1 if these
// are the bounds the instance has now (0: the ones it left), then the step of
// the bounds' centre this frame and the margin the box was grown by. The final
// gather follows a mover's surface by that step (it has no motion vectors).
void CollectDirtyBoxes(SurfaceCacheWorldState& state)
{
    constexpr size_t kFloats = SurfaceCacheGrid::kDirtyBoxFloats;
    const auto& changes = state.scene->bvh.Scene().Changes();
    if (changes.empty())
        return;
    std::vector<float>& boxes = state.grid.pendingBoxes;
    const auto valid = [](const collision::AABB& box)
    {
        return box.min.x <= box.max.x && box.min.y <= box.max.y && box.min.z <= box.max.z;
    };
    // Once over capacity, reduce in place as boxes arrive. Do not append
    // thousands of moving bounds only to read them back for the same union.
    bool merged = false;
    const auto extend = [&](const float* values)
    {
        boxes[3] = std::max(boxes[3], values[3]);
        for (size_t k = 0u; k < 3u; ++k)
        {
            boxes[k] = std::min(boxes[k], values[k]);
            boxes[4u + k] = std::max(boxes[4u + k], values[4u + k]);
        }
    };
    const auto push = [&](const collision::AABB& box, float shift, bool current, const float step[3])
    {
        if (!valid(box))
            return;
        const float sx = box.max.x - box.min.x;
        const float sy = box.max.y - box.min.y;
        const float sz = box.max.z - box.min.z;
        const float margin = 0.5f + 0.1f * std::max(sx, std::max(sy, sz));
        const float values[kFloats] = { box.min.x - margin, box.min.y - margin, box.min.z - margin, shift,
                                        box.max.x + margin, box.max.y + margin, box.max.z + margin, current ? 1.0f : 0.0f,
                                        step[0], step[1], step[2], margin };
        if (!merged && boxes.size() >= SurfaceCacheGrid::kMaxDirtyBoxes * kFloats)
        {
            for (size_t i = kFloats; i < boxes.size(); i += kFloats)
                extend(boxes.data() + i);
            boxes.resize(kFloats);
            std::fill(boxes.begin() + 7, boxes.end(), 0.f);
            merged = true;
        }
        if (merged)
            extend(values);
        else
            boxes.insert(boxes.end(), values, values + kFloats);
    };
    for (const collision::SceneBvhChange& c : changes)
    {
        float shift = 1e9f;
        float step[3] = { 0.0f, 0.0f, 0.0f };
        // New holes in place: the light around it is new, as if it came.
        const bool moved = valid(c.oldBounds) && valid(c.newBounds) && c.kind != collision::SceneBvhChangeKind::Appearance;
        if (moved)
        {
            shift = std::max({ std::fabs(c.newBounds.min.x - c.oldBounds.min.x), std::fabs(c.newBounds.min.y - c.oldBounds.min.y),
                               std::fabs(c.newBounds.min.z - c.oldBounds.min.z), std::fabs(c.newBounds.max.x - c.oldBounds.max.x),
                               std::fabs(c.newBounds.max.y - c.oldBounds.max.y), std::fabs(c.newBounds.max.z - c.oldBounds.max.z) });
            step[0] = 0.5f * ((c.newBounds.min.x + c.newBounds.max.x) - (c.oldBounds.min.x + c.oldBounds.max.x));
            step[1] = 0.5f * ((c.newBounds.min.y + c.newBounds.max.y) - (c.oldBounds.min.y + c.oldBounds.max.y));
            step[2] = 0.5f * ((c.newBounds.min.z + c.newBounds.max.z) - (c.oldBounds.min.z + c.oldBounds.max.z));
        }
        push(c.oldBounds, shift, false, step);
        push(c.newBounds, shift, moved, step);
    }
}

class SurfaceCacheExtractionStep final : public ISceneExtractionStep
{
public:
    explicit SurfaceCacheExtractionStep(std::shared_ptr<SurfaceCacheGpuResources> resources)
        : m_resources(std::move(resources)) {}

    std::string_view GetName() const noexcept override { return "surface_cache.extract"; }

    void Extract(const SceneExtractionContext& ctx) const override
    {
        auto& frame = ctx.GetOrCreateFrameData<SurfaceCacheFrameData>(kFrameDataName);
        frame = SurfaceCacheFrameData{};
        SurfaceCacheGpuResources* res = m_resources.get();
        if (!res || !res->device)
            return;
        IDevice& device = *res->device;
        if (!res->settings.enabled || !res->supported)
        {
            // Off: give everything back, so an unused feature costs nothing.
            if (AnythingAllocated(*res))
            {
                ReleaseSurfaceCacheGpu(device, *res);
                res->programsFailed = false;
                Debug::Log("SurfaceCacheFeature.cpp: surface cache off, GPU data released");
            }
            return;
        }
        // Main scene and game views only (they allow the depth prepass);
        // previews, captures and probe bakes have their own worlds.
        if (!ctx.view || !ctx.view->enableDepthPrepass || !ctx.assetRegistry)
            return;
        if (!EnsureSurfaceCachePrograms(device, *res))
            return;

        const auto* frameBvh = ctx.extractionView.GetFrameData<scene_bvh::SceneBvhFrameData>();
        if (!frameBvh || !frameBvh->world)
            return;
        const auto& shared = frameBvh->world;
        const SurfaceCacheGpuResources::ViewKey key{ &ctx.world, ctx.view->sceneOutputRT.value };
        auto& viewSlot = res->views[key];
        if (!viewSlot)
            viewSlot = std::make_shared<SurfaceCacheViewState>();
        auto& slot = res->worlds[key];
        if (!slot || slot->scene != shared)
        {
            if (slot)
                ReleaseSurfaceCacheGrid(device, slot->grid);
            slot = std::make_shared<SurfaceCacheWorldState>();
            slot->scene = shared;
            viewSlot->historyValid = false;
        }
        else if (shared->updates > slot->collectedUpdate + 1u ||
                 slot->movingReceiversOnly != res->settings.movingReceiversOnly)
        {
            // A hidden output missed scene changes or the GI visibility policy changed.
            slot->resetRequested = true;
            slot->reuse = {};
            viewSlot->historyValid = false;
        }
        slot->movingReceiversOnly = res->settings.movingReceiversOnly;
        slot->idleExtractions = 0u;
        if (slot->collectedUpdate != shared->updates)
        {
            CollectDirtyBoxes(*slot);
            slot->collectedUpdate = shared->updates;
        }
        // GPU indices remain stable when GI is disabled but another user keeps tracing.
        const auto& ids = res->sceneBvh->MaterialIds();
        auto& entries = res->materials.entries;
        while (entries.size() < ids.size())
            entries.push_back(SurfaceCacheMaterialTable::Entry{ids[entries.size()]});
        frame.world = slot;
        viewSlot->idleExtractions = 0u;
        frame.view = viewSlot;

        res->lastInstances = slot->scene->gpu.instanceCount;
        res->lastTriangles = slot->scene->gpu.triangleCount;
        res->lastPendingBlas = slot->scene->bvh.PendingBlasBuilds();
        res->lastVersion = slot->scene->bvh.Scene().Version();
        res->lastUploads = slot->scene->gpu.uploads;
    }

private:
    std::shared_ptr<SurfaceCacheGpuResources> m_resources;
};

// featureParams[8] (pbr_gi.hlsl): the PBR shaders take the GI texture only
// when this view's cache exists and the resolve for shading runs.
class SurfaceCacheFrameConstantsContributor final : public IFrameConstantsContributor
{
public:
    explicit SurfaceCacheFrameConstantsContributor(std::shared_ptr<SurfaceCacheGpuResources> resources)
        : m_resources(std::move(resources)) {}

    std::string_view GetName() const noexcept override { return "krom-surface-cache-constants"; }

    void Contribute(const FrameConstantsContributionContext& ctx, FrameConstants& fc) const override
    {
        SurfaceCacheFrameParams params{};
        const SurfaceCacheGpuResources* res = m_resources.get();
        if (res && res->settings.enabled && res->supported && ctx.view.enableDepthPrepass)
        {
            const SurfaceCacheSettings& s = res->settings;
            // The shaded debug views also show where GI is not applied (switched off: blue).
            if (IsShadedDebugView(s.debugView))
                params.debugView = static_cast<uint32_t>(s.debugView) -
                                   static_cast<uint32_t>(SurfaceCacheDebugView::ShadedIrradiance) + 1u;
            const auto* frame = ctx.GetFrameData<SurfaceCacheFrameData>();
            // The view of this frame for the final gather (next frame's "last view").
            if (frame && frame->view)
            {
                SurfaceCacheViewState::View& view = frame->view->current;
                std::memcpy(view.viewProj, fc.viewProjMatrix, sizeof(view.viewProj));
                std::memcpy(view.invViewProj, fc.invViewProjMatrix, sizeof(view.invViewProj));
                std::memcpy(view.camera, fc.cameraPosition, sizeof(view.camera));
                const math::Vec3 forward = ctx.view.cameraForward.Normalized();
                view.forward[0] = forward.x;
                view.forward[1] = forward.y;
                view.forward[2] = forward.z;
                view.forward[3] = 0.0f;
                // The raster projection in fc includes the per-frame TAA offset.
                // Compare the original camera, including roll and lens changes.
                auto& camera = frame->view->camera;
                std::copy_n(ctx.view.view.Data(), 12u, camera.orientation.begin());
                std::copy_n(ctx.view.projection.Data(), 16u, camera.projection.begin());
                std::copy_n(fc.ambientColor, 4u, camera.ambient.begin());
                camera.layers = ctx.view.visibilityLayerMask;
                camera.shadows = ctx.view.enableShadows;
                camera.lodError = ctx.view.meshLodErrorPixels;
                frame->view->currentKnown = true;
            }
            if (s.apply && res->programsReady && frame && frame->world && frame->world->grid.ready)
            {
                params.flags = kSurfaceCacheShadeFlagEnabled;
                params.strength = std::clamp(s.strength, 0.0f, 4.0f);
                params.depthTolerance = std::clamp(s.depthTolerance, 0.001f, 1.0f);
            }
            // Far shadows: the first directional light with shadows (the far shadow
            // pass reads its direction from PerFrame lights[], hence at most 7).
            if (s.farShadows && res->programsReady && res->farShadowPipelines[0].IsValid() && frame && frame->world &&
                frame->world->scene->gpu.tlasNodeCount > 0u)
            {
                const auto* lighting = ctx.GetFrameData<engine::addons::lighting::LightingFrameData>();
                const int light = lighting ? SelectFarShadowLight(lighting->lights) : -1;
                if (light >= 0)
                    params.flags |= kSurfaceCacheShadeFlagFarShadow |
                                    (static_cast<uint32_t>(light) << kSurfaceCacheShadeFarLightShift);
            }
        }
        WriteFrameParameterBlock(fc, kSurfaceCacheFrameParameterBlock, params);
    }

private:
    std::shared_ptr<SurfaceCacheGpuResources> m_resources;
};

class SurfaceCacheFeature final : public IEngineFeature
{
public:
    explicit SurfaceCacheFeature(std::shared_ptr<scene_bvh::SceneBvhResources> scene)
        : m_resources(std::make_shared<SurfaceCacheGpuResources>())
        , m_extraction(std::make_shared<SurfaceCacheExtractionStep>(m_resources))
        , m_compute(std::make_shared<SurfaceCacheComputePass>(m_resources))
        , m_overlay(std::make_shared<SurfaceCacheOverlayPass>(m_resources))
        , m_constants(std::make_shared<SurfaceCacheFrameConstantsContributor>(m_resources))
    {
        // Preserve the standalone factory for hosts without a registered BVH feature.
        if (!scene)
        {
            scene = std::make_shared<scene_bvh::SceneBvhResources>();
            m_privateScene = scene_bvh::CreateSceneBvhFeature(scene);
        }
        m_resources->sceneBvh = std::move(scene);
    }

    std::string_view GetName() const noexcept override { return "krom-surface-cache"; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("krom-surface-cache"); }
    std::vector<FeatureID> GetDependencies() const noexcept override
    {
        if (m_privateScene)
            return {};
        return { FeatureID::FromString("krom-scene-bvh") };
    }

    void Register(FeatureRegistrationContext& context) override
    {
        using namespace engine::renderer;
        context.RegisterSceneBinding({DescriptorType::ShaderResource, bindings::surface_cache::kIrradianceTexture, 2u});

        if (m_privateScene)
            m_privateScene->Register(context);
        context.RegisterSceneExtractionStep(m_extraction);
        context.RegisterPassContributor(m_compute);
        context.RegisterPassContributor(m_overlay);
        if (context.RegisterFrameParameterBlock(kSurfaceCacheFrameParameterBlock))
            context.RegisterFrameConstantsContributor(m_constants);
        else
            Debug::LogError("SurfaceCacheFeature.cpp: featureParams[8] taken, GI cannot reach the PBR shaders");
    }

    bool Initialize(const FeatureInitializationContext& context) override
    {
        if (m_privateScene && !m_privateScene->Initialize(context))
            return false;
        m_resources->sceneBvh->RegisterUser(scene_bvh::User::Gi, [weak = std::weak_ptr(m_resources)] {
            const auto res = weak.lock();
            return res && res->settings.enabled && res->supported && !res->programsFailed;
        });
        m_resources->sceneBvh->RegisterUser(scene_bvh::User::StationaryGi, [weak = std::weak_ptr(m_resources)] {
            const auto res = weak.lock();
            return res && res->settings.enabled && res->supported && !res->programsFailed && res->settings.movingReceiversOnly;
        });
        m_resources->device = &context.device;
        const ComputeRuntimeDesc compute = context.device.GetComputeRuntime();
        m_resources->supported = compute.computePipelinesSupported && compute.computeDispatchSupported;
        if (!m_resources->supported)
            Debug::LogWarning("SurfaceCacheFeature.cpp: backend without compute, surface cache not available");
        return true;
    }

    void Shutdown(const FeatureShutdownContext& context) override
    {
        m_resources->sceneBvh->UnregisterUser(scene_bvh::User::StationaryGi);
        m_resources->sceneBvh->UnregisterUser(scene_bvh::User::Gi);
        if (m_privateScene)
            m_privateScene->Shutdown(context);
        if (m_resources && m_resources->device)
            ReleaseSurfaceCacheGpu(*m_resources->device, *m_resources);
        if (m_resources)
            m_resources->device = nullptr;
    }

    [[nodiscard]] std::shared_ptr<SurfaceCacheGpuResources> GetResources() const noexcept { return m_resources; }

private:
    std::unique_ptr<IEngineFeature> m_privateScene;
    std::shared_ptr<SurfaceCacheGpuResources>  m_resources;
    std::shared_ptr<SurfaceCacheExtractionStep> m_extraction;
    std::shared_ptr<SurfaceCacheComputePass>    m_compute;
    std::shared_ptr<SurfaceCacheOverlayPass>    m_overlay;
    std::shared_ptr<SurfaceCacheFrameConstantsContributor> m_constants;
};

const char* KindName(SurfaceCacheRayKind kind) noexcept
{
    switch (kind)
    {
    case SurfaceCacheRayKind::Primary:   return "primary";
    case SurfaceCacheRayKind::Diffuse:   return "diffuse";
    case SurfaceCacheRayKind::Occlusion: return "occlusion";
    default:                             return "validate";
    }
}

// Timings of the radiance cache passes and how fast it settled after the reset
// at the start of the run.
void FinishCacheBench(SurfaceCacheGpuResources& res)
{
    SurfaceCacheBench& bench = res.bench;
    double ms[SurfaceCacheBench::kCachePassCount] = {};
    double totalMs = 0.0;
    for (size_t i = 0u; i < SurfaceCacheBench::kCachePassCount; ++i)
    {
        ms[i] = bench.cacheSamples[i] > 0u ? bench.cacheSumMs[i] / bench.cacheSamples[i] : 0.0;
        totalMs += ms[i];
    }
    const SurfaceCacheCounters counters = SurfaceCacheLastCounters(res);
    bench.resultApplyMs = ms[3];
    bench.resultOpaqueMs = bench.opaqueSamples > 0u ? bench.opaqueSumMs / bench.opaqueSamples : 0.0;
    // Noise floor: median change over the second half of the run (the cells keep
    // changing a little with every frame's new rays). Settled: first readback
    // frame from which the change stays below 1.5 x that floor.
    std::vector<float> late;
    for (size_t i = bench.cacheTimeline.size() / 2u; i < bench.cacheTimeline.size(); ++i)
        late.push_back(bench.cacheTimeline[i].change);
    float floor = 0.0f;
    if (!late.empty())
    {
        std::nth_element(late.begin(), late.begin() + late.size() / 2u, late.end());
        floor = late[late.size() / 2u];
    }
    int settled = -1;
    for (const SurfaceCacheBench::CacheSample& sample : bench.cacheTimeline)
    {
        if (sample.change < 1.5f * floor)
        {
            if (settled < 0)
                settled = static_cast<int>(sample.frame);
        }
        else
            settled = -1;
    }
    const SurfaceCacheSettings& s = res.settings;
    char line[900];
    std::snprintf(line, sizeof(line),
        "SurfaceCacheFeature.cpp: GI cache bench backend=%s scene=%s budget=%u rayLength=%.0fm register=%.3fms "
        "trace=%.3fms resolve=%.3fms apply=%.3fms total=%.3fms opaque=%.3fms shade=%s history=%u active=%u fromHits=%u occupied=%u rays=%u sunCsm=%u sunRays=%u full=%u change=%.2f%% meanL=%.4f "
        "noiseFloor=%.2f%% settled=%d (cache frame from which the change stays below 1.5 x the noise floor)",
        bench.backend.c_str(), bench.label.c_str(), s.rayBudget, s.rayLength, ms[0], ms[1], ms[2], ms[3], totalMs,
        bench.resultOpaqueMs, s.apply ? "gi" : "probe/ibl", s.maxSamples,
        counters.active, counters.fromHits, counters.occupied, counters.rays, counters.sunFromCascades, counters.sunRays, counters.full,
        100.0f * counters.change, counters.meanRadiance, 100.0f * floor, settled);
    bench.results.emplace_back(line);
    Debug::Log("%s", line);
    std::string timeline = "SurfaceCacheFeature.cpp: GI cache timeline (frame:change%) ";
    for (const SurfaceCacheBench::CacheSample& sample : bench.cacheTimeline)
    {
        char entry[48];
        std::snprintf(entry, sizeof(entry), "%u:%.2f ", sample.frame, 100.0f * sample.change);
        timeline += entry;
    }
    Debug::Log("%s", timeline.c_str());
}

// stats: the counters of SurfaceCacheGpuResources::stats. Secondary rays start
// only where the primary ray of the same resolution hit, so their ray count is
// the average number of hits of that primary pass.
void FinishBench(SurfaceCacheGpuResources& res, const uint32_t* stats)
{
    SurfaceCacheBench& bench = res.bench;
    bench.results.clear();
    const auto average = [&](size_t slot) -> double
    {
        const uint32_t dispatches = stats[3u + 2u * slot];
        return dispatches > 0u ? static_cast<double>(stats[2u + 2u * slot]) / dispatches : 0.0;
    };
    for (size_t i = 0u; i < bench.passes.size(); ++i)
    {
        const SurfaceCacheBenchPass& p = bench.passes[i];
        const double ms = bench.samples[i] > 0u ? bench.sumMs[i] / bench.samples[i] : 0.0;
        double rays = static_cast<double>(p.width) * p.height;
        if (p.kind != SurfaceCacheRayKind::Primary)
            for (size_t k = 0u; k < bench.passes.size(); ++k)
                if (bench.passes[k].kind == SurfaceCacheRayKind::Primary &&
                    bench.passes[k].width == p.width && bench.passes[k].height == p.height)
                    rays = average(k);
        const double hits = average(i);
        char tMax[16];
        if (p.tMax > 0.0f)
            std::snprintf(tMax, sizeof(tMax), "%.0fm", p.tMax);
        else
            std::snprintf(tMax, sizeof(tMax), "inf");
        char line[640];
        std::snprintf(line, sizeof(line),
            "SurfaceCacheFeature.cpp: GI bench backend=%s scene=%s res=%ux%u kind=%s tMax=%s rays/frame=%.0f "
            "hit=%.1f%% ms=%.3f rays/ms=%.0f instances=%u triangles=%llu maxStack=%u overflows=%u samples=%u",
            bench.backend.c_str(), bench.label.c_str(), p.width, p.height, KindName(p.kind), tMax, rays,
            rays > 0.0 ? 100.0 * hits / rays : 0.0, ms, ms > 0.0 ? rays / ms : 0.0, bench.instances,
            static_cast<unsigned long long>(bench.triangles), stats[0], stats[1], bench.samples[i]);
        bench.results.emplace_back(line);
        Debug::Log("%s", line);
    }
    FinishCacheBench(res);
    bench.state = SurfaceCacheBench::State::Idle;
}

void FinishValidation(SurfaceCacheGpuResources& res)
{
    SurfaceCacheValidation& v = res.validation;
    v.state = SurfaceCacheValidation::State::Idle;
    const std::shared_ptr<SurfaceCacheWorldState> world = v.world.lock();
    if (!world || !v.Matches(world->scene->bvh.Scene()))
    {
        v.result = "SurfaceCacheFeature.cpp: GPU/CPU check skipped, the scene changed meanwhile - run it again";
        Debug::LogWarning("%s", v.result.c_str());
        return;
    }
    const void* mapped = res.device->MapBuffer(res.readback[1]);
    if (!mapped)
    {
        v.result = "SurfaceCacheFeature.cpp: GPU/CPU check failed, readback not mappable";
        Debug::LogError("%s", v.result.c_str());
        return;
    }
    std::vector<uint32_t> words(SurfaceCacheValidation::kRays * SurfaceCacheValidation::kWordsPerRay);
    std::memcpy(words.data(), mapped, words.size() * sizeof(uint32_t));
    res.device->UnmapBuffer(res.readback[1]);

    const auto asFloat = [](uint32_t u) { float f; std::memcpy(&f, &u, sizeof(f)); return f; };
    collision::BvhAlphaContext alpha = res.sceneBvh->Alpha().CpuLayers();
    alpha.uvs = world->scene->bvh.Scene().AlphaUvs().data();
    const collision::SceneBvh& scene = world->scene->bvh.Scene();
    const std::vector<collision::GpuBvhInstance> traced = std::move(v.instances);
    v.instances.clear();
    uint32_t hits = 0u, mismatches = 0u, gpuOverflows = 0u;
    float maxDiff = 0.0f;
    for (uint32_t i = 0u; i < SurfaceCacheValidation::kRays; ++i)
    {
        const uint32_t* w = words.data() + i * SurfaceCacheValidation::kWordsPerRay;
        const math::Vec3 origin{ asFloat(w[0]), asFloat(w[1]), asFloat(w[2]) };
        const math::Vec3 dir{ asFloat(w[3]), asFloat(w[4]), asFloat(w[5]) };
        const bool gpuHit = w[6] != 0xFFFFFFFFu;
        gpuOverflows += w[11];
        collision::SceneRayHit cpu{};
        bool cpuHit = false;
        if (traced.empty())
            cpuHit = scene.TraceClosest(origin, dir, 0.0f, 1e30f, cpu, nullptr, &alpha);
        else
        {
            // Holes have moved since: with the instances of the traced frame.
            collision::WideBvhHit hit{};
            cpuHit = collision::WideBvhTraceClosest(scene.WideTlasNodes().data(), static_cast<uint32_t>(scene.WideTlasNodes().size()),
                scene.WideBlasNodes().data(), scene.BlasTriangles().data(), traced.data(), origin, dir, 0.0f, 1e30f, hit,
                nullptr, &alpha);
            cpu.distance = hit.t;
            cpu.entity = cpuHit ? traced[hit.instance].entity : 0u;
        }
        hits += gpuHit ? 1u : 0u;
        if (gpuHit != cpuHit)
        {
            ++mismatches;
            continue;
        }
        if (!gpuHit)
            continue;
        const float gpuT = asFloat(w[6]);
        const float diff = std::fabs(gpuT - cpu.distance);
        maxDiff = std::max(maxDiff, diff);
        const bool sameSurface = w[9] == cpu.entity || diff < 1e-4f;
        if (diff > 1e-3f * std::max(1.0f, cpu.distance) || !sameSurface)
            ++mismatches;
    }
    char line[256];
    std::snprintf(line, sizeof(line),
        "SurfaceCacheFeature.cpp: GPU/CPU check: %u rays, %u hits, %u mismatches, max |dt| %.6f, GPU stack overflows %u",
        SurfaceCacheValidation::kRays, hits, mismatches, maxDiff, gpuOverflows);
    v.result = line;
    if (mismatches == 0u)
        Debug::Log("%s", line);
    else
        Debug::LogWarning("%s", line);
}

} // namespace

std::unique_ptr<IEngineFeature> CreateSurfaceCacheFeature(std::shared_ptr<SurfaceCacheGpuResources>* outResources,
    std::shared_ptr<scene_bvh::SceneBvhResources> scene)
{
    auto feature = std::make_unique<SurfaceCacheFeature>(std::move(scene));
    if (outResources)
        *outResources = feature->GetResources();
    return feature;
}

void StartSurfaceCacheBench(SurfaceCacheGpuResources& res, std::string backend, std::string label)
{
    SurfaceCacheBench& bench = res.bench;
    bench = SurfaceCacheBench{};
    bench.state = SurfaceCacheBench::State::Warmup;
    bench.passes = MakeBenchPasses();
    bench.sumMs.assign(bench.passes.size(), 0.0);
    bench.samples.assign(bench.passes.size(), 0u);
    bench.backend = std::move(backend);
    bench.label = std::move(label);
    // The cache starts empty, so the run also shows how fast it settles.
    RequestSurfaceCacheReset(res);
    res.statsReadbackPending = false;
    res.statsCopied = false;
    if (res.device && res.stats.IsValid())
    {
        const std::array<uint32_t, SurfaceCacheGpuResources::kStatsWords> zeros{};
        if (!res.device->UploadBufferData(res.stats, zeros.data(), sizeof(zeros)))
        {
            bench.state = SurfaceCacheBench::State::Idle;
            Debug::LogError("SurfaceCacheFeature.cpp: GI bench could not reset the counters");
            return;
        }
    }
    Debug::Log("SurfaceCacheFeature.cpp: GI bench started (%u passes, %u warm-up + %u frames)",
               static_cast<uint32_t>(bench.passes.size()), SurfaceCacheBench::kWarmupFrames, SurfaceCacheBench::kFrames);
}

bool SurfaceCacheGpuResources::RegisterGather(std::string id, std::shared_ptr<ISurfaceCacheGather> provider,
                                              bool asDefault)
{
    if (id.empty() || id == "screen_probes" || !provider)
        return false;
    for (const auto& entry : m_gathers)
        if (entry.second == provider)
            return false;
    if ((asDefault && !m_defaultId.empty()) || !m_gathers.emplace(id, std::move(provider)).second)
        return false;
    if (asDefault)
        m_defaultId = std::move(id);
    ResolveGather();
    return true;
}

std::vector<std::string> SurfaceCacheGpuResources::GatherIds() const
{
    std::vector<std::string> ids{"screen_probes"};
    for (const auto& entry : m_gathers)
        ids.push_back(entry.first);
    std::sort(ids.begin() + 1, ids.end());
    return ids;
}

void SurfaceCacheGpuResources::RequestGather(const std::string& id)
{
    if (m_requestedId == id)
        return;
    m_requestedId = id;
    ResolveGather();
}

void SurfaceCacheGpuResources::ResolveGather()
{
    auto it = m_gathers.find(m_requestedId);
    const bool missing = it == m_gathers.end() && m_requestedId != "screen_probes";
    m_missingGatherWarning = missing && !m_requestedId.empty();
    if (missing)
        it = m_gathers.find(m_defaultId);
    const auto next = it == m_gathers.end() ? nullptr : it->second;
    if (next != m_selectedGather)
    {
        if (m_selectedGather)
            m_selectedGather->SetEnabled(false);
        ++m_gatherRevision;
        m_selectedGather = next;
        m_selectedId = next ? it->first : "screen_probes";
        RequestSurfaceCacheReset(*this);
    }
}

void SurfaceCacheGpuResources::ResetGatherHistory()
{
    if (m_selectedGather)
        m_selectedGather->ResetHistory();
}

void SurfaceCacheGpuResources::TickGather()
{
    if (m_selectedGather)
        m_selectedGather->SetEnabled(settings.enabled && settings.apply && supported);
    if (!settings.enabled || !m_missingGatherWarning)
        return;
    m_missingGatherWarning = false;
    Debug::LogWarning("GI provider '%s' unavailable, using '%s'", m_requestedId.c_str(), m_selectedId.c_str());
}

bool SurfaceCacheGpuResources::UnregisterGather(const std::string& id, const ISurfaceCacheGather& owner)
{
    const auto it = m_gathers.find(id);
    if (it == m_gathers.end() || it->second.get() != &owner)
        return false;
    if (id == m_defaultId)
        m_defaultId.clear();
    m_gathers.erase(it);
    ResolveGather();
    return true;
}

void RequestSurfaceCacheReset(SurfaceCacheGpuResources& res)
{
    res.ResetGatherHistory();
    // A hidden output consumes its own reset when it renders again.
    for (auto& [key, state] : res.worlds)
        if (state)
        {
            state->resetRequested = true;
            state->reuse = {};
        }
    // The final gather keeps the old light in its own history as well.
    for (auto& [key, view] : res.views)
        if (view)
            view->historyValid = false;
}

SurfaceCacheCounters SurfaceCacheLastCounters(const SurfaceCacheGpuResources& res) noexcept
{
    SurfaceCacheCounters best{};
    for (const auto& [world, state] : res.worlds)
        if (state && state->grid.ready && state->grid.lastCounters.occupied >= best.occupied)
            best = state->grid.lastCounters;
    return best;
}

void RequestSurfaceCacheValidation(SurfaceCacheGpuResources& res)
{
    if (res.validation.state == SurfaceCacheValidation::State::Idle)
    {
        res.validation.state = SurfaceCacheValidation::State::Requested;
        res.validation.result.clear();
    }
}

bool SurfaceCacheWantsGpuTimings(const SurfaceCacheGpuResources& res) noexcept
{
    return res.bench.state == SurfaceCacheBench::State::Warmup || res.bench.state == SurfaceCacheBench::State::Measuring;
}

bool SurfaceCacheBenchRunning(const SurfaceCacheGpuResources& res) noexcept
{
    return res.bench.state != SurfaceCacheBench::State::Idle;
}

void TickSurfaceCache(SurfaceCacheGpuResources& res, const GpuPassTimingReport& report)
{
    ++res.frameCounter;
    res.TickGather();

    // Release grids of outputs that have been idle for a while (e.g. ended Play).
    if (res.device)
        for (auto it = res.worlds.begin(); it != res.worlds.end();)
        {
            if (it->second && ++it->second->idleExtractions > kWorldIdleTicks)
            {
                ReleaseSurfaceCacheGrid(*res.device, it->second->grid);
                it = res.worlds.erase(it);
            }
            else
                ++it;
        }
    // The same for the final gather state of views that are gone (a resized
    // view keeps its key and gets new targets).
    if (res.device)
        for (auto it = res.views.begin(); it != res.views.end();)
        {
            if (it->second && ++it->second->idleExtractions > kWorldIdleTicks)
            {
                ReleaseSurfaceCacheView(*res.device, *it->second);
                it = res.views.erase(it);
            }
            else
                ++it;
        }

    // Counters of the radiance caches (copied every few frames by the resolve step).
    if (res.device)
        for (auto& [world, state] : res.worlds)
        {
            if (!state || !state->grid.readbackPending)
                continue;
            SurfaceCacheGrid& g = state->grid;
            if (g.readbackWait > 0u)
                --g.readbackWait;
            if (g.readbackWait > 0u)
                continue;
            if (const void* mapped = res.device->MapBuffer(g.readback))
            {
                uint32_t words[SurfaceCacheGrid::kCounterWords] = {};
                std::memcpy(words, mapped, sizeof(words));
                res.device->UnmapBuffer(g.readback);
                SurfaceCacheCounters& c = g.lastCounters;
                c.active = words[0];
                c.created = words[1];
                c.full = words[2];
                c.rays = words[3];
                c.occupied = words[4];
                c.evicted = words[5];
                c.resolved = words[7];
                c.change = words[7] > 0u ? static_cast<float>(words[6]) / (1000.0f * static_cast<float>(words[7])) : 0.0f;
                c.sunFromCascades = words[9];
                c.sunRays = words[10];
                c.sunLit = words[9] + words[10] > 0u
                    ? static_cast<float>(words[11]) / (1000.0f * static_cast<float>(words[9] + words[10])) : 0.0f;
                c.meanRadiance = words[7] > 0u ? static_cast<float>(words[8]) / (1000.0f * static_cast<float>(words[7])) : 0.0f;
                c.fromHits = words[13];
                c.chainBreaks = words[14];
                g.lastCountersFrame = g.readbackFrameOfCopy;
                if ((res.bench.state == SurfaceCacheBench::State::Warmup ||
                     res.bench.state == SurfaceCacheBench::State::Measuring) && res.bench.cacheTimeline.size() < 256u)
                    res.bench.cacheTimeline.push_back({ g.lastCountersFrame, c.change, c.active, c.occupied });
            }
            g.readbackPending = false;
        }

    SurfaceCacheBench& bench = res.bench;
    if (!res.settings.enabled && bench.state != SurfaceCacheBench::State::Idle)
    {
        Debug::LogWarning("SurfaceCacheFeature.cpp: GI bench aborted, surface cache was switched off");
        bench.state = SurfaceCacheBench::State::Idle;
    }
    switch (bench.state)
    {
    case SurfaceCacheBench::State::Warmup:
        if (++bench.frame >= SurfaceCacheBench::kWarmupFrames)
        {
            bench.state = SurfaceCacheBench::State::Measuring;
            bench.frame = 0u;
        }
        break;
    case SurfaceCacheBench::State::Measuring:
        for (size_t i = 0u; i < bench.passes.size(); ++i)
            for (const GpuPassTiming& timing : report.passes)
                if (timing.name == bench.passes[i].name && timing.ms > 0.0f)
                {
                    bench.sumMs[i] += timing.ms;
                    ++bench.samples[i];
                    break;
                }
        for (size_t i = 0u; i < SurfaceCacheBench::kCachePassCount; ++i)
            for (const GpuPassTiming& timing : report.passes)
                if (timing.name == SurfaceCacheBench::kCachePassNames[i] && timing.ms > 0.0f)
                {
                    bench.cacheSumMs[i] += timing.ms;
                    ++bench.cacheSamples[i];
                    break;
                }
        for (const GpuPassTiming& timing : report.passes)
            if (timing.name == "MainOpaquePass" && timing.ms > 0.0f)
            {
                bench.opaqueSumMs += timing.ms;
                ++bench.opaqueSamples;
                break;
            }
        bench.instances = res.lastInstances;
        bench.triangles = res.lastTriangles;
        if (++bench.frame >= SurfaceCacheBench::kFrames)
        {
            bench.state = SurfaceCacheBench::State::Readback;
            res.statsReadbackPending = true;
            res.statsCopied = false;
            if (!report.supported)
                Debug::LogWarning("SurfaceCacheFeature.cpp: backend has no GPU timestamps, bench times are 0");
        }
        break;
    case SurfaceCacheBench::State::Readback:
        if (res.statsCopied)
        {
            if (res.statsReadbackWait > 0u)
                --res.statsReadbackWait;
            if (res.statsReadbackWait == 0u)
            {
                std::array<uint32_t, SurfaceCacheGpuResources::kStatsWords> stats{};
                if (const void* mapped = res.device ? res.device->MapBuffer(res.readback[0]) : nullptr)
                {
                    std::memcpy(stats.data(), mapped, sizeof(stats));
                    res.device->UnmapBuffer(res.readback[0]);
                }
                res.lastMaxStack = stats[0];
                res.lastOverflows = stats[1];
                res.statsReadbackPending = false;
                res.statsCopied = false;
                FinishBench(res, stats.data());
            }
        }
        break;
    default:
        break;
    }

    SurfaceCacheValidation& v = res.validation;
    if (v.state == SurfaceCacheValidation::State::Dispatched)
    {
        if (v.waitFrames > 0u)
            --v.waitFrames;
        if (v.waitFrames == 0u && res.device)
            FinishValidation(res);
    }
}

} // namespace engine::renderer::addons::surface_cache
