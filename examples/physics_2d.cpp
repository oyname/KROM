// =============================================================================
// KROM Engine - examples/physics_2d.cpp
// 2D physics with the Krom:: wrapper (krom2d.h, Jolt): boxes and balls fall
// onto a floor and a slope, bounce and roll, and stay in the screen plane.
// Space drops more, Enter kicks everything up, G flips gravity.
// --demo: drops by itself and ends after 8 seconds.
// =============================================================================
#include "krom2d.h"
#include "ExampleBackend.hpp"
#include "core/Debug.hpp"

#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr int kWidth = 640;
constexpr int kHeight = 480;

struct Scene
{
    LPENTITY camera = NULL_LPENTITY;
    LPSPRITE tile = NULL_SPRITE;
    LPSPRITE balls = NULL_SPRITE;
    std::vector<LPENTITY> bodies;
    float gravity = 981.f;
    float clock = 0.f;
    float nextDrop = 0.f;
    bool demo = false;

    LPENTITY Wall(float x, float y, float w, float h, float angle)
    {
        const LPENTITY e = Krom::CreateSprite(tile, x, y, "Wall");
        Krom::ScaleSprite(e, w / 128.f, h / 128.f);
        Krom::RotateSprite(e, angle);
        Krom::SpriteColor(e, 0.35f, 0.4f, 0.5f);
        Krom::SpriteCollider(e);   // the frame rectangle
        Krom::SpriteBody(e, Krom::BODY_STATIC);
        return e;
    }

    void Drop(float x)
    {
        const bool ball = std::rand() % 2 == 0;
        LPENTITY e;
        if (ball)
        {
            e = Krom::CreateSprite(balls, x, -20.f);
            // The frames are balls of 16, 20, 24 and 28 pixels.
            const int frame = std::rand() % 4;
            Krom::SpriteFrame(e, frame);
            Krom::SpriteColliderCircle(e, 8.f + 2.f * static_cast<float>(frame));
            Krom::SpriteBody(e, Krom::BODY_DYNAMIC, 1.f);
            Krom::SpriteBodyMaterial(e, 0.4f, 0.6f);
        }
        else
        {
            e = Krom::CreateSprite(tile, x, -20.f);
            Krom::ScaleSprite(e, 0.25f, 0.25f);
            Krom::RotateSprite(e, static_cast<float>(std::rand() % 90));
            Krom::SpriteCollider(e);
            Krom::SpriteBody(e, Krom::BODY_DYNAMIC, 2.f);
            Krom::SpriteBodyMaterial(e, 0.6f, 0.1f);
        }
        Krom::SpriteVelocity(e, static_cast<float>(std::rand() % 200 - 100), 0.f);
        bodies.push_back(e);
    }

    bool Init()
    {
        camera = Krom::Create2DCamera(kWidth, kHeight, Krom::STRETCH_FIT);
        Krom::CameraColor(camera, 24, 26, 34);
        tile = Krom::LoadSprite("krom.bmp");
        balls = Krom::LoadSprite("sprite2d/balls.sprite");
        if (!tile.IsValid() || !balls.IsValid())
            return false;
        Wall(320.f, 470.f, 640.f, 20.f, 0.f);      // floor
        Wall(10.f, 240.f, 20.f, 480.f, 0.f);       // walls
        Wall(630.f, 240.f, 20.f, 480.f, 0.f);
        Wall(200.f, 300.f, 260.f, 16.f, 18.f);     // slopes
        Wall(450.f, 200.f, 220.f, 16.f, -22.f);
        return true;
    }

    void Tick(float dt)
    {
        clock += dt;
        if (Krom::KeyHit(Krom::Key::Escape))
            Krom::Quit();
        if (Krom::KeyHit(Krom::Key::Space) || (demo && clock >= nextDrop && bodies.size() < 60u))
        {
            Drop(80.f + static_cast<float>(std::rand() % 480));
            nextDrop = clock + 0.15f;
        }
        if (Krom::KeyHit(Krom::Key::Enter))
            for (LPENTITY e : bodies)
                Krom::SpriteImpulse(e, 0.f, -500.f);
        if (Krom::KeyHit(Krom::Key::G))
        {
            gravity = -gravity;
            Krom::Gravity2D(0.f, gravity);
        }
        Krom::Text2D(16.f, 12.f, "Space: drop   Enter: kick   G: gravity", 16.f, 200, 200, 210);
        if (demo && clock > 8.f)
        {
            float vx = 0.f, vy = 0.f;
            const bool moving = !bodies.empty() && Krom::SpriteGetVelocity(bodies.front(), &vx, &vy);
            engine::Debug::Log("physics_2d: demo over, %zu bodies, first at %.0f,%.0f (velocity %s %.0f,%.0f)",
                               bodies.size(), bodies.empty() ? 0.f : Krom::SpriteX(bodies.front()),
                               bodies.empty() ? 0.f : Krom::SpriteY(bodies.front()), moving ? "ok" : "none", vx, vy);
            Krom::Quit();
        }
    }
};

} // namespace

int main(int argc, char** argv)
{
    engine::Debug::ResetMinLevelForBuild();
    Krom::SetAssetRoot("assets");
    static Scene scene;
    for (int i = 1; i < argc; ++i)
        scene.demo |= std::strcmp(argv[i], "--demo") == 0;
    if (!Krom::Graphics(ExampleRenderer(), kWidth * 2, kHeight * 2, "Physics 2D"))
        return 1;
    Krom::SetTonemapping(engine::renderer::addons::forward::TonemapOperator::None);
    std::srand(3);
    if (!scene.Init())
        return 1;
    return Krom::Run([](float dt) { scene.Tick(dt); });
}
