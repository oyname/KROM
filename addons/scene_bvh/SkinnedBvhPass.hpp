#pragma once
// =============================================================================
// KROM Engine - addons/scene_bvh/SkinnedBvhPass.hpp
// Moves the skinned meshes of the scene BVH into this frame's pose on the GPU
// (collision/SkinnedBvh.hpp, shaders/scene_bvh_skin.hlsl).
//
// PrepareSkinnedBvh() runs with the BVH upload (extraction): it keeps the job
// lists and uploads the palette. DispatchSkinnedBvh() runs in the first graph
// pass of the frame that has it (SkinnedBvhPass, before anything traces) and
// writes the triangles and node boxes in place. Nothing is dispatched while
// the pose and the BLAS pool stay as they are.
// =============================================================================
#include "collision/SkinnedBvh.hpp"
#include "core/Types.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include <cstdint>
#include <memory>
#include <vector>

namespace engine::mesh_renderer { class MeshSceneBvh; }

namespace engine::renderer::addons::scene_bvh {

class SceneBvhResources;

// Kernel sources, also compiled by the tests.
inline constexpr const char* kSkinnedBvhSkinCs = "#define KROM_BVH_SKIN 1\n#include \"scene_bvh_skin.hlsl\"\n";
inline constexpr const char* kSkinnedBvhRefitCs = "#define KROM_BVH_REFIT 1\n#include \"scene_bvh_skin.hlsl\"\n";

// The two pipelines, shared by all worlds.
struct SkinnedBvhPrograms
{
    ShaderHandle   skinShader, refitShader;
    PipelineHandle skin, refit;
    bool ready = false;
    bool failed = false;
};

// The skinned geometry of one world.
struct SkinnedBvhGpu
{
    BufferHandle vertices, triangles, skinJobs, refitJobs;
    uint64_t vertexCapacity = 0u, triangleCapacity = 0u, skinJobCapacity = 0u, refitJobCapacity = 0u;
    FrameRingBuffer bones;
    struct Dispatch
    {
        BufferHandle constants;
        uint32_t     groups = 0u;
        bool         refit = false;
    };
    std::vector<Dispatch> dispatches;
#if defined(KROM_EXPERIMENT_POSE_REFIT)
    // Each batch covers one kernel level. The endpoints index the original
    // immutable job buffers, including empty ranges for shallower trees.
    struct Batch
    {
        uint32_t first = 0u;
        std::vector<uint32_t> ends;
    };
    std::vector<Batch> batches; // skin, then refit deepest to root
    std::vector<uint8_t> selected;
    std::vector<Dispatch> partial;
    bool usePartial = false;
#endif

    // What the job lists were made from.
    struct Entry
    {
        uint64_t key = 0u;
        const collision::MeshBvh* blas = nullptr;
        const collision::SkinnedBvhSource* source = nullptr;
        uint32_t firstBone = 0u;
        uint32_t boneCount = 0u;
        bool operator==(const Entry&) const = default;
    };
    std::vector<Entry> entries;
    // Own the sources and copies, so an address is never reused while compared.
    std::vector<std::shared_ptr<const void>> keepAlive;
    uint64_t blasUploads = UINT64_MAX;   // SceneBvhGpu::blasUploads the target buffers hold
    std::vector<collision::GpuBoneMatrix> uploadedBones;
    bool     pending = false;            // the buffers hold an older pose
    uint32_t triangleCount = 0u;         // skinned triangles over all instances
    uint32_t runs = 0u;                  // dispatched so far (diagnostics)
};

bool EnsureSkinnedBvhPrograms(IDevice& device, SkinnedBvhPrograms& programs);
void ReleaseSkinnedBvhPrograms(IDevice& device, SkinnedBvhPrograms& programs);
void ReleaseSkinnedBvh(IDevice& device, SkinnedBvhGpu& gpu);

// After the BLAS pool was uploaded. false: a buffer could not be made.
bool PrepareSkinnedBvh(IDevice& device, SkinnedBvhGpu& gpu, const mesh_renderer::MeshSceneBvh& bvh,
                       uint64_t blasUploads);
void DispatchSkinnedBvh(ICommandList& cmd, const SkinnedBvhPrograms& programs, SkinnedBvhGpu& gpu,
                        BufferHandle blasTriangles, BufferHandle blasNodes);

class SkinnedBvhPass final : public IPassContributor
{
public:
    static constexpr uint32_t kId = 0x53424856u;   // "SBHV"
    static constexpr std::string_view kToken = "SceneBvhSkinned";

    explicit SkinnedBvhPass(std::shared_ptr<SceneBvhResources> resources) : m_resources(std::move(resources)) {}

    uint32_t GetContributorId() const noexcept override { return kId; }
    PassPhase GetPhase() const noexcept override { return PassPhase::BeforeOpaque; }
    bool DeclaresResource(std::string_view name) const noexcept override;
    uint64_t GetStructureRevision() const noexcept override;
    void BuildPass(const PassBuildContext& ctx) const override;

private:
    std::shared_ptr<SceneBvhResources> m_resources;
};

} // namespace engine::renderer::addons::scene_bvh
