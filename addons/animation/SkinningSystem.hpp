#pragma once
// =============================================================================
// KROM Engine - addons/animation/SkinningSystem.hpp
// Laedt SkinComponent::bonePalette als StructuredBuffer auf die GPU.
//
// Every entity with a SkinComponent owns a ring of StructuredBuffer<Mat4>. A
// changed palette goes into the next copy (FrameRingBuffer): writing the copy the
// previous frame draws with would wait for the GPU to finish that frame. The
// shader slot is configured by the render feature.
// =============================================================================
#include "addons/animation/AnimationComponents.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/IDevice.hpp"
#include "assets/AssetRegistry.hpp"

#include <unordered_map>

namespace engine::addons::animation {

class SkinningSystem
{
public:
    // registry: lets skins without a pose yet (edit mode, clip not started) upload a
    // bind-pose palette, so skinning shaders never read an unbound bone buffer.
    explicit SkinningSystem(renderer::IDevice& device,
                            const assets::AssetRegistry* registry = nullptr) noexcept
        : m_device(device)
        , m_registry(registry)
    {}
    ~SkinningSystem();

    // Einmal pro Frame aufrufen — nach AnimationSystem::Update(), vor RenderFrame().
    // Laedt geaenderte Bone-Paletten auf die GPU hoch.
    void Upload(ecs::World& world);

    // Gibt den GPU-Buffer fuer eine Entity zurueck (ungueltig wenn keine Palette).
    [[nodiscard]] BufferHandle GetBoneBuffer(EntityID entity) const noexcept;

    // Raeumt GPU-Buffer fuer nicht mehr existierende Entities auf.
    void GarbageCollect(const ecs::World& world);

private:
    struct BoneBufferEntry
    {
        renderer::FrameRingBuffer buffers;
        uint32_t                  boneCount = 0u;
        // Last uploaded palette: unchanged poses (edit mode, pause, bind pose) are
        // not written again and keep their copy.
        std::vector<math::Mat4> uploaded;
        std::vector<math::Mat4> drawn;   // palette with SkinComponent::skeletonToMesh applied
    };

    renderer::IDevice&                          m_device;
    const assets::AssetRegistry*                m_registry = nullptr;
    std::unordered_map<EntityID, BoneBufferEntry> m_buffers;

    void DestroyEntry(BoneBufferEntry& entry) noexcept;
};

} // namespace engine::addons::animation
