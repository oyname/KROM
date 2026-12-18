#pragma once
// =============================================================================
// KROM Engine - addons/shadow/ShadowAtlasCache.hpp
// Cached shadow maps.
//
// Every frame graph (scene view, game view, ...) gets its own pair of
// persistent atlases with the same tile layout:
//   static atlas - depth of the static casters only,
//   main atlas   - what the lighting samples: the static depth copied in,
//                  plus the dynamic casters drawn on top.
//
// Static or dynamic is found automatically (no mobility flag): a caster is
// static once its world matrix has not changed for kStillFrames frames and it
// is not skinned. A main tile whose signature (light view, static tile
// version, dynamic casters) is unchanged keeps last frame's depth.
//
// Sun cascades follow the camera in whole texels. Their static tile is
// addressed with wrap-around (like a clipmap): when the cascade moves, only
// the newly exposed border strips are drawn, the rest is reused. The static
// tile keeps its own depth range (covering every static caster), and the copy
// into the main tile converts it into the cascade's current range.
//
// Never cached: skinned casters and frames with shader variants compiling.
// KROM_SHADOW_CACHE=0 switches the cache off.
// =============================================================================
#include "core/Math.hpp"
#include "renderer/RenderWorldViews.hpp"
#include "renderer/RendererTypes.hpp"
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace engine::renderer {
class IDevice;
class ICommandList;
class MaterialSystem;
}

namespace engine::addons::shadow {

// ---- Signatures -------------------------------------------------------------

struct ShadowTileSignature
{
    uint64_t value = 0u;
    // A caster changes every frame (skinning, animated cutout) or the frame is incomplete
    // (shaders compiling): draw the tile, but do not keep it.
    bool cacheable = true;
};

// `salt` mixes in further state (e.g. the static tile version).
[[nodiscard]] ShadowTileSignature ComputeShadowTileSignature(
    const math::Mat4& adjustedViewProj,
    uint32_t atlasX, uint32_t atlasY, uint32_t tileSize,
    const renderer::DrawList& casters,
    const renderer::RenderQueue& queue,
    const renderer::MaterialSystem* materials,
    bool shadersCompiling,
    uint64_t salt = 0u) noexcept;

// ---- Static / dynamic casters -------------------------------------------------

class ShadowCasterMotionTracker
{
public:
    static constexpr uint64_t kStillFrames = 30u;

    // Splits `list` into static and dynamic items (order kept) and returns the
    // signature of the whole static set. A new caster starts dynamic.
    uint64_t Classify(const renderer::DrawList& list,
                      const renderer::RenderQueue& queue,
                      const renderer::MaterialSystem* materials,
                      uint64_t frame,
                      renderer::DrawList& outStatic,
                      renderer::DrawList& outDynamic);

    void Clear() noexcept { m_motion.clear(); }

private:
    struct Motion
    {
        uint64_t matrixHash = 0u;
        uint64_t lastChange = 0u;
        uint64_t lastSeen = 0u;
    };
    std::unordered_map<uint64_t, Motion> m_motion;
};

// ---- Scrolling (sun cascades) -----------------------------------------------

// Pixel rectangle [x0, x1) x [y0, y1) inside one tile.
struct ShadowTileRect
{
    uint32_t x0 = 0u, y0 = 0u, x1 = 0u, y1 = 0u;
    [[nodiscard]] bool Empty() const noexcept { return x0 >= x1 || y0 >= y1; }
};

struct ShadowScroll
{
    bool compatible = false;   // same orientation and size: the static tile can be reused
    int32_t dx = 0;            // content moved: new pixel p shows what old pixel p + d showed
    int32_t dy = 0;
};

// Compares the view-projection the static tile was drawn with (moved along by
// ScrollShadowReference) with the
// current one (both already clip-space adjusted). Orthographic views may move
// by whole texels; any other change, and perspective views that changed at
// all, are not compatible.
[[nodiscard]] ShadowScroll ComputeShadowScroll(const math::Mat4& referenceViewProj,
                                               const math::Mat4& currentViewProj,
                                               uint32_t tileSize) noexcept;

// The reference after a scroll: moved by exactly the scrolled texels, so the
// remainder below one texel stays visible to the next ComputeShadowScroll.
[[nodiscard]] math::Mat4 ScrollShadowReference(const math::Mat4& referenceViewProj,
                                               const ShadowScroll& scroll,
                                               uint32_t tileSize) noexcept;

// Pixels of the current window that were outside the old one after a move by
// (dx, dy). At most two non-overlapping rectangles.
void ComputeExposedShadowStrips(int32_t dx, int32_t dy, uint32_t tileSize,
                                std::vector<ShadowTileRect>& out);

// A rectangle of the current window, split where its wrapped position in the
// static tile crosses the tile edge. dstX/dstY: tile-local wrapped origin.
struct ShadowWrappedPiece
{
    ShadowTileRect window;
    uint32_t dstX = 0u;
    uint32_t dstY = 0u;
};
void SplitShadowRectAtWrap(const ShadowTileRect& rect, uint32_t wrapX, uint32_t wrapY,
                           uint32_t tileSize, std::vector<ShadowWrappedPiece>& out);

// Clip-space matrix that stretches the window part `rect` over the whole
// viewport (rect in tile pixels, y down like the rasterizer: py = (1-ndc.y)/2*N).
[[nodiscard]] math::Mat4 MakeShadowCropMatrix(const ShadowTileRect& rect, uint32_t tileSize) noexcept;

// viewProj with its depth row replaced.
[[nodiscard]] math::Mat4 ReplaceDepthRow(const math::Mat4& viewProj, const math::Vec4& depthRow) noexcept;
[[nodiscard]] math::Vec4 GetDepthRow(const math::Mat4& viewProj) noexcept;

// Depth row of the static tile of an orthographic view: same direction as the
// view's, range widened to every static caster (and the view's own 0..1).
[[nodiscard]] math::Vec4 ComputeStaticDepthRow(const math::Mat4& viewProj,
                                               const renderer::DrawList& staticCasters) noexcept;

// Converts static depth into the current view's depth: d = ds * scale + bias.
struct ShadowDepthRemap
{
    float scale = 1.0f;
    float bias = 0.0f;
};
[[nodiscard]] ShadowDepthRemap ComputeShadowDepthRemap(const math::Vec4& staticDepthRow,
                                                       const math::Vec4& currentDepthRow) noexcept;

// ---- Cache --------------------------------------------------------------------

class ShadowAtlasCache
{
public:
    static constexpr uint32_t kMaxOwners = 4u;

    struct Tile
    {
        uint32_t x = 0u;
        uint32_t y = 0u;
        uint32_t size = 0u;
        uint64_t signature = 0u;
    };

    struct StaticTile
    {
        uint32_t x = 0u;
        uint32_t y = 0u;
        uint32_t size = 0u;
        bool valid = false;
        uint64_t staticSignature = 0u;
        math::Mat4 referenceViewProj = math::Mat4::Identity();
        math::Vec4 depthRow{};
        uint32_t wrapX = 0u;
        uint32_t wrapY = 0u;
        uint64_t version = 0u;
    };

    // What the static pass decided for one shadow view; read by the main pass.
    struct ViewPlan
    {
        bool hasStatic = false;
        bool cacheable = false;
        uint32_t wrapX = 0u;
        uint32_t wrapY = 0u;
        ShadowDepthRemap remap{};
        uint64_t staticVersion = 0u;
    };

    struct Atlas
    {
        uint32_t size = 0u;
        std::weak_ptr<const void> owner;
        uint64_t viewKey = 0u;
        bool free = false;
        uint64_t lastUse = 0u;
        RenderTargetHandle renderTarget;
        TextureHandle depthTexture;
        RenderTargetHandle staticRenderTarget;
        TextureHandle staticDepthTexture;

        std::vector<Tile> tiles;
        std::vector<StaticTile> staticTiles;
        uint64_t staticVersionCounter = 0u;

        ShadowCasterMotionTracker motion;
        uint64_t frame = 0u;
        renderer::DrawList staticCasters;
        renderer::DrawList dynamicCasters;
        std::vector<ViewPlan> plans;

        // True if the tile at this rectangle still holds `signature`.
        [[nodiscard]] bool IsTileValid(uint32_t x, uint32_t y, uint32_t tileSize,
                                       uint64_t signature) const noexcept;
        // The tile was drawn: drop every entry it overlapped, then remember it
        // (only when cacheable).
        void StoreTile(uint32_t x, uint32_t y, uint32_t tileSize,
                       uint64_t signature, bool cacheable);

        [[nodiscard]] StaticTile& FindOrAddStaticTile(uint32_t x, uint32_t y, uint32_t tileSize);

        void ResetContent() noexcept;
    };

    ShadowAtlasCache();

    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }

    // Atlases of one view (`owner` = its frame graph stage, `viewKey` = the
    // view within it) with this edge length. A slot whose owner is gone, or
    // that was not used for kStaleUses uses, is reused; atlases are only
    // destroyed by Release, because cached frame graphs keep their handles.
    // Null if all slots are taken.
    [[nodiscard]] Atlas* Acquire(renderer::IDevice& device, uint32_t size,
                                 const std::shared_ptr<const void>& owner, uint64_t viewKey);

    // Marks the atlas as used now (called each frame it renders).
    void Touch(Atlas& atlas) noexcept { atlas.lastUse = ++m_useCounter; }

    static constexpr uint64_t kStaleUses = 240u;

    // Clear and copy pipelines. False: the cache cannot be used.
    bool EnsurePipelines(renderer::IDevice& device);

    // Writes depth 1 into the current viewport (one tile or strip).
    void ClearViewport(renderer::ICommandList& cmd) const;

    // Fills the current viewport (one main tile) from the static atlas.
    // The constants (ShadowCopyConstants) must already be bound to b2.
    void CopyStaticIntoViewport(renderer::ICommandList& cmd, TextureHandle staticDepth) const;

    // Destroys the atlases and pipelines on the device they were made on.
    void Release() noexcept;

private:
    bool m_enabled = true;
    uint64_t m_useCounter = 0u;
    renderer::IDevice* m_device = nullptr;
    std::vector<std::unique_ptr<Atlas>> m_atlases;
    ShaderHandle m_clearVs;
    ShaderHandle m_copyVs;
    ShaderHandle m_copyPs;
    PipelineHandle m_clearPipeline;
    PipelineHandle m_copyPipeline;
    bool m_pipelinesFailed = false;
};

// Constants of the static-to-main copy (register b2).
struct alignas(16) ShadowCopyConstants
{
    float tile[4];     // x, y = tile origin in the atlas, z = tile size
    float wrap[4];     // x, y = wrap offset of the static tile
    float depth[4];    // x = scale, y = bias (current depth = static * scale + bias)
};

} // namespace engine::addons::shadow
