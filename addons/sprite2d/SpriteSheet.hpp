#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/SpriteSheet.hpp
// A sprite sheet (.sprite, JSON): one picture cut into frames of the same size,
// row by row from the top left, like loadanimimage() in giDX2D. A plain picture
// file is a sheet with one frame.
// =============================================================================
#include "core/Math.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace engine::sprite2d {

enum class SpriteFilter : uint8_t
{
    Point = 0,    // pixel art: hard pixels
    Linear = 1,
};

// A named event on one step of a clip (footstep, shot ...): fired when the clip
// reaches that step. Scripts and the wrapper ask for it in the same frame.
struct SpriteClipEvent
{
    uint32_t    step = 0u;   // index into SpriteClip::frames
    std::string name;
    bool operator==(const SpriteClipEvent&) const = default;
};

// An animation of the sheet: frames in the order they play.
struct SpriteClip
{
    std::string           name;
    std::vector<uint32_t> frames;      // frame numbers of the sheet; empty = all frames in order
    float                 fps = 8.f;
    bool                  loop = true;
    std::vector<SpriteClipEvent> events;
    bool operator==(const SpriteClip&) const = default;
};

struct SpriteSheet
{
    std::string image;               // picture, relative to the asset root
    std::string normalMap;           // 2D light: normal map with the same grid (optional)
    uint32_t    frameWidth = 0u;     // 0 = whole picture
    uint32_t    frameHeight = 0u;
    uint32_t    frameCount = 0u;     // 0 = every cell of the grid
    uint32_t    columns = 0u;        // 0 = as many as fit
    float       pixelsPerUnit = 100.f;
    math::Vec2  pivot{0.5f, 0.5f};   // 0,0 = top left, 1,1 = bottom right
    SpriteFilter filter = SpriteFilter::Point;
    // Colour of old pictures without alpha that counts as transparent.
    bool        useColorKey = false;
    uint8_t     colorKey[3] = {0u, 0u, 0u};
    // 9-slice borders in pixels of a frame (sprites with draw mode Sliced).
    uint32_t    sliceLeft = 0u, sliceTop = 0u, sliceRight = 0u, sliceBottom = 0u;
    std::vector<SpriteClip> clips;  // animations (giDX2D: drawanimimage with a frame counter)

    bool operator==(const SpriteSheet& other) const noexcept;
};

// Where one frame lies in the picture.
struct SpriteFrameRect
{
    uint32_t x = 0u, y = 0u, width = 0u, height = 0u;   // pixels
    float u0 = 0.f, v0 = 0.f, u1 = 1.f, v1 = 1.f;       // 0..1, v from the top
};

// Frames of the sheet for a picture of this size (at least 1).
[[nodiscard]] uint32_t SpriteFrameCount(const SpriteSheet& sheet, uint32_t imageWidth, uint32_t imageHeight) noexcept;
// Frame index is clamped to the frames there are; false when the picture is empty.
[[nodiscard]] bool SpriteFrame(const SpriteSheet& sheet, uint32_t imageWidth, uint32_t imageHeight,
                               uint32_t frame, SpriteFrameRect& out) noexcept;

[[nodiscard]] bool IsSpriteSheetPath(const std::string& path) noexcept;

// The clip of that name, null when the sheet has none.
[[nodiscard]] const SpriteClip* FindSpriteClip(const SpriteSheet& sheet, const std::string& name) noexcept;

// JSON text of a .sprite file and back. Reading fills defaults for missing fields;
// nullopt and error when the text is no sheet.
[[nodiscard]] std::string WriteSpriteSheet(const SpriteSheet& sheet);
[[nodiscard]] std::optional<SpriteSheet> ReadSpriteSheet(const std::string& json, std::string* error = nullptr);

} // namespace engine::sprite2d
