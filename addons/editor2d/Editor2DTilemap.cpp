// =============================================================================
// KROM Engine - addons/editor2d/Editor2DTilemap.cpp
// Inspector section "Tilemap" (doc/EDITOR_UI_RULES.md) and painting tiles in
// the scene view, like Godot's TileMap and Unity's Tile Palette: pick a tile or
// an auto-tile terrain in the palette of the card, then brush, rectangle or fill;
// left button paints, right button erases, Esc ends. One stroke is one undo step.
// =============================================================================
#include "addons/editor2d/Editor2DInternal.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/debug_draw/DebugDraw.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorComponentClipboard.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "addons/editor2d/Editor2DUndo.hpp"
#include "addons/sprite2d/Tilemap2D.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>

namespace engine::renderer::addons::editor::editor2d {

using namespace detail;

namespace {

constexpr ImU32 kTilemapColor = IM_COL32(120, 210, 170, 255);
constexpr const char* kPaintKey = "viewport.tilemap_paint";
constexpr float kPaletteCell = 40.f;

std::string Label(const char* key, const char* id) { return TranslateLabel(key, id); }

void Tip(const char* key)
{
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate(key));
}

const sprite2d::SpritePictureLookup& SceneLookup()
{
    static const sprite2d::SpritePictureLookup lookup = [](const std::string& path) { return PictureOf(path); };
    return lookup;
}

std::string ShownPath(const std::string& path)
{
    return path.empty() ? std::string(Translate("common.none")) : PathToUtf8(PathFromUtf8(path).filename());
}

std::string NormalPath(const std::string& path)
{
    return PathToGenericUtf8(PathFromUtf8(path).lexically_normal());
}

std::string AcceptPictureDrop()
{
    std::string dropped;
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kTexturePayload))
            dropped.assign(static_cast<const char*>(payload->Data), static_cast<size_t>(payload->DataSize));
        ImGui::EndDragDropTarget();
    }
    while (!dropped.empty() && dropped.back() == '\0')
        dropped.pop_back();
    return dropped;
}

// The tilemap being painted, or null (and painting ends) when it is gone or unselected.
sprite2d::TilemapComponent* PaintedMap(EditorFrameContext& ctx)
{
    TilePaint& paint = Get().tilePaint;
    if (!paint.entity.IsValid())
        return nullptr;
    auto* map = ctx.world.IsAlive(paint.entity) ? ctx.world.Get<sprite2d::TilemapComponent>(paint.entity) : nullptr;
    if (!map || ctx.state.selectedEntity != paint.entity || IsPlaySessionActive(ctx.state))
    {
        EndTilePaint(ctx);
        return nullptr;
    }
    return map;
}

// The cell under the mouse, on the sprite plane.
bool MouseCell(const EditorFrameContext& ctx, EntityID entity, uint32_t& column, uint32_t& row)
{
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    math::Vec3 origin, dir;
    if (!EditorScreenRay(ctx, {mouse.x, mouse.y}, origin, dir) || std::abs(dir.z) < 1e-6f)
        return false;
    const float t = -origin.z / dir.z;
    if (t <= 0.f)
        return false;
    return sprite2d::TilemapCellAt2D(ctx.world, entity, {origin.x + dir.x * t, origin.y + dir.y * t}, SceneLookup(),
                                     column, row);
}

// Puts what the palette chose into the cells: the tile, the terrain (fitted to
// its neighbours) or nothing (erase; terrain neighbours are fitted again).
void ApplyToCells(sprite2d::TilemapComponent& map, const sprite2d::SpriteSheet* sheet, const TilePaint& paint,
                  std::span<const sprite2d::TileCell> cells, bool erase)
{
    if (cells.empty())
        return;
    const bool hasTerrains = sheet && !sheet->terrains.empty();
    if (!erase && paint.terrain >= 0 && hasTerrains)
    {
        sprite2d::PaintTerrain2D(map, *sheet, paint.terrain, cells);
        return;
    }
    const bool clear = erase || paint.tile < 0;
    if (clear && hasTerrains)
    {
        sprite2d::PaintTerrain2D(map, *sheet, -1, cells);
        return;
    }
    sprite2d::SetTiles2D(map, cells, clear ? sprite2d::kTileEmpty : paint.tile);
}

// Corners of cells c0..c1 x r0..r1 (exclusive ends) in the world.
void CellCorners(const sprite2d::SpritePlacement2D& placement, const math::Vec2& tile, float c0, float r0, float c1,
                 float r1, math::Vec3 (&out)[4])
{
    const math::Vec2 local[4] = {{c0 * tile.x, -r0 * tile.y}, {c1 * tile.x, -r0 * tile.y},
                                 {c1 * tile.x, -r1 * tile.y}, {c0 * tile.x, -r1 * tile.y}};
    for (int i = 0; i < 4; ++i)
    {
        const math::Vec2 p = placement.Apply(local[i]);
        out[i] = {p.x, p.y, 0.f};
    }
}

void Outline(engine::addons::debug_draw::DebugDrawRenderer& dd, const math::Vec3 (&c)[4], const math::Vec4& color)
{
    for (int i = 0; i < 4; ++i)
        dd.Line(c[i], c[(i + 1) % 4], color);
}

// Sorting layer combo like the sprite card: names of the project, "edit layers" last.
bool LayerCombo(const char* label, std::string& layer)
{
    State& s = Get();
    std::vector<std::string> names;
    for (const sprite2d::SpriteLayer& l : s.layers.layers)
        names.push_back(l.name);
    int current = -1;
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i] == layer)
            current = static_cast<int>(i);
    if (current < 0)
    {
        names.push_back(layer + " (?)");
        current = static_cast<int>(names.size() - 1u);
    }
    const std::string editLayers = std::string(ICON_LC_LAYERS "  ") + Translate("sprite2d.edit_layers");
    std::vector<const char*> items;
    for (const std::string& name : names)
        items.push_back(name.c_str());
    items.push_back(editLayers.c_str());
    int chosen = current;
    if (!value_ui::Combo(label, &chosen, items.data(), static_cast<int>(items.size())) || chosen == current)
        return false;
    if (chosen == static_cast<int>(items.size()) - 1)
    {
        s.settingsOpen = true;
        return false;
    }
    if (static_cast<size_t>(chosen) >= s.layers.layers.size())
        return false;
    layer = s.layers.layers[static_cast<size_t>(chosen)].name;
    return true;
}

// Auto-tile terrains of the tile set: one chip each (its full tile and name).
bool DrawTerrainPalette(EditorFrameContext& ctx, const sprite2d::SpritePicture& tileset, TilePaint& paint)
{
    bool chosen = false;
    const auto& terrains = tileset.sheet.terrains;
    for (size_t t = 0; t < terrains.size(); ++t)
    {
        ImGui::PushID(static_cast<int>(t) + 10000);
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const ImVec2 max(min.x + width, min.y + kPaletteCell);
        if (ImGui::InvisibleButton("##terrain", ImVec2(width, kPaletteCell)))
        {
            paint.terrain = static_cast<int>(t);
            chosen = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, max, ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 3.f);
        const int32_t full = sprite2d::TerrainTile(terrains[t], 15u);
        if (full >= 0)
            (void)DrawSheetFrame(ctx, tileset.sheet, static_cast<uint32_t>(full), {min.x + 3.f, min.y + 3.f},
                                 {kPaletteCell - 6.f, kPaletteCell - 6.f});
        const ImVec2 text = ImGui::CalcTextSize(terrains[t].name.c_str());
        draw->AddText(ImVec2(min.x + kPaletteCell + 6.f, min.y + (kPaletteCell - text.y) * 0.5f),
                      ImGui::GetColorU32(ImGuiCol_Text), terrains[t].name.c_str());
        if (hovered)
            value_ui::HintTooltip(Translate("tilemap.terrain_tip"));
        if (paint.terrain == static_cast<int>(t))
            draw->AddRect(min, max, IM_COL32(255, 200, 40, 255), 3.f, 0, 2.f);
        ImGui::PopID();
    }
    return chosen;
}

// The palette: the frames of the tile set, the eraser first. Returns true when a tile was chosen.
bool DrawPalette(EditorFrameContext& ctx, const sprite2d::SpritePicture& tileset, int& selected, bool tileActive)
{
    const uint32_t frames = sprite2d::SpriteFrameCount(tileset.sheet, tileset.width, tileset.height);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x * 0.5f;
    const int perRow = std::max(1, static_cast<int>((avail + spacing) / (kPaletteCell + spacing)));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    bool chosen = false;
    for (int i = -1; i < static_cast<int>(frames); ++i)
    {
        const int slot = i + 1;
        if (slot % perRow != 0)
            ImGui::SameLine(0.f, spacing);
        ImGui::PushID(i);
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const ImVec2 max(min.x + kPaletteCell, min.y + kPaletteCell);
        if (ImGui::InvisibleButton("##tile", ImVec2(kPaletteCell, kPaletteCell)))
        {
            selected = i;
            chosen = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        draw->AddRectFilled(min, max, ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 3.f);
        if (i < 0)
        {
            const char* icon = ICON_LC_SQUARE_DASHED;
            const ImVec2 size = ImGui::CalcTextSize(icon);
            draw->AddText(ImVec2(min.x + (kPaletteCell - size.x) * 0.5f, min.y + (kPaletteCell - size.y) * 0.5f),
                          ImGui::GetColorU32(ImGuiCol_Text), icon);
            if (hovered)
                value_ui::HintTooltip(Translate("tilemap.eraser_tip"));
        }
        else
        {
            if (!DrawSheetFrame(ctx, tileset.sheet, static_cast<uint32_t>(i), {min.x + 3.f, min.y + 3.f},
                                {kPaletteCell - 6.f, kPaletteCell - 6.f}))
                draw->AddText(ImVec2(min.x + 4.f, min.y + 4.f), ImGui::GetColorU32(ImGuiCol_TextDisabled), "...");
            if (hovered)
            {
                char text[32];
                std::snprintf(text, sizeof(text), "%s %d", Translate("tilemap.tile"), i);
                value_ui::HintTooltip(text);
            }
        }
        if (tileActive && selected == i)
            draw->AddRect(min, max, IM_COL32(255, 200, 40, 255), 3.f, 0, 2.f);
        // Marks of the tile set: passable (no collision) and animated tiles.
        if (i >= 0)
            if (const sprite2d::SpriteTileInfo* info = sprite2d::FindTileInfo(tileset.sheet, static_cast<uint32_t>(i)))
            {
                if (!info->solid)
                    draw->AddRectFilled(ImVec2(max.x - 9.f, min.y + 3.f), ImVec2(max.x - 3.f, min.y + 9.f),
                                        IM_COL32(80, 170, 255, 230), 1.f);
                if (!info->animation.empty())
                    draw->AddTriangleFilled(ImVec2(min.x + 3.f, max.y - 10.f), ImVec2(min.x + 3.f, max.y - 3.f),
                                            ImVec2(min.x + 9.f, max.y - 6.5f), IM_COL32(255, 220, 80, 230));
            }
        ImGui::PopID();
    }
    return chosen;
}

} // namespace

void BeginTilePaint(EditorFrameContext& ctx, EntityID entity)
{
    TilePaint& paint = Get().tilePaint;
    if (paint.entity == entity)
        return;
    EndTilePaint(ctx);
    EndPolygonEdit(ctx);   // one edit mode in the view at a time
    paint.entity = entity;
}

void EndTilePaint(EditorFrameContext& ctx)
{
    TilePaint& paint = Get().tilePaint;
    if (paint.stroke)
        CommitPendingComponentEdit(ctx, kPaintKey);
    const TilePaint keep = paint;
    paint = TilePaint{};
    // What was chosen stays for the next time.
    paint.tile = keep.tile;
    paint.terrain = keep.terrain;
    paint.tool = keep.tool;
}

bool IsTilePainting(EntityID entity)
{
    return Get().tilePaint.entity == entity && entity.IsValid();
}

bool UpdateTilePaint(EditorFrameContext& ctx)
{
    sprite2d::TilemapComponent* map = PaintedMap(ctx);
    if (!map)
        return false;
    TilePaint& paint = Get().tilePaint;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::GetIO().WantTextInput)
    {
        EndTilePaint(ctx);
        return false;
    }
    const bool inView = EditorMouseInSceneView(ctx);
    uint32_t column = 0u, row = 0u;
    const bool onCell = MouseCell(ctx, paint.entity, column, row);
    // While dragging a rectangle the last cell stays when the mouse leaves the map.
    if (onCell || !(paint.stroke && paint.tool == TileTool::Rect))
    {
        paint.hoverColumn = onCell ? static_cast<int>(column) : -1;
        paint.hoverRow = onCell ? static_cast<int>(row) : -1;
    }

    // A stroke: left paints, right erases; one undo step until release. The
    // brush paints every cell it passes, the rectangle the cells between press
    // and release, fill the joined cells that held the same tile.
    if (!paint.stroke && inView)
    {
        const bool left = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        const bool right = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        if ((left || right) && (onCell || paint.tool == TileTool::Brush))
        {
            BeginPendingComponentEdit<sprite2d::TilemapComponent>(ctx, kPaintKey, "history.paint_tiles", paint.entity);
            paint.stroke = true;
            paint.erase = right;
            paint.startColumn = onCell ? static_cast<int>(column) : -1;
            paint.startRow = onCell ? static_cast<int>(row) : -1;
            map = ctx.world.Get<sprite2d::TilemapComponent>(paint.entity);
            if (map && onCell && paint.tool == TileTool::Fill)
            {
                const auto tileset = PictureOf(map->tileset);
                const auto cells = sprite2d::TileFloodCells(*map, {column, row});
                ApplyToCells(*map, tileset ? &tileset->sheet : nullptr, paint, cells, paint.erase);
            }
        }
    }
    if (paint.stroke)
    {
        const ImGuiMouseButton button = paint.erase ? ImGuiMouseButton_Right : ImGuiMouseButton_Left;
        const auto tileset = map ? PictureOf(map->tileset) : std::nullopt;
        const sprite2d::SpriteSheet* sheet = tileset ? &tileset->sheet : nullptr;
        if (ImGui::IsMouseDown(button))
        {
            if (onCell && map && paint.tool == TileTool::Brush)
            {
                const sprite2d::TileCell cell{column, row};
                ApplyToCells(*map, sheet, paint, std::span<const sprite2d::TileCell>(&cell, 1u), paint.erase);
            }
        }
        else
        {
            if (map && paint.tool == TileTool::Rect && paint.startColumn >= 0 && paint.startRow >= 0)
            {
                // The end: the cell under the mouse, else the last one it was on.
                const sprite2d::TileCell a{static_cast<uint32_t>(paint.startColumn), static_cast<uint32_t>(paint.startRow)};
                const sprite2d::TileCell b = onCell ? sprite2d::TileCell{column, row}
                                           : paint.hoverColumn >= 0 && paint.hoverRow >= 0
                                               ? sprite2d::TileCell{static_cast<uint32_t>(paint.hoverColumn),
                                                                    static_cast<uint32_t>(paint.hoverRow)}
                                               : a;
                const auto cells = sprite2d::TileRectCells(*map, a, b);
                ApplyToCells(*map, sheet, paint, cells, paint.erase);
            }
            CommitPendingComponentEdit(ctx, kPaintKey);
            paint.stroke = false;
            paint.startColumn = paint.startRow = -1;
        }
    }
    // While painting, clicks in the view belong to the brush (no selection, no gizmo).
    return inView || paint.stroke;
}

void DrawTilemapGizmos(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw)
        return;
    auto& dd = *ctx.debugDraw;
    const TilePaint& paint = Get().tilePaint;
    std::as_const(ctx.world).View<sprite2d::TilemapComponent, WorldTransformComponent>(
        [&](EntityID id, const sprite2d::TilemapComponent& map, const WorldTransformComponent& transform) {
            if (!IsSelected2D(ctx, id))
                return;
            const auto tileset = PictureOf(map.tileset);
            const math::Vec2 tile = tileset ? sprite2d::TileSize2D(*tileset) : math::Vec2{};
            if (tile.x <= 0.f || tile.y <= 0.f)
                return;
            const sprite2d::SpritePlacement2D placement = sprite2d::SpritePlacement(transform.matrix);
            math::Vec3 border[4];
            CellCorners(placement, tile, 0.f, 0.f, static_cast<float>(map.columns), static_cast<float>(map.rows), border);
            Outline(dd, border, {1.f, 0.55f, 0.1f, 1.f});
            if (paint.entity != id)
                return;
            // The grid while painting (thin lines; skipped for very large maps).
            if (map.columns <= 128u && map.rows <= 128u)
            {
                const math::Vec4 grid{0.6f, 0.6f, 0.65f, 0.35f};
                for (uint32_t c = 1; c < map.columns; ++c)
                {
                    math::Vec3 line[4];
                    CellCorners(placement, tile, static_cast<float>(c), 0.f, static_cast<float>(c), static_cast<float>(map.rows), line);
                    dd.Line(line[0], line[3], grid);
                }
                for (uint32_t r = 1; r < map.rows; ++r)
                {
                    math::Vec3 line[4];
                    CellCorners(placement, tile, 0.f, static_cast<float>(r), static_cast<float>(map.columns), static_cast<float>(r), line);
                    dd.Line(line[0], line[1], grid);
                }
            }
            if (paint.hoverColumn >= 0 && paint.hoverRow >= 0)
            {
                math::Vec3 cell[4];
                float c0 = static_cast<float>(paint.hoverColumn), r0 = static_cast<float>(paint.hoverRow);
                float c1 = c0 + 1.f, r1 = r0 + 1.f;
                if (paint.stroke && paint.tool == TileTool::Rect && paint.startColumn >= 0 && paint.startRow >= 0)
                {
                    const float sc = static_cast<float>(paint.startColumn), sr = static_cast<float>(paint.startRow);
                    c1 = std::max(c0, sc) + 1.f;
                    r1 = std::max(r0, sr) + 1.f;
                    c0 = std::min(c0, sc);
                    r0 = std::min(r0, sr);
                }
                CellCorners(placement, tile, c0, r0, c1, r1, cell);
                const bool erase = paint.stroke ? paint.erase : (paint.tile < 0 && paint.terrain < 0);
                Outline(dd, cell, erase ? math::Vec4{1.f, 0.2f, 0.1f, 1.f} : math::Vec4{1.f, 0.85f, 0.f, 1.f});
            }
        });
}

void DrawTilemapSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::TilemapComponent>(entity))
        return;
    SyncProject(ctx);
    const bool open = EditorComponentHeader(Label("component.tilemap", "tilemap_hdr").c_str(), ICON_LC_GRID_3X3, kTilemapColor);
    if (BeginEditorComponentMenu("##tilemap_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::TilemapComponent>(ctx, entity, "component.tilemap");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("tilemap.clear", "tilemap_clear").c_str()))
            EditComponents<sprite2d::TilemapComponent>(ctx, "history.edit_tilemap", entity, [&] {
                if (auto* map = ctx.world.Get<sprite2d::TilemapComponent>(entity))
                    std::fill(map->tiles.begin(), map->tiles.end(), sprite2d::kTileEmpty);
            });
        if (ImGui::MenuItem(Label("tilemap.remove", "tilemap_remove").c_str()))
        {
            if (IsTilePainting(entity))
                EndTilePaint(ctx);
            EditComponents<sprite2d::TilemapComponent>(ctx, "history.remove_component", entity, [&] {
                ctx.world.Remove<sprite2d::TilemapComponent>(entity);
            });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    State& s = Get();
    TilePaint& paint = s.tilePaint;
    bool commit = false;
    bool toggleCollision = false;
    {
        UndoScope<sprite2d::TilemapComponent> undo(ctx, entity, "tilemap", "history.edit_tilemap");
        auto* map = ctx.world.Get<sprite2d::TilemapComponent>(entity);
        const auto tileset = PictureOf(map->tileset);

        // 1. What is going on.
        if (map->tileset.empty())
            ImGui::TextColored(theme::kWarning, "%s", Translate("tilemap.status_no_tileset"));
        else if (!tileset)
            ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.status_missing"));

        // 2. Tile set: a .sprite sheet (frames = tiles) or a plain picture.
        {
            bool clear = false;
            std::string pictureDrop;
            EditorAssetFieldOptions options;
            options.payload = kSpritePayload;
            options.hint = Translate("tilemap.tileset_hint");
            if (sprite2d::IsSpriteSheetPath(map->tileset))
            {
                options.actionIcon = ICON_LC_EXTERNAL_LINK;
                options.actionTip = Translate("sprite2d.open_in_editor");
            }
            options.menu = [&] {
                if (!map->tileset.empty())
                    clear = ImGui::MenuItem(Label("common.remove", "tilemap_tileset_clear").c_str());
            };
            options.afterField = [&] { pictureDrop = AcceptPictureDrop(); };
            const EditorAssetFieldResult field = EditorAssetField(
                ctx, Label("tilemap.tileset", "tilemap_tileset").c_str(), ShownPath(map->tileset), map->tileset, options);
            if (!field.dropped.empty())
                map->tileset = NormalPath(field.dropped);
            if (!pictureDrop.empty() && IsPicturePath(PathFromUtf8(pictureDrop)))
                map->tileset = NormalPath(pictureDrop);
            if (clear)
                map->tileset.clear();
            if (field.action)
                (void)OpenSpriteSheet(ctx, map->tileset);
            if (!field.dropped.empty() || !pictureDrop.empty() || clear)
                commit = true;
        }

        // Size of the grid: applied when the field is let go, so shrinking while
        // dragging does not throw tiles away on the way.
        {
            value_ui::GridScope grid;
            TileGridEdit& edit = s.tileGridEdit;
            if (edit.entity != entity)
                edit = TileGridEdit{entity, static_cast<int>(map->columns), static_cast<int>(map->rows), false};
            if (!edit.active)
            {
                edit.columns = static_cast<int>(map->columns);
                edit.rows = static_cast<int>(map->rows);
            }
            const int maxCells = static_cast<int>(sprite2d::kTilemapMaxCells);
            if (value_ui::DragInt(Label("tilemap.columns", "tilemap_columns").c_str(), &edit.columns, 0.2f, 1, maxCells))
                edit.active = true;
            const bool doneColumns = ImGui::IsItemDeactivated();
            if (value_ui::DragInt(Label("tilemap.rows", "tilemap_rows").c_str(), &edit.rows, 0.2f, 1, maxCells))
                edit.active = true;
            const bool doneRows = ImGui::IsItemDeactivated();
            if (edit.active && (doneColumns || doneRows))
            {
                edit.active = false;
                const uint32_t columns = static_cast<uint32_t>(std::clamp(edit.columns, 1, maxCells));
                const uint32_t rows = static_cast<uint32_t>(std::clamp(edit.rows, 1, maxCells));
                if (columns != map->columns || rows != map->rows)
                {
                    map->Resize(columns, rows);
                    commit = true;
                }
            }
            if (tileset)
            {
                const math::Vec2 tile = sprite2d::TileSize2D(*tileset);
                const float ppu = tileset->sheet.pixelsPerUnit > 0.f ? tileset->sheet.pixelsPerUnit : 100.f;
                char text[64];
                std::snprintf(text, sizeof(text), "%.0f x %.0f px", tile.x * ppu, tile.y * ppu);
                value_ui::RowLabel(Translate("tilemap.tile_size"));
                ImGui::TextDisabled("%s", text);
            }
        }

        // 3. Palette, tool and brush.
        if (tileset)
        {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", Translate("tilemap.palette"));
            ImGui::PopStyleColor();
            const uint32_t frames = sprite2d::SpriteFrameCount(tileset->sheet, tileset->width, tileset->height);
            if (paint.tile >= static_cast<int>(frames))
                paint.tile = 0;
            if (paint.terrain >= static_cast<int>(tileset->sheet.terrains.size()))
                paint.terrain = -1;
            if (!tileset->sheet.terrains.empty())
            {
                if (DrawTerrainPalette(ctx, *tileset, paint))
                    BeginTilePaint(ctx, entity);
                ImGui::Spacing();
            }
            if (DrawPalette(ctx, *tileset, paint.tile, paint.terrain < 0))
            {
                paint.terrain = -1;
                BeginTilePaint(ctx, entity);   // choosing a tile starts painting
            }
            ImGui::Spacing();
            value_ui::GridScope grid;
            const char* tools[] = {Translate("tilemap.tool_brush"), Translate("tilemap.tool_rect"), Translate("tilemap.tool_fill")};
            const char* tips[] = {Translate("tilemap.tool_brush_tip"), Translate("tilemap.tool_rect_tip"),
                                  Translate("tilemap.tool_fill_tip")};
            int tool = static_cast<int>(paint.tool);
            if (value_ui::Segmented(Label("tilemap.tool", "tilemap_tool").c_str(), &tool, tools, 3, tips))
            {
                paint.tool = static_cast<TileTool>(std::clamp(tool, 0, 2));
                BeginTilePaint(ctx, entity);
            }
        }
        const bool painting = IsTilePainting(entity);
        ImGui::BeginDisabled(!tileset);
        if (painting)
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        const std::string paintLabel = std::string(ICON_LC_MOUSE_POINTER_2 "  ") +
                                       Translate(painting ? "tilemap.paint_done" : "tilemap.paint");
        if (EditorSectionButton(paintLabel.c_str(), -1.f))
        {
            if (painting)
                EndTilePaint(ctx);
            else
                BeginTilePaint(ctx, entity);
        }
        if (painting)
            ImGui::PopStyleColor();
        ImGui::EndDisabled();
        Tip("tilemap.paint_tip");
        if (painting)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", Translate("tilemap.paint_hint"));
            ImGui::PopStyleColor();
        }

        // 4. Look and order.
        {
            value_ui::GridScope grid;
            bool solid = std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(entity) != nullptr;
            if (value_ui::Checkbox(Label("tilemap.collision", "tilemap_collision").c_str(), &solid))
                toggleCollision = true;
            Tip("tilemap.collision_tip");
            value_ui::ColorEdit4(Label("sprite2d.color", "tilemap_color").c_str(), &map->color.x);
            if (LayerCombo(Label("sprite2d.layer", "tilemap_layer").c_str(), map->sortingLayer))
                commit = true;
            int order = map->order;
            if (value_ui::DragInt(Label("sprite2d.order", "tilemap_order").c_str(), &order, 0.2f))
                map->order = order;
            Tip("sprite2d.order_tip");
            if (value_ui::Checkbox(Label("sprite2d.visible", "tilemap_visible").c_str(), &map->visible))
                commit = true;
        }
        if (commit)
            undo.CommitOnExit();
    }
    // Collision is its own component (a collider without shapes = the filled cells).
    if (toggleCollision)
        EditComponents<sprite2d::Collider2DComponent>(ctx, "history.edit_tilemap", entity, [&] {
            if (std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(entity))
                ctx.world.Remove<sprite2d::Collider2DComponent>(entity);
            else
                ctx.world.Add<sprite2d::Collider2DComponent>(entity);
        });
}

} // namespace engine::renderer::addons::editor::editor2d

#else

namespace engine::renderer::addons::editor::editor2d {
void DrawTilemapSection(EditorFrameContext&, EntityID) {}
void BeginTilePaint(EditorFrameContext&, EntityID) {}
void EndTilePaint(EditorFrameContext&) {}
bool IsTilePainting(EntityID) { return false; }
bool UpdateTilePaint(EditorFrameContext&) { return false; }
void DrawTilemapGizmos(EditorFrameContext&) {}
} // namespace engine::renderer::addons::editor::editor2d

#endif
