// =============================================================================
// KROM Engine - addons/animation/SkinningSystem.cpp
// =============================================================================
#include "SkinningSystem.hpp"
#include "animation/SkeletonPoseEvaluator.hpp"
#include "renderer/RendererTypes.hpp"
#include "scene/BoundsSystem.hpp"
#include "core/Debug.hpp"

#include <cstring>

namespace engine::addons::animation {

namespace {

// The box of a skinned mesh follows its root bone (the first bone without a
// parent), like Unity's and Unreal's skinned mesh bounds. Writes the world box
// at once, so culling and picking see this frame's pose.
void FollowRootBone(ecs::World& world, EntityID entity,
                    const assets::SkeletonAsset* skeleton,
                    const std::vector<math::Mat4>& palette,
                    const math::Mat4& skeletonToMesh)
{
    auto* bounds = world.Get<BoundsComponent>(entity);
    if (!bounds)
        return;

    math::Mat4 meshToLocal = math::Mat4::Identity();
    if (skeleton)
    {
        for (size_t i = 0; i < skeleton->bones.size() && i < palette.size(); ++i)
        {
            if (skeleton->bones[i].parentIndex < 0)
            {
                meshToLocal = skeletonToMesh * palette[i];
                break;
            }
        }
    }

    if (std::memcmp(&bounds->meshToLocal, &meshToLocal, sizeof(math::Mat4)) == 0)
        return;
    bounds->meshToLocal = meshToLocal;
    bounds->localDirty = true;
    BoundsSystem::ComputeBoundsForEntity(world, entity);
}

EntityID TopAncestor(const ecs::World& world, EntityID entity)
{
    for (int guard = 0; guard < 4096; ++guard)
    {
        const auto* parent = world.Get<ParentComponent>(entity);
        if (!parent || !parent->parent.IsValid() || !world.IsAlive(parent->parent))
            return entity;
        entity = parent->parent;
    }
    return entity;
}

bool IsUnder(const ecs::World& world, EntityID entity, EntityID ancestor)
{
    for (int guard = 0; guard < 4096 && entity.IsValid(); ++guard)
    {
        if (entity == ancestor)
            return true;
        const auto* parent = world.Get<ParentComponent>(entity);
        entity = parent && world.IsAlive(parent->parent) ? parent->parent : NULL_ENTITY;
    }
    return false;
}

// Where the skeleton's space sits relative to the mesh object: the parent of the
// root bone object (searched within the same model), as glTF and Unity draw a
// skinned mesh from its bones. Identity without bone objects (a mesh placed by
// its own transform, e.g. a skinned mesh without its rig in the scene).
math::Mat4 SkeletonToMesh(ecs::World& world, EntityID entity, SkinComponent& skin,
                          const assets::SkeletonAsset* skeleton)
{
    if (!skeleton)
        return math::Mat4::Identity();
    const assets::Bone* root = nullptr;
    for (const auto& bone : skeleton->bones)
        if (bone.parentIndex < 0)
        {
            root = &bone;
            break;
        }
    if (!root || root->name.empty())
        return math::Mat4::Identity();

    const EntityID model = TopAncestor(world, entity);
    const auto valid = [&](EntityID id) {
        if (!id.IsValid() || !world.IsAlive(id))
            return false;
        const auto* name = world.Get<NameComponent>(id);
        return name && name->name == root->name && IsUnder(world, id, model);
    };
    if (!valid(skin.rootBoneEntity))
    {
        skin.rootBoneEntity = NULL_ENTITY;
        if (skin.rootBoneRetry > 0)
            --skin.rootBoneRetry;
        else
        {
            world.View<NameComponent>([&](EntityID id, NameComponent&) {
                if (!skin.rootBoneEntity.IsValid() && valid(id))
                    skin.rootBoneEntity = id;
            });
            if (!skin.rootBoneEntity.IsValid())
                skin.rootBoneRetry = 30;   // models without bone objects: look again now and then
        }
    }
    if (!skin.rootBoneEntity.IsValid())
        return math::Mat4::Identity();

    const auto* meshWorld = world.Get<WorldTransformComponent>(entity);
    if (!meshWorld)
        return math::Mat4::Identity();
    math::Mat4 skeletonWorld = math::Mat4::Identity();
    if (const auto* parent = world.Get<ParentComponent>(skin.rootBoneEntity); parent && world.IsAlive(parent->parent))
        if (const auto* parentWorld = world.Get<WorldTransformComponent>(parent->parent))
            skeletonWorld = parentWorld->matrix;
    return meshWorld->inverse * skeletonWorld;
}

bool IsIdentity(const math::Mat4& m)
{
    const math::Mat4 identity = math::Mat4::Identity();
    return std::memcmp(&m, &identity, sizeof(math::Mat4)) == 0;
}

} // namespace

SkinningSystem::~SkinningSystem()
{
    for (auto& [entity, entry] : m_buffers)
    {
        (void)entity;
        DestroyEntry(entry);
    }
}

void SkinningSystem::Upload(ecs::World& world)
{
    world.View<SkinComponent>(
        [&](EntityID entity, SkinComponent& skin)
        {
            // No pose yet (edit mode, no clip): the model's rest pose, evaluated like
            // a clip. Not the identity: the inverse bind matrices may hold the rig's
            // root transform (Blender/Mixamo: scale 0.01, rotated), which only the
            // evaluated pose cancels. A skinned material must always get a bone
            // buffer; without one the shader reads an unwritten descriptor
            // (Vulkan: VK_ERROR_DEVICE_LOST). The rest pose is kept in the
            // component, so CPU users (picking) see the palette the GPU draws with.
            const assets::SkeletonAsset* skeleton =
                m_registry ? m_registry->skeletons.Get(skin.skeleton) : nullptr;
            if (skin.bonePalette.empty() && skeleton && !skeleton->bones.empty())
            {
                skin.bonePalette = engine::animation::SkeletonPoseEvaluator::Evaluate(
                    *skeleton, engine::animation::SkeletonPoseEvaluator::RestPose(*skeleton));
            }
            skin.skeletonToMesh = SkeletonToMesh(world, entity, skin, skeleton);
            const std::vector<math::Mat4>* palette = &skin.bonePalette;
            FollowRootBone(world, entity, skeleton, *palette, skin.skeletonToMesh);

            if (palette->empty())
            {
                auto existing = m_buffers.find(entity);
                if (existing != m_buffers.end())
                {
                    DestroyEntry(existing->second);
                    m_buffers.erase(existing);
                }
                skin.gpuBuffer = BufferHandle{};
                return;
            }

            const uint32_t boneCount =
                static_cast<uint32_t>(palette->size());
            const size_t byteSize = boneCount * sizeof(math::Mat4);

            auto it = m_buffers.find(entity);

            // Buffer (neu) anlegen wenn er fehlt oder die Knochen-Anzahl sich geaendert hat
            if (it == m_buffers.end() || it->second.boneCount != boneCount)
            {
                if (it != m_buffers.end() && it->second.handle.IsValid())
                    m_device.DestroyBuffer(it->second.handle);

                renderer::BufferDesc desc{};
                desc.byteSize     = byteSize;
                desc.stride       = sizeof(math::Mat4);
                desc.type         = renderer::BufferType::Structured;
                desc.usage        = renderer::ResourceUsage::ShaderResource;
                // DX11 updates structured buffers through UpdateSubresource.
                desc.access       = m_device.GetShaderTargetProfile() == assets::ShaderTargetProfile::DirectX11_SM5
                    ? renderer::MemoryAccess::GpuOnly
                    : renderer::MemoryAccess::CpuWrite;
                desc.initialState = renderer::ResourceState::ShaderRead;
                desc.debugName    = "Animation_BonePalette";

                const BufferHandle handle = m_device.CreateBuffer(desc);
                if (!handle.IsValid())
                {
                    Debug::LogError("SkinningSystem: CreateBuffer failed for entity %u",
                                    entity.value);
                    return;
                }

                m_buffers[entity] = { handle, boneCount };
                it = m_buffers.find(entity);
            }

            BoneBufferEntry& entry = it->second;
            // The GPU draws with the skeleton's placement (see SkinComponent::skeletonToMesh).
            if (!IsIdentity(skin.skeletonToMesh))
            {
                entry.drawn.resize(palette->size());
                for (size_t i = 0; i < palette->size(); ++i)
                    entry.drawn[i] = skin.skeletonToMesh * (*palette)[i];
                palette = &entry.drawn;
            }
            const bool unchanged =
                entry.uploaded.size() == palette->size() &&
                std::memcmp(entry.uploaded.data(), palette->data(), byteSize) == 0;
            if (!unchanged)
            {
                m_device.UploadBufferData(entry.handle, palette->data(), byteSize);
                entry.uploaded = *palette;
            }
            skin.gpuBuffer = entry.handle;
        });
}

BufferHandle SkinningSystem::GetBoneBuffer(EntityID entity) const noexcept
{
    const auto it = m_buffers.find(entity);
    return (it != m_buffers.end()) ? it->second.handle : BufferHandle{};
}

void SkinningSystem::GarbageCollect(const ecs::World& world)
{
    for (auto it = m_buffers.begin(); it != m_buffers.end(); )
    {
        if (!world.IsAlive(it->first) || !world.Has<SkinComponent>(it->first))
        {
            DestroyEntry(it->second);
            it = m_buffers.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void SkinningSystem::DestroyEntry(BoneBufferEntry& entry) noexcept
{
    if (entry.handle.IsValid())
        m_device.DestroyBuffer(entry.handle);
    entry.handle = BufferHandle::Invalid();
    entry.boneCount = 0u;
    entry.uploaded.clear();
}

} // namespace engine::addons::animation
