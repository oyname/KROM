#pragma once
// Per-view slots published during extraction for scene shading.
// An invalid handle explicitly clears a binding left by an earlier view.
#include "renderer/RendererTypes.hpp"
#include <array>
#include <cstdint>

namespace engine::renderer {

struct SceneTextureBinding
{
    uint32_t      slot = 0u;           // TexSlots value, e.g. TexSlots::FeatureCube0
    TextureHandle texture = TextureHandle::Invalid();
};

struct SceneBindings
{
    static constexpr const char* kFrameDataName = "forward.scene_bindings";
    static constexpr uint32_t kMaxTextures = 4u;

    std::array<SceneTextureBinding, kMaxTextures> textures{};
    uint32_t textureCount = 0u;

    // Sets the texture for a slot, replacing an earlier entry for the same slot.
    bool SetTexture(uint32_t slot, TextureHandle texture) noexcept
    {
        for (uint32_t i = 0u; i < textureCount; ++i)
        {
            if (textures[i].slot == slot)
            {
                textures[i].texture = texture;
                return true;
            }
        }
        if (textureCount >= kMaxTextures)
            return false;
        textures[textureCount++] = SceneTextureBinding{ slot, texture };
        return true;
    }

    void Clear() noexcept { textureCount = 0u; }
};

} // namespace engine::renderer
