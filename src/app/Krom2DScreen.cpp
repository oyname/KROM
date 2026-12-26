// =============================================================================
// KROM Engine - src/app/Krom2DScreen.cpp
// Krom:: screen commands of 2D games (krom2d.h): background colour and text in
// virtual pixels, like color()/cls() and print() in giDX2D.
// =============================================================================
#include "krom2d.h"
#include "src/app/Krom2DSetup.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/SpriteBatch.hpp"
#include "addons/text/TextRenderer.hpp"

#include <algorithm>

namespace Krom {

namespace {

// Virtual pixels of the main 2D camera's view to window pixels: scale and the
// window pixel of virtual 0,0. Without a 2D camera one virtual pixel is one window pixel.
struct ScreenMap
{
    float scale = 1.f;
    float originX = 0.f;
    float originY = 0.f;
};

ScreenMap MapOf(const internal::Wrapper2DContext& ctx)
{
    ScreenMap map;
    const auto* camera = ctx.world ? internal::MainCamera2D(*ctx.world) : nullptr;
    if (!camera || ctx.viewportWidth == 0u || ctx.viewportHeight == 0u)
        return map;
    const engine::sprite2d::Camera2DView view =
        engine::sprite2d::ComputeCamera2DView(*camera, ctx.viewportWidth, ctx.viewportHeight);
    map.scale = view.screenPixelsPerVirtualPixel > 0.f ? view.screenPixelsPerVirtualPixel : 1.f;
    // The view is centred in the window (letterbox with STRETCH_FIT).
    map.originX = 0.5f * static_cast<float>(ctx.viewportWidth) - 0.5f * static_cast<float>(camera->virtualWidth) * map.scale;
    map.originY = 0.5f * static_cast<float>(ctx.viewportHeight) - 0.5f * static_cast<float>(camera->virtualHeight) * map.scale;
    return map;
}

float Channel(int v) { return static_cast<float>(std::clamp(v, 0, 255)) / 255.f; }

} // namespace

bool CameraColor(LPENTITY camera, int r, int g, int b)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    auto* component = world && world->IsAlive(camera) ? world->Get<engine::CameraComponent>(camera) : nullptr;
    if (!component)
        return false;
    // sRGB in, the clear value is linear (like the sprite colours).
    const engine::math::Vec4 linear = engine::sprite2d::SpriteColorToLinear({Channel(r), Channel(g), Channel(b), 1.f});
    component->backgroundMode = engine::BackgroundMode::ClearColor;
    component->clearColor = {linear.x, linear.y, linear.z, 1.f};
    return true;
}

bool Text2D(float x, float y, const char* text, float size, int r, int g, int b)
{
    const internal::Wrapper2DContext ctx = internal::Get2DContext();
    if (!ctx.text || !text || size <= 0.f)
        return false;
    const ScreenMap map = MapOf(ctx);
    ctx.text->Draw(text, map.originX + x * map.scale, map.originY + y * map.scale, size * map.scale,
                   {Channel(r), Channel(g), Channel(b), 1.f});
    return true;
}

float TextWidth2D(const char* text, float size)
{
    const internal::Wrapper2DContext ctx = internal::Get2DContext();
    if (!ctx.text || !text || size <= 0.f)
        return 0.f;
    // Measured at the screen size, so it matches what Text2D draws.
    const ScreenMap map = MapOf(ctx);
    return ctx.text->Measure(text, size * map.scale).x / map.scale;
}

} // namespace Krom
