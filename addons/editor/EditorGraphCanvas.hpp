#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorGraphCanvas.hpp
// Shared canvas of the node editors (controller graph, material graph) and the UI window:
// background, grid (every fifth line stronger), pan with the middle mouse
// button, zoom with the wheel around the mouse, snapping to the grid (Alt
// places freely). Pan and zoom belong to the caller, so each editor keeps its
// own view.
// =============================================================================
#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorTheme.hpp"
#include "imgui.h"

#include <algorithm>
#include <cmath>

namespace engine::renderer::addons::editor::graph_canvas {

inline constexpr float kGrid = 20.f;

struct View
{
    ImVec2 origin;      // top left of the canvas on screen
    ImVec2 size;
    ImVec2 pan;         // world offset, in world units
    float  zoom = 1.f;

    [[nodiscard]] ImVec2 ToScreen(ImVec2 world) const
    {
        return ImVec2(origin.x + (world.x + pan.x) * zoom, origin.y + (world.y + pan.y) * zoom);
    }
    [[nodiscard]] ImVec2 ToWorld(ImVec2 screen) const
    {
        return ImVec2((screen.x - origin.x) / zoom - pan.x, (screen.y - origin.y) / zoom - pan.y);
    }
    [[nodiscard]] ImVec2 Max() const { return ImVec2(origin.x + size.x, origin.y + size.y); }
};

// A world coordinate on the grid; with Alt held it stays where it is.
[[nodiscard]] inline float Snap(float value)
{
    return ImGui::GetIO().KeyAlt ? value : std::round(value / kGrid) * kGrid;
}

// All positions and extents here are graph units. No document edits for framing.
struct NodeBounds
{
    ImVec2 min{}, max{};
    bool empty = true;
    void Include(ImVec2 pos, ImVec2 size)
    {
        min = empty ? pos : ImVec2(std::min(min.x, pos.x), std::min(min.y, pos.y));
        ImVec2 end(pos.x + size.x, pos.y + size.y);
        max = empty ? end : ImVec2(std::max(max.x, end.x), std::max(max.y, end.y));
        empty = false;
    }
    void Fit(ImVec2 size, ImVec2& pan, float& zoom, float minZoom, float maxZoom) const
    {
        if (empty || size.x <= 0 || size.y <= 0) return;
        zoom = std::clamp(std::min(size.x / std::max(1.f, max.x-min.x),
                                   size.y / std::max(1.f, max.y-min.y)) * .9f, minZoom, maxZoom);
        pan = {(size.x/zoom - max.x - min.x)*.5f, (size.y/zoom - max.y - min.y)*.5f};
    }
};

inline bool WantsFrame(bool hovered)
{
    return hovered && !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() &&
           ImGui::IsKeyPressed(ImGuiKey_Home, false);
}

inline ImVec2 DragPosition(ImVec2 point, ImVec2 offset, float limit)
{
    return {std::clamp(Snap(point.x - offset.x), -limit, limit),
            std::clamp(Snap(point.y - offset.y), -limit, limit)};
}

// Applies pan (middle mouse) and zoom (wheel, around the mouse) while `hovered`.
inline View Navigate(ImVec2 origin, ImVec2 size, ImVec2& pan, float& zoom, bool hovered, float minZoom, float maxZoom)
{
    ImGuiIO& io = ImGui::GetIO();
    View view{origin, size, pan, zoom};
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.f))
    {
        pan.x += io.MouseDelta.x / zoom;
        pan.y += io.MouseDelta.y / zoom;
    }
    if (hovered && io.MouseWheel != 0.f)
    {
        const ImVec2 before = view.ToWorld(io.MousePos);
        zoom = std::clamp(zoom * std::pow(1.12f, io.MouseWheel), minZoom, maxZoom);
        view.zoom = zoom;
        const ImVec2 after = view.ToWorld(io.MousePos);
        pan.x += after.x - before.x;
        pan.y += after.y - before.y;
    }
    view.pan = pan;
    view.zoom = zoom;
    return view;
}

// Lines every `grid` world units, every fifth one stronger. Lines closer than a few
// pixels are left out, first the weak ones.
inline void DrawGrid(ImDrawList& drawList, const View& view, float grid, ImU32 minor, ImU32 major)
{
    constexpr float kMinPixels = 5.f;
    int every = 1;
    if (grid * view.zoom < kMinPixels)
        every = 5;
    const float step = grid * static_cast<float>(every) * view.zoom;
    if (step < kMinPixels)
        return;
    const ImVec2 max = view.Max();
    // Index of the grid line at a screen offset, to make every fifth one stronger.
    const auto strong = [&](float offset, float panAxis) {
        return every == 5 || std::lround((offset / view.zoom - panAxis) / grid) % 5 == 0;
    };
    for (float x = std::fmod(view.pan.x * view.zoom, step); x < view.size.x; x += step)
        drawList.AddLine(ImVec2(view.origin.x + x, view.origin.y), ImVec2(view.origin.x + x, max.y), strong(x, view.pan.x) ? major : minor);
    for (float y = std::fmod(view.pan.y * view.zoom, step); y < view.size.y; y += step)
        drawList.AddLine(ImVec2(view.origin.x, view.origin.y + y), ImVec2(max.x, view.origin.y + y), strong(y, view.pan.y) ? major : minor);
}

// The canvas of the node editors: navigation, background and grid. Colors come from
// the theme (linear), so the grid stays faint on every display.
inline View Update(ImDrawList& drawList, ImVec2 origin, ImVec2 size, ImVec2& pan, float& zoom, bool hovered,
                   float minZoom = 0.35f, float maxZoom = 2.5f)
{
    const View view = Navigate(origin, size, pan, zoom, hovered, minZoom, maxZoom);
    drawList.AddRectFilled(origin, view.Max(), theme::U32(theme::kField));
    DrawGrid(drawList, view, kGrid, theme::U32(theme::Hex(0x35404B, 0.22f)), theme::U32(theme::Hex(0x35404B, 0.55f)));
    return view;
}

} // namespace engine::renderer::addons::editor::graph_canvas

#endif // KROM_EDITOR_HAS_IMGUI
