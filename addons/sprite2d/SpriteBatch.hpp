#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/SpriteBatch.hpp
// Turns the sprites of a world into sorted quads and draw batches. CPU only,
// no GPU: the renderer uploads the result, tests check it directly.
//
// Order (back to front): sorting layer, then within a layer with Y-Sort the
// lower sprite in front, then "order", then the entity id. The last key makes
// sprites with equal keys keep their order from frame to frame, so they never
// flicker. Sprites test against the depth of the 3D scene but do not write it.
// =============================================================================
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteSheet.hpp"
#include "core/Math.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace engine::ecs { class World; }

namespace engine::sprite2d {

// One sorting layer of the project. Default: a single layer "Default".
struct SpriteLayer
{
    std::string name;
    bool ySort = false;   // top-down and isometric games: lower sprites in front
    bool lit = true;      // reserved for 2D light; unlit layers (background, UI) skip it
};

struct SpriteLayers
{
    std::vector<SpriteLayer> layers{SpriteLayer{"Default"}};
    // Names of the 32 collision layers (Collider2DComponent::layer), same file;
    // an empty name is an unused layer. Editor help only: the engine uses numbers.
    std::array<std::string, 32> collisionNames{"Default"};
    // Index of a layer by name; unknown names go to the first layer.
    [[nodiscard]] uint32_t IndexOf(const std::string& name) const noexcept;
    bool operator==(const SpriteLayers&) const = default;
};
inline bool operator==(const SpriteLayer& a, const SpriteLayer& b) noexcept
{
    return a.name == b.name && a.ySort == b.ySort && a.lit == b.lit;
}

// The sorting layers of a project: this file at the asset root (JSON). The
// editor writes it, the runtime reads it; without it there is only "Default".
inline constexpr const char* kSpriteLayersFile = "sorting_layers.json";
[[nodiscard]] std::string WriteSpriteLayers(const SpriteLayers& layers);
// Empty names are dropped, duplicates keep the first; nullopt when the text is no layer list.
[[nodiscard]] std::optional<SpriteLayers> ReadSpriteLayers(const std::string& json, std::string* error = nullptr);

// Which pixels of a picture are solid (alpha >= threshold, colour key off), for
// pixel-exact collision. One bit per pixel, rows from the top.
struct SpriteAlphaMask
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint64_t> bits;
    [[nodiscard]] bool Test(uint32_t x, uint32_t y) const noexcept
    {
        if (x >= width || y >= height)
            return false;
        const size_t i = static_cast<size_t>(y) * width + x;
        return (bits[i >> 6u] >> (i & 63u)) & 1u;
    }
};
inline constexpr uint8_t kSpriteMaskAlpha = 128u;
// RGBA8 pixels (width * height * 4); with colorKey the key colour counts as empty.
[[nodiscard]] SpriteAlphaMask BuildSpriteAlphaMask(uint32_t width, uint32_t height, const uint8_t* rgba,
                                                   const uint8_t* colorKey = nullptr,
                                                   uint8_t threshold = kSpriteMaskAlpha);

// What a picture path of a sprite resolves to: the sheet (a plain picture is a
// sheet with one frame) and the size of its picture.
struct SpritePicture
{
    SpriteSheet sheet;          // sheet.image = the picture file the texture is made from
    uint32_t    width = 0u;
    uint32_t    height = 0u;
    std::shared_ptr<const SpriteAlphaMask> mask;   // null: not known (no pixel collision)

    [[nodiscard]] uint32_t FrameCount() const noexcept
    {
        return width && height ? SpriteFrameCount(sheet, width, height) : 0u;
    }
};

// Where a sprite stands on the 2D plane: position, turn around z and scale x/y
// of its world matrix. Tilts and z do not count (sprites stay flat on z = 0).
struct SpritePlacement2D
{
    float x = 0.f, y = 0.f;
    float angle = 0.f;           // radians, counter-clockwise
    float scaleX = 1.f, scaleY = 1.f;   // scaleY < 0: mirrored
    [[nodiscard]] math::Vec2 Apply(const math::Vec2& local) const noexcept;
    [[nodiscard]] math::Vec2 Inverse(const math::Vec2& world) const noexcept;
    // Use the same local top left for the picture and its shadow geometry.
    void Snap(const math::Vec2& localAnchor, float snapUnit) noexcept;
};
[[nodiscard]] SpritePlacement2D SpritePlacement(const math::Mat4& world) noexcept;
// nullopt: not loaded (yet); the sprite is skipped this frame.
using SpritePictureLookup = std::function<std::optional<SpritePicture>(const std::string& path)>;

struct SpriteVertex
{
    math::Vec3 position;
    float u = 0.f, v = 0.f;
    math::Vec4 color;   // linear, straight alpha
    // Where the picture's right (x, y) and up (z, w) point in the world, unit
    // length: turns the normal map with the sprite (turn, scale sign, flip).
    math::Vec4 axes{1.f, 0.f, 0.f, 1.f};
    // The frame's uv (min u, min v, max u, max v) half a texel inside: the shader
    // clamps to it, so edge pixels never sample the neighbouring frame.
    math::Vec4 uvClamp{0.f, 0.f, 1.f, 1.f};
    // 2D shadows: the shadow caster this picture belongs to (1 ...), whose own
    // edges do not darken it; 0 = none (every shadow edge counts).
    float caster = 0.f;
};

struct SpriteBatch
{
    std::string  texture;   // picture file
    std::string  normalMap; // empty = none
    SpriteFilter filter = SpriteFilter::Point;
    SpriteBlend  blend = SpriteBlend::Alpha;
    bool         lit = false;   // 2D light applies (lights in the scene, lit layer, not additive)
    uint32_t     firstVertex = 0u;
    uint32_t     vertexCount = 0u;
};

// A point light of the view, ready for the shader.
struct SpriteLight
{
    math::Vec2 position{};
    float radius = 1.f;
    float falloff = 1.f;
    math::Vec3 color{1.f, 1.f, 1.f};   // linear, times intensity
    float height = 0.5f;
    // Shadows: its edges in SpriteDrawList::shadowSegments (none = no shadow).
    bool shadows = false;
    float shadowStrength = 0.f;   // 0..1
    uint32_t shadowFirst = 0u, shadowCount = 0u;
};

// One edge of a shadow caster that faces a light, in world units.
struct SpriteShadowSegment
{
    math::Vec2 a{}, b{};
    uint32_t caster = 0u;   // 1 ... (SpriteVertex::caster)
};

struct SpriteDrawList
{
    std::vector<SpriteVertex> vertices;   // 6 per quad
    std::vector<SpriteBatch>  batches;
    uint32_t spriteCount = 0u;   // sprites and tilemaps drawn
    uint32_t quadCount = 0u;     // a sliced sprite has 9, a tilemap one per tile
    // 2D light: on as soon as one enabled Light2DComponent is in the scene.
    bool lighting = false;
    math::Vec3 ambient{};        // sum of the global lights, linear
    std::vector<SpriteLight> lights;   // at most kMaxSpriteLights, strongest first
    std::vector<SpriteShadowSegment> shadowSegments;   // at most kMaxShadowSegments
    void Clear()
    {
        vertices.clear(); batches.clear(); spriteCount = 0u; quadCount = 0u;
        lighting = false; ambient = {}; lights.clear(); shadowSegments.clear();
    }
};

struct SpriteBuildOptions
{
    // > 0: corners land on whole multiples of this (world units of one virtual
    // pixel) for sharp pixel art. 0 = off.
    float snapUnit = 0.f;
    // Seconds for animated tiles (SpriteTileInfo::animation); 0 = first frame.
    float time = 0.f;
};

// Size of a sprite in its local units: the frame (Simple) or "size" (Sliced).
[[nodiscard]] math::Vec2 SpriteLocalSize(const SpriteComponent& sprite, const SpritePicture& picture,
                                         const SpriteFrameRect& frame) noexcept;

// The four corners of a sprite in the world (top left, top right, bottom left,
// bottom right) and the frame it shows; false when nothing is drawn. A sliced
// sprite gives its outer corners.
struct SpriteQuad
{
    math::Vec3 corners[4];
    SpriteFrameRect frame;
};
[[nodiscard]] bool BuildSpriteQuad(const SpriteComponent& sprite, const SpritePicture& picture,
                                   const math::Mat4& world, float snapUnit, SpriteQuad& out) noexcept;

// sRGB colour (component) to linear for the HDR scene.
[[nodiscard]] math::Vec4 SpriteColorToLinear(const math::Vec4& srgb) noexcept;

// The 9 parts of a sliced sprite (row by row from the top left): corners and
// uv of each; false when nothing is drawn. Borders that do not fit shrink.
[[nodiscard]] bool BuildSlicedQuads(const SpriteComponent& sprite, const SpritePicture& picture,
                                    const math::Mat4& world, float snapUnit, std::array<SpriteQuad, 9>& out) noexcept;

// Size of one tile of a tilemap in world units (frame size of the tile set).
[[nodiscard]] math::Vec2 TileSize2D(const SpritePicture& tileset) noexcept;

// Collects visible sprites and tilemaps (active and visible in the hierarchy,
// with a world transform) and the 2D lights.
void BuildSpriteDrawList(const ecs::World& world, const SpriteLayers& layers, const SpritePictureLookup& lookup,
                         const SpriteBuildOptions& options, SpriteDrawList& out);

} // namespace engine::sprite2d
