// =============================================================================
// KROM Engine - examples/world_2d.cpp
// Tilemap, 9-slice and 2D light with the Krom:: wrapper (krom2d.h): a cave of
// tiles lit by flickering torches and a lamp you move; the tiles have a normal
// map, so the bricks show relief. Balls fall onto the tiles (physics), the
// panel at the top is one 9-slice sprite.
//   Arrows: move the lamp   Space: dig the tile under the lamp
//   Enter: drop a ball       L: lamp on/off
// --demo: moves the lamp, digs and drops by itself, checks the commands and
// ends after 6 seconds (exit code 2 when a command failed).
// =============================================================================
#include "krom2d.h"
#include "ExampleBackend.hpp"
#include "core/Debug.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr int kWidth = 320;
constexpr int kHeight = 240;
constexpr int kTile = 16;
constexpr int kColumns = kWidth / kTile;
constexpr int kRows = kHeight / kTile;

enum Tile { Grass = 0, Dirt = 1, Stone = 2, WallBrick = 3, Wood = 4, Water = 5, Metal = 6, Crate = 7 };

struct World
{
    LPENTITY camera = NULL_LPENTITY;
    LPSPRITE tiles = NULL_SPRITE;
    LPSPRITE panel = NULL_SPRITE;
    LPSPRITE balls = NULL_SPRITE;
    LPENTITY back = NULL_LPENTITY;
    LPENTITY level = NULL_LPENTITY;
    LPENTITY lamp = NULL_LPENTITY;
    LPENTITY box = NULL_LPENTITY;
    std::vector<LPENTITY> torches;
    std::vector<LPENTITY> balls_;
    float lampX = 160.f, lampY = 120.f;
    bool lampOn = true;
    float clock = 0.f;
    bool demo = false;
    int failures = 0;

    void Check(bool ok, const char* what)
    {
        if (!ok)
        {
            ++failures;
            engine::Debug::LogError("world_2d: %s failed", what);
        }
    }

    void Torch(float x, float y)
    {
        const LPENTITY light = Krom::CreateLight2D(Krom::LIGHT_POINT, x, y, 90.f, 255, 150, 60, 1.4f);
        Check(light.IsValid(), "CreateLight2D");
        Check(Krom::Light2DHeight(light, 24.f), "Light2DHeight");
        torches.push_back(light);
        // The flame: a small additive ball (additive sprites are light themselves, unlit).
        const LPENTITY flame = Krom::CreateSprite(balls, x, y, "Flame");
        Krom::SpriteFrame(flame, 0);
        Krom::SpriteBlend(flame, Krom::BLEND_ADD);
        Krom::SpriteColor(flame, 1.f, 0.55f, 0.15f);
        Krom::ScaleSprite(flame, 0.35f, 0.5f);
        Krom::SpriteOrder(flame, "World", 10);
    }

    bool Init()
    {
        camera = Krom::Create2DCamera(kWidth, kHeight, Krom::STRETCH_PIXEL);
        Krom::CameraColor(camera, 8, 8, 12);
        Check(Krom::DefineSortingLayer("Background"), "DefineSortingLayer");
        Krom::DefineSortingLayer("World");
        Krom::DefineSortingLayer("UI");
        Check(Krom::SortingLayerLit("UI", false), "SortingLayerLit");

        tiles = Krom::LoadSprite("sprite2d/tiles.sprite");
        panel = Krom::LoadSprite("sprite2d/panel.sprite");
        balls = Krom::LoadSprite("sprite2d/balls.sprite");
        if (!tiles.IsValid() || !panel.IsValid() || !balls.IsValid())
            return false;

        // Back wall: dark bricks everywhere, a bit darker.
        back = Krom::CreateTilemap(tiles, kColumns, kRows, 0.f, 0.f, "Back");
        Check(Krom::FillTiles(back, 0, 0, kColumns, kRows, WallBrick), "FillTiles");
        Check(Krom::TilemapOrder(back, "Background", 0), "TilemapOrder");
        Check(Krom::TilemapColor(back, 0.6f, 0.6f, 0.7f), "TilemapColor");

        // The level: ground, platforms, water, crates.
        level = Krom::CreateTilemap(tiles, kColumns, kRows, 0.f, 0.f, "Level");
        Krom::TilemapOrder(level, "World", 0);
        Krom::FillTiles(level, 0, kRows - 2, kColumns, 1, Grass);
        Krom::FillTiles(level, 0, kRows - 1, kColumns, 1, Dirt);
        Krom::FillTiles(level, 0, 0, 1, kRows - 2, Stone);
        Krom::FillTiles(level, kColumns - 1, 0, 1, kRows - 2, Stone);
        Krom::FillTiles(level, 0, 0, kColumns, 1, Metal);
        Krom::FillTiles(level, 3, 9, 6, 1, Stone);
        Krom::FillTiles(level, 12, 6, 5, 1, Wood);
        Krom::FillTiles(level, 8, kRows - 2, 4, 1, Water);
        Krom::SetTile(level, 4, 8, Crate);
        Krom::SetTile(level, 14, 5, Crate);
        Check(Krom::GetTile(level, 4, 8) == Crate, "GetTile");
        Check(Krom::GetTile(level, 99, 0) == -1, "GetTile outside");
        Check(Krom::TilemapCollision(level, true), "TilemapCollision");
        Check(Krom::SpriteBody(level, Krom::BODY_STATIC), "SpriteBody(tilemap)");
        Check(Krom::ResizeTilemap(back, kColumns, kRows), "ResizeTilemap");

        // Light: a dim blue ambient, torches and the lamp.
        Check(Krom::CreateLight2D(Krom::LIGHT_GLOBAL, 0.f, 0.f, 0.f, 70, 80, 130, 0.5f).IsValid(), "CreateLight2D global");
        Torch(48.f, 120.f);
        Torch(272.f, 72.f);
        lamp = Krom::CreateLight2D(Krom::LIGHT_POINT, lampX, lampY, 110.f, 220, 235, 255, 1.2f);
        Check(Krom::Light2DRadius(lamp, 110.f, 1.5f), "Light2DRadius");
        Check(Krom::Light2DColor(lamp, 220, 235, 255, 1.2f), "Light2DColor");

        // 9-slice panel behind the help text, on the unlit UI layer.
        box = Krom::CreateSprite(panel, 8.f, 20.f, "Panel");
        Check(Krom::SpriteSize(box, 304.f, 26.f), "SpriteSize");
        Krom::SpriteOrder(box, "UI", 0);
        return true;
    }

    void DropBall(float x)
    {
        const LPENTITY e = Krom::CreateSprite(balls, x, 30.f, "Ball");
        const int frame = std::rand() % 4;
        Krom::SpriteFrame(e, frame);
        Krom::ScaleSprite(e, 0.5f, 0.5f);
        Krom::SpriteOrder(e, "World", 5);
        Krom::SpriteColliderCircle(e, 8.f + 2.f * static_cast<float>(frame));
        Krom::SpriteBody(e, Krom::BODY_DYNAMIC, 1.f);
        Krom::SpriteBodyMaterial(e, 0.4f, 0.5f);
        balls_.push_back(e);
    }

    void Dig()
    {
        int column = 0, row = 0;
        if (Krom::TileAt(level, lampX, lampY, &column, &row))
            Krom::SetTile(level, column, row, -1);
    }

    void Tick(float dt)
    {
        clock += dt;
        if (Krom::KeyHit(Krom::Key::Escape))
            Krom::Quit();
        const float speed = 120.f * dt;
        if (Krom::KeyDown(Krom::Key::Left)) lampX -= speed;
        if (Krom::KeyDown(Krom::Key::Right)) lampX += speed;
        if (Krom::KeyDown(Krom::Key::Up)) lampY -= speed;
        if (Krom::KeyDown(Krom::Key::Down)) lampY += speed;
        if (demo)
        {
            lampX = 160.f + 120.f * std::sin(clock * 0.9f);
            lampY = 130.f + 60.f * std::cos(clock * 1.3f);
        }
        Krom::PositionSprite(lamp, lampX, lampY);
        if (Krom::KeyHit(Krom::Key::Space))
            Dig();
        if (Krom::KeyHit(Krom::Key::Enter))
            DropBall(40.f + static_cast<float>(std::rand() % 240));
        if (Krom::KeyHit(Krom::Key::L))
        {
            lampOn = !lampOn;
            Krom::Light2DEnable(lamp, lampOn);
        }
        // Torches flicker (steady, not random per frame: no flashing).
        for (size_t i = 0; i < torches.size(); ++i)
        {
            const float t = clock * 7.f + static_cast<float>(i) * 1.7f;
            const float flicker = 1.25f + 0.12f * std::sin(t) + 0.06f * std::sin(t * 2.3f);
            Krom::Light2DColor(torches[i], 255, 150, 60, flicker);
        }
        Krom::Text2D(16.f, 26.f, "Arrows: lamp  Space: dig  Enter: ball  L: lamp", 12.f, 240, 220, 170);

        if (demo)
        {
            if (balls_.size() < 6u && clock > 0.5f * static_cast<float>(balls_.size() + 1u))
                DropBall(60.f + 40.f * static_cast<float>(balls_.size()));
            if (clock > 3.f && clock - dt <= 3.f)
            {
                // Dig out the crate on the stone platform.
                int column = 0, row = 0;
                Check(Krom::TileAt(level, 4.f * kTile + 8.f, 8.f * kTile + 8.f, &column, &row) && column == 4 && row == 8,
                      "TileAt");
                Check(Krom::SetTile(level, column, row, -1) && Krom::GetTile(level, 4, 8) == -1, "SetTile");
            }
            if (clock > 6.f)
            {
                float vx = 0.f, vy = 0.f;
                const bool resting = !balls_.empty() && Krom::SpriteGetVelocity(balls_.front(), &vx, &vy);
                const float y = balls_.empty() ? 0.f : Krom::SpriteY(balls_.front());
                // The first ball lies on the ground (row 13 starts at 208): not fallen through.
                Check(resting && y > 150.f && y < 210.f, "ball on the tiles");
                engine::Debug::Log("world_2d: demo over, %zu balls, first at y %.0f, %d failure(s)", balls_.size(), y,
                                   failures);
                Krom::Quit();
            }
        }
    }
};

} // namespace

int main(int argc, char** argv)
{
    engine::Debug::ResetMinLevelForBuild();
    Krom::SetAssetRoot("assets");
    static World world;
    for (int i = 1; i < argc; ++i)
        world.demo |= std::strcmp(argv[i], "--demo") == 0;
    if (!Krom::Graphics(ExampleRenderer(), kWidth * 3, kHeight * 3, "World 2D"))
        return 1;
    Krom::SetTonemapping(engine::renderer::addons::forward::TonemapOperator::None);
    std::srand(5);
    if (!world.Init())
        return 1;
    const int result = Krom::Run([](float dt) { world.Tick(dt); });
    return world.failures > 0 ? 2 : result;
}
