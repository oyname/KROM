#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiDrawList.hpp
// Turns solved layouts into quads in screen pixels. CPU only.
// Edges are placed on whole pixels, so borders and text are sharp.
// =============================================================================
#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiImageLibrary.hpp"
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
    float source = 0.f;    // 0 = plain area, 1 = coverage from the glyph atlas, 2 = color times the picture,
                           // 3 = the backdrop of the frame
    float pad = 0.f;
};

struct UiVertex
{
    float x = 0.f, y = 0.f;   // pixels
    float u = 0.f, v = 0.f;   // atlas texels; pictures: 0 to 1
    float shape = 0.f;        // index into shapes
};

// Vertices drawn with the same picture; areas and text go along with any.
struct UiBatch
{
    uint32_t firstVertex = 0u;
    const UiImage* image = nullptr;   // null = needs none
};

struct UiDrawList
{
    std::vector<UiVertex> vertices;   // triangles
    std::vector<UiShape>  shapes;
    std::vector<UiBatch>  batches;    // each up to the start of the next
    void Clear() { vertices.clear(); shapes.clear(); batches.clear(); }
};

// Appends the layout. Glyphs are added to the atlas as needed. Without images no
// pictures are drawn.
void AppendUiLayout(const UiSolved& solved, text::FontLibrary& fonts, text::GlyphAtlas& atlas, UiDrawList& out,
                    UiImageLibrary* images = nullptr);

} // namespace engine::addons::ui
