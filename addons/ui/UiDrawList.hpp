#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiDrawList.hpp
// Turns solved layouts into quads in screen pixels. CPU only.
// Edges are placed on whole pixels, so borders and text are sharp.
// =============================================================================
#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiLayout.hpp"

#include <cstdint>
#include <vector>

namespace engine::addons::ui {

// Same layout as "Shape" in the shader (UiRenderer.cpp).
struct UiShape
{
    float rect[4]{};       // left, top, right, bottom in pixels
    float gradient[4]{};   // the rectangle the four colors belong to
    float colors[4][4]{};  // sRGB with alpha: top left, top right, bottom left, bottom right
    float borderColor[4]{};
    float cornerRadius = 0.f;
    float borderWidth = 0.f;
    float glyph = 0.f;     // 1 = coverage comes from the glyph atlas
    float pad = 0.f;
};

struct UiVertex
{
    float x = 0.f, y = 0.f;   // pixels
    float u = 0.f, v = 0.f;   // atlas texels
    float shape = 0.f;        // index into shapes
};

struct UiDrawList
{
    std::vector<UiVertex> vertices;   // triangles
    std::vector<UiShape>  shapes;
    void Clear() { vertices.clear(); shapes.clear(); }
};

// Appends the layout. Glyphs are added to the atlas as needed.
void AppendUiLayout(const UiSolved& solved, text::FontLibrary& fonts, text::GlyphAtlas& atlas, UiDrawList& out);

} // namespace engine::addons::ui
