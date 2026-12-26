// =============================================================================
// KROM Engine - examples/sprite_2d.cpp
// 2D with the Krom:: wrapper (krom2d.h): a 640 x 480 virtual screen, a tiled
// background, bouncing balls animated by clips (alpha and additive, forwards
// and backwards) that light up when they touch (circle colliders), and a
// turning sprite. Space switches the camera between 2D and 3D, 1/2/3 the
// stretch mode.
// =============================================================================
#include "krom2d.h"
#include "ExampleBackend.hpp"
#include "core/Debug.hpp"

#include <cstdlib>
#include <vector>

namespace {

struct Ball
{
    LPENTITY entity;
    float dx, dy;
    float flash;   // seconds of the hit colour left
};

constexpr int kWidth = 640;
constexpr int kHeight = 480;

} // namespace

int main()
{
    engine::Debug::ResetMinLevelForBuild();
    Krom::SetAssetRoot("assets");

    if (!Krom::Graphics(ExampleRenderer(), 1280, 960, "Sprite 2D"))
        return 1;

    LPENTITY camera = Krom::Create2DCamera(kWidth, kHeight, Krom::STRETCH_FIT);
    Krom::DefineSortingLayer("Back");
    Krom::DefineSortingLayer("Default");
    Krom::DefineSortingLayer("Actors", true);

    // Background: 128 x 128 tiles, top left at 0,0.
    const LPSPRITE tile = Krom::LoadSprite("krom.bmp");
    Krom::SpritePivot(tile, 0.f, 0.f);
    for (int y = 0; y < kHeight; y += 128)
        for (int x = 0; x < kWidth; x += 128)
        {
            const LPENTITY e = Krom::CreateSprite(tile, static_cast<float>(x), static_cast<float>(y));
            Krom::SpriteOrder(e, "Back", 0);
            Krom::SpriteColor(e, 0.45f, 0.45f, 0.55f);
        }

    const LPSPRITE balls = Krom::LoadSprite("sprite2d/balls.sprite");
    engine::Debug::Log("sprite_2d: balls %d x %d, %d frames", Krom::SpriteWidth(balls), Krom::SpriteHeight(balls),
                       Krom::SpriteFrameCount(balls));
    // Clips: frames 0..3 forwards and backwards; "round" fires on the first frame.
    Krom::DefineSpriteClip(balls, "spin", 0, 3, 4.f);
    Krom::DefineSpriteClip(balls, "spin back", 3, 0, 6.f);
    Krom::SpriteClipEvent(balls, "spin", 0, "round");
    std::srand(7);
    std::vector<Ball> moving;
    for (int i = 0; i < 60; ++i)
    {
        const float x = 32.f + static_cast<float>(std::rand() % (kWidth - 64));
        const float y = 32.f + static_cast<float>(std::rand() % (kHeight - 64));
        Ball ball{Krom::CreateSprite(balls, x, y), static_cast<float>(std::rand() % 200 - 100),
                  static_cast<float>(std::rand() % 200 - 100), 0.f};
        Krom::SpriteOrder(ball.entity, "Actors", 0);
        Krom::SpritePlay(ball.entity, i % 2 ? "spin back" : "spin");
        Krom::SpriteAnimSpeed(ball.entity, 0.75f + 0.1f * static_cast<float>(i % 6));
        Krom::SpriteColliderCircle(ball.entity, 14.f);
        if (i % 5 == 0)
            Krom::SpriteBlend(ball.entity, Krom::BLEND_ADD);
        moving.push_back(ball);
    }

    const LPENTITY spinner = Krom::CreateSprite(tile, kWidth * 0.5f, kHeight * 0.5f, "Spinner");
    Krom::SpriteOrder(spinner, "Default", 0);
    Krom::SpriteAlpha(spinner, 0.8f);

    float angle = 0.f;
    int rounds = 0;
    return Krom::Run([=](float dt) mutable {
        if (Krom::KeyHit(Krom::Key::Escape)) { Krom::Quit(); return; }
        if (Krom::KeyHit(Krom::Key::Space))
        {
            if (Krom::Is2DMode(camera))
                Krom::Set3DMode(camera, 60.f);
            else
                Krom::Set2DMode(camera, kWidth, kHeight, Krom::STRETCH_FIT);
        }
        if (Krom::KeyHit(Krom::Key::Num1)) Krom::Set2DMode(camera, kWidth, kHeight, Krom::STRETCH_PIXEL);
        if (Krom::KeyHit(Krom::Key::Num2)) Krom::Set2DMode(camera, kWidth, kHeight, Krom::STRETCH_FIT);
        if (Krom::KeyHit(Krom::Key::Num3)) Krom::Set2DMode(camera, kWidth, kHeight, Krom::STRETCH_EXPAND);

        angle += 45.f * dt;
        Krom::RotateSprite(spinner, angle);

        for (Ball& ball : moving)
        {
            Krom::MoveSprite(ball.entity, ball.dx * dt, ball.dy * dt);
            const float x = Krom::SpriteX(ball.entity), y = Krom::SpriteY(ball.entity);
            if ((x < 16.f && ball.dx < 0.f) || (x > kWidth - 16.f && ball.dx > 0.f)) ball.dx = -ball.dx;
            if ((y < 16.f && ball.dy < 0.f) || (y > kHeight - 16.f && ball.dy > 0.f)) ball.dy = -ball.dy;
            if (Krom::SpriteEvent(ball.entity, "round") && ++rounds == 100)
                engine::Debug::Log("sprite_2d: 100 clip rounds, animation runs");
            // Two balls met in this frame: both glow for a moment.
            if (Krom::SpriteHitEnter(ball.entity))
                ball.flash = 0.25f;
            if (ball.flash > 0.f)
            {
                ball.flash -= dt;
                Krom::SpriteColor(ball.entity, 1.f, ball.flash > 0.f ? 0.6f : 1.f, ball.flash > 0.f ? 0.2f : 1.f);
            }
        }
    });
}
