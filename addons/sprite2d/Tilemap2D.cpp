// =============================================================================
// KROM Engine - addons/sprite2d/Tilemap2D.cpp
// =============================================================================
#include "addons/sprite2d/Tilemap2D.hpp"

#include <algorithm>

namespace engine::sprite2d {

std::vector<TileCell> TileRectCells(const TilemapComponent& map, TileCell a, TileCell b)
{
    std::vector<TileCell> cells;
    if (map.columns == 0u || map.rows == 0u)
        return cells;
    const uint32_t c0 = std::min(std::min(a.column, b.column), map.columns - 1u);
    const uint32_t c1 = std::min(std::max(a.column, b.column), map.columns - 1u);
    const uint32_t r0 = std::min(std::min(a.row, b.row), map.rows - 1u);
    const uint32_t r1 = std::min(std::max(a.row, b.row), map.rows - 1u);
    cells.reserve(static_cast<size_t>(c1 - c0 + 1u) * (r1 - r0 + 1u));
    for (uint32_t r = r0; r <= r1; ++r)
        for (uint32_t c = c0; c <= c1; ++c)
            cells.push_back({c, r});
    return cells;
}

std::vector<TileCell> TileFloodCells(const TilemapComponent& map, TileCell start, size_t maxCells)
{
    std::vector<TileCell> cells;
    if (start.column >= map.columns || start.row >= map.rows)
        return cells;
    const int32_t target = map.At(start.column, start.row);
    std::vector<uint8_t> seen(static_cast<size_t>(map.columns) * map.rows, 0u);
    std::vector<TileCell> open{start};
    seen[static_cast<size_t>(start.row) * map.columns + start.column] = 1u;
    while (!open.empty() && cells.size() < maxCells)
    {
        const TileCell cell = open.back();
        open.pop_back();
        cells.push_back(cell);
        const auto visit = [&](int64_t c, int64_t r) {
            if (c < 0 || r < 0 || c >= map.columns || r >= map.rows)
                return;
            uint8_t& mark = seen[static_cast<size_t>(r) * map.columns + static_cast<size_t>(c)];
            if (mark || map.At(static_cast<uint32_t>(c), static_cast<uint32_t>(r)) != target)
                return;
            mark = 1u;
            open.push_back({static_cast<uint32_t>(c), static_cast<uint32_t>(r)});
        };
        visit(int64_t(cell.column) + 1, cell.row);
        visit(int64_t(cell.column) - 1, cell.row);
        visit(cell.column, int64_t(cell.row) + 1);
        visit(cell.column, int64_t(cell.row) - 1);
    }
    // Row by row: the same order for the same map (undo, tests).
    std::sort(cells.begin(), cells.end(), [](const TileCell& a, const TileCell& b) {
        return a.row != b.row ? a.row < b.row : a.column < b.column;
    });
    return cells;
}

size_t SetTiles2D(TilemapComponent& map, std::span<const TileCell> cells, int32_t tile)
{
    size_t changed = 0u;
    for (const TileCell& cell : cells)
        if (map.At(cell.column, cell.row) != (tile < 0 ? kTileEmpty : tile) && map.Set(cell.column, cell.row, tile))
            ++changed;
    return changed;
}

uint32_t TerrainMask2D(const TilemapComponent& map, const SpriteSheet& sheet, int32_t terrain, TileCell cell) noexcept
{
    if (terrain < 0)
        return 0u;
    const auto same = [&](int64_t c, int64_t r) {
        if (c < 0 || r < 0 || c >= map.columns || r >= map.rows)
            return false;
        return TerrainOf(sheet, map.At(static_cast<uint32_t>(c), static_cast<uint32_t>(r))) == terrain;
    };
    uint32_t mask = 0u;
    if (same(cell.column, int64_t(cell.row) - 1)) mask |= kTerrainNorth;
    if (same(int64_t(cell.column) + 1, cell.row)) mask |= kTerrainEast;
    if (same(cell.column, int64_t(cell.row) + 1)) mask |= kTerrainSouth;
    if (same(int64_t(cell.column) - 1, cell.row)) mask |= kTerrainWest;
    return mask;
}

size_t PaintTerrain2D(TilemapComponent& map, const SpriteSheet& sheet, int32_t terrain, std::span<const TileCell> cells)
{
    if (terrain >= static_cast<int32_t>(sheet.terrains.size()))
        return 0u;
    const std::vector<int32_t> before = map.tiles;
    // First mark the cells as the terrain (any of its tiles), then fit them.
    int32_t marker = kTileEmpty;
    if (terrain >= 0)
    {
        marker = TerrainTile(sheet.terrains[static_cast<size_t>(terrain)], 15u);
        if (marker < 0)
            return 0u;   // the terrain has no tiles yet
    }
    for (const TileCell& cell : cells)
        map.Set(cell.column, cell.row, marker);
    // The cells and their neighbours that are terrain tiles get the tile of their pattern.
    std::vector<TileCell> fit;
    fit.reserve(cells.size() * 5u);
    const auto add = [&](int64_t c, int64_t r) {
        if (c >= 0 && r >= 0 && c < map.columns && r < map.rows)
            fit.push_back({static_cast<uint32_t>(c), static_cast<uint32_t>(r)});
    };
    for (const TileCell& cell : cells)
    {
        add(cell.column, cell.row);
        add(int64_t(cell.column) + 1, cell.row);
        add(int64_t(cell.column) - 1, cell.row);
        add(cell.column, int64_t(cell.row) + 1);
        add(cell.column, int64_t(cell.row) - 1);
    }
    std::sort(fit.begin(), fit.end(), [](const TileCell& a, const TileCell& b) {
        return a.row != b.row ? a.row < b.row : a.column < b.column;
    });
    fit.erase(std::unique(fit.begin(), fit.end()), fit.end());
    // Masks from the marked map first, then write: the result does not depend on the order.
    std::vector<std::pair<TileCell, int32_t>> results;
    for (const TileCell& cell : fit)
    {
        const int32_t t = TerrainOf(sheet, map.At(cell.column, cell.row));
        if (t < 0)
            continue;
        const int32_t tile = TerrainTile(sheet.terrains[static_cast<size_t>(t)], TerrainMask2D(map, sheet, t, cell));
        if (tile >= 0)
            results.push_back({cell, tile});
    }
    for (const auto& [cell, tile] : results)
        map.Set(cell.column, cell.row, tile);
    size_t changed = 0u;
    for (size_t i = 0; i < map.tiles.size() && i < before.size(); ++i)
        changed += map.tiles[i] != before[i] ? 1u : 0u;
    return changed;
}

} // namespace engine::sprite2d
