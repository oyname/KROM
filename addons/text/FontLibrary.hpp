#pragma once
// =============================================================================
// KROM Engine - addons/text/FontLibrary.hpp
// Fonts (.ttf, .otf) by file and a glyph atlas for any size. CPU only.
//
// FontFace gives metrics relative to the text size, so text breaks and aligns the
// same at every resolution. GlyphAtlas rasterizes glyphs on demand in the pixel
// size they appear in on screen: text stays sharp at 4K, and every character
// of the font is available. "Size" is the line height (ascent - descent), as in
// TextRenderer.
// =============================================================================
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine::addons::text {

// Next code point of UTF-8 text from index (moved on). Invalid bytes give U+FFFD.
[[nodiscard]] uint32_t DecodeUtf8(std::string_view text, size_t& index) noexcept;

class FontFace
{
public:
    FontFace();
    ~FontFace();
    FontFace(const FontFace&) = delete;
    FontFace& operator=(const FontFace&) = delete;

    bool LoadFromFile(const std::filesystem::path& path);
    bool LoadFromMemory(std::vector<uint8_t> data);

    // All values for size 1; multiply by the text size.
    [[nodiscard]] float Ascent() const noexcept { return m_ascent; }
    [[nodiscard]] float LineHeight() const noexcept { return m_lineHeight; }
    [[nodiscard]] float Advance(uint32_t codepoint) const;
    [[nodiscard]] float Kerning(uint32_t left, uint32_t right) const;
    [[nodiscard]] bool  HasGlyph(uint32_t codepoint) const;

    // Coverage (0..255) of a glyph. left/top: offset of the bitmap from the pen on
    // the baseline, y down. shiftX: sub-pixel position of the pen, 0..1.
    // False if the glyph has no outline (space).
    bool Rasterize(uint32_t codepoint, float pixelSize, float shiftX, std::vector<uint8_t>& coverage,
                   int& width, int& height, int& left, int& top) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    float m_ascent = 0.f;
    float m_lineHeight = 0.f;
    float m_unitsToSize = 0.f;
    mutable std::unordered_map<uint32_t, float> m_advances;
    mutable std::unordered_map<uint64_t, float> m_kerning;   // left << 32 | right
};

// Fonts by asset path. An empty or unusable path gives the default font.
class FontLibrary
{
public:
    void SetAssetRoot(const std::filesystem::path& root);
    // Files tried in this order for the default font.
    void SetDefaultCandidates(std::vector<std::filesystem::path> candidates);
    // nullptr only if not even a default font was found.
    [[nodiscard]] const FontFace* Get(const std::string& assetPath);
    // True if the path itself is usable (no fallback to the default font).
    [[nodiscard]] bool IsUsable(const std::string& assetPath);
    [[nodiscard]] const FontFace* Default() { return Get({}); }
    // Tries fonts that were not usable again once their file has changed. Call it now
    // and then; it only looks at the files of missing fonts.
    void RetryMissing();
    // Changes whenever faces are dropped: pointers and glyphs are then out of date.
    [[nodiscard]] uint32_t Generation() const noexcept { return m_generation; }

private:
    struct Entry
    {
        std::unique_ptr<FontFace> face;            // null = not usable
        std::filesystem::path path;
        std::filesystem::file_time_type written{};  // of the file that was not usable
        uintmax_t bytes = 0u;
    };
    void Clear();
    const FontFace* Find(const std::string& assetPath);

    std::filesystem::path m_root;
    std::vector<std::filesystem::path> m_candidates;
    std::unordered_map<std::string, Entry> m_faces;
    std::unique_ptr<FontFace> m_default;
    bool m_defaultTried = false;
    uint32_t m_generation = 1u;
};

// Default font of a game: fonts/default.ttf of the project, then of the engine, then a
// font of the system.
[[nodiscard]] std::vector<std::filesystem::path> DefaultFontCandidates(const std::filesystem::path& assetRoot,
                                                                       const std::filesystem::path& engineRoot);

struct AtlasGlyph
{
    int  x = 0, y = 0;             // texels in the atlas
    int  width = 0, height = 0;    // 0 = nothing to draw
    int  left = 0, top = 0;        // pixels from the pen on the baseline, y down
};

// One R8 texture with glyphs of all fonts and sizes.
class GlyphAtlas
{
public:
    static constexpr uint32_t kInitialSize = 512u;
    static constexpr uint32_t kMaxSize = 4096u;

    // Start of a frame. Empties an atlas that overflowed in the last one, so
    // sizes no longer in use give their space back.
    void BeginFrame(uint32_t fontGeneration);

    // outlinePixels > 0: the glyph widened by that radius (text outline).
    // nullptr if the atlas is full; it is rebuilt with the next frame.
    const AtlasGlyph* Get(const FontFace& face, uint32_t codepoint, float pixelSize, float penFraction,
                          float outlinePixels = 0.f);

    [[nodiscard]] uint32_t Size() const noexcept { return m_size; }
    [[nodiscard]] const std::vector<uint8_t>& Pixels() const noexcept { return m_pixels; }
    // Counts up with every change of the pixels.
    [[nodiscard]] uint64_t Revision() const noexcept { return m_revision; }
    [[nodiscard]] bool Overflowed() const noexcept { return m_overflowed; }

    // The sub-pixel step used for a pen position (0, 1/4, 1/2, 3/4).
    [[nodiscard]] static int SubPixelStep(float penFraction) noexcept;

private:
    struct Key
    {
        const FontFace* face;
        uint32_t codepoint;
        uint32_t size;      // quarter pixels
        uint16_t outline;   // quarter pixels
        uint16_t step;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash { size_t operator()(const Key& k) const noexcept; };

    void Reset();
    bool Place(int width, int height, int& x, int& y);
    void Grow();

    std::unordered_map<Key, AtlasGlyph, KeyHash> m_glyphs;
    std::vector<uint8_t> m_pixels;
    uint32_t m_size = 0u;
    int m_shelfX = 0, m_shelfY = 0, m_shelfHeight = 0;
    uint64_t m_revision = 0u;
    uint32_t m_fontGeneration = 0u;
    bool m_overflowed = false;
};

} // namespace engine::addons::text
