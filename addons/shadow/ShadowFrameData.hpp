#pragma once
// =============================================================================
// KROM Engine - addons/shadow/ShadowFrameData.hpp
// Per-Frame Shadow-Laufzeitdaten mit gemeinsamem Request/View-Vertrag.
// requests enthält alle shadow-casting Lichter; currentRenderPath führt sie
// in den Atlas-Renderer (Multi-Light, Multi-View, CSM).
// Directional Lights erzeugen bei cascadeCount > 1 mehrere Views (CSM).
// =============================================================================
#include "addons/shadow/ShadowMaskChannels.hpp"
#include "addons/shadow/ShadowTypes.hpp"
#include "renderer/RendererTypes.hpp"
#include <cstddef>
#include <vector>

namespace engine::addons::shadow {

struct CurrentRenderPathShadowPlan
{
    std::vector<size_t> requestIndices;
    std::vector<uint32_t> visibleLightIndices;
    size_t primaryRequestIndex = static_cast<size_t>(-1);
    uint32_t primaryVisibleLightIndex = UINT32_MAX;

    void Reset() noexcept
    {
        requestIndices.clear();
        visibleLightIndices.clear();
        primaryRequestIndex = static_cast<size_t>(-1);
        primaryVisibleLightIndex = UINT32_MAX;
    }
};

struct ShadowFrameData
{
    struct GpuFrameResources
    {
        BufferHandle lightBuffer = BufferHandle::Invalid();
        BufferHandle viewBuffer = BufferHandle::Invalid();
        uint32_t lightCount = 0u;
        uint32_t viewCount = 0u;
        uint32_t lightCapacity = 0u;
        uint32_t viewCapacity = 0u;
        // Ray-traced point/spot lights this frame and the scene BVH they trace
        // (TLAS nodes, BLAS nodes, BLAS triangles, instances). The Forward+
        // passes bind them at engine::renderer::bindings::scene_bvh::kFirstBuffer.. (t24..t27).
        uint32_t rayLightCount = 0u;
        // With its alpha test: engine::renderer::bindings::scene_bvh::kOpacityTexture, engine::renderer::bindings::scene_bvh::kAlphaBuffer.
        TextureHandle sceneBvhOpacity{};
        BufferHandle sceneBvhAlphaUvs{};
        BufferHandle sceneBvh[4] = { BufferHandle::Invalid(), BufferHandle::Invalid(),
                                     BufferHandle::Invalid(), BufferHandle::Invalid() };
    };

    std::vector<ShadowRequest> requests;
    std::vector<uint32_t> shadowedLightIndices;
    CurrentRenderPathShadowPlan currentRenderPath;
    GpuFrameResources gpu;
    uint32_t culledReceiverCount = 0u;
    uint32_t culledBudgetCount = 0u;
    // Every drawn shadow light has a shadow mask channel. If not (too many
    // overlapping lights for the four channels), the mask holds the lights with
    // a channel and the opaque pass filters/traces the others itself.
    bool maskChannelsComplete = true;
    // Soft ray-traced lights per mask channel (DescribeSoftShadowLights).
    ShadowMaskChannelKeys maskChannelKeys{};
    // What the shadow mask pass and the opaque pass do in this view, decided
    // once before both (ShadowFeature.cpp). Inactive: the opaque pass filters
    // and traces every light itself.
    // A partial mask is used only if it holds every ray-traced light and there
    // is one: the opaque shader then needs no tracing code, which gained 0.05 to
    // 0.6 ms (GTX 1660, 1240x700, 5 to 12 lights). With shadow maps only, or with
    // tracing left in the opaque pass, it needs both the mask and all of its code
    // and lost 0.1 to 0.6 ms in every scene measured. A second mask target for
    // eight lights would not help either: a mask that holds all lights of a place
    // was no faster than no mask (-0.06 to +0.02 ms).
    struct MaskPlan
    {
        [[nodiscard]] bool Worthwhile() const noexcept { return !partial || (maskedRay && !unmaskedRay); }

        bool active = false;
        bool partial = false;        // some drawn lights have no channel
        bool maskedRay = false;      // a light with a channel is ray-traced
        bool unmaskedRay = false;    // one without is
        bool unmaskedPcss = false;   // one without uses PCSS
        bool maskedSoftRay = false;  // a ray-traced light with a channel has a size
        bool denoise = false;        // the mask pass traces one ray per pixel, the denoiser follows
        uint64_t frame = 0u;
    };
    MaskPlan mask;

    void Reset() noexcept
    {
        requests.clear();
        shadowedLightIndices.clear();
        currentRenderPath.Reset();
        gpu.lightBuffer = BufferHandle::Invalid();
        gpu.viewBuffer = BufferHandle::Invalid();
        gpu.lightCount = 0u;
        gpu.viewCount = 0u;
        gpu.lightCapacity = 0u;
        gpu.viewCapacity = 0u;
        gpu.rayLightCount = 0u;
        gpu.sceneBvhOpacity = TextureHandle::Invalid();
        gpu.sceneBvhAlphaUvs = BufferHandle::Invalid();
        for (BufferHandle& b : gpu.sceneBvh)
            b = BufferHandle::Invalid();
        culledReceiverCount = 0u;
        culledBudgetCount = 0u;
        maskChannelsComplete = true;
        maskChannelKeys = {};
        mask = {};
    }

    void AddShadowedLightIndex(uint32_t visibleLightIndex) noexcept
    {
        for (uint32_t index : shadowedLightIndices)
        {
            if (index == visibleLightIndex)
                return;
        }
        shadowedLightIndices.push_back(visibleLightIndex);
    }

    [[nodiscard]] bool IsVisibleLightShadowed(uint32_t visibleLightIndex) const noexcept
    {
        for (uint32_t index : shadowedLightIndices)
        {
            if (index == visibleLightIndex)
                return true;
        }
        return false;
    }

    void ClearCurrentRenderPathRequests() noexcept
    {
        currentRenderPath.Reset();
    }

    void AddCurrentRenderPathRequest(size_t requestIndex, uint32_t visibleLightIndex) noexcept
    {
        for (size_t currentIndex : currentRenderPath.requestIndices)
        {
            if (currentIndex == requestIndex)
                return;
        }

        currentRenderPath.requestIndices.push_back(requestIndex);
        currentRenderPath.visibleLightIndices.push_back(visibleLightIndex);
        if (currentRenderPath.primaryRequestIndex >= requests.size())
        {
            currentRenderPath.primaryRequestIndex = requestIndex;
            currentRenderPath.primaryVisibleLightIndex = visibleLightIndex;
        }
    }

    [[nodiscard]] bool HasCurrentRenderPathRequests() const noexcept
    {
        return !currentRenderPath.requestIndices.empty();
    }

    [[nodiscard]] bool HasCurrentRenderPathPrimaryRequest() const noexcept
    {
        return currentRenderPath.primaryRequestIndex < requests.size();
    }

    [[nodiscard]] bool HasCurrentRenderPathPrimaryVisibleLight() const noexcept
    {
        return currentRenderPath.primaryVisibleLightIndex != UINT32_MAX;
    }

    [[nodiscard]] ShadowRequest* GetCurrentRenderPathPrimaryRequest() noexcept
    {
        return HasCurrentRenderPathPrimaryRequest() ? &requests[currentRenderPath.primaryRequestIndex] : nullptr;
    }

    [[nodiscard]] const ShadowRequest* GetCurrentRenderPathPrimaryRequest() const noexcept
    {
        return HasCurrentRenderPathPrimaryRequest() ? &requests[currentRenderPath.primaryRequestIndex] : nullptr;
    }

    [[nodiscard]] uint32_t GetCurrentRenderPathPrimaryVisibleLightIndex() const noexcept
    {
        return currentRenderPath.primaryVisibleLightIndex;
    }

    [[nodiscard]] const ShadowView* GetCurrentRenderPathPrimaryView(uint32_t index = 0u) const noexcept
    {
        const ShadowRequest* request = GetCurrentRenderPathPrimaryRequest();
        if (!request || index >= request->views.size())
            return nullptr;
        return &request->views[index];
    }
};

} // namespace engine::addons::shadow
