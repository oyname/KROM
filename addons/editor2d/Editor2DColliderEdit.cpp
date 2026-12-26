// =============================================================================
// KROM Engine - addons/editor2d/Editor2DColliderEdit.cpp
// Editing the points of a 2D collider polygon in the scene view (like Godot's
// CollisionPolygon2D): drag a point to move it, left click elsewhere inserts a
// point into the nearest edge, right click on a point removes it, Esc ends.
// In the 2D view points snap to whole virtual pixels.
// =============================================================================
#include "addons/editor2d/Editor2DInternal.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/debug_draw/DebugDraw.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::renderer::addons::editor::editor2d {

namespace {

constexpr float kPointPickPx = 8.f;
constexpr float kPointSizePx = 5.f;
constexpr const char* kDragKey = "viewport.collider2d_point";

const sprite2d::SpritePictureLookup& SceneLookup()
{
    static const sprite2d::SpritePictureLookup lookup = [](const std::string& path) { return PictureOf(path); };
    return lookup;
}

// The polygon being edited, or null (and the edit ends) when it is gone.
sprite2d::Collider2DShape* EditedShape(EditorFrameContext& ctx)
{
    PolygonEdit& edit = Get().polygonEdit;
    if (!edit.entity.IsValid())
        return nullptr;
    auto* collider = ctx.world.IsAlive(edit.entity) ? ctx.world.Get<sprite2d::Collider2DComponent>(edit.entity) : nullptr;
    if (!collider || edit.shape < 0 || edit.shape >= static_cast<int>(collider->shapes.size()) ||
        collider->shapes[static_cast<size_t>(edit.shape)].type != sprite2d::Collider2DShapeType::Polygon ||
        ctx.state.selectedEntity != edit.entity)
    {
        EndPolygonEdit(ctx);
        return nullptr;
    }
    return &collider->shapes[static_cast<size_t>(edit.shape)];
}

// The mouse on the sprite plane (z = 0).
bool MouseOnPlane(const EditorFrameContext& ctx, math::Vec2& out)
{
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    math::Vec3 origin, dir;
    if (!EditorScreenRay(ctx, {mouse.x, mouse.y}, origin, dir) || std::abs(dir.z) < 1e-6f)
        return false;
    const float t = -origin.z / dir.z;
    if (t <= 0.f)
        return false;
    out = {origin.x + dir.x * t, origin.y + dir.y * t};
    // The 2D view: whole virtual pixels.
    if (ctx.state.viewport2D && ctx.state.viewport2DPixelStep > 0.f)
    {
        const float step = ctx.state.viewport2DPixelStep;
        out = {std::round(out.x / step) * step, std::round(out.y / step) * step};
    }
    return true;
}

float DistanceToSegment(const math::Vec2& p, const math::Vec2& a, const math::Vec2& b)
{
    const math::Vec2 ab = b - a;
    const float len = ab.x * ab.x + ab.y * ab.y;
    const float t = len > 1e-12f ? std::clamp(((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / len, 0.f, 1.f) : 0.f;
    return (p - (a + ab * t)).Length();
}

} // namespace

void BeginPolygonEdit(EditorFrameContext& ctx, EntityID entity, int shape)
{
    EndPolygonEdit(ctx);
    EndTilePaint(ctx);   // one edit mode in the view at a time
    PolygonEdit& edit = Get().polygonEdit;
    edit.entity = entity;
    edit.shape = shape;
}

void EndPolygonEdit(EditorFrameContext& ctx)
{
    PolygonEdit& edit = Get().polygonEdit;
    if (edit.drag >= 0)
        CommitPendingComponentEdit(ctx, kDragKey);
    edit = PolygonEdit{};
}

bool IsPolygonEditing(EntityID entity, int shape)
{
    const PolygonEdit& edit = Get().polygonEdit;
    return edit.entity == entity && edit.shape == shape;
}

bool UpdatePolygonEdit(EditorFrameContext& ctx)
{
    sprite2d::Collider2DShape* shape = EditedShape(ctx);
    if (!shape)
        return false;
    PolygonEdit& edit = Get().polygonEdit;
    const bool inView = EditorMouseInSceneView(ctx);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::GetIO().WantTextInput)
    {
        EndPolygonEdit(ctx);
        return false;
    }
    sprite2d::ColliderSpace2D space;
    if (!sprite2d::BuildColliderSpace2D(ctx.world, edit.entity, SceneLookup(), space))
        return false;
    const ImGuiIO& io = ImGui::GetIO();

    // Point under the mouse (screen distance).
    edit.hover = -1;
    if (edit.drag < 0 && inView)
    {
        float best = kPointPickPx * kPointPickPx;
        for (size_t i = 0; i < shape->points.size(); ++i)
        {
            const math::Vec2 world = space.ToWorld(shape->points[i] + shape->offset);
            math::Vec2 screen;
            if (!EditorWorldToScreen(ctx, {world.x, world.y, 0.f}, screen))
                continue;
            const float dx = screen.x - io.MousePos.x, dy = screen.y - io.MousePos.y;
            if (dx * dx + dy * dy < best)
            {
                best = dx * dx + dy * dy;
                edit.hover = static_cast<int>(i);
            }
        }
    }

    math::Vec2 mouse;
    const bool onPlane = MouseOnPlane(ctx, mouse);
    if (inView && onPlane && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        if (edit.hover >= 0)
        {
            // Drag a point: one undo step for the whole drag.
            BeginPendingComponentEdit<sprite2d::Collider2DComponent>(ctx, kDragKey, "history.edit_collider_2d", edit.entity);
            edit.drag = edit.hover;
        }
        else if (shape->points.size() < sprite2d::kCollider2DMaxPoints)
        {
            // Insert into the nearest edge, at the mouse.
            const math::Vec2 local = space.ToLocal(mouse) - shape->offset;
            size_t bestEdge = 0;
            float bestDistance = std::numeric_limits<float>::max();
            for (size_t i = 0; i < shape->points.size(); ++i)
            {
                const float d = DistanceToSegment(local, shape->points[i], shape->points[(i + 1) % shape->points.size()]);
                if (d < bestDistance)
                {
                    bestDistance = d;
                    bestEdge = i;
                }
            }
            const EntityID entity = edit.entity;
            const int index = edit.shape;
            EditComponents<sprite2d::Collider2DComponent>(ctx, "history.edit_collider_2d", entity, [&] {
                if (auto* collider = ctx.world.Get<sprite2d::Collider2DComponent>(entity))
                {
                    auto& points = collider->shapes[static_cast<size_t>(index)].points;
                    points.insert(points.begin() + static_cast<std::ptrdiff_t>(bestEdge + 1u), local);
                }
            });
            shape = EditedShape(ctx);
            if (!shape)
                return false;
            // Keep the new point under the mouse: it can be dragged at once.
            BeginPendingComponentEdit<sprite2d::Collider2DComponent>(ctx, kDragKey, "history.edit_collider_2d", entity);
            edit.drag = static_cast<int>(bestEdge + 1u);
        }
    }
    if (edit.drag >= 0)
    {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            if (onPlane && edit.drag < static_cast<int>(shape->points.size()))
                shape->points[static_cast<size_t>(edit.drag)] = space.ToLocal(mouse) - shape->offset;
        }
        else
        {
            CommitPendingComponentEdit(ctx, kDragKey);
            edit.drag = -1;
        }
    }

    // Right click on a point removes it (a right drag pans the view instead).
    if (inView && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        edit.rightPoint = edit.hover;
        edit.rightPress = {io.MousePos.x, io.MousePos.y};
    }
    if (edit.rightPoint >= 0 && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
    {
        const float dx = io.MousePos.x - edit.rightPress.x, dy = io.MousePos.y - edit.rightPress.y;
        const int index = edit.rightPoint;
        edit.rightPoint = -1;
        if (dx * dx + dy * dy < 16.f && shape->points.size() > 3u && index < static_cast<int>(shape->points.size()))
        {
            const EntityID entity = edit.entity;
            const int shapeIndex = edit.shape;
            EditComponents<sprite2d::Collider2DComponent>(ctx, "history.edit_collider_2d", entity, [&] {
                if (auto* collider = ctx.world.Get<sprite2d::Collider2DComponent>(entity))
                {
                    auto& points = collider->shapes[static_cast<size_t>(shapeIndex)].points;
                    points.erase(points.begin() + index);
                }
            });
        }
    }
    // While editing, clicks in the view belong to the polygon (no selection, no gizmo).
    return inView || edit.drag >= 0;
}

void DrawPolygonEdit(EditorFrameContext& ctx)
{
    sprite2d::Collider2DShape* shape = ctx.debugDraw ? EditedShape(ctx) : nullptr;
    if (!shape)
        return;
    const PolygonEdit& edit = Get().polygonEdit;
    sprite2d::ColliderSpace2D space;
    if (!sprite2d::BuildColliderSpace2D(ctx.world, edit.entity, SceneLookup(), space))
        return;
    auto& dd = *ctx.debugDraw;
    for (size_t i = 0; i < shape->points.size(); ++i)
    {
        const math::Vec2 p = space.ToWorld(shape->points[i] + shape->offset);
        const math::Vec2 q = space.ToWorld(shape->points[(i + 1) % shape->points.size()] + shape->offset);
        dd.Line({p.x, p.y, 0.f}, {q.x, q.y, 0.f}, {1.f, 0.8f, 0.05f, 1.f});
        // A square of a few screen pixels around the point.
        math::Vec2 a, b;
        float unit = 0.05f;
        if (EditorWorldToScreen(ctx, {p.x, p.y, 0.f}, a) && EditorWorldToScreen(ctx, {p.x + 1.f, p.y, 0.f}, b))
        {
            const float px = std::abs(b.x - a.x);
            if (px > 1e-6f)
                unit = 1.f / px;
        }
        const bool hot = static_cast<int>(i) == edit.hover || static_cast<int>(i) == edit.drag;
        const float h = kPointSizePx * unit * (hot ? 1.5f : 1.f);
        const math::Vec4 color = hot ? math::Vec4{1.f, 0.3f, 0.f, 1.f} : math::Vec4{1.f, 0.85f, 0.f, 1.f};
        const math::Vec3 c[4] = {{p.x - h, p.y - h, 0.f}, {p.x + h, p.y - h, 0.f}, {p.x + h, p.y + h, 0.f}, {p.x - h, p.y + h, 0.f}};
        for (int k = 0; k < 4; ++k)
            dd.Line(c[k], c[(k + 1) % 4], color);
    }
}

} // namespace engine::renderer::addons::editor::editor2d

#else

namespace engine::renderer::addons::editor::editor2d {
void BeginPolygonEdit(EditorFrameContext&, EntityID, int) {}
void EndPolygonEdit(EditorFrameContext&) {}
bool IsPolygonEditing(EntityID, int) { return false; }
bool UpdatePolygonEdit(EditorFrameContext&) { return false; }
void DrawPolygonEdit(EditorFrameContext&) {}
} // namespace engine::renderer::addons::editor::editor2d

#endif
