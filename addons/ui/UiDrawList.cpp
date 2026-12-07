#include "addons/ui/UiDrawList.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace engine::addons::ui {
namespace {

// Larger glyphs are scaled up from this size; they would fill the atlas.
constexpr float kMaxGlyphPixels = 384.f;

struct PixelRect { float left = 0.f, top = 0.f, right = 0.f, bottom = 0.f; };

PixelRect SnapRect(const UiRect& r, float scale)
{
    PixelRect out{std::round(r.x * scale), std::round(r.y * scale), std::round(r.Right() * scale), std::round(r.Bottom() * scale)};
    // A thin line must not vanish on a small screen.
    if (r.width > 0.f) out.right = std::max(out.right, out.left + 1.f);
    if (r.height > 0.f) out.bottom = std::max(out.bottom, out.top + 1.f);
    return out;
}

void SetRect(float (&target)[4], const PixelRect& r)
{
    target[0] = r.left;
    target[1] = r.top;
    target[2] = r.right;
    target[3] = r.bottom;
}

void SetColor(float (&target)[4], const math::Vec4& c, float opacity)
{
    target[0] = c.x;
    target[1] = c.y;
    target[2] = c.z;
    target[3] = c.w * opacity;
}

void SetColors(UiShape& shape, const std::array<math::Vec4, 4>& colors, float opacity)
{
    for (size_t i = 0; i < 4u; ++i)
        SetColor(shape.colors[i], colors[i], opacity);
}

void AddQuad(UiDrawList& out, const PixelRect& r, const PixelRect& uv)
{
    const float shape = static_cast<float>(out.shapes.size() - 1u);
    const UiVertex tl{r.left, r.top, uv.left, uv.top, shape};
    const UiVertex tr{r.right, r.top, uv.right, uv.top, shape};
    const UiVertex bl{r.left, r.bottom, uv.left, uv.bottom, shape};
    const UiVertex br{r.right, r.bottom, uv.right, uv.bottom, shape};
    out.vertices.insert(out.vertices.end(), {tl, tr, bl, tr, br, bl});
}

void AppendPanel(const UiBox& box, float scale, UiDrawList& out)
{
    const UiElement& e = *box.element;
    const PixelRect rect = SnapRect(box.rect, scale);
    if (rect.right <= rect.left || rect.bottom <= rect.top)
        return;
    UiShape& shape = out.shapes.emplace_back();
    SetRect(shape.rect, rect);
    SetRect(shape.gradient, rect);
    SetColors(shape, e.fill.Corners(), box.opacity);
    SetColor(shape.borderColor, e.borderColor, box.opacity);
    shape.cornerRadius = std::min({e.cornerRadius * scale, (rect.right - rect.left) * 0.5f, (rect.bottom - rect.top) * 0.5f});
    shape.borderWidth = e.borderWidth > 0.f ? std::max(1.f, std::round(e.borderWidth * scale)) : 0.f;
    AddQuad(out, rect, {});
}

struct PlacedGlyph
{
    const text::FontFace* face;
    uint32_t codepoint;
    float x;          // pen, pixels
    float baseline;   // whole pixels
};

void AppendText(const UiBox& box, float scale, text::FontLibrary& fonts, text::GlyphAtlas& atlas, UiDrawList& out)
{
    const UiElement& e = *box.element;
    const UiTextStyle& style = e.text;
    const text::FontFace* face = fonts.Get(style.font);
    const text::FontFace* fallback = fonts.Default();
    if (!face || box.text.lines.empty() || box.text.size <= 0.f)
        return;
    const float pixelSize = box.text.size * scale;
    const float rasterSize = std::min(pixelSize, kMaxGlyphPixels);
    const float enlarge = pixelSize / rasterSize;

    std::vector<PlacedGlyph> glyphs;
    PixelRect bounds{1e9f, 1e9f, -1e9f, -1e9f};
    for (const UiTextLine& line : box.text.lines)
    {
        float pen = line.x * scale;
        const float baseline = std::round((line.y + face->Ascent() * box.text.size) * scale);
        bounds.left = std::min(bounds.left, pen);
        bounds.right = std::max(bounds.right, (line.x + line.width) * scale);
        bounds.top = std::min(bounds.top, line.y * scale);
        bounds.bottom = std::max(bounds.bottom, (line.y + box.text.size) * scale);
        const text::FontFace* previousFace = nullptr;
        uint32_t previous = 0u;
        size_t index = 0u;
        while (index < line.text.size())
        {
            const uint32_t codepoint = text::DecodeUtf8(line.text, index);
            const text::FontFace* used = !fallback || fallback == face || face->HasGlyph(codepoint) ? face : fallback;
            if (previousFace == used)
                pen += used->Kerning(previous, codepoint) * pixelSize;
            glyphs.push_back({used, codepoint, pen, baseline});
            pen += used->Advance(codepoint) * pixelSize;
            previous = codepoint;
            previousFace = used;
        }
    }

    const auto pass = [&](const std::array<math::Vec4, 4>& colors, float outline, float dx, float dy, bool perGlyph) {
        bool shapeOpen = false;
        for (const PlacedGlyph& g : glyphs)
        {
            const float x = g.x + dx;
            const float whole = std::floor(x);
            const text::AtlasGlyph* glyph = atlas.Get(*g.face, g.codepoint, rasterSize,
                                                      enlarge > 1.f ? 0.f : x - whole, outline / enlarge);
            if (!glyph || glyph->width == 0)
                continue;
            PixelRect quad;
            quad.left = (enlarge > 1.f ? x : whole) + static_cast<float>(glyph->left) * enlarge;
            quad.top = g.baseline + dy + static_cast<float>(glyph->top) * enlarge;
            quad.right = quad.left + static_cast<float>(glyph->width) * enlarge;
            quad.bottom = quad.top + static_cast<float>(glyph->height) * enlarge;
            if (!shapeOpen || perGlyph)
            {
                UiShape& shape = out.shapes.emplace_back();
                SetRect(shape.rect, bounds);
                SetRect(shape.gradient, perGlyph ? quad : bounds);
                SetColors(shape, colors, box.opacity);
                shape.glyph = 1.f;
                shapeOpen = true;
            }
            AddQuad(out, quad, {static_cast<float>(glyph->x), static_cast<float>(glyph->y),
                                static_cast<float>(glyph->x + glyph->width), static_cast<float>(glyph->y + glyph->height)});
        }
    };
    const auto solid = [](const math::Vec4& c) { return std::array<math::Vec4, 4>{c, c, c, c}; };
    const float outline = style.outlineWidth * scale;
    if ((style.shadowOffset.x != 0.f || style.shadowOffset.y != 0.f) && style.shadowColor.w > 0.f)
        pass(solid(style.shadowColor), outline, std::round(style.shadowOffset.x * scale), std::round(style.shadowOffset.y * scale), false);
    if (outline > 0.f && style.outlineColor.w > 0.f)
        pass(solid(style.outlineColor), outline, 0.f, 0.f, false);
    pass(e.fill.Corners(), 0.f, 0.f, 0.f, style.fillPerGlyph);
}

} // namespace

void AppendUiLayout(const UiSolved& solved, text::FontLibrary& fonts, text::GlyphAtlas& atlas, UiDrawList& out)
{
    for (const UiBox& box : solved.boxes)
    {
        if (box.opacity <= 0.f)
            continue;
        if (box.element->type == UiElementType::Text)
            AppendText(box, solved.canvas.scale, fonts, atlas, out);
        else
            AppendPanel(box, solved.canvas.scale, out);
    }
}

} // namespace engine::addons::ui
