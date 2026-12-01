#pragma once
// =============================================================================
// KROM Engine - addons/shadow/ShadowAtlasCache.hpp
// Cached shadow maps: the shadow atlas lives across frames, and a tile is only
// cleared and drawn again when its content would change.
//
// Like the page invalidation of Unreal's virtual shadow maps, there is no
// static/movable flag: every tile keeps a signature of what it holds (light
// view-projection, tile rectangle, and every caster with mesh, material
// revision and world matrix). A tile whose signature is unchanged keeps last
// frame's depth. Skinned casters and frames with shader variants still
// compiling are never cached. KROM_SHADOW_CACHE=0 switches the cache off.
// =============================================================================
#include "core/Math.hpp"
#include "renderer/RenderWorldViews.hpp"
#include "renderer/RendererTypes.hpp"
#include <cstdint>
#include <memory>
#include <vector>

namespace engine::renderer {
class IDevice;
class ICommandList;
class MaterialSystem;
}

namespace engine::addons::shadow {

struct ShadowTileSignature
{
    uint64_t value = 0u;
    // A caster changes every frame (skinning) or the frame is incomplete
    // (shaders compiling): draw the tile, but do not keep it.
    bool cacheable = true;
};

[[nodiscard]] ShadowTileSignature ComputeShadowTileSignature(
    const math::Mat4& adjustedViewProj,
    uint32_t atlasX, uint32_t atlasY, uint32_t tileSize,
    const renderer::DrawList& casters,
    const renderer::RenderQueue& queue,
    const renderer::MaterialSystem* materials,
    bool shadersCompiling) noexcept;

class ShadowAtlasCache
{
public:
    struct Atlas
    {
        struct Tile
        {
            uint32_t x = 0u;
            uint32_t y = 0u;
            uint32_t size = 0u;
            uint64_t signature = 0u;
        };

        uint32_t size = 0u;
        RenderTargetHandle renderTarget;
        TextureHandle depthTexture;
        std::vector<Tile> tiles;

        // True if the tile at this rectangle still holds `signature`.
        [[nodiscard]] bool IsTileValid(uint32_t x, uint32_t y, uint32_t tileSize,
                                       uint64_t signature) const noexcept;
        // The tile was drawn: drop every entry it overlapped, then remember it
        // (only when cacheable).
        void StoreTile(uint32_t x, uint32_t y, uint32_t tileSize,
                       uint64_t signature, bool cacheable);
    };

    ShadowAtlasCache();

    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }

    // Atlas of this edge length; created on first use. Atlases stay alive
    // until Release, because cached frame graphs keep their handles.
    [[nodiscard]] Atlas* Acquire(renderer::IDevice& device, uint32_t size);

    // Creates the pipeline that clears one tile. False: the cache cannot be
    // used (tiles could not be cleared), render without it.
    bool EnsureClearPipeline(renderer::IDevice& device);

    // Writes depth 1 into the current viewport (one tile).
    void ClearViewport(renderer::ICommandList& cmd) const;

    // Destroys the atlases and the clear pipeline on the device they were made on.
    void Release() noexcept;

private:

    bool m_enabled = true;
    renderer::IDevice* m_device = nullptr;
    std::vector<std::unique_ptr<Atlas>> m_atlases;
    ShaderHandle m_clearVs;
    PipelineHandle m_clearPipeline;
    bool m_clearPipelineFailed = false;
};

} // namespace engine::addons::shadow
