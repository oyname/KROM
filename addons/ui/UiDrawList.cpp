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

bool IsEmpty(const PixelRect& r) { return r.right <= r.left || r.bottom <= r.top; }

float FitRadius(float radius, const PixelRect& r)
{
    return std::clamp(radius, 0.f, std::min(r.right - r.left, r.bottom - r.top) * 0.5f);
}

// The fill a button has in its state, else the one of the element.
const UiFill& FillOf(const UiBox& box)
{
    const UiElement& e = *box.element;
    if (UiIsControl(e.type))
        switch (box.state)
        {
        case UiButtonState::Hover:    return e.button.hover;
        case UiButtonState::Pressed:  return e.button.pressed;
        case UiButtonState::Disabled: return e.button.disabled;
        case UiButtonState::Normal:   break;
        }
    return e.fill;
}

// Area with corners and border; without a quad yet.
UiShape& AddFrame(const UiBox& box, const PixelRect& rect, float scale, UiDrawList& out)
{
    const UiElement& e = *box.element;
    UiShape& shape = out.shapes.emplace_back();
    SetRect(shape.rect, rect);
    SetRect(shape.gradient, rect);
    SetColors(shape, FillOf(box).Corners(), box.opacity);
    SetColor(shape.borderColor, e.borderColor, box.opacity);
    shape.cornerRadius = FitRadius(e.cornerRadius * scale, rect);
    shape.borderWidth = e.borderWidth > 0.f ? std::max(1.f, std::round(e.borderWidth * scale)) : 0.f;
    return shape;
}

void AppendPanel(const UiBox& box, float scale, UiDrawList& out)
{
    const PixelRect rect = SnapRect(box.rect, scale);
    if (IsEmpty(rect))
        return;
    (void)AddFrame(box, rect, scale, out);
    AddQuad(out, rect, {});
}

void AppendImage(const UiBox& box, const UiImage& image, float scale, UiDrawList& out)
{
    const UiImageStyle& style = box.element->image;
    const float width = static_cast<float>(image.width), height = static_cast<float>(image.height);
    UiRect area = box.rect;
    if (style.keepAspect)
    {
        // As large as it fits, in the middle.
        const float fit = std::min(area.width / width, area.height / height);
        area = {area.x + (area.width - width * fit) * 0.5f, area.y + (area.height - height * fit) * 0.5f, width * fit, height * fit};
    }
    const PixelRect rect = SnapRect(area, scale);
    if (IsEmpty(rect))
        return;
    if (out.batches.empty() || (out.batches.back().image && out.batches.back().image != &image))
        out.batches.push_back({static_cast<uint32_t>(out.vertices.size()), &image});
    out.batches.back().image = &image;
    AddFrame(box, rect, scale, out).source = 2.f;
    if (style.keepAspect || style.slice == UiEdges{})
    {
        AddQuad(out, rect, {0.f, 0.f, 1.f, 1.f});
        return;
    }
    // Four lines per axis. Borders that do not fit are made smaller together.
    const auto lines = [scale](float start, float end, float first, float last, float pixels, std::array<float, 4>& at, std::array<float, 4>& uv) {
        first = std::min(first, pixels);
        last = std::min(last, pixels - first);
        const float room = (first + last) * scale;
        const float shrink = room > end - start ? (end - start) / room : 1.f;
        at = {start, start + std::round(first * scale * shrink), end - std::round(last * scale * shrink), end};
        at[2] = std::max(at[1], at[2]);
        uv = {0.f, first / pixels, 1.f - last / pixels, 1.f};
    };
    std::array<float, 4> x, y, u, v;
    lines(rect.left, rect.right, style.slice.left, style.slice.right, width, x, u);
    lines(rect.top, rect.bottom, style.slice.top, style.slice.bottom, height, y, v);
    for (size_t row = 0; row < 3u; ++row)
        for (size_t column = 0; column < 3u; ++column)
            if (const PixelRect part{x[column], y[row], x[column + 1u], y[row + 1u]}; !IsEmpty(part))
                AddQuad(out, part, {u[column], v[row], u[column + 1u], v[row + 1u]});
}

// The growing part: the whole bar inside border and padding, of which a piece is drawn.
void AppendBar(const UiBox& box, float scale, UiDrawList& out)
{
    const UiElement& e = *box.element;
    const UiRect inner = UiInnerRect(e, box.rect);
    const float border = std::max(e.borderWidth, 0.f);
    const UiRect area{inner.x + border, inner.y + border, inner.width - 2.f * border, inner.height - 2.f * border};
    const float value = std::clamp(e.bar.value, 0.f, 1.f);
    if (value <= 0.f || area.width <= 0.f || area.height <= 0.f)
        return;
    const PixelRect full = SnapRect(area, scale);
    PixelRect part = full;
    const float width = std::max(std::round((full.right - full.left) * value), 1.f);
    const float height = std::max(std::round((full.bottom - full.top) * value), 1.f);
    switch (e.bar.direction)
    {
    case UiBarDirection::Right: part.right = part.left + width; break;
    case UiBarDirection::Left:  part.left = part.right - width; break;
    case UiBarDirection::Up:    part.top = part.bottom - height; break;
    case UiBarDirection::Down:  part.bottom = part.top + height; break;
    }
    UiShape& shape = out.shapes.emplace_back();
    SetRect(shape.rect, full);
    SetRect(shape.gradient, full);
    SetColors(shape, e.bar.fill.Corners(), box.opacity);
    const float inset = border + std::min({e.padding.left, e.padding.top, e.padding.right, e.padding.bottom});
    shape.cornerRadius = FitRadius((e.cornerRadius - inset) * scale, full);
    AddQuad(out, part, {});
}

// Cuts a quad and its texture rectangle to a clip rectangle; false if nothing is left.
bool ClipQuad(PixelRect& quad, PixelRect& uv, const PixelRect& clip)
{
    const PixelRect original = quad;
    quad.left = std::max(quad.left, clip.left);
    quad.right = std::min(quad.right, clip.right);
    quad.top = std::max(quad.top, clip.top);
    quad.bottom = std::min(quad.bottom, clip.bottom);
    if (IsEmpty(quad))
        return false;
    const float du = (uv.right - uv.left) / std::max(original.right - original.left, 1e-4f);
    const float dv = (uv.bottom - uv.top) / std::max(original.bottom - original.top, 1e-4f);
    const PixelRect source = uv;
    uv.left = source.left + (quad.left - original.left) * du;
    uv.right = source.left + (quad.right - original.left) * du;
    uv.top = source.top + (quad.top - original.top) * dv;
    uv.bottom = source.top + (quad.bottom - original.top) * dv;
    return true;
}

// A plain rectangle in one color, cut to a clip rectangle.
void AppendSolid(const PixelRect& rect, const PixelRect& clip, const math::Vec4& color, float opacity, UiDrawList& out)
{
    PixelRect cut = rect, uv{};
    if (color.w <= 0.f || !ClipQuad(cut, uv, clip))
        return;
    UiShape& shape = out.shapes.emplace_back();
    SetRect(shape.rect, cut);
    SetRect(shape.gradient, cut);
    SetColors(shape, {color, color, color, color}, opacity);
    AddQuad(out, cut, {});
}

// The part of a text field where text, selection and caret stay.
PixelRect FieldClip(const UiBox& box, float scale)
{
    // Inside the padding, where the text starts, and never over the border.
    const UiElement& e = *box.element;
    const float border = std::max(e.borderWidth, 0.f);
    const UiRect inner = UiInnerRect(e, box.rect);
    const float left = std::max(inner.x, box.rect.x + border), right = std::min(inner.Right(), box.rect.Right() - border);
    return SnapRect({left, inner.y, std::max(right - left, 0.f), inner.height}, scale);
}

// Top of the line of a text field, in units.
float FieldLineTop(const UiBox& box)
{
    if (!box.text.lines.empty())
        return box.text.lines.front().y;
    const UiElement& e = *box.element;
    const UiRect inner = UiInnerRect(e, box.rect);
    const float factor = e.text.alignY == UiAnchor::Start ? 0.f : e.text.alignY == UiAnchor::Center ? 0.5f : 1.f;
    return inner.y + (inner.height - e.text.size) * factor;
}

void AppendFieldSelection(const UiBox& box, float scale, UiDrawList& out)
{
    if (box.selectionEnd <= box.selectionStart)
        return;
    const UiElement& e = *box.element;
    const float top = FieldLineTop(box);
    const PixelRect rect{std::round(box.selectionStart * scale), std::round(top * scale), std::round(box.selectionEnd * scale),
                         std::round((top + e.text.size) * scale)};
    AppendSolid(rect, FieldClip(box, scale), e.textField.selectionColor, box.opacity, out);
}

void AppendFieldCaret(const UiBox& box, float scale, UiDrawList& out)
{
    if (!box.caretShown)
        return;
    const UiElement& e = *box.element;
    const float top = FieldLineTop(box);
    const float width = std::max(1.f, std::round(2.f * scale));
    PixelRect clip = FieldClip(box, scale);
    clip.right += width;   // at the end of a full field the caret stays visible
    const float x = std::round(box.caretX * scale);
    const PixelRect rect{x, std::round(top * scale), x + width, std::round((top + e.text.size) * scale)};
    AppendSolid(rect, clip, e.textField.caretColor, box.opacity, out);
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
    const bool field = e.type == UiElementType::TextField;
    const float shift = field ? box.textShift : 0.f;
    const PixelRect clip = field ? FieldClip(box, scale) : PixelRect{};
    const float pixelSize = box.text.size * scale;
    const float rasterSize = std::min(pixelSize, kMaxGlyphPixels);
    const float enlarge = pixelSize / rasterSize;

    std::vector<PlacedGlyph> glyphs;
    PixelRect bounds{1e9f, 1e9f, -1e9f, -1e9f};
    for (const UiTextLine& line : box.text.lines)
    {
        float pen = (line.x + shift) * scale;
        const float baseline = std::round((line.y + face->Ascent() * box.text.size) * scale);
        bounds.left = std::min(bounds.left, pen);
        bounds.right = std::max(bounds.right, (line.x + shift + line.width) * scale);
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
            PixelRect uv{static_cast<float>(glyph->x), static_cast<float>(glyph->y),
                         static_cast<float>(glyph->x + glyph->width), static_cast<float>(glyph->y + glyph->height)};
            if (field && !ClipQuad(quad, uv, clip))
                continue;
            if (!shapeOpen || perGlyph)
            {
                UiShape& shape = out.shapes.emplace_back();
                SetRect(shape.rect, bounds);
                SetRect(shape.gradient, perGlyph ? quad : bounds);
                SetColors(shape, colors, box.opacity);
                shape.source = 1.f;
                shapeOpen = true;
            }
            AddQuad(out, quad, uv);
        }
    };
    const auto solid = [](const math::Vec4& c) { return std::array<math::Vec4, 4>{c, c, c, c}; };
    const float outline = style.outlineWidth * scale;
    if ((style.shadowOffset.x != 0.f || style.shadowOffset.y != 0.f) && style.shadowColor.w > 0.f)
        pass(solid(style.shadowColor), outline, std::round(style.shadowOffset.x * scale), std::round(style.shadowOffset.y * scale), false);
    if (outline > 0.f && style.outlineColor.w > 0.f)
        pass(solid(style.outlineColor), outline, 0.f, 0.f, false);
    if (field && box.placeholder)
        pass(solid(e.textField.placeholderColor), 0.f, 0.f, 0.f, false);
    else if (UiIsControl(e.type))
        pass(solid(box.state == UiButtonState::Disabled ? e.button.disabledTextColor : e.button.textColor), 0.f, 0.f, 0.f, false);
    else
        pass(e.fill.Corners(), 0.f, 0.f, 0.f, style.fillPerGlyph);
}

} // namespace

void AppendUiLayout(const UiSolved& solved, text::FontLibrary& fonts, text::GlyphAtlas& atlas, UiDrawList& out,
                    UiImageLibrary* images)
{
    const float scale = solved.canvas.scale;
    if (out.batches.empty())
        out.batches.push_back({});
    for (const UiBox& box : solved.boxes)
    {
        if (box.opacity <= 0.f)
            continue;
        const UiElementType type = box.element->type;
        if (const UiImage* image = images && UiHasImage(type) ? images->Get(box.element->image.path) : nullptr)
            AppendImage(box, *image, scale, out);
        else if (type != UiElementType::Text && type != UiElementType::Image)
            AppendPanel(box, scale, out);
        if (type == UiElementType::Bar)
            AppendBar(box, scale, out);
        if (type == UiElementType::TextField)
            AppendFieldSelection(box, scale, out);
        if (UiHasText(type))
            AppendText(box, scale, fonts, atlas, out);
        if (type == UiElementType::TextField)
            AppendFieldCaret(box, scale, out);
    }
}

} // namespace engine::addons::ui
