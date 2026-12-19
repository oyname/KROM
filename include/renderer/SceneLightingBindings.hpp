#pragma once
#include "renderer/IDevice.hpp"
#include <array>

namespace engine::renderer {

// Fragment resources prepared per view after extraction. The owning feature
// publishes handles during frame upload. A cached graph always reads this view.
struct SceneLightingBindings
{
    static constexpr const char* kFrameDataName = "scene.lighting_bindings";

    struct Inputs
    {
        std::array<BufferHandle, BufSRVSlots::COUNT> buffers{};
        std::array<TextureHandle, TexSlots::COUNT> textures{};
        uint32_t bufferMask = 0u;
        uint32_t textureMask = 0u;

        void Set(uint32_t slot, BufferHandle handle) noexcept
        {
            if (slot >= buffers.size())
                return;
            buffers[slot] = handle;
            bufferMask |= 1u << slot;
        }
        void Set(uint32_t slot, TextureHandle handle) noexcept
        {
            if (slot >= textures.size())
                return;
            textures[slot] = handle;
            textureMask |= 1u << slot;
        }
        void Bind(ICommandList& cmd) const
        {
            static_assert(BufSRVSlots::COUNT <= 32 && TexSlots::COUNT <= 32);
            for (uint32_t slot = 0u; slot < buffers.size(); ++slot)
                if (bufferMask & (1u << slot))
                    cmd.SetShaderResource(slot, buffers[slot], ShaderStageMask::Fragment);
            for (uint32_t slot = 0u; slot < textures.size(); ++slot)
                if (textureMask & (1u << slot))
                    cmd.SetShaderResource(slot, textures[slot], ShaderStageMask::Fragment);
        }
    };
    mutable Inputs gpu;
};

} // namespace engine::renderer
