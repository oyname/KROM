#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/SpriteComponents.hpp
// Components of the 2D addon. Sprites are ordinary entities with a transform:
// they may stand in 3D scenes, and 3D models in 2D scenes. The camera decides
// what the game shows (CameraComponent orthographic + Camera2DComponent).
// =============================================================================
#include "core/Math.hpp"
#include "ecs/ComponentMeta.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace engine::sprite2d {

enum class SpriteBlend : uint8_t
{
    Alpha = 0,
    Additive = 1,   // fire and light; black stays invisible (GXADD in giDX2D)
    Multiply = 2,
};
inline constexpr uint32_t kSpriteBlendCount = 3u;

// How the picture fills the sprite.
enum class SpriteDrawMode : uint8_t
{
    Simple = 0,   // the frame at its own size (pixels per unit of the sheet)
    Sliced = 1,   // 9-slice: corners keep their size, edges and middle stretch to "size"
};

// One picture: a whole image or one frame of a sprite sheet (.sprite).
struct SpriteComponent
{
    std::string image;                    // asset path: picture file or .sprite sheet
    uint32_t    frame = 0u;               // 0 = first frame of the sheet
    math::Vec4  color{1.f, 1.f, 1.f, 1.f};   // sRGB with alpha, multiplies the picture
    bool        flipX = false;
    bool        flipY = false;
    SpriteBlend blend = SpriteBlend::Alpha;
    std::string sortingLayer = "Default"; // names in the project, unknown = Default
    int32_t     order = 0;                // within the layer, higher is in front
    bool        visible = true;
    SpriteDrawMode drawMode = SpriteDrawMode::Simple;
    math::Vec2  size{1.f, 1.f};           // Sliced: width and height in world units

    bool operator==(const SpriteComponent& o) const noexcept
    {
        return image == o.image && frame == o.frame && color == o.color && flipX == o.flipX && flipY == o.flipY &&
               blend == o.blend && sortingLayer == o.sortingLayer && order == o.order && visible == o.visible &&
               drawMode == o.drawMode && size.x == o.size.x && size.y == o.size.y;
    }
};

// How a camera shows 2D: a virtual resolution the game works in, scaled to the
// window. Lives next to an orthographic CameraComponent.
enum class Stretch2D : uint8_t
{
    Pixel = 0,    // whole multiples only (x2, x3 ...); sharp pixel art
    Fit = 1,      // the whole virtual area is always visible
    Expand = 2,   // height fixed, wider windows show more of the world
};

struct Camera2DComponent
{
    uint32_t  virtualWidth = 640u;
    uint32_t  virtualHeight = 480u;
    Stretch2D stretch = Stretch2D::Fit;
    float     pixelsPerUnit = 100.f;   // world unit = this many virtual pixels
    bool      pixelSnap = true;        // sprites on whole virtual pixels

    bool operator==(const Camera2DComponent&) const = default;
};

// Plays clips of the sprite's sheet (next to a SpriteComponent): sets its frame.
struct SpriteAnimatorComponent
{
    std::string clip;              // clip started at Play / by PlaySpriteClip
    bool        playOnStart = true;
    float       speed = 1.f;       // 2 = twice as fast, 0 = stopped

    // Runtime, not saved.
    std::string playing;           // clip that runs now; empty = none
    uint32_t    step = 0u;         // index into the clip's frames
    float       time = 0.f;        // seconds into the current step
    bool        started = false;   // playOnStart was handled
    bool        finished = false;  // a clip without loop reached its end
    bool        stepEntered = false; // events of the current step were sent

    bool operator==(const SpriteAnimatorComponent&) const = default;
};

// One shape of a 2D collider, in world units around the entity's position
// (y up), turned and scaled with it. With a sprite the shapes follow its flip.
enum class Collider2DShapeType : uint8_t { Rect = 0, Circle = 1, Polygon = 2, Pixel = 3 };
inline constexpr uint32_t kCollider2DShapeTypeCount = 4u;

struct Collider2DShape
{
    Collider2DShapeType type = Collider2DShapeType::Rect;
    math::Vec2 offset{};                 // centre (Rect, Circle) or shift of the points (Polygon)
    math::Vec2 size{1.f, 1.f};           // Rect: width and height
    float radius = 0.5f;                 // Circle
    std::vector<math::Vec2> points;      // Polygon: convex, counter-clockwise (3..16)
    // Pixel: the solid pixels of the sprite's current frame (no other fields).
    bool operator==(const Collider2DShape& o) const noexcept
    {
        if (type != o.type || offset.x != o.offset.x || offset.y != o.offset.y || size.x != o.size.x ||
            size.y != o.size.y || radius != o.radius || points.size() != o.points.size())
            return false;
        for (size_t i = 0; i < points.size(); ++i)
            if (points[i].x != o.points[i].x || points[i].y != o.points[i].y)
                return false;
        return true;
    }
};
inline constexpr size_t kCollider2DMaxPoints = 16u;

// 2D collision without a physics engine: overlaps, queries and enter/exit events.
struct Collider2DComponent
{
    std::vector<Collider2DShape> shapes;   // empty = the rectangle of the sprite's frame
    bool     trigger = false;              // reported, but meant to be walked through
    uint32_t layer = 0u;                   // collision layer 0..31
    uint32_t mask = 0xFFFFFFFFu;           // layers it collides with (bit n = layer n)
    bool operator==(const Collider2DComponent&) const = default;
};
inline constexpr uint32_t kCollider2DLayerCount = 32u;

// Physics through Jolt (only in builds with physics): the entity becomes a body
// that stays in the sprite plane (moves in X/Y, turns about Z). Its solid
// Collider2D shapes (and those of children without their own body) are its form;
// trigger colliders stay 2D collision only.
enum class Body2DType : uint8_t
{
    Static = 0,      // never moves, only blocks
    Dynamic = 1,     // gravity, forces, collisions
    Kinematic = 2,   // follows the transform (script), pushes dynamic bodies away
};
struct Rigidbody2DComponent
{
    Body2DType type = Body2DType::Dynamic;
    bool  enabled = true;
    float mass = 1.f;             // kg
    float friction = 0.5f;
    float restitution = 0.f;      // 0 = no bounce, 1 = fully elastic
    float linearDamping = 0.05f;
    float angularDamping = 0.05f;
    float gravityScale = 1.f;
    bool  fixedRotation = false;  // does not turn (platformer figures)
    bool operator==(const Rigidbody2DComponent&) const = default;
};

// A grid of tiles from one tile set: a picture or a .sprite sheet whose frames
// are the tiles (frame size = tile size). The entity's position is the top left
// corner of cell 0,0; rows go down. With a Collider2DComponent without shapes
// every filled cell is solid (runs of a row become one rectangle).
inline constexpr int32_t kTileEmpty = -1;
struct TilemapComponent
{
    std::string tileset;                  // asset path: picture or .sprite sheet
    uint32_t    columns = 16u;
    uint32_t    rows = 16u;
    std::vector<int32_t> tiles;           // columns * rows, row by row; kTileEmpty = no tile
    math::Vec4  color{1.f, 1.f, 1.f, 1.f};   // sRGB with alpha
    std::string sortingLayer = "Default";
    int32_t     order = 0;
    bool        visible = true;

    [[nodiscard]] int32_t At(uint32_t column, uint32_t row) const noexcept
    {
        const size_t i = static_cast<size_t>(row) * columns + column;
        return column < columns && row < rows && i < tiles.size() ? tiles[i] : kTileEmpty;
    }
    // Resizes the grid, keeping what stays inside it.
    void Resize(uint32_t newColumns, uint32_t newRows)
    {
        std::vector<int32_t> next(static_cast<size_t>(newColumns) * newRows, kTileEmpty);
        for (uint32_t r = 0; r < std::min(rows, newRows); ++r)
            for (uint32_t c = 0; c < std::min(columns, newColumns); ++c)
                next[static_cast<size_t>(r) * newColumns + c] = At(c, r);
        columns = newColumns;
        rows = newRows;
        tiles = std::move(next);
    }
    bool Set(uint32_t column, uint32_t row, int32_t tile)
    {
        if (column >= columns || row >= rows)
            return false;
        if (tiles.size() != static_cast<size_t>(columns) * rows)
            tiles.resize(static_cast<size_t>(columns) * rows, kTileEmpty);
        tiles[static_cast<size_t>(row) * columns + column] = tile < 0 ? kTileEmpty : tile;
        return true;
    }
    bool operator==(const TilemapComponent&) const = default;
};
inline constexpr uint32_t kTilemapMaxCells = 1024u;   // per side

// 2D light (doc/PLAN_2D.md, step 8). As soon as one light is in the scene, the
// sprites of lit sorting layers are lit: by the sum of the global lights
// (ambient; none = dark) plus the point lights near them. Without any light the
// sprites stay as they are. Additive sprites are light themselves and stay unlit.
enum class Light2DType : uint8_t { Point = 0, Global = 1 };
struct Light2DComponent
{
    Light2DType type = Light2DType::Point;
    math::Vec4  color{1.f, 1.f, 1.f, 1.f};   // sRGB, alpha unused
    float intensity = 1.f;
    float radius = 2.f;      // Point: world units to where the light ends
    float falloff = 1.f;     // Point: 1 = soft towards the edge, higher = shorter core
    float height = 0.5f;     // Point: above the plane, for normal maps
    bool  enabled = true;
    // Point: objects with a ShadowCaster2DComponent block it (hard shadows).
    bool  shadows = false;
    float shadowStrength = 0.85f;   // 0 = no darkening, 1 = black
    bool operator==(const Light2DComponent&) const = default;
};
inline constexpr uint32_t kMaxSpriteLights = 16u;   // point lights per view
inline constexpr uint32_t kMaxShadowSegments = 256u;   // shadow edges per view, all lights together

// Blocks point lights with shadows: its form is its Collider2D shapes, without
// a collider the sprite's rectangle or the solid tiles of its tilemap. Without
// selfShadow the object's own picture stays lit (only what lies behind darkens).
struct ShadowCaster2DComponent
{
    bool enabled = true;
    bool selfShadow = false;
    bool operator==(const ShadowCaster2DComponent&) const = default;
};

inline void RegisterSprite2DComponents(ecs::ComponentMetaRegistry& registry)
{
    ecs::RegisterComponent<Collider2DComponent>(registry, "Collider2DComponent");
    ecs::RegisterComponent<SpriteComponent>(registry, "SpriteComponent");
    ecs::RegisterComponent<Camera2DComponent>(registry, "Camera2DComponent");
    ecs::RegisterComponent<SpriteAnimatorComponent>(registry, "SpriteAnimatorComponent");
    ecs::RegisterComponent<Rigidbody2DComponent>(registry, "Rigidbody2DComponent");
    ecs::RegisterComponent<TilemapComponent>(registry, "TilemapComponent");
    ecs::RegisterComponent<Light2DComponent>(registry, "Light2DComponent");
    ecs::RegisterComponent<ShadowCaster2DComponent>(registry, "ShadowCaster2DComponent");
}

} // namespace engine::sprite2d
