#pragma once
// =============================================================================
// KROM Engine - collision/SceneBvh.hpp
//
// Two-level scene BVH: a top-level BVH (TLAS) over instances, each instance
// pointing at a bottom-level MeshBvh (BLAS) and carrying its object-to-world
// matrix. Pure CPU, no ECS: the caller hands over the instance list each frame
// (addons/mesh_renderer/MeshSceneBvh collects it from the scene).
//
// Update() compares the new list with the previous one by instance key:
//   nothing moved, came or went   -> TLAS kept, Version() unchanged
//   few instances moved           -> refit (boxes bottom-up)
//   many moved, instances added or removed, or the refitted tree has become
//   too poor                      -> rebuild
// It also reports the per-frame change list (moved / added / removed, with old
// and new world AABB) and marks instances that have not moved for
// kRestingFrames updates as resting.
//
// All arrays are flat and GPU-ready (doc/PLAN_GI.md, package 2):
//   TlasNodes()      BvhNode; leaves hold exactly one instance (a = index into
//                    Instances(), count = 1)
//   Instances()      GpuBvhInstance (144 bytes)
//   BlasNodes()      the nodes of all BLAS used, packed; an instance's BLAS
//                    starts at blasNodeOffset, child indices are local
//   BlasTriangles()  the triangles of all BLAS, packed; leaf indices are local
//                    to blasTriangleOffset
// Version() changes whenever TLAS nodes or instance table change,
// BlasPoolVersion() whenever the packed BLAS arrays change.
// =============================================================================
#include "collision/MeshBvh.hpp"
#include "collision/WideBvh.hpp"
#include "core/Math.hpp"
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace engine::collision {

// How the traversal decides whether a hit on an instance counts.
enum class SceneBvhAlphaMode : uint32_t
{
    Opaque = 0u,      // every hit counts
    MeshUv = 1u,      // opacity layer at uv * uvScale + uvOffset
    BoxUv = 2u,       // opacity layer at the box projection of the hit point (shaders/pbr_box_projection.hlsl)
    Invisible = 3u,   // the material cuts everything away
};

// The opacity of an alpha-tested material: a hit counts when the layer's value
// is at least the threshold (the material's cutoff divided by its factors).
struct SceneBvhAlpha
{
    SceneBvhAlphaMode mode = SceneBvhAlphaMode::Opaque;
    uint32_t layer = 0u;
    float    threshold = 0.f;
    float    uvScale[2] = { 1.f, 1.f };
    float    uvOffset[2] = { 0.f, 0.f };
    float    boxTileSize = 0.f;        // BoxUv: world size of one tile
    // Not 0: the material moves its holes. threshold, uvScale and uvOffset are
    // those of the current frame (SceneBvh::MoveAlpha); the same number later
    // means the same material with the same holes, moved on.
    uint64_t animation = 0u;
    // Number of the content of the layer: a layer that is free gets another one.
    uint64_t content = 0u;
    // The layer holds the mesh coordinates 0..1 and does not repeat outside of
    // them (MeshSceneBvh makes meshes that leave them opaque).
    bool     unitUv = false;

    // The same holes: those of an animation stay the same while they move.
    bool operator==(const SceneBvhAlpha& o) const noexcept
    {
        return mode == o.mode && layer == o.layer && content == o.content && animation == o.animation && unitUv == o.unitUv &&
               boxTileSize == o.boxTileSize && (animation != 0u || SamePlace(o));
    }
    [[nodiscard]] bool SamePlace(const SceneBvhAlpha& o) const noexcept
    {
        return threshold == o.threshold && uvScale[0] == o.uvScale[0] && uvScale[1] == o.uvScale[1] &&
               uvOffset[0] == o.uvOffset[0] && uvOffset[1] == o.uvOffset[1];
    }
};

// One instance as the caller describes it.
struct SceneBvhInstanceDesc
{
    uint64_t key = 0u;          // stable and unique, e.g. (entity << 32) | submesh
    uint32_t entity = 0u;       // opaque here (EntityID::value)
    uint32_t submesh = 0u;
    uint32_t materialId = 0u;
    std::shared_ptr<const MeshBvh> blas;
    math::Mat4 objectToWorld = math::Mat4::Identity();
    // Changes whenever objectToWorld may have changed (TransformComponent::worldVersion).
    // Same value as last time: the matrix is taken as unchanged without comparing it.
    uint64_t transformVersion = 0u;
    uint32_t flags = 0u;   // Resting is derived by SceneBvh.
    SceneBvhAlpha alpha{};
    // MeshUv only: one entry per triangle of the BLAS, in its order. Shared by
    // all instances of the BLAS; without it the instance is opaque.
    std::shared_ptr<const std::vector<BvhTriangleUv>> alphaUvs;
    // Skinned geometry: the object-space box of this frame's pose, instead of
    // the box of the BLAS (which holds the bind pose).
    bool hasPoseBounds = false;
    AABB poseBounds{};
};

// Instance flags (GpuBvhInstance::flags).
inline constexpr uint32_t kSceneBvhInstanceResting = 1u << 0u;
inline constexpr uint32_t kSceneBvhInstanceNoShadow = 1u << 1u;
inline constexpr uint32_t kSceneBvhInstanceDoubleSided = 1u << 2u;
inline constexpr uint32_t kSceneBvhInstanceAlphaTest = 1u << 3u; // the material is alpha-tested
inline constexpr uint32_t kSceneBvhAlphaModeShift = 4u;    // 2 bits, SceneBvhAlphaMode
// Only shadow and contact queries see the instance; visibility queries (GI) and
// the change list do not. Skinned meshes: GI would never settle around them.
inline constexpr uint32_t kSceneBvhInstanceShadowOnly = 1u << 6u;
inline constexpr uint32_t kSceneBvhAlphaLayerShift = 8u;   // 16 bits, opacity layer

// GPU layout of one instance (16-byte aligned rows).
struct GpuBvhInstance
{
    float    worldToObject[12] = {};   // rows 0..2 of the 3x4 affine inverse
    float    objectToWorld[12] = {};   // rows 0..2 of the 3x4 matrix (hit points, normals)
    uint32_t blasNodeOffset     = 0u;
    uint32_t blasTriangleOffset = 0u;
    uint32_t materialId         = 0u;
    uint32_t flags              = 0u;  // kSceneBvhInstance*
    // Alpha test (SceneBvhAlpha). BoxUv keeps object scale / tile size per axis
    // in alphaUvScale[0], alphaUvScale[1], alphaUvOffsetU.
    uint32_t alphaUvBase        = 0u;  // first entry in AlphaUvs(); + triangle index within the BLAS
    float    alphaThreshold     = 0.f;
    float    alphaUvOffsetU     = 0.f;
    uint32_t entity             = 0u;
    float    alphaUvScale[2]    = { 1.f, 1.f };
    float    alphaUvOffsetV     = 0.f;
    uint32_t submesh            = 0u;
};
static_assert(sizeof(GpuBvhInstance) == 144u, "GpuBvhInstance must stay 144 bytes (GPU layout)");

// Appearance: same place, but its alpha test changed (other holes).
enum class SceneBvhChangeKind : uint8_t { Moved, Added, Removed, Appearance };

struct SceneBvhChange
{
    SceneBvhChangeKind kind = SceneBvhChangeKind::Moved;
    uint64_t key = 0u;
    uint32_t entity = 0u;
    uint32_t submesh = 0u;
    AABB     oldBounds{};   // world AABB before (invalid for Added: min > max)
    AABB     newBounds{};   // world AABB after (invalid for Removed)
};

enum class SceneBvhUpdateKind : uint8_t { None, Refit, Rebuild };

struct SceneBvhUpdateStats
{
    SceneBvhUpdateKind kind = SceneBvhUpdateKind::None;
    uint32_t moved = 0u;
    uint32_t added = 0u;
    uint32_t removed = 0u;
    uint32_t restingChanged = 0u;
    uint32_t refitsSinceRebuild = 0u;
    float    sahCost = 0.f;          // after this update
    float    sahCostAtRebuild = 0.f; // right after the last rebuild
    double   ms = 0.0;               // whole Update()
    double   tlasMs = 0.0;           // refit or rebuild only
};

struct SceneRayHit
{
    float      distance = 0.f;   // in units of the ray direction (world units if normalised)
    uint32_t   instance = 0u;    // index into Instances()
    uint64_t   key = 0u;
    uint32_t   entity = 0u;
    uint32_t   submesh = 0u;
    uint32_t   triangle = 0u;    // triangle index in the submesh's index buffer (index / 3)
    float      u = 0.f;          // barycentric weight of the triangle's second vertex
    float      v = 0.f;          // barycentric weight of the third vertex
    math::Vec3 position{};       // world
    math::Vec3 normal{};         // geometric normal, world, unit length, along the winding
};

class SceneBvh
{
public:
    // Thresholds of the update policy.
    static constexpr float    kRefitMaxMovedFraction  = 0.10f; // fraction displaced by >= 1/4 of their extent
    static constexpr float    kRefitMaxSahGrowth      = 1.30f; // refitted cost / cost at rebuild
    static constexpr uint32_t kRefitMaxCount          = 240u;  // refits in a row before a rebuild
    static constexpr uint32_t kRestingFrames          = 30u;   // unmoved updates until "resting"
    static constexpr uint32_t kTlasSahBins            = 8u;
    static constexpr uint32_t kTlasMedianSplitBelow   = 16u;   // smaller TLAS nodes: median split, no SAH
    // Packed BLAS arrays are compacted when more than this share is unused.
    static constexpr float    kBlasPoolMaxWaste       = 0.5f;

    void Update(const std::vector<SceneBvhInstanceDesc>& instances);
    // The place of animated holes in this frame. No entry in the change list and
    // no new Version(): the holes move all the time, and users that wait for the
    // scene to rest would wait forever. AlphaMotionVersion() changes instead.
    // Entries without an instance, or of another animation than it has, do nothing.
    struct AlphaMove
    {
        uint64_t key = 0u;
        SceneBvhAlpha alpha{};
    };
    void MoveAlpha(const std::vector<AlphaMove>& moves);
    void Clear();

    [[nodiscard]] uint64_t Version() const noexcept { return m_version; }
    [[nodiscard]] uint64_t BlasPoolVersion() const noexcept { return m_blasPoolVersion; }
    // Changes only when the traced geometry changes (moved, added, removed, new BLAS),
    // not for the resting bit, a material id or the alpha test.
    [[nodiscard]] uint64_t GeometryVersion() const noexcept { return m_geometryVersion; }
    // Texture coordinates of the alpha-tested geometry (GpuBvhInstance::alphaUvBase);
    // the version changes with the array.
    [[nodiscard]] const std::vector<BvhTriangleUv>& AlphaUvs() const noexcept { return m_alphaUvs; }
    [[nodiscard]] uint64_t AlphaUvVersion() const noexcept { return m_alphaUvVersion; }
    // Changes when MoveAlpha() moved something: of the instances
    // [AlphaMotionBegin(), AlphaMotionEnd()) in its last call that did.
    [[nodiscard]] uint64_t AlphaMotionVersion() const noexcept { return m_alphaMotionVersion; }
    [[nodiscard]] uint32_t AlphaMotionBegin() const noexcept { return m_alphaMotionBegin; }
    [[nodiscard]] uint32_t AlphaMotionEnd() const noexcept { return m_alphaMotionEnd; }
    [[nodiscard]] const std::vector<SceneBvhChange>& Changes() const noexcept { return m_changes; }
    // True when the last update changed nothing and every instance is resting:
    // another update with the same list would change nothing either.
    [[nodiscard]] bool Settled() const noexcept { return m_changes.empty() && m_settlingInstances == 0u; }
    [[nodiscard]] const SceneBvhUpdateStats& LastUpdate() const noexcept { return m_lastUpdate; }

    [[nodiscard]] const std::vector<BvhNode>& TlasNodes() const noexcept { return m_tlasNodes; }
    [[nodiscard]] const std::vector<GpuBvhInstance>& Instances() const noexcept { return m_gpuInstances; }
    [[nodiscard]] const std::vector<BvhNode>& BlasNodes() const noexcept { return m_blasNodes; }
    [[nodiscard]] const std::vector<BvhTriangle>& BlasTriangles() const noexcept { return m_blasTriangles; }
    // 4-wide form for GPU traversal (collision/WideBvh.hpp), derived from the
    // binary arrays when they changed and kept until they change again.
    // WideInstances() is Instances() with blasNodeOffset pointing into WideBlasNodes();
    // triangles stay BlasTriangles(). Version() / BlasPoolVersion() tell when to upload.
    // The policy only applies when refreshing stale bounds. A current tree
    // stays valid for all readers, including those sharing a GPU upload.
    enum class WideUpdate { Rebuild, AllowRefit };
    [[nodiscard]] const std::vector<Bvh4Node>& WideTlasNodes(WideUpdate policy = WideUpdate::Rebuild) const;
    // Same instance indices and BLAS as the full tree. Newly loaded geometry participates
    // immediately. A mover rejoins after kRestingFrames consecutive stationary updates.
    [[nodiscard]] std::vector<Bvh4Node> BuildStationaryTlas() const;
    [[nodiscard]] uint64_t StationaryVersion() const noexcept { return m_stationaryVersion; }
    [[nodiscard]] uint32_t MovingCount() const noexcept { return m_movingCount; }
    [[nodiscard]] const std::vector<Bvh4Node>& WideBlasNodes() const;
    [[nodiscard]] const std::vector<GpuBvhInstance>& WideInstances() const;
    [[nodiscard]] uint32_t InstanceCount() const noexcept { return static_cast<uint32_t>(m_instances.size()); }
    // Triangles over all instances (a shared BLAS counts once per instance).
    [[nodiscard]] uint64_t InstancedTriangleCount() const noexcept;
    [[nodiscard]] AABB InstanceBounds(uint32_t instance) const noexcept;
    // Index into Instances() for a key, or UINT32_MAX.
    [[nodiscard]] uint32_t FindInstance(uint64_t key) const noexcept;

    // Closest hit with t in [tMin, tMax]; direction need not be normalised.
    // alpha (uvs = AlphaUvs().data()): hits an alpha-tested material cuts away do
    // not count; null: they count like any other.
    bool TraceClosest(const math::Vec3& origin, const math::Vec3& direction,
                      float tMin, float tMax, SceneRayHit& outHit,
                      BvhTraversalStats* stats = nullptr,
                      const BvhAlphaContext* alpha = nullptr) const;
    // Any hit with t in [tMin, tMax] (occlusion).
    bool TraceAny(const math::Vec3& origin, const math::Vec3& direction,
                  float tMin, float tMax, BvhTraversalStats* stats = nullptr,
                  const BvhAlphaContext* alpha = nullptr) const;

private:
    struct InstanceState
    {
        uint64_t key = 0u;
        uint32_t entity = 0u;
        uint32_t submesh = 0u;
        uint32_t materialId = 0u;
        uint32_t flags = 0u;
        SceneBvhAlpha alpha{};
        std::shared_ptr<const std::vector<BvhTriangleUv>> alphaUvs;
        std::shared_ptr<const MeshBvh> blas;
        math::Mat4 objectToWorld = math::Mat4::Identity();
        uint64_t transformVersion = 0u;
        AABB     localBounds{};
        AABB     worldBounds{};
        bool     poseBounds = false;   // localBounds is a skinned pose box, not the BLAS box
        uint32_t unmovedUpdates = 0u;
        bool     seen = false;
        bool     moving = false;
    };
    struct BlasPoolEntry
    {
        std::shared_ptr<const MeshBvh> blas;
        uint32_t nodeOffset = 0u;
        uint32_t triangleOffset = 0u;
        uint32_t users = 0u;
    };

    void RebuildTlas();
    void BuildTlas(std::vector<BvhNode>& nodes, std::vector<uint32_t>* leafOfInstance, bool stationaryOnly) const;
    void RefitTlas();
    void WriteGpuInstance(uint32_t index);
    BlasPoolEntry& AcquireBlas(const std::shared_ptr<const MeshBvh>& blas);
    void ReleaseBlas(const MeshBvh* blas);
    void CompactBlasPoolIfWasteful();
    void RebuildAlphaUvs();

    std::vector<InstanceState>  m_instances;      // same order as m_gpuInstances
    std::unordered_map<uint64_t, uint32_t> m_indexByKey;
    std::vector<GpuBvhInstance> m_gpuInstances;
    std::vector<BvhNode>        m_tlasNodes;
    std::vector<uint32_t>       m_leafOfInstance; // TLAS node index per instance

    std::unordered_map<const MeshBvh*, BlasPoolEntry> m_blasPool;
    std::vector<BvhNode>        m_blasNodes;
    std::vector<BvhTriangle>    m_blasTriangles;
    size_t                      m_blasLiveNodes = 0u;
    std::vector<BvhTriangleUv>  m_alphaUvs;
    // Offset of each packed SceneBvhInstanceDesc::alphaUvs. Owns them, so an
    // address is never reused while it is a key.
    std::unordered_map<std::shared_ptr<const std::vector<BvhTriangleUv>>, uint32_t> m_alphaUvOffset;
    uint64_t                    m_alphaUvVersion = 0u;
    uint64_t                    m_alphaMotionVersion = 0u;
    uint32_t                    m_alphaMotionBegin = 0u;
    uint32_t                    m_alphaMotionEnd = 0u;

    // Wide form, derived on demand (WideTlasNodes() and friends).
    mutable std::vector<Bvh4Node> m_wideTlas;
    mutable uint64_t m_wideTlasVersion = UINT64_MAX;
    mutable std::vector<Bvh4Node> m_wideBlas;
    mutable std::unordered_map<const MeshBvh*, uint32_t> m_wideBlasOffset;
    mutable uint64_t m_wideBlasVersion = UINT64_MAX;
    mutable std::vector<GpuBvhInstance> m_wideInstances;
    mutable uint64_t m_wideInstancesVersion = UINT64_MAX;
    mutable uint64_t m_wideInstancesBlasVersion = UINT64_MAX;

    std::vector<SceneBvhChange> m_changes;
    uint32_t m_settlingInstances = 0u;   // not yet resting after the last update
    SceneBvhUpdateStats         m_lastUpdate{};
    float                       m_sahCostAtRebuild = 0.f;
    uint32_t                    m_refitsSinceRebuild = 0u;
    uint64_t                    m_version = 0u;
    uint64_t                    m_blasPoolVersion = 0u;
    uint64_t                    m_geometryVersion = 0u;
    uint64_t                    m_stationaryVersion = 0u;
    uint32_t                    m_movingCount = 0u;
};

// World AABB of a box under an affine matrix (8 corners).
[[nodiscard]] AABB TransformAABB(const AABB& box, const math::Mat4& m) noexcept;

} // namespace engine::collision
