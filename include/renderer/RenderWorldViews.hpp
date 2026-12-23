#pragma once

#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderPassRegistry.hpp"
#include "renderer/RendererTypes.hpp"
#include <unordered_map>
#include <vector>

namespace engine::renderer {

class MaterialSystem;

struct RenderProxy
{
    EntityID       entity;
    MeshHandle     mesh;
    MaterialHandle material;
    math::Mat4     worldMatrix;
    math::Mat4     worldMatrixInvT;
    math::Vec3     boundsCenter;
    math::Vec3     boundsExtents;
    float          boundsRadius  = 1.f;
    // The box is the object's real world bounds (a BoundsComponent with extent,
    // or bounds the caller gave), not a stand-in: only then may GPU occlusion
    // hide the object.
    bool           realBounds    = false;
    uint32_t       submeshIndex  = 0u;
    uint32_t       layerMask     = 0xFFFFFFFFu;
    bool           castShadows   = true;
    bool           visible       = true;
    BufferHandle   boneBuffer;  // invalid if not skinned
};

struct DrawItem
{
    SortKey    sortKey;

    MeshHandle     mesh;
    MaterialHandle material;
    EntityID       entity;
    uint32_t       layerMask = 0xFFFFFFFFu;

    BufferHandle gpuVertexBuffer;
    BufferHandle gpuIndexBuffer;
    BufferHandle boneBuffer;     // invalid if not skinned
    uint32_t     gpuIndexCount   = 0u;
    uint32_t     gpuVertexStride = 0u;
    uint32_t     submeshIndex    = 0u;

    uint32_t   cbOffset      = 0u;
    uint32_t   cbSize        = 0u;
    uint32_t   instanceDrawOffset = 0u;
    uint32_t   instanceCount = 1u;
    uint32_t   firstInstance = 0u;

    // World-space AABB (center + half extents) used for per-view culling in
    // passes that draw one list several times (shadow views). A merged
    // instanced draw holds the union of all its instances.
    math::Vec3 boundsCenter{};
    math::Vec3 boundsExtents{};
    bool       hasBounds = false;
    bool       realBounds = false;   // RenderProxy::realBounds (GPU occlusion only)

    // Mirrored object (negative determinant) drawn with face culling: its triangles
    // wind the other way, so the pipeline needs the opposite front face.
    bool flipFrontFace = false;

    uint8_t geometryLod = 0u; // independent of material slot and visibility ID
    uint32_t fullIndexCount = 0u;
    float lodTolerance = 0.f; // object-space error matching this view's pixel budget

    [[nodiscard]] bool hasGpuData() const noexcept
    {
        return gpuVertexBuffer.IsValid() && gpuIndexBuffer.IsValid() && gpuIndexCount > 0u;
    }

    bool operator<(const DrawItem& o) const noexcept { return sortKey < o.sortKey; }
};

struct alignas(16) PerObjectConstants
{
    float worldMatrix[16];
    float worldMatrixInvT[16];
    float entityId[4];
};

struct alignas(16) VulkanPerObjectPushConstants
{
    float worldRow0[4];
    float worldRow1[4];
    float worldRow2[4];
    float worldInvTRow0[4];
    float worldInvTRow1[4];
    float worldInvTRow2[4];
    float entityId[4];
};
static_assert(sizeof(VulkanPerObjectPushConstants) == 112u,
              "Vulkan per-object push constants must stay within the 128-byte minimum guarantee");

struct DrawList
{
    RenderPassID          passId = StandardRenderPasses::Opaque();
    std::vector<DrawItem> items;
    bool                  sorted = false;

    void Clear() { items.clear(); sorted = false; }
    void Add(DrawItem&& item) { items.push_back(std::move(item)); sorted = false; }
    void Sort();
    size_t Size() const noexcept { return items.size(); }
};

struct RenderQueue
{
    std::vector<DrawList> lists;
    std::unordered_map<RenderPassID, size_t> indices;
    std::vector<PerObjectConstants> objectConstants;
    std::vector<PerObjectConstants> instanceObjectConstants;
    // Exact entity handle for every entry in instanceObjectConstants.  The
    // float entityId stored in the GPU constants contains only the entity
    // index, so editor passes must not try to reconstruct the generation.
    std::vector<EntityID> instanceEntities;
    // World AABB of every entry in instanceObjectConstants (GPU occlusion culling
    // tests instances one by one; a merged DrawItem only has the union).
    struct InstanceBounds
    {
        math::Vec3 center{};
        math::Vec3 extents{};
        uint32_t   submeshIndex = 0u;
        bool       hasBounds = false;
    };
    std::vector<InstanceBounds> instanceBounds;
    uint32_t activeShadowResolution = 0u;

    void Clear()
    {
        lists.clear();
        indices.clear();
        objectConstants.clear();
        instanceObjectConstants.clear();
        instanceEntities.clear();
        instanceBounds.clear();
        activeShadowResolution = 0u;
    }

    void SortAll()
    {
        for (DrawList& list : lists)
            list.Sort();
    }

    [[nodiscard]] DrawList& GetOrCreateList(RenderPassID passId) noexcept
    {
        auto it = indices.find(passId);
        if (it != indices.end())
            return lists[it->second];

        const size_t index = lists.size();
        DrawList list{};
        list.passId = passId;
        lists.push_back(std::move(list));
        indices.emplace(passId, index);
        return lists.back();
    }

    [[nodiscard]] DrawList* FindList(RenderPassID passId) noexcept
    {
        const auto it = indices.find(passId);
        return it != indices.end() ? &lists[it->second] : nullptr;
    }

    [[nodiscard]] const DrawList* FindList(RenderPassID passId) const noexcept
    {
        const auto it = indices.find(passId);
        return it != indices.end() ? &lists[it->second] : nullptr;
    }

    [[nodiscard]] std::vector<DrawList>& GetLists() noexcept { return lists; }
    [[nodiscard]] const std::vector<DrawList>& GetLists() const noexcept { return lists; }
};

void OptimizeRenderQueueForInstancing(RenderQueue& queue,
                                      const MaterialSystem& materials,
                                      const RenderPassRegistry& renderPassRegistry,
                                      bool structuredPerObjectEnabled);

} // namespace engine::renderer
