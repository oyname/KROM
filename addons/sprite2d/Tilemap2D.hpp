#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/Tilemap2D.hpp
// Editing a tilemap like the editor's tools do: rectangles, flood fill and
// auto-tile terrains (SpriteTerrain). Used by the editor, scripts and the
// Krom wrapper alike, so all three paint the same.
// =============================================================================
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteSheet.hpp"

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace engine::sprite2d {

struct TileCell
{
    uint32_t column = 0u, row = 0u;
    bool operator==(const TileCell&) const = default;
};

// The cells of the rectangle between two corners (any order), clipped to the map.
[[nodiscard]] std::vector<TileCell> TileRectCells(const TilemapComponent& map, TileCell a, TileCell b);
// The cells joined to start (4 neighbours) that hold the same tile as start, at
// most maxCells. Empty when start lies outside.
[[nodiscard]] std::vector<TileCell> TileFloodCells(const TilemapComponent& map, TileCell start,
                                                   size_t maxCells = 1u << 20u);
// Puts tile into every cell (kTileEmpty clears). Returns how many changed.
size_t SetTiles2D(TilemapComponent& map, std::span<const TileCell> cells, int32_t tile);

// Which neighbours of a cell belong to the terrain (kTerrainNorth ...).
[[nodiscard]] uint32_t TerrainMask2D(const TilemapComponent& map, const SpriteSheet& sheet, int32_t terrain,
                                     TileCell cell) noexcept;
// Paints the terrain into the cells (terrain < 0 clears them) and fits them and
// their neighbours of the same terrain to each other. Returns how many changed.
size_t PaintTerrain2D(TilemapComponent& map, const SpriteSheet& sheet, int32_t terrain, std::span<const TileCell> cells);

} // namespace engine::sprite2d
