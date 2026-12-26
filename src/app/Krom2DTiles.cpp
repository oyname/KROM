// =============================================================================
// KROM Engine - src/app/Krom2DTiles.cpp
// Krom:: tilemaps (krom2d.h): a TilemapComponent whose tiles are the frames of
// a LPSPRITE. Positions in virtual pixels of the main 2D camera.
// =============================================================================
#include "krom2d.h"
#include "KromEntityApi.hpp"
#include "src/app/Krom2DSetup.hpp"

#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/Tilemap2D.hpp"

#include <algorithm>
#include <cmath>

namespace Krom {

namespace {

using engine::sprite2d::TilemapComponent;

engine::ecs::World* LiveWorld()
{
    return internal::Get2DContext().world;
}

TilemapComponent* MapOf(LPENTITY entity)
{
    engine::ecs::World* world = LiveWorld();
    return world && world->IsAlive(entity) ? world->Get<TilemapComponent>(entity) : nullptr;
}

engine::sprite2d::Camera2DComponent Camera(const engine::ecs::World& world)
{
    if (const auto* camera = internal::MainCamera2D(world))
        return *camera;
    return {};
}

bool ValidSize(int columns, int rows)
{
    return columns > 0 && rows > 0 && static_cast<uint32_t>(columns) <= engine::sprite2d::kTilemapMaxCells &&
           static_cast<uint32_t>(rows) <= engine::sprite2d::kTilemapMaxCells;
}

} // namespace

LPENTITY CreateTilemap(LPSPRITE tileset, int columns, int rows, float x, float y, const char* name)
{
    engine::ecs::World* world = LiveWorld();
    const std::string* image = internal::SpriteName2D(tileset);
    if (!world || !image || !ValidSize(columns, rows))
        return NULL_LPENTITY;
    const LPENTITY entity = internal::CreateEntity(world, name ? name : "Tilemap");
    if (!entity.IsValid())
        return NULL_LPENTITY;
    TilemapComponent map;
    map.tileset = *image;
    map.columns = static_cast<uint32_t>(columns);
    map.rows = static_cast<uint32_t>(rows);
    map.tiles.assign(static_cast<size_t>(columns) * static_cast<size_t>(rows), engine::sprite2d::kTileEmpty);
    world->Add<TilemapComponent>(entity, std::move(map));
    (void)internal::SetPosition(world, entity, engine::sprite2d::VirtualToWorld(Camera(*world), x, y));
    return entity;
}

bool SetTile(LPENTITY map, int column, int row, int tile)
{
    TilemapComponent* component = MapOf(map);
    return component && column >= 0 && row >= 0 &&
           component->Set(static_cast<uint32_t>(column), static_cast<uint32_t>(row), tile);
}

int GetTile(LPENTITY map, int column, int row)
{
    const TilemapComponent* component = MapOf(map);
    if (!component || column < 0 || row < 0)
        return engine::sprite2d::kTileEmpty;
    return component->At(static_cast<uint32_t>(column), static_cast<uint32_t>(row));
}

bool FillTiles(LPENTITY map, int column, int row, int width, int height, int tile)
{
    TilemapComponent* component = MapOf(map);
    if (!component || width <= 0 || height <= 0)
        return false;
    const int c0 = std::max(column, 0), r0 = std::max(row, 0);
    const int c1 = std::min(column + width, static_cast<int>(component->columns));
    const int r1 = std::min(row + height, static_cast<int>(component->rows));
    for (int r = r0; r < r1; ++r)
        for (int c = c0; c < c1; ++c)
            component->Set(static_cast<uint32_t>(c), static_cast<uint32_t>(r), tile);
    return c0 < c1 && r0 < r1;
}

bool ResizeTilemap(LPENTITY map, int columns, int rows)
{
    TilemapComponent* component = MapOf(map);
    if (!component || !ValidSize(columns, rows))
        return false;
    component->Resize(static_cast<uint32_t>(columns), static_cast<uint32_t>(rows));
    return true;
}

bool TileAt(LPENTITY map, float x, float y, int* column, int* row)
{
    engine::ecs::World* world = LiveWorld();
    if (!world || !MapOf(map))
        return false;
    const engine::math::Vec3 p = engine::sprite2d::VirtualToWorld(Camera(*world), x, y);
    uint32_t c = 0u, r = 0u;
    if (!engine::sprite2d::TilemapCellAt2D(*world, map, {p.x, p.y}, internal::PictureLookup2D(), c, r))
        return false;
    if (column) *column = static_cast<int>(c);
    if (row) *row = static_cast<int>(r);
    return true;
}

bool TilemapCollision(LPENTITY map, bool solid)
{
    engine::ecs::World* world = LiveWorld();
    if (!world || !MapOf(map))
        return false;
    if (!solid)
    {
        world->Remove<engine::sprite2d::Collider2DComponent>(map);
        return true;
    }
    // No shapes of its own: the filled cells are the shapes.
    world->SetComponent(map, engine::sprite2d::Collider2DComponent{});
    return true;
}

bool TilemapOrder(LPENTITY map, const char* layer, int order)
{
    TilemapComponent* component = MapOf(map);
    if (!component)
        return false;
    component->sortingLayer = layer && layer[0] != '\0' ? layer : "Default";
    component->order = order;
    return true;
}

bool TilemapColor(LPENTITY map, float r, float g, float b, float a)
{
    TilemapComponent* component = MapOf(map);
    if (!component)
        return false;
    component->color = {std::clamp(r, 0.f, 1.f), std::clamp(g, 0.f, 1.f), std::clamp(b, 0.f, 1.f), std::clamp(a, 0.f, 1.f)};
    return true;
}

int FloodFillTiles(LPENTITY map, int column, int row, int tile)
{
    TilemapComponent* component = MapOf(map);
    if (!component || column < 0 || row < 0)
        return 0;
    const auto cells = engine::sprite2d::TileFloodCells(
        *component, {static_cast<uint32_t>(column), static_cast<uint32_t>(row)});
    return static_cast<int>(engine::sprite2d::SetTiles2D(*component, cells, tile));
}

bool IsTileSolid(LPENTITY map, int column, int row)
{
    const TilemapComponent* component = MapOf(map);
    if (!component || column < 0 || row < 0)
        return false;
    const int32_t tile = component->At(static_cast<uint32_t>(column), static_cast<uint32_t>(row));
    if (tile < 0)
        return false;
    const auto tileset = internal::PictureLookup2D()(component->tileset);
    return tileset && engine::sprite2d::IsTileSolid(tileset->sheet, tile, tileset->FrameCount());
}

bool PaintTerrain(LPENTITY map, int column, int row, const char* terrain)
{
    TilemapComponent* component = MapOf(map);
    if (!component || column < 0 || row < 0 || static_cast<uint32_t>(column) >= component->columns ||
        static_cast<uint32_t>(row) >= component->rows)
        return false;
    const auto tileset = internal::PictureLookup2D()(component->tileset);
    if (!tileset)
        return false;
    int32_t index = -1;
    if (terrain && *terrain)
    {
        for (size_t i = 0; i < tileset->sheet.terrains.size(); ++i)
            if (tileset->sheet.terrains[i].name == terrain)
                index = static_cast<int32_t>(i);
        if (index < 0)
            return false;
    }
    const engine::sprite2d::TileCell cell{static_cast<uint32_t>(column), static_cast<uint32_t>(row)};
    engine::sprite2d::PaintTerrain2D(*component, tileset->sheet, index, std::span<const engine::sprite2d::TileCell>(&cell, 1u));
    return true;
}

} // namespace Krom
