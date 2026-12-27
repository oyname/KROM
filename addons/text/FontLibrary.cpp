#include "platform/AssetFile.hpp"
#include "addons/text/FontLibrary.hpp"

#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
// Static like in TextRenderer.cpp: does not collide with ImGui's copy.
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace engine::addons::text {

uint32_t DecodeUtf8(std::string_view text, size_t& index) noexcept
{
    constexpr uint32_t kReplacement = 0xFFFDu;
    if (index >= text.size())
        return 0u;

    const auto byte = [&](size_t i) { return static_cast<uint8_t>(text[i]); };
    const uint8_t lead = byte(index);
    if (lead < 0x80u)
    {
        ++index;
        return lead;
    }

    uint32_t length = 0u;
    uint32_t codepoint = 0u;
    if ((lead & 0xE0u) == 0xC0u)      { length = 2u; codepoint = lead & 0x1Fu; }
    else if ((lead & 0xF0u) == 0xE0u) { length = 3u; codepoint = lead & 0x0Fu; }
    else if ((lead & 0xF8u) == 0xF0u) { length = 4u; codepoint = lead & 0x07u; }
    else
    {
        ++index;
        return kReplacement;
    }

    if (index + length > text.size())
    {
        index = text.size();
        return kReplacement;
    }
    for (uint32_t i = 1u; i < length; ++i)
    {
        const uint8_t next = byte(index + i);
        if ((next & 0xC0u) != 0x80u)
        {
            index += i;
            return kReplacement;
        }
        codepoint = (codepoint << 6u) | (next & 0x3Fu);
    }
    index += length;
    return codepoint;
}

struct FontFace::Impl
{
    std::vector<uint8_t> data;
    stbtt_fontinfo info{};
};

FontFace::FontFace() = default;
FontFace::~FontFace() = default;

bool FontFace::LoadFromFile(const std::filesystem::path& path)
{
    engine::platform::AssetInput file(path, std::ios::binary);
    if (!file)
        return false;
    return LoadFromMemory({std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()});
}

bool FontFace::LoadFromMemory(std::vector<uint8_t> data)
{
    // stb_truetype reads the table directory without a size check.
    if (data.size() < 512u)
        return false;
    auto impl = std::make_unique<Impl>();
    impl->data = std::move(data);
    const int offset = stbtt_GetFontOffsetForIndex(impl->data.data(), 0);
    if (offset < 0 || !stbtt_InitFont(&impl->info, impl->data.data(), offset))
        return false;
    int ascent = 0, descent = 0, lineGap = 0;
    stbtt_GetFontVMetrics(&impl->info, &ascent, &descent, &lineGap);
    if (ascent - descent <= 0)
        return false;
    m_unitsToSize = 1.f / static_cast<float>(ascent - descent);
    m_ascent = static_cast<float>(ascent) * m_unitsToSize;
    m_lineHeight = static_cast<float>(ascent - descent + lineGap) * m_unitsToSize;
    m_advances.clear();
    m_kerning.clear();
    m_impl = std::move(impl);
    return true;
}

bool FontFace::HasGlyph(uint32_t codepoint) const
{
    return m_impl && stbtt_FindGlyphIndex(&m_impl->info, static_cast<int>(codepoint)) != 0;
}

float FontFace::Advance(uint32_t codepoint) const
{
    if (!m_impl)
        return 0.f;
    const auto [it, added] = m_advances.try_emplace(codepoint, 0.f);
    if (added)
    {
        int advance = 0, bearing = 0;
        stbtt_GetCodepointHMetrics(&m_impl->info, static_cast<int>(codepoint), &advance, &bearing);
        it->second = static_cast<float>(advance) * m_unitsToSize;
    }
    return it->second;
}

float FontFace::Kerning(uint32_t left, uint32_t right) const
{
    if (!m_impl || left == 0u)
        return 0.f;
    const auto [it, added] = m_kerning.try_emplace((static_cast<uint64_t>(left) << 32u) | right, 0.f);
    if (added)
        it->second = static_cast<float>(stbtt_GetCodepointKernAdvance(&m_impl->info, static_cast<int>(left),
                                                                      static_cast<int>(right))) * m_unitsToSize;
    return it->second;
}

bool FontFace::Rasterize(uint32_t codepoint, float pixelSize, float shiftX, std::vector<uint8_t>& coverage,
                         int& width, int& height, int& left, int& top) const
{
    width = height = left = top = 0;
    coverage.clear();
    if (!m_impl || pixelSize <= 0.f)
        return false;
    // Characters the font lacks use its glyph 0 (usually an empty box).
    const int glyph = stbtt_FindGlyphIndex(&m_impl->info, static_cast<int>(codepoint));
    if (stbtt_IsGlyphEmpty(&m_impl->info, glyph))
        return false;
    const float scale = pixelSize * m_unitsToSize;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBoxSubpixel(&m_impl->info, glyph, scale, scale, shiftX, 0.f, &x0, &y0, &x1, &y1);
    width = x1 - x0;
    height = y1 - y0;
    left = x0;
    top = y0;
    if (width <= 0 || height <= 0)
        return false;
    coverage.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0u);
    stbtt_MakeGlyphBitmapSubpixel(&m_impl->info, coverage.data(), width, height, width, scale, scale,
                                  shiftX, 0.f, glyph);
    return true;
}

// ---------------------------------------------------------------------------
// FontLibrary
// ---------------------------------------------------------------------------
void FontLibrary::Clear()
{
    m_faces.clear();
    m_default.reset();
    m_defaultTried = false;
    ++m_generation;
}

void FontLibrary::SetAssetRoot(const std::filesystem::path& root)
{
    if (root == m_root)
        return;
    m_root = root;
    Clear();
}

void FontLibrary::SetDefaultCandidates(std::vector<std::filesystem::path> candidates)
{
    if (candidates == m_candidates)
        return;
    m_candidates = std::move(candidates);
    Clear();
}

namespace {
void FileState(const std::filesystem::path& path, std::filesystem::file_time_type& written, uintmax_t& bytes)
{
    std::error_code ec;
    written = engine::platform::AssetTime(path, ec);
    if (ec)
        written = {};
    bytes = engine::platform::AssetSize(path, ec);
    if (ec)
        bytes = 0u;
}
} // namespace

const FontFace* FontLibrary::Find(const std::string& assetPath)
{
    if (assetPath.empty())
        return nullptr;
    const auto [it, added] = m_faces.try_emplace(assetPath);
    Entry& entry = it->second;
    if (added)
    {
        entry.path = PathFromUtf8(assetPath);
        if (entry.path.is_relative())
            entry.path = m_root / entry.path;
        FileState(entry.path, entry.written, entry.bytes);
        auto face = std::make_unique<FontFace>();
        if (face->LoadFromFile(entry.path))
            entry.face = std::move(face);
        else
            Debug::LogWarning("UI: font '%s' is missing or not usable, the default font is used", assetPath.c_str());
    }
    return entry.face.get();
}

void FontLibrary::RetryMissing()
{
    const size_t dropped = std::erase_if(m_faces, [](const auto& item) {
        const Entry& entry = item.second;
        if (entry.face)
            return false;
        std::filesystem::file_time_type written{};
        uintmax_t bytes = 0u;
        FileState(entry.path, written, bytes);
        return written != entry.written || bytes != entry.bytes;
    });
    if (dropped > 0u)
        ++m_generation;
}

bool FontLibrary::IsUsable(const std::string& assetPath)
{
    return Find(assetPath) != nullptr;
}

const FontFace* FontLibrary::Get(const std::string& assetPath)
{
    if (const FontFace* face = Find(assetPath))
        return face;
    if (!m_defaultTried)
    {
        m_defaultTried = true;
        for (const std::filesystem::path& candidate : m_candidates)
        {
            auto face = std::make_unique<FontFace>();
            if (face->LoadFromFile(candidate))
            {
                m_default = std::move(face);
                break;
            }
        }
        if (!m_default)
            Debug::LogWarning("UI: no default font found, text without a font is not drawn");
    }
    return m_default.get();
}

std::vector<std::filesystem::path> DefaultFontCandidates(const std::filesystem::path& assetRoot,
                                                         const std::filesystem::path& engineRoot)
{
    std::vector<std::filesystem::path> candidates;
    for (const std::filesystem::path& root : {assetRoot, engineRoot})
        if (!root.empty())
            candidates.push_back(root / "fonts" / "default.ttf");
#if defined(__EMSCRIPTEN__)
    candidates.push_back("/fonts/DejaVuSans.ttf");
#elif defined(_WIN32)
    const wchar_t* windir = _wgetenv(L"WINDIR");
    const std::filesystem::path system = std::filesystem::path(windir && *windir ? windir : L"C:/Windows") / "Fonts";
    candidates.push_back(system / "segoeui.ttf");
    candidates.push_back(system / "arial.ttf");
#else
    candidates.push_back("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
#endif
    return candidates;
}

// ---------------------------------------------------------------------------
// GlyphAtlas
// ---------------------------------------------------------------------------
size_t GlyphAtlas::KeyHash::operator()(const Key& k) const noexcept
{
    uint64_t h = reinterpret_cast<uintptr_t>(k.face) * 0x9E3779B97F4A7C15ull;
    h = (h ^ k.codepoint) * 0x100000001B3ull;
    h = (h ^ k.size) * 0x100000001B3ull;
    h = (h ^ (static_cast<uint64_t>(k.outline) << 16u | k.step)) * 0x100000001B3ull;
    return static_cast<size_t>(h ^ (h >> 32u));
}

int GlyphAtlas::SubPixelStep(float penFraction) noexcept
{
    return std::clamp(static_cast<int>(penFraction * 4.f), 0, 3);
}

void GlyphAtlas::Reset()
{
    m_glyphs.clear();
    std::fill(m_pixels.begin(), m_pixels.end(), uint8_t{0});
    m_shelfX = m_shelfY = m_shelfHeight = 0;
    m_overflowed = false;
    ++m_revision;
}

void GlyphAtlas::BeginFrame(uint32_t fontGeneration)
{
    if (m_overflowed || fontGeneration != m_fontGeneration)
        Reset();
    m_fontGeneration = fontGeneration;
}

void GlyphAtlas::Grow()
{
    const uint32_t size = m_size == 0u ? kInitialSize : m_size * 2u;
    std::vector<uint8_t> pixels(static_cast<size_t>(size) * size, uint8_t{0});
    for (uint32_t y = 0u; y < m_size; ++y)
        std::memcpy(&pixels[static_cast<size_t>(y) * size], &m_pixels[static_cast<size_t>(y) * m_size], m_size);
    m_pixels = std::move(pixels);
    m_size = size;
    ++m_revision;
}

bool GlyphAtlas::Place(int width, int height, int& x, int& y)
{
    // Rows of glyphs, one empty texel between them.
    const int w = width + 1, h = height + 1;
    for (;;)
    {
        const int size = static_cast<int>(m_size);
        if (w <= size && h <= size)
        {
            if (m_shelfX + w > size)
            {
                m_shelfY += m_shelfHeight;
                m_shelfX = 0;
                m_shelfHeight = 0;
            }
            if (m_shelfY + h <= size)
            {
                x = m_shelfX;
                y = m_shelfY;
                m_shelfX += w;
                m_shelfHeight = std::max(m_shelfHeight, h);
                return true;
            }
        }
        if (m_size >= kMaxSize)
            return false;
        Grow();
    }
}

const AtlasGlyph* GlyphAtlas::Get(const FontFace& face, uint32_t codepoint, float pixelSize, float penFraction,
                                  float outlinePixels)
{
    const int step = SubPixelStep(penFraction);
    const Key key{&face, codepoint, static_cast<uint32_t>(std::lround(pixelSize * 4.f)),
                  static_cast<uint16_t>(std::clamp(std::lround(outlinePixels * 4.f), 0l, 256l)),
                  static_cast<uint16_t>(step)};
    if (const auto it = m_glyphs.find(key); it != m_glyphs.end())
        return &it->second;

    AtlasGlyph glyph;
    std::vector<uint8_t> coverage;
    if (face.Rasterize(codepoint, static_cast<float>(key.size) / 4.f, static_cast<float>(step) / 4.f, coverage,
                       glyph.width, glyph.height, glyph.left, glyph.top))
    {
        if (key.outline > 0u)
        {
            // Widened glyph: the strongest coverage within the radius, soft at the rim.
            const float radius = static_cast<float>(key.outline) / 4.f;
            const int reach = static_cast<int>(std::ceil(radius));
            const int w = glyph.width + 2 * reach, h = glyph.height + 2 * reach;
            std::vector<uint8_t> wide(static_cast<size_t>(w) * static_cast<size_t>(h), uint8_t{0});
            for (int dy = -reach; dy <= reach; ++dy)
                for (int dx = -reach; dx <= reach; ++dx)
                {
                    const float weight = std::clamp(radius + 0.5f - std::sqrt(static_cast<float>(dx * dx + dy * dy)), 0.f, 1.f);
                    if (weight <= 0.f)
                        continue;
                    for (int y = 0; y < glyph.height; ++y)
                        for (int x = 0; x < glyph.width; ++x)
                        {
                            const uint8_t value = static_cast<uint8_t>(
                                static_cast<float>(coverage[static_cast<size_t>(y) * glyph.width + x]) * weight + 0.5f);
                            uint8_t& target = wide[static_cast<size_t>(y + dy + reach) * w + (x + dx + reach)];
                            target = std::max(target, value);
                        }
                }
            coverage = std::move(wide);
            glyph.width = w;
            glyph.height = h;
            glyph.left -= reach;
            glyph.top -= reach;
        }
        if (!Place(glyph.width, glyph.height, glyph.x, glyph.y))
        {
            m_overflowed = true;
            return nullptr;
        }
        for (int y = 0; y < glyph.height; ++y)
            std::memcpy(&m_pixels[static_cast<size_t>(glyph.y + y) * m_size + glyph.x],
                        &coverage[static_cast<size_t>(y) * glyph.width], static_cast<size_t>(glyph.width));
        ++m_revision;
    }
    return &m_glyphs.emplace(key, glyph).first->second;
}

} // namespace engine::addons::text
