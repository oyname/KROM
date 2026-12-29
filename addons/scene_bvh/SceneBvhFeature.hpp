#pragma once
#include "addons/mesh_renderer/MeshSceneBvh.hpp"
#include "addons/scene_bvh/AlphaMaterials.hpp"
#include "addons/scene_bvh/SkinnedBvhPass.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace engine::renderer { struct SceneExtractionContext; }

namespace engine::renderer::addons::scene_bvh {

inline constexpr const char* kShaderExperiments[] = {
    "KROM_OPT_BVH_ACCESS", "KROM_OPT_BVH_TRIANGLE"
};

// The scene BVH of one world on the GPU.
struct SceneBvhGpu
{
    BufferHandle tlasNodes;
    BufferHandle blasNodes;
    BufferHandle blasTriangles;
    BufferHandle instances;
    // Alpha test: coordinates of the alpha-tested triangles, and the opacity
    // layers (SceneBvhResources owns the texture).
    BufferHandle alphaUvs;
    TextureHandle opacity;
    uint64_t alphaUvCapacity = 0u;
    uint64_t uploadedAlphaUvVersion = UINT64_MAX;
    uint64_t tlasCapacity = 0u;        // elements
    uint64_t blasNodeCapacity = 0u;
    uint64_t blasTriangleCapacity = 0u;
    uint64_t instanceCapacity = 0u;
    uint64_t uploadedGeometryVersion = UINT64_MAX;
    uint32_t tlasUploads = 0u;
    uint64_t uploadedVersion = UINT64_MAX;
    uint64_t uploadedAlphaMotion = 0u;   // SceneBvh::AlphaMotionVersion() in the instances
    uint64_t uploadedBlasVersion = UINT64_MAX;
    // BLAS pool the uploaded instances point into (their wide node offsets follow its layout).
    uint64_t uploadedInstanceBlasVersion = UINT64_MAX;
    uint32_t tlasNodeCount = 0u;
    uint32_t instanceCount = 0u;
    bool opaqueOnly = false;  // True only after checking the uploaded instance flags.
    uint64_t triangleCount = 0u;       // over all instances
    uint32_t uploads = 0u;             // instance uploads so far (diagnostics)
    uint32_t alphaMotionUploads = 0u;  // ... of a part, for animated holes alone
    uint32_t blasUploads = 0u;
};

struct SceneBvhWorld
{
    mesh_renderer::MeshSceneBvh bvh;
    SceneBvhGpu gpu;
    // Only the top level is separate. All leaf indices still address gpu.instances.
    BufferHandle stationaryTlas;
    uint64_t stationaryCapacity = 0u;
    uint64_t stationaryVersion = UINT64_MAX;
    uint32_t stationaryNodes = 0u;
    [[nodiscard]] SceneBvhGpu GiGpu() const
    {
        SceneBvhGpu result = gpu;
        if (stationaryTlas.IsValid() && stationaryVersion == bvh.Scene().StationaryVersion())
        {
            result.tlasNodes = stationaryTlas;
            result.tlasNodeCount = stationaryNodes;
        }
        return result;
    }
    // Poses of the skinned meshes; written by the pass that executes them, so
    // also through a const world.
    std::shared_ptr<SkinnedBvhGpu> skinned = std::make_shared<SkinnedBvhGpu>();
    uint64_t lastFrame = UINT64_MAX;
    uint64_t updates = 0u;
    bool ready = false;
};

// Published once per extraction. The snapshot is shared by all users and views
// of one world in the frame. Never cull shadow casters by camera visibility.
struct SceneBvhFrameData
{
    std::shared_ptr<const SceneBvhWorld> world;
};
inline constexpr std::string_view kFrameName = "scene_bvh.frame";

// One bit per consumer. Predicates are sampled on the extraction thread before
// any consumer runs. Capture feature resources weakly to allow independent shutdown.
enum class User : uint32_t { Gi = 1u, Shadows = 2u, Contacts = 4u, Debug = 8u, Reflections = 16u, StationaryGi = 32u };

class SceneBvhResources
{
public:
    void RegisterUser(User user, std::function<bool()> requested);
    void UnregisterUser(User user);
    [[nodiscard]] uint32_t Requests() const;
    [[nodiscard]] const std::vector<uint32_t>& MaterialIds() const { return m_materialIds; }
    [[nodiscard]] const AlphaMaterials& Alpha() const { return m_alpha; }
    // Any thread: as of the last update.
    [[nodiscard]] AlphaMaterials::Stats AlphaStats() const
    {
        std::lock_guard<std::mutex> lock(m_alphaStatsMutex);
        return m_alphaStats;
    }
    // Likewise: skinned meshes in the BVH of the last updated world.
    struct SkinnedStats
    {
        uint32_t instances = 0u;
        uint32_t triangles = 0u;
        uint32_t bones = 0u;
        uint32_t runs = 0u;      // frames that moved them on the GPU so far
    };
    [[nodiscard]] SkinnedStats GetSkinnedStats() const
    {
        std::lock_guard<std::mutex> lock(m_alphaStatsMutex);
        return m_skinnedStats;
    }
    [[nodiscard]] size_t WorldCount() const { return m_worlds.size(); }
    std::shared_ptr<const SceneBvhWorld> Update(IDevice& device, const SceneExtractionContext& ctx);
    void Release(IDevice& device);
    // Some world has (had) skinned casters: the graph needs the skinning pass.
    // Stays on until the BVH is released, so the graph is not rebuilt whenever
    // a character comes or goes.
    [[nodiscard]] bool SkinnedPassNeeded() const noexcept { return m_skinnedPrograms.ready; }
    [[nodiscard]] const SkinnedBvhPrograms& SkinnedPrograms() const noexcept { return m_skinnedPrograms; }

private:
    bool Upload(IDevice& device, SceneBvhWorld& world, bool stationaryGi, jobs::JobSystem* pool);
    std::unordered_map<User, std::function<bool()>> m_users;
    std::unordered_map<uint64_t, std::shared_ptr<SceneBvhWorld>> m_worlds;
    std::unordered_map<uint32_t, uint32_t> m_indexById;
    std::vector<uint32_t> m_materialIds;
    std::vector<collision::GpuBvhInstance> m_scratch;
    AlphaMaterials m_alpha;
    SkinnedBvhPrograms m_skinnedPrograms;
    mutable std::mutex m_alphaStatsMutex;
    AlphaMaterials::Stats m_alphaStats{};
    SkinnedStats m_skinnedStats{};
};

// firstSlot 0: compute passes (t0..t3); engine::renderer::bindings::scene_bvh::kFirstBuffer:
// material passes (KROM_SCENE_BVH_HIGH_SLOTS). The alpha test takes the same
// slots in all of them (engine::renderer::bindings::scene_bvh::kAlphaBuffer, engine::renderer::bindings::scene_bvh::kOpacityTexture).
void BindSceneBvh(ICommandList& cmd, const SceneBvhGpu& gpu, ShaderStageMask stage, uint32_t firstSlot = 0u);
bool EnsureStructuredBuffer(IDevice& device, BufferHandle& buffer, uint64_t& capacity, uint64_t count,
                            uint32_t stride, bool unorderedAccess, const char* debugName);
std::unique_ptr<IEngineFeature> CreateSceneBvhFeature(std::shared_ptr<SceneBvhResources> resources);

} // namespace engine::renderer::addons::scene_bvh
