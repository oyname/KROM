// =============================================================================
// KROM Engine - tests/test_sprite2d.cpp
// 2D addon: sprite sheets, sorting and batches, the 2D camera, serialization
// and the sprite shaders.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/Sprite2DScriptService.hpp"
#include "addons/sprite2d/SpriteAnimation.hpp"
#include "addons/sprite2d/SpriteBatch.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteRenderer.hpp"
#include "addons/sprite2d/SpriteSerialization.hpp"
#include "addons/sprite2d/SpriteSheet.hpp"
#include "addons/sprite2d/SpriteView.hpp"
#include "addons/sprite2d/Shadow2D.hpp"
#include "addons/sprite2d/Tilemap2D.hpp"
#include "core/Debug.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::sprite2d;

namespace {

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

ecs::ComponentMetaRegistry MakeRegistry()
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterCameraComponents(registry);
    RegisterSprite2DComponents(registry);
    return registry;
}

EntityID AddSprite(ecs::World& world, const char* image, const math::Vec3& position, const char* layer = "Default",
                   int32_t order = 0)
{
    const EntityID id = world.CreateEntity();
    WorldTransformComponent transform;
    transform.position = position;
    transform.matrix = math::Mat4::Translation(position);
    world.Add<WorldTransformComponent>(id, transform);
    SpriteComponent sprite;
    sprite.image = image;
    sprite.sortingLayer = layer;
    sprite.order = order;
    world.Add<SpriteComponent>(id, sprite);
    return id;
}

// 64 x 32 pictures; "sheet.sprite" cuts "atlas.png" into 16 x 16 frames.
SpritePictureLookup TestLookup()
{
    return [](const std::string& path) -> std::optional<SpritePicture> {
        SpritePicture picture;
        picture.width = 64u;
        picture.height = 32u;
        if (path == "sheet.sprite")
        {
            picture.sheet.image = "atlas.png";
            picture.sheet.frameWidth = 16u;
            picture.sheet.frameHeight = 16u;
            return picture;
        }
        if (path == "missing.png")
            return std::nullopt;
        picture.sheet.image = path;
        return picture;
    };
}

void TestSheetFrames(test::TestContext& ctx)
{
    SpriteSheet sheet;
    sheet.frameWidth = 16u;
    sheet.frameHeight = 16u;
    CHECK_EQ(ctx, SpriteFrameCount(sheet, 64u, 32u), 8u);
    sheet.frameCount = 5u;
    CHECK_EQ(ctx, SpriteFrameCount(sheet, 64u, 32u), 5u);
    sheet.columns = 2u;
    CHECK_EQ(ctx, SpriteFrameCount(sheet, 64u, 32u), 4u);   // 2 columns x 2 rows
    sheet.columns = 0u;
    sheet.frameCount = 0u;

    SpriteFrameRect rect;
    CHECK(ctx, SpriteFrame(sheet, 64u, 32u, 5u, rect));   // second row, second cell
    CHECK_EQ(ctx, rect.x, 16u);
    CHECK_EQ(ctx, rect.y, 16u);
    CHECK(ctx, Near(rect.u0, 0.25f) && Near(rect.u1, 0.5f) && Near(rect.v0, 0.5f) && Near(rect.v1, 1.f));
    CHECK(ctx, SpriteFrame(sheet, 64u, 32u, 99u, rect));   // clamped to the last frame
    CHECK_EQ(ctx, rect.x, 48u);
    CHECK_EQ(ctx, rect.y, 16u);
    CHECK(ctx, !SpriteFrame(sheet, 0u, 0u, 0u, rect));

    SpriteSheet whole;   // a plain picture: one frame
    CHECK_EQ(ctx, SpriteFrameCount(whole, 64u, 32u), 1u);
    CHECK(ctx, SpriteFrame(whole, 64u, 32u, 3u, rect));
    CHECK_EQ(ctx, rect.width, 64u);
    CHECK_EQ(ctx, rect.height, 32u);
}

void TestSheetJson(test::TestContext& ctx)
{
    SpriteSheet sheet;
    sheet.image = "hero \"run\".png";
    sheet.normalMap = "hero_n.png";
    sheet.frameWidth = 24u;
    sheet.frameHeight = 32u;
    sheet.frameCount = 7u;
    sheet.columns = 4u;
    sheet.pixelsPerUnit = 32.f;
    sheet.pivot = {0.5f, 1.f};
    sheet.filter = SpriteFilter::Linear;
    sheet.useColorKey = true;
    sheet.colorKey[0] = 255u;
    sheet.colorKey[2] = 255u;
    SpriteClip run;
    run.name = "run \"fast\"";
    run.frames = {2u, 0u, 1u};
    run.fps = 12.5f;
    run.loop = false;
    run.events = {{1u, "step"}, {2u, "jump"}};
    SpriteClip all;
    all.name = "idle";
    sheet.clips = {run, all};
    const std::optional<SpriteSheet> back = ReadSpriteSheet(WriteSpriteSheet(sheet));
    CHECK(ctx, back.has_value());
    CHECK(ctx, back && *back == sheet);
    CHECK(ctx, back && FindSpriteClip(*back, "idle") && FindSpriteClip(*back, "idle")->frames.empty());
    CHECK(ctx, back && !FindSpriteClip(*back, "walk"));

    // Clips without a name and the second clip of a name are dropped.
    const std::optional<SpriteSheet> clips = ReadSpriteSheet(
        R"({"image": "a.png", "clips": [{"name": "a", "fps": 4}, {"frames": [1]}, {"name": "a", "fps": 9}]})");
    CHECK(ctx, clips && clips->clips.size() == 1u && clips->clips[0].fps == 4.f);

    const std::optional<SpriteSheet> minimal = ReadSpriteSheet(R"({"image": "a.png"})");
    CHECK(ctx, minimal && minimal->image == "a.png" && minimal->filter == SpriteFilter::Point &&
                   minimal->pivot.x == 0.5f && minimal->pixelsPerUnit == 100.f);
    std::string error;
    CHECK(ctx, !ReadSpriteSheet("[1, 2]", &error));
    CHECK(ctx, !error.empty());
    CHECK(ctx, IsSpriteSheetPath("chars/Hero.SPRITE") && !IsSpriteSheetPath("hero.png"));
}

void TestQuad(test::TestContext& ctx)
{
    SpritePicture picture;
    picture.width = 64u;
    picture.height = 32u;
    picture.sheet.image = "a.png";
    SpriteComponent sprite;
    SpriteQuad quad;
    CHECK(ctx, BuildSpriteQuad(sprite, picture, math::Mat4::Translation({1.f, 2.f, 0.f}), 0.f, quad));
    // 64 x 32 pixels at 100 per unit, centred.
    CHECK(ctx, Near(quad.corners[0].x, 0.68f) && Near(quad.corners[0].y, 2.16f));
    CHECK(ctx, Near(quad.corners[3].x, 1.32f) && Near(quad.corners[3].y, 1.84f));

    // Pixel snap moves the quad onto whole pixels without changing its size.
    CHECK(ctx, BuildSpriteQuad(sprite, picture, math::Mat4::Translation({0.0049f, 0.f, 0.f}), 0.01f, quad));
    CHECK(ctx, Near(quad.corners[0].x, -0.32f) && Near(quad.corners[1].x - quad.corners[0].x, 0.64f));

    sprite.flipX = true;
    CHECK(ctx, BuildSpriteQuad(sprite, picture, math::Mat4::Identity(), 0.f, quad));
    CHECK(ctx, Near(quad.frame.u0, 1.f) && Near(quad.frame.u1, 0.f));
}

void TestMirroredPlacement(test::TestContext& ctx)
{
    for (float angle : {0.f, 37.f, 180.f})
        for (float sx : {-2.f, 2.f})
            for (float sy : {-3.f, 3.f})
            {
                const auto matrix = math::Mat4::TRS({2.f, -1.f, 0.f},
                    math::Quat::FromAxisAngleDeg({0.f, 0.f, 1.f}, angle), {sx, sy, 1.f});
                const auto expected = matrix.TransformPoint({1.f, 0.5f, 0.f});
                const auto placement = SpritePlacement(matrix);
                const auto actual = placement.Apply({1.f, 0.5f});
                CHECK(ctx, Near(actual.x, expected.x) && Near(actual.y, expected.y));
                const auto local = placement.Inverse({expected.x, expected.y});
                CHECK(ctx, Near(local.x, 1.f) && Near(local.y, 0.5f));
            }
}

void TestSortAndBatch(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    SpriteLayers layers;
    layers.layers = {SpriteLayer{"Back"}, SpriteLayer{"Default"}, SpriteLayer{"Actors", true}};

    const EntityID front = AddSprite(world, "a.png", {0.f, 0.f, 0.f}, "Default", 5);
    const EntityID back = AddSprite(world, "b.png", {0.f, 0.f, 0.f}, "Back", 100);
    const EntityID middle = AddSprite(world, "a.png", {0.f, 0.f, 0.f}, "Default", 1);
    const EntityID high = AddSprite(world, "sheet.sprite", {0.f, 3.f, 0.f}, "Actors");
    const EntityID low = AddSprite(world, "sheet.sprite", {0.f, -3.f, 0.f}, "Actors");
    AddSprite(world, "missing.png", {0.f, 0.f, 0.f});
    const EntityID hidden = AddSprite(world, "a.png", {0.f, 0.f, 0.f});
    world.Get<SpriteComponent>(hidden)->visible = false;
    const EntityID unknownLayer = AddSprite(world, "b.png", {0.f, 0.f, 0.f}, "NoSuchLayer", -1);
    (void)front; (void)back; (void)middle; (void)high; (void)low; (void)unknownLayer;

    SpriteDrawList list;
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, list);
    CHECK_EQ(ctx, list.spriteCount, 6u);
    CHECK_EQ(ctx, list.vertices.size(), size_t{36});
    // Back: unknownLayer (-1), back (100) -> b.png; Default: middle, front -> a.png;
    // Actors with Y-Sort: high first, low in front -> atlas.png.
    CHECK_EQ(ctx, list.batches.size(), size_t{3});
    if (list.batches.size() == 3u)
    {
        CHECK(ctx, list.batches[0].texture == "b.png" && list.batches[0].vertexCount == 12u);
        CHECK(ctx, list.batches[1].texture == "a.png" && list.batches[1].firstVertex == 12u);
        CHECK(ctx, list.batches[2].texture == "atlas.png" && list.batches[2].vertexCount == 12u);
    }
    // In the Actors batch the higher sprite (y = 3) comes first.
    if (list.vertices.size() == 36u)
        CHECK(ctx, list.vertices[24].position.y > list.vertices[30].position.y);

    // The same scene gives the same list again (no flicker from unstable order).
    SpriteDrawList again;
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, again);
    bool same = again.vertices.size() == list.vertices.size();
    for (size_t i = 0; same && i < list.vertices.size(); ++i)
        same = again.vertices[i].position == list.vertices[i].position && again.vertices[i].u == list.vertices[i].u;
    CHECK(ctx, same);

    // Blend modes split batches.
    world.Get<SpriteComponent>(front)->blend = SpriteBlend::Additive;
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, list);
    CHECK_EQ(ctx, list.batches.size(), size_t{4});
}

void TestCameraMath(test::TestContext& ctx)
{
    Camera2DComponent camera;   // 640 x 480, Fit, 100 per unit
    Camera2DView view = ComputeCamera2DView(camera, 640u, 480u);
    CHECK(ctx, Near(view.orthoHalfHeight, 2.4f) && Near(view.screenPixelsPerVirtualPixel, 1.f));
    view = ComputeCamera2DView(camera, 1920u, 1080u);   // wider: full height, more width
    CHECK(ctx, Near(view.orthoHalfHeight, 2.4f) && Near(view.screenPixelsPerVirtualPixel, 2.25f));
    view = ComputeCamera2DView(camera, 480u, 640u);     // taller: full width, more height
    CHECK(ctx, Near(view.screenPixelsPerVirtualPixel, 0.75f));

    camera.stretch = Stretch2D::Pixel;
    view = ComputeCamera2DView(camera, 1920u, 1080u);   // x2, not x2.25
    CHECK(ctx, Near(view.screenPixelsPerVirtualPixel, 2.f));
    CHECK(ctx, Near(view.orthoHalfHeight, 0.5f * 540.f / 100.f));

    camera.stretch = Stretch2D::Expand;
    view = ComputeCamera2DView(camera, 480u, 640u);
    CHECK(ctx, Near(view.orthoHalfHeight, 2.4f));

    const math::Vec3 world = VirtualToWorld(camera, 320.f, 240.f);
    CHECK(ctx, Near(world.x, 3.2f) && Near(world.y, -2.4f));
    const math::Vec2 back = WorldToVirtual(camera, world);
    CHECK(ctx, Near(back.x, 320.f) && Near(back.y, 240.f));

    // At home the window corners are the corners of the virtual area.
    camera.stretch = Stretch2D::Fit;
    const math::Vec3 home = Camera2DHome(camera);
    CHECK(ctx, Near(home.x, 3.2f) && Near(home.y, -2.4f) && home.z > 0.f);
    math::Vec2 mouse = WindowToVirtual(camera, home, 1280u, 960u, 0.f, 0.f);
    CHECK(ctx, Near(mouse.x, 0.f, 1e-3f) && Near(mouse.y, 0.f, 1e-3f));
    mouse = WindowToVirtual(camera, home, 1280u, 960u, 1280.f, 960.f);
    CHECK(ctx, Near(mouse.x, 640.f, 1e-3f) && Near(mouse.y, 480.f, 1e-3f));

    CameraComponent component;
    ApplyCamera2D(camera, component, 1280u, 960u);
    CHECK(ctx, component.projection == ProjectionType::Orthographic);
    CHECK(ctx, Near(component.orthoSize, 2.4f) && Near(component.aspectRatio, 1280.f / 960.f));
}

void TestSerialization(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World first(registry);
    const EntityID id = first.CreateEntity();
    first.Add<NameComponent>(id, NameComponent{"Hero"});
    SpriteComponent sprite;
    sprite.image = "chars/hero \"x\".sprite";
    sprite.frame = 4u;
    sprite.color = {1.f, 0.5f, 0.25f, 0.75f};
    sprite.flipX = true;
    sprite.blend = SpriteBlend::Multiply;
    sprite.sortingLayer = "Actors";
    sprite.order = -3;
    sprite.visible = false;
    first.Add<SpriteComponent>(id, sprite);
    Camera2DComponent camera2d;
    camera2d.virtualWidth = 320u;
    camera2d.virtualHeight = 180u;
    camera2d.stretch = Stretch2D::Pixel;
    camera2d.pixelsPerUnit = 16.f;
    camera2d.pixelSnap = false;
    first.Add<Camera2DComponent>(id, camera2d);
    SpriteAnimatorComponent animator;
    animator.clip = "walk";
    animator.playOnStart = false;
    animator.speed = 1.5f;
    animator.playing = "run";   // runtime: not saved
    animator.step = 3u;
    first.Add<SpriteAnimatorComponent>(id, animator);

    serialization::SceneSerializer serializer(first);
    RegisterSprite2DSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("S");

    ecs::World second(registry);
    serialization::SceneDeserializer deserializer(second);
    RegisterSprite2DDeserializationHandlers(deserializer);
    const serialization::DeserializeResult result = deserializer.DeserializeFromJson(json);
    CHECK(ctx, result.success);
    const SpriteComponent* loaded = nullptr;
    const Camera2DComponent* loadedCamera = nullptr;
    const SpriteAnimatorComponent* loadedAnimator = nullptr;
    second.View<SpriteComponent>([&](EntityID e, const SpriteComponent& c) {
        loaded = &c;
        loadedCamera = second.Get<Camera2DComponent>(e);
        loadedAnimator = second.Get<SpriteAnimatorComponent>(e);
    });
    CHECK(ctx, loaded && *loaded == sprite);
    CHECK(ctx, loadedCamera && *loadedCamera == camera2d);
    CHECK(ctx, loadedAnimator && loadedAnimator->clip == "walk" && !loadedAnimator->playOnStart &&
                   loadedAnimator->speed == 1.5f && loadedAnimator->playing.empty() && loadedAnimator->step == 0u);
}

void TestViewResolvesSheets(test::TestContext& ctx)
{
    SpriteView view;
    std::map<std::string, int> imageLoads;
    view.SetLoaders(
        [&](const std::string& path, SpriteImage& image) {
            ++imageLoads[path];
            if (path != "atlas.png" && path != "a.png")
                return false;
            image.width = 64u;
            image.height = 32u;
            image.rgba.assign(64u * 32u * 4u, 255u);
            return true;
        },
        [](const std::string& path) -> std::optional<std::string> {
            if (path == "anim.sprite")
                return std::string(R"({"image": "atlas.png", "frameWidth": 32, "frameHeight": 16})");
            return std::nullopt;
        });
    const auto sheet = view.Picture("anim.sprite");
    CHECK(ctx, sheet && sheet->sheet.image == "atlas.png" && sheet->width == 64u && sheet->sheet.frameWidth == 32u);
    CHECK(ctx, view.Picture("a.png").has_value());
    CHECK(ctx, !view.Picture("gone.png").has_value());
    CHECK(ctx, !view.Picture("gone.sprite").has_value());
    (void)view.Picture("gone.png");   // failures are remembered, not retried each frame
    CHECK_EQ(ctx, imageLoads["gone.png"], 1);

    SpriteSheet defined;
    defined.image = "a.png";
    defined.frameWidth = 8u;
    defined.frameHeight = 8u;
    view.DefineSheet("a.png#8x8", defined);
    const auto fromMemory = view.Picture("a.png#8x8");
    CHECK(ctx, fromMemory && fromMemory->sheet.frameWidth == 8u);

    view.Reset();
    CHECK_EQ(ctx, view.Layers().layers.size(), size_t{1});
    CHECK(ctx, !view.Picture("a.png#8x8").has_value());   // defined sheets are gone
}

// "hero.sprite": 8 frames of 16 x 16 with the clips walk (loop, event "step"
// on its second step) and die (no loop).
SpritePictureLookup AnimLookup()
{
    return [](const std::string& path) -> std::optional<SpritePicture> {
        if (path != "hero.sprite")
            return std::nullopt;
        SpritePicture picture;
        picture.width = 64u;
        picture.height = 32u;
        picture.sheet.image = "hero.png";
        picture.sheet.frameWidth = 16u;
        picture.sheet.frameHeight = 16u;
        SpriteClip walk;
        walk.name = "walk";
        walk.frames = {1u, 3u, 5u};
        walk.fps = 10.f;
        walk.events = {{1u, "step"}};
        SpriteClip die;
        die.name = "die";
        die.frames = {6u, 7u};
        die.fps = 10.f;
        die.loop = false;
        SpriteClip all;
        all.name = "all";
        all.fps = 10.f;
        picture.sheet.clips = {walk, die, all};
        return picture;
    };
}

uint32_t FrameOf(const ecs::World& world, EntityID id)
{
    const SpriteComponent* sprite = world.Get<SpriteComponent>(id);
    return sprite ? sprite->frame : 999u;
}

void TestAnimator(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const SpritePictureLookup lookup = AnimLookup();
    std::vector<SpriteAnimEvent> events;

    const EntityID hero = AddSprite(world, "hero.sprite", {0.f, 0.f, 0.f});
    SpriteAnimatorComponent animator;
    animator.clip = "walk";
    world.Add<SpriteAnimatorComponent>(hero, animator);

    // Play on start: the first update shows the first step.
    UpdateSpriteAnimators(world, 0.f, lookup, &events);
    CHECK(ctx, IsSpriteClipPlaying(world, hero));
    CHECK_EQ(ctx, FrameOf(world, hero), 1u);
    CHECK(ctx, events.empty());
    UpdateSpriteAnimators(world, 0.1f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 3u);
    CHECK(ctx, HasSpriteAnimEvent(events, hero, "step"));
    UpdateSpriteAnimators(world, 0.1f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 5u);
    CHECK(ctx, events.empty());   // the events of the last update are cleared
    UpdateSpriteAnimators(world, 0.1f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 1u);   // loop
    CHECK(ctx, IsSpriteClipPlaying(world, hero));

    // Speed: twice as fast, 0 halts.
    CHECK(ctx, SetSpriteClipSpeed(world, hero, 2.f));
    UpdateSpriteAnimators(world, 0.05f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 3u);
    CHECK(ctx, SetSpriteClipSpeed(world, hero, 0.f));
    UpdateSpriteAnimators(world, 1.f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 3u);
    CHECK(ctx, !SetSpriteClipSpeed(world, hero, -1.f));
    CHECK(ctx, SetSpriteClipSpeed(world, hero, 1.f));

    // restart = false keeps a running clip where it is.
    CHECK(ctx, PlaySpriteClip(world, hero, "walk", false));
    UpdateSpriteAnimators(world, 0.f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 3u);

    // A clip without loop stops on its last frame and reports "end" once.
    CHECK(ctx, PlaySpriteClip(world, hero, "die"));
    UpdateSpriteAnimators(world, 0.f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 6u);
    UpdateSpriteAnimators(world, 0.1f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 7u);
    UpdateSpriteAnimators(world, 0.1f, lookup, &events);
    CHECK(ctx, HasSpriteAnimEvent(events, hero, kSpriteClipEndEvent));
    CHECK(ctx, !IsSpriteClipPlaying(world, hero));
    CHECK_EQ(ctx, FrameOf(world, hero), 7u);
    UpdateSpriteAnimators(world, 0.1f, lookup, &events);
    CHECK(ctx, events.empty());

    // A long frame does not run the clip round many times.
    CHECK(ctx, PlaySpriteClip(world, hero, "walk"));
    UpdateSpriteAnimators(world, 100.f, lookup, &events);
    CHECK(ctx, IsSpriteClipPlaying(world, hero));
    CHECK(ctx, events.size() <= 2u);

    // A clip without frames plays every frame of the sheet.
    CHECK(ctx, PlaySpriteClip(world, hero, "all"));
    UpdateSpriteAnimators(world, 0.f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 0u);
    UpdateSpriteAnimators(world, 0.75f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 7u);
    CHECK(ctx, StopSpriteClip(world, hero));
    CHECK(ctx, !IsSpriteClipPlaying(world, hero));
    UpdateSpriteAnimators(world, 0.1f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, hero), 7u);   // stopped: the frame stays

    // PlaySpriteClip adds the animator; it does not play its own clip on start.
    const EntityID other = AddSprite(world, "hero.sprite", {1.f, 0.f, 0.f});
    CHECK(ctx, !IsSpriteClipPlaying(world, other));
    CHECK(ctx, !StopSpriteClip(world, other));
    CHECK(ctx, PlaySpriteClip(world, other, "die"));
    CHECK(ctx, world.Get<SpriteAnimatorComponent>(other) != nullptr);
    UpdateSpriteAnimators(world, 0.f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, other), 6u);
    CHECK(ctx, !PlaySpriteClip(world, world.CreateEntity(), "die"));   // no sprite

    // An unknown clip or a picture that is not loaded yet leaves the frame alone.
    const EntityID waiting = AddSprite(world, "later.sprite", {2.f, 0.f, 0.f});
    SpriteComponent* waitingSprite = world.Get<SpriteComponent>(waiting);
    waitingSprite->frame = 2u;
    CHECK(ctx, PlaySpriteClip(world, waiting, "walk"));
    CHECK(ctx, PlaySpriteClip(world, other, "fly"));
    UpdateSpriteAnimators(world, 0.5f, lookup, &events);
    CHECK_EQ(ctx, FrameOf(world, waiting), 2u);
    CHECK_EQ(ctx, FrameOf(world, other), 6u);
}

void TestClipSteps(test::TestContext& ctx)
{
    SpriteClip clip;
    clip.name = "c";
    // Empty frames become the explicit list first.
    CHECK(ctx, InsertSpriteClipStep(clip, 4u, 99u, 9u));
    CHECK(ctx, (clip.frames == std::vector<uint32_t>{0u, 1u, 2u, 3u, 9u}));
    SetSpriteClipStepEvent(clip, 3u, "hit");
    SetSpriteClipStepEvent(clip, 1u, "step");
    CHECK(ctx, SpriteClipStepEvent(clip, 3u) == "hit" && clip.events.front().step == 1u);
    // Inserting before an event moves it along.
    CHECK(ctx, InsertSpriteClipStep(clip, 4u, 0u, 7u));
    CHECK(ctx, SpriteClipStepEvent(clip, 4u) == "hit" && SpriteClipStepEvent(clip, 2u) == "step");
    // Moving a step takes its event with it, the steps between shift.
    CHECK(ctx, MoveSpriteClipStep(clip, 4u, 4u, 0u));
    CHECK(ctx, clip.frames[0] == 3u && SpriteClipStepEvent(clip, 0u) == "hit");
    CHECK(ctx, SpriteClipStepEvent(clip, 3u) == "step");
    CHECK(ctx, MoveSpriteClipStep(clip, 4u, 0u, 5u));
    CHECK(ctx, clip.frames[5] == 3u && SpriteClipStepEvent(clip, 5u) == "hit" && SpriteClipStepEvent(clip, 2u) == "step");
    CHECK(ctx, !MoveSpriteClipStep(clip, 4u, 2u, 2u));
    // Removing a step removes its event; later events move back.
    CHECK(ctx, RemoveSpriteClipStep(clip, 4u, 2u));
    CHECK(ctx, clip.events.size() == 1u && SpriteClipStepEvent(clip, 4u) == "hit");
    CHECK(ctx, !RemoveSpriteClipStep(clip, 4u, 50u));
    SetSpriteClipStepEvent(clip, 4u, "");
    CHECK(ctx, clip.events.empty());
}

void TestAnimationScriptService(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID hero = AddSprite(world, "hero.sprite", {0.f, 0.f, 0.f});
    std::vector<SpriteAnimEvent> events;
    Sprite2DScriptService service;
    service.SetWorld(&world);
    service.SetAnimationEvents(&events);

    CHECK(ctx, !service.IsAnimationPlaying(hero));
    CHECK(ctx, service.PlayAnimation(hero, "walk", true));
    CHECK(ctx, service.IsAnimationPlaying(hero));
    CHECK(ctx, service.SetAnimationSpeed(hero, 1.f));
    UpdateSpriteAnimators(world, 0.f, AnimLookup(), &events);
    UpdateSpriteAnimators(world, 0.1f, AnimLookup(), &events);
    CHECK(ctx, service.AnimationEvent(hero, "step"));
    CHECK(ctx, !service.AnimationEvent(hero, "end"));
    CHECK(ctx, service.StopAnimation(hero));
    CHECK(ctx, !service.IsAnimationPlaying(hero));
    CHECK(ctx, !service.PlayAnimation(world.CreateEntity(), "walk", true));
    service.SetAnimationEvents(nullptr);
    CHECK(ctx, !service.AnimationEvent(hero, "step"));   // no events: none fired
}

void TestColorKey(test::TestContext& ctx)
{
    SpriteImage image;
    image.width = 2u;
    image.height = 1u;
    image.rgba = {255u, 0u, 255u, 255u, 10u, 20u, 30u, 255u};
    const uint8_t key[3] = {255u, 0u, 255u};
    ApplySpriteColorKey(image, key);
    CHECK_EQ(ctx, static_cast<int>(image.rgba[3]), 0);
    CHECK_EQ(ctx, static_cast<int>(image.rgba[7]), 255);
}

void TestShadersCompile(test::TestContext& ctx)
{
    std::string error;
#ifdef _WIN32
    CHECK(ctx, CompileSpriteShaders(assets::ShaderTargetProfile::DirectX11_SM5, &error));
#endif
    error.clear();
    if (!CompileSpriteShaders(assets::ShaderTargetProfile::Vulkan_SPIRV, &error))
    {
        // No DXC on this machine: only logged.
        CHECK(ctx, renderer::FindShaderTool(renderer::ShaderTool::Dxc).path.empty());
        Debug::LogWarning("Sprite shader test: Vulkan not compilable (%s), skipped", error.c_str());
    }
    else
    {
        CHECK(ctx, true);
    }
}


// --- Step 8: 9-slice, tilemaps, 2D light ------------------------------------

// "panel.png": 30 x 30 pixels, borders of 10 on every side, 10 pixels per unit.
SpritePictureLookup PanelLookup()
{
    return [](const std::string& path) -> std::optional<SpritePicture> {
        if (path != "panel.png")
            return TestLookup()(path);
        SpritePicture picture;
        picture.width = 30u;
        picture.height = 30u;
        picture.sheet.image = "panel.png";
        picture.sheet.pixelsPerUnit = 10.f;
        picture.sheet.sliceLeft = picture.sheet.sliceTop = picture.sheet.sliceRight = picture.sheet.sliceBottom = 10u;
        return picture;
    };
}

void TestSliced(test::TestContext& ctx)
{
    const SpritePicture picture = *PanelLookup()("panel.png");
    SpriteComponent sprite;
    sprite.image = "panel.png";
    sprite.drawMode = SpriteDrawMode::Sliced;
    sprite.size = {6.f, 4.f};
    std::array<SpriteQuad, 9> parts;
    CHECK(ctx, BuildSlicedQuads(sprite, picture, math::Mat4::Identity(), 0.f, parts));
    // Corners keep 1 x 1 unit, the middle stretches; centred pivot.
    CHECK(ctx, Near(parts[0].corners[0].x, -3.f) && Near(parts[0].corners[0].y, 2.f));
    CHECK(ctx, Near(parts[0].corners[3].x, -2.f) && Near(parts[0].corners[3].y, 1.f));
    CHECK(ctx, Near(parts[4].corners[0].x, -2.f) && Near(parts[4].corners[3].x, 2.f) && Near(parts[4].corners[3].y, -1.f));
    CHECK(ctx, Near(parts[8].corners[3].x, 3.f) && Near(parts[8].corners[3].y, -2.f));
    CHECK(ctx, Near(parts[0].frame.u0, 0.f) && Near(parts[0].frame.u1, 1.f / 3.f));
    CHECK(ctx, Near(parts[4].frame.u0, 1.f / 3.f) && Near(parts[4].frame.v1, 2.f / 3.f));
    CHECK(ctx, Near(parts[8].frame.u1, 1.f) && Near(parts[8].frame.v1, 1.f));

    // Outer quad of a sliced sprite: its size (editor outline, picking).
    SpriteQuad outer;
    CHECK(ctx, BuildSpriteQuad(sprite, picture, math::Mat4::Identity(), 0.f, outer));
    CHECK(ctx, Near(outer.corners[0].x, -3.f) && Near(outer.corners[3].x, 3.f) && Near(outer.corners[3].y, -2.f));

    // Narrower than both borders: they shrink together, the middle column vanishes.
    sprite.size = {1.f, 4.f};
    CHECK(ctx, BuildSlicedQuads(sprite, picture, math::Mat4::Identity(), 0.f, parts));
    CHECK(ctx, Near(parts[0].corners[1].x - parts[0].corners[0].x, 0.5f));
    CHECK(ctx, Near(parts[1].corners[1].x - parts[1].corners[0].x, 0.f));

    // Mirrored: the right border of the picture is drawn on the left.
    sprite.size = {6.f, 4.f};
    sprite.flipX = true;
    CHECK(ctx, BuildSlicedQuads(sprite, picture, math::Mat4::Identity(), 0.f, parts));
    CHECK(ctx, Near(parts[0].frame.u0, 1.f) && Near(parts[0].frame.u1, 2.f / 3.f));
    sprite.flipX = false;

    // Draw list: 9 quads for one sprite; the default collider is the size.
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID id = AddSprite(world, "panel.png", {0.f, 0.f, 0.f});
    *world.Get<SpriteComponent>(id) = sprite;
    SpriteDrawList list;
    BuildSpriteDrawList(world, SpriteLayers{}, PanelLookup(), SpriteBuildOptions{}, list);
    CHECK_EQ(ctx, list.spriteCount, 1u);
    CHECK_EQ(ctx, list.quadCount, 9u);
    CHECK_EQ(ctx, list.vertices.size(), size_t{54});
    CHECK_EQ(ctx, list.batches.size(), size_t{1});
    const auto shapes = DefaultCollider2DShapes(world, id, PanelLookup());
    CHECK(ctx, shapes.size() == 1u && Near(shapes[0].size.x, 6.f) && Near(shapes[0].size.y, 4.f));
    world.Add<Collider2DComponent>(id);
    CHECK_EQ(ctx, QueryPoint2D(world, {2.9f, 1.9f}, PanelLookup()).size(), size_t{1});
    CHECK(ctx, QueryPoint2D(world, {3.1f, 0.f}, PanelLookup()).empty());

    // Borders are part of the sheet file.
    SpriteSheet sheet = picture.sheet;
    sheet.sliceRight = 7u;
    const auto read = ReadSpriteSheet(WriteSpriteSheet(sheet));
    CHECK(ctx, read && *read == sheet && read->sliceRight == 7u && read->sliceTop == 10u);
}

// A 4 x 3 map of "sheet.sprite" tiles (16 x 16 pixels, 8 frames, 0.16 units).
EntityID AddTilemap(ecs::World& world)
{
    const EntityID id = world.CreateEntity();
    WorldTransformComponent transform;
    transform.matrix = math::Mat4::Identity();
    world.Add<WorldTransformComponent>(id, transform);
    TilemapComponent map;
    map.tileset = "sheet.sprite";
    map.columns = 4u;
    map.rows = 3u;
    map.tiles = {0, 1, kTileEmpty, 2,
                 kTileEmpty, kTileEmpty, kTileEmpty, kTileEmpty,
                 7, 8, 3, 3};
    world.Add<TilemapComponent>(id, map);
    return id;
}

void TestTilemap(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID id = AddTilemap(world);
    SpriteDrawList list;
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), SpriteBuildOptions{}, list);
    // Tile 8 does not exist in the sheet: not drawn.
    CHECK_EQ(ctx, list.spriteCount, 1u);
    CHECK_EQ(ctx, list.quadCount, 6u);
    CHECK_EQ(ctx, list.batches.size(), size_t{1});
    if (list.vertices.size() == 36u)
    {
        // Cell 0,0 from the origin to the right and down; its uv is frame 0.
        CHECK(ctx, Near(list.vertices[0].position.x, 0.f) && Near(list.vertices[0].position.y, 0.f));
        CHECK(ctx, Near(list.vertices[5].position.x, 0.16f) && Near(list.vertices[5].position.y, -0.16f));
        CHECK(ctx, Near(list.vertices[0].u, 0.f, 1e-3f) && Near(list.vertices[5].u, 0.25f, 1e-3f) && Near(list.vertices[5].v, 0.5f, 1e-3f));
        // Cell 3,2 (tile 3) is the last one.
        CHECK(ctx, Near(list.vertices[35].position.x, 0.64f) && Near(list.vertices[35].position.y, -0.48f));
    }

    // Collision: runs of a row become one rectangle.
    const auto rects = TilemapRects2D(*world.Get<TilemapComponent>(id), {0.16f, 0.16f});
    CHECK_EQ(ctx, rects.size(), size_t{3});
    if (rects.size() == 3u)
    {
        CHECK(ctx, Near(rects[0].size.x, 0.32f) && Near(rects[0].offset.x, 0.16f) && Near(rects[0].offset.y, -0.08f));
        CHECK(ctx, Near(rects[1].size.x, 0.16f) && Near(rects[1].offset.x, 0.56f));
        CHECK(ctx, Near(rects[2].size.x, 0.64f) && Near(rects[2].offset.y, -0.40f));
    }
    world.Add<Collider2DComponent>(id);
    CHECK_EQ(ctx, QueryPoint2D(world, {0.08f, -0.08f}, TestLookup()).size(), size_t{1});
    CHECK(ctx, QueryPoint2D(world, {0.40f, -0.08f}, TestLookup()).empty());   // empty cell
    CHECK(ctx, QueryPoint2D(world, {0.20f, -0.24f}, TestLookup()).empty());   // empty row
    const auto hit = Raycast2D(world, {0.40f, 0.5f}, {0.f, -1.f}, 5.f, TestLookup());
    CHECK(ctx, hit && hit->entity == id && Near(hit->point.y, -0.32f));       // falls through to row 2

    uint32_t column = 99u, row = 99u;
    CHECK(ctx, TilemapCellAt2D(world, id, {0.5f, -0.4f}, TestLookup(), column, row) && column == 3u && row == 2u);
    CHECK(ctx, !TilemapCellAt2D(world, id, {0.7f, -0.1f}, TestLookup(), column, row));
    CHECK(ctx, !TilemapCellAt2D(world, id, {0.1f, 0.1f}, TestLookup(), column, row));

    // Resize keeps what fits; Set ignores cells outside.
    TilemapComponent map = *world.Get<TilemapComponent>(id);
    map.Resize(2u, 4u);
    CHECK(ctx, map.tiles.size() == 8u && map.At(1u, 0u) == 1 && map.At(0u, 2u) == 7 && map.At(0u, 3u) == kTileEmpty);
    CHECK(ctx, !map.Set(2u, 0u, 1) && map.Set(1u, 3u, 5) && map.At(1u, 3u) == 5);
    CHECK(ctx, map.Set(1u, 3u, -7) && map.At(1u, 3u) == kTileEmpty);

    // Hidden or without tile set: nothing drawn.
    world.Get<TilemapComponent>(id)->visible = false;
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), SpriteBuildOptions{}, list);
    CHECK_EQ(ctx, list.quadCount, 0u);
}

EntityID AddLight(ecs::World& world, Light2DType type, const math::Vec3& position, float radius, float intensity = 1.f)
{
    const EntityID id = world.CreateEntity();
    WorldTransformComponent transform;
    transform.position = position;
    transform.matrix = math::Mat4::Translation(position);
    world.Add<WorldTransformComponent>(id, transform);
    Light2DComponent light;
    light.type = type;
    light.radius = radius;
    light.intensity = intensity;
    world.Add<Light2DComponent>(id, light);
    return id;
}

void TestLights(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    SpriteLayers layers;
    layers.layers = {SpriteLayer{"Back"}, SpriteLayer{"Default"}};
    layers.layers[0].lit = false;
    AddSprite(world, "a.png", {0.f, 0.f, 0.f}, "Back");
    const EntityID hero = AddSprite(world, "a.png", {0.f, 0.f, 0.f}, "Default");
    const EntityID fire = AddSprite(world, "b.png", {0.f, 0.f, 0.f}, "Default", 1);
    world.Get<SpriteComponent>(fire)->blend = SpriteBlend::Additive;

    // Without lights nothing is lit: scenes look as before.
    SpriteDrawList list;
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, !list.lighting);
    CHECK(ctx, std::none_of(list.batches.begin(), list.batches.end(), [](const SpriteBatch& b) { return b.lit; }));

    // A global light is the ambient; lit layer only, additive sprites stay unlit.
    const EntityID sun = AddLight(world, Light2DType::Global, {}, 0.f, 0.5f);
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, list.lighting && Near(list.ambient.x, 0.5f) && Near(list.ambient.z, 0.5f) && list.lights.empty());
    CHECK_EQ(ctx, list.batches.size(), size_t{3});
    if (list.batches.size() == 3u)
        CHECK(ctx, !list.batches[0].lit && list.batches[1].lit && !list.batches[2].lit);

    // Point lights: the 16 strongest, the same order every frame.
    for (int i = 0; i < 20; ++i)
        AddLight(world, Light2DType::Point, {static_cast<float>(i), 0.f, 0.f}, 1.f + static_cast<float>(i % 5));
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, list);
    CHECK_EQ(ctx, list.lights.size(), size_t{kMaxSpriteLights});
    bool sorted = true;
    for (size_t i = 1; i < list.lights.size(); ++i)
        sorted = sorted && list.lights[i - 1].radius >= list.lights[i].radius;
    CHECK(ctx, sorted && Near(list.lights.front().radius, 5.f) && Near(list.lights.back().radius, 2.f));
    SpriteDrawList again;
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, again);
    bool same = again.lights.size() == list.lights.size();
    for (size_t i = 0; same && i < list.lights.size(); ++i)
        same = again.lights[i].position.x == list.lights[i].position.x && again.lights[i].position.y == list.lights[i].position.y;
    CHECK(ctx, same);

    // Disabled lights do not count; a scene of only disabled lights is unlit.
    world.View<Light2DComponent>([](EntityID, Light2DComponent& light) { light.enabled = false; });
    BuildSpriteDrawList(world, layers, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, !list.lighting && list.lights.empty());
    world.Get<Light2DComponent>(sun)->enabled = true;

    // A normal map of the sheet is used by lit batches only.
    const SpritePictureLookup withNormal = [](const std::string& path) -> std::optional<SpritePicture> {
        auto picture = TestLookup()(path);
        if (picture && path == "a.png")
            picture->sheet.normalMap = "a_n.png";
        return picture;
    };
    BuildSpriteDrawList(world, layers, withNormal, SpriteBuildOptions{}, list);
    if (list.batches.size() == 3u)
        CHECK(ctx, list.batches[0].normalMap.empty() && list.batches[1].normalMap == "a_n.png");
    // The picture's axes follow the sprite's turn and flip (normal map shading).
    world.Get<SpriteComponent>(hero)->flipX = true;
    BuildSpriteDrawList(world, layers, withNormal, SpriteBuildOptions{}, list);
    if (list.vertices.size() >= 12u)
        CHECK(ctx, Near(list.vertices[6].axes.x, -1.f) && Near(list.vertices[6].axes.w, 1.f));
}

void TestStep8Serialization(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World first(registry);
    const EntityID id = AddTilemap(first);
    // A copy: adding components below moves the entity's storage.
    TilemapComponent map = *first.Get<TilemapComponent>(id);
    map.color = {0.5f, 1.f, 1.f, 0.75f};
    map.sortingLayer = "Ground";
    map.order = -2;
    map.tiles[3] = 123;
    *first.Get<TilemapComponent>(id) = map;
    Light2DComponent light;
    light.type = Light2DType::Point;
    light.color = {1.f, 0.5f, 0.25f, 1.f};
    light.intensity = 2.f;
    light.radius = 3.f;
    light.falloff = 2.f;
    light.height = 0.25f;
    light.enabled = false;
    first.Add<Light2DComponent>(id, light);
    SpriteComponent sprite;
    sprite.image = "panel.png";
    sprite.drawMode = SpriteDrawMode::Sliced;
    sprite.size = {2.5f, 1.5f};
    first.Add<SpriteComponent>(id, sprite);

    serialization::SceneSerializer serializer(first);
    RegisterSprite2DSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("S");
    CHECK(ctx, json.find("\"0,1,-,123\"") != std::string::npos);   // one short text per row

    ecs::World second(registry);
    serialization::SceneDeserializer deserializer(second);
    RegisterSprite2DDeserializationHandlers(deserializer);
    CHECK(ctx, deserializer.DeserializeFromJson(json).success);
    const TilemapComponent* loadedMap = nullptr;
    second.View<TilemapComponent>([&](EntityID e, const TilemapComponent& c) {
        loadedMap = &c;
        const auto* loadedLight = second.Get<Light2DComponent>(e);
        const auto* loadedSprite = second.Get<SpriteComponent>(e);
        CHECK(ctx, loadedLight && *loadedLight == light);
        CHECK(ctx, loadedSprite && *loadedSprite == sprite);
    });
    CHECK(ctx, loadedMap && *loadedMap == map);

    // Broken cells read as empty; a missing row stays empty.
    TilemapComponent broken;
    const std::string text = R"({"tileset":"t.png","columns":3,"rows":2,"tiles":["4,x,-1"]})";
    std::string error;
    const serialization::JsonValue value = serialization::JsonParser::Parse(text, error);
    ReadTilemapFields(value, broken);
    CHECK(ctx, broken.tiles.size() == 6u && broken.At(0u, 0u) == 4 && broken.At(1u, 0u) == kTileEmpty &&
                   broken.At(2u, 0u) == kTileEmpty && broken.At(0u, 1u) == kTileEmpty);
}

void TestStep8ScriptService(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID map = AddTilemap(world);
    const EntityID panel = AddSprite(world, "panel.png", {0.f, 0.f, 0.f});
    const EntityID lamp = AddLight(world, Light2DType::Point, {}, 1.f);
    Sprite2DScriptService service;
    service.SetWorld(&world);
    service.SetCollision(nullptr, TestLookup());

    // Tiles; positions in pixels (100 per unit without a 2D camera).
    CHECK(ctx, service.GetTile(map, 1u, 0u) == 1 && service.GetTile(map, 9u, 0u) == -1);
    CHECK(ctx, service.SetTile(map, 2u, 1u, 5) && world.Get<TilemapComponent>(map)->At(2u, 1u) == 5);
    CHECK(ctx, !service.SetTile(map, 4u, 0u, 5) && !service.SetTile(panel, 0u, 0u, 1));
    uint32_t column = 0u, row = 0u;
    CHECK(ctx, service.TileAt(map, {50.f, 40.f}, column, row) && column == 3u && row == 2u);
    CHECK(ctx, !service.TileAt(map, {70.f, 10.f}, column, row));

    // 9-slice size in pixels, 0,0 = simple again.
    CHECK(ctx, service.SetSpriteSize(panel, {300.f, 150.f}));
    const SpriteComponent* sprite = world.Get<SpriteComponent>(panel);
    CHECK(ctx, sprite->drawMode == SpriteDrawMode::Sliced && Near(sprite->size.x, 3.f) && Near(sprite->size.y, 1.5f));
    CHECK(ctx, service.SetSpriteSize(panel, {0.f, 0.f}) && sprite->drawMode == SpriteDrawMode::Simple);
    CHECK(ctx, !service.SetSpriteSize(map, {10.f, 10.f}));

    // Light: colour, intensity, radius in pixels, on and off.
    CHECK(ctx, service.SetLight2D(lamp, {1.f, 0.5f, 2.f}, 3.f, 250.f));
    const Light2DComponent* light = world.Get<Light2DComponent>(lamp);
    CHECK(ctx, Near(light->color.y, 0.5f) && Near(light->color.z, 1.f) && Near(light->intensity, 3.f) &&
                   Near(light->radius, 2.5f));
    CHECK(ctx, service.SetLight2D(lamp, {1.f, 1.f, 1.f}, 1.f, 0.f) && Near(light->radius, 2.5f));   // 0 keeps it
    CHECK(ctx, service.SetLight2DEnabled(lamp, false) && !light->enabled);
    CHECK(ctx, !service.SetLight2D(map, {1.f, 1.f, 1.f}, 1.f, 1.f) && !service.SetLight2DEnabled(map, true));
}


// "tiles.sprite": the frames of "sheet.sprite" as a tile set; tile 3 is water
// (passable, animates 3 -> 4 at 2 fps), terrain "Wall" uses frame 100 + pattern.
SpritePictureLookup TilesLookup()
{
    return [](const std::string& path) -> std::optional<SpritePicture> {
        if (path != "tiles.sprite")
            return TestLookup()(path);
        auto picture = TestLookup()("sheet.sprite");
        SpriteTileInfo& water = EditTileInfo(picture->sheet, 3u);
        water.solid = false;
        water.animation = {3u, 4u};
        water.fps = 2.f;
        SpriteTerrain wall;
        wall.name = "Wall";
        for (uint32_t m = 0; m < 16u; ++m)
            wall.tiles[m] = static_cast<int32_t>(100u + m);
        picture->sheet.terrains.push_back(wall);
        return picture;
    };
}

void TestTileInfos(test::TestContext& ctx)
{
    SpriteSheet sheet;
    sheet.image = "atlas.png";
    CHECK(ctx, IsTileSolid(sheet, 0) && !IsTileSolid(sheet, kTileEmpty));
    EditTileInfo(sheet, 5u).solid = false;
    SpriteTileInfo& anim = EditTileInfo(sheet, 2u);
    anim.animation = {2u, 6u, 7u};
    anim.fps = 4.f;
    EditTileInfo(sheet, 9u);   // says nothing: pruned
    PruneTileInfos(sheet);
    CHECK_EQ(ctx, sheet.tiles.size(), size_t{2});
    CHECK(ctx, sheet.tiles.size() == 2u && sheet.tiles[0].frame == 2u && sheet.tiles[1].frame == 5u);   // sorted
    CHECK(ctx, !IsTileSolid(sheet, 5) && IsTileSolid(sheet, 2));
    CHECK(ctx, AnimatedTile(sheet, 2, 0.f) == 2 && AnimatedTile(sheet, 2, 0.26f) == 6 && AnimatedTile(sheet, 2, 0.51f) == 7);
    CHECK(ctx, AnimatedTile(sheet, 2, 0.76f) == 2 && AnimatedTile(sheet, 5, 3.f) == 5 && AnimatedTile(sheet, -1, 1.f) == -1);

    // Terrains: the exact pattern, else the closest set one; -1 when none is set.
    SpriteTerrain grass;
    grass.name = "Grass";
    CHECK(ctx, TerrainTile(grass, 15u) == -1);
    grass.tiles[15] = 40;
    grass.tiles[kTerrainEast | kTerrainWest] = 41;
    CHECK(ctx, TerrainTile(grass, 15u) == 40 && TerrainTile(grass, 10u) == 41);
    CHECK(ctx, TerrainTile(grass, kTerrainEast) == 41);   // 2 of 4 neighbours agree with 10, 1 with 15
    CHECK(ctx, TerrainTile(grass, 14u) == 40);
    sheet.terrains.push_back(grass);
    CHECK(ctx, TerrainOf(sheet, 41) == 0 && TerrainOf(sheet, 3) == -1 && FindTerrain(sheet, "Grass"));

    // JSON round trip; broken entries are dropped.
    const std::optional<SpriteSheet> back = ReadSpriteSheet(WriteSpriteSheet(sheet));
    CHECK(ctx, back && *back == sheet);
    const std::optional<SpriteSheet> odd = ReadSpriteSheet(
        R"({"image":"a.png","tiles":[{"frame":1},{"solid":false},{"frame":4,"solid":false}],)"
        R"("terrains":[{"name":"A","tiles":[1,2]},{"tiles":[3]},{"name":"A"}]})");
    CHECK(ctx, odd && odd->tiles.size() == 1u && odd->tiles[0].frame == 4u && !odd->tiles[0].solid);
    CHECK(ctx, odd && odd->terrains.size() == 1u && odd->terrains[0].tiles[1] == 2 && odd->terrains[0].tiles[2] == -1);
}

void TestTileTools(test::TestContext& ctx)
{
    TilemapComponent map;
    map.columns = 5u;
    map.rows = 4u;
    map.tiles.assign(20u, kTileEmpty);
    // Rectangle: corners in any order, clipped to the map.
    const auto rect = TileRectCells(map, {3u, 2u}, {1u, 1u});
    CHECK_EQ(ctx, rect.size(), size_t{6});
    CHECK_EQ(ctx, SetTiles2D(map, rect, 7), size_t{6});
    CHECK_EQ(ctx, SetTiles2D(map, rect, 7), size_t{0});
    CHECK_EQ(ctx, TileRectCells(map, {3u, 3u}, {9u, 9u}).size(), size_t{2});
    // Flood: the joined cells of the same tile, not through other tiles.
    CHECK_EQ(ctx, TileFloodCells(map, {2u, 1u}).size(), size_t{6});
    CHECK_EQ(ctx, TileFloodCells(map, {0u, 0u}).size(), size_t{14});
    CHECK(ctx, TileFloodCells(map, {5u, 0u}).empty());
    map.Set(2u, 0u, 7);   // a wall through the empty cells? no: 0,0 still reaches around below
    CHECK_EQ(ctx, TileFloodCells(map, {0u, 0u}).size(), size_t{13});

    // Terrain: a row of three fits its ends, a block gets corners and edges.
    const auto sheet = TilesLookup()("tiles.sprite")->sheet;
    TilemapComponent ground;
    ground.columns = 4u;
    ground.rows = 3u;
    ground.tiles.assign(12u, kTileEmpty);
    const auto row = TileRectCells(ground, {0u, 1u}, {2u, 1u});
    CHECK(ctx, PaintTerrain2D(ground, sheet, 0, row) > 0u);
    CHECK(ctx, ground.At(0u, 1u) == 100 + int(kTerrainEast) && ground.At(1u, 1u) == 100 + int(kTerrainEast | kTerrainWest) &&
                   ground.At(2u, 1u) == 100 + int(kTerrainWest));
    const TileCell above{1u, 0u};
    PaintTerrain2D(ground, sheet, 0, std::span<const TileCell>(&above, 1u));
    CHECK(ctx, ground.At(1u, 0u) == 100 + int(kTerrainSouth) && ground.At(1u, 1u) == 100 + int(kTerrainEast | kTerrainWest | kTerrainNorth));
    // Erasing fits the neighbours again; other tiles stay.
    ground.Set(3u, 2u, 5);
    const TileCell middle{1u, 1u};
    PaintTerrain2D(ground, sheet, -1, std::span<const TileCell>(&middle, 1u));
    CHECK(ctx, ground.At(1u, 1u) == kTileEmpty && ground.At(0u, 1u) == 100 && ground.At(2u, 1u) == 100 &&
                   ground.At(1u, 0u) == 100 && ground.At(3u, 2u) == 5);
    CHECK_EQ(ctx, TerrainMask2D(ground, sheet, 0, {1u, 1u}), kTerrainNorth | kTerrainEast | kTerrainWest);
    // Unknown terrain or one without tiles: nothing changes.
    CHECK_EQ(ctx, PaintTerrain2D(ground, sheet, 5, row), size_t{0});
}

void TestTileCollisionAndAnimation(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID id = AddTilemap(world);
    world.Get<TilemapComponent>(id)->tileset = "tiles.sprite";
    // Row 2 is 7, 8, 3, 3: the water tiles 3 are passable with the tile set's sheet.
    const auto sheet = TilesLookup()("tiles.sprite")->sheet;
    const auto rects = TilemapRects2D(*world.Get<TilemapComponent>(id), {0.16f, 0.16f}, &sheet);
    CHECK_EQ(ctx, rects.size(), size_t{3});
    if (rects.size() == 3u)
        CHECK(ctx, Near(rects[2].size.x, 0.32f) && Near(rects[2].offset.x, 0.16f));
    world.Add<Collider2DComponent>(id);
    CHECK_EQ(ctx, QueryPoint2D(world, {0.08f, -0.40f}, TilesLookup()).size(), size_t{1});
    CHECK(ctx, QueryPoint2D(world, {0.56f, -0.40f}, TilesLookup()).empty());   // water

    // Animation: at 0.6 s (2 fps) the water shows frame 4 (second row of the atlas: v from 0.5).
    SpriteDrawList list;
    SpriteBuildOptions options;
    BuildSpriteDrawList(world, SpriteLayers{}, TilesLookup(), options, list);
    CHECK(ctx, list.vertices.size() == 36u && Near(list.vertices[35].v, 0.5f, 1e-3f) && Near(list.vertices[35].u, 1.f, 1e-3f));
    options.time = 0.6f;
    BuildSpriteDrawList(world, SpriteLayers{}, TilesLookup(), options, list);
    CHECK(ctx, list.vertices.size() == 36u && Near(list.vertices[35].v, 1.f, 1e-3f) && Near(list.vertices[35].u, 0.25f, 1e-3f));
}

void TestInvalidTiles(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID id = AddTilemap(world);
    world.Add<Collider2DComponent>(id);
    world.Add<ShadowCaster2DComponent>(id);
    auto& map = *world.Get<TilemapComponent>(id);
    map.tiles.assign(12u, kTileEmpty);
    map.Set(0u, 0u, 8);
    const SpritePictureLookup lookup = [](const std::string& path) {
        auto picture = TestLookup()(path);
        if (picture)
        {
            EditTileInfo(picture->sheet, 8u).animation = {0u};
            EditTileInfo(picture->sheet, 1u).animation = {99u};
        }
        return picture;
    };
    Sprite2DScriptService service;
    service.SetWorld(&world);
    service.SetCollision(nullptr, lookup);
    SpriteDrawList list;
    SpriteBuildOptions options;
    options.time = 1.f;
    BuildSpriteDrawList(world, SpriteLayers{}, lookup, options, list);
    CHECK(ctx, list.vertices.empty() && !service.IsTileSolid(id, 0u, 0u));
    CHECK(ctx, QueryPoint2D(world, {0.08f, -0.08f}, lookup).empty());
    CHECK(ctx, !HasShadowCaster2D(world, lookup));
    map.Set(0u, 0u, 1);
    BuildSpriteDrawList(world, SpriteLayers{}, lookup, options, list);
    CHECK(ctx, list.vertices.size() == 6u && Near(list.vertices.front().u, 0.25f));
    CHECK(ctx, service.IsTileSolid(id, 0u, 0u) && HasShadowCaster2D(world, lookup));
    map.tileset = "missing.png";
    CHECK(ctx, !service.IsTileSolid(id, 0u, 0u) && !HasShadowCaster2D(world, lookup));
}

void TestSnappedShadows(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    const auto box = AddSprite(world, "box.png", {2.004f, 0.003f, 0.f});
    world.Add<ShadowCaster2DComponent>(box);
    const auto lamp = AddLight(world, Light2DType::Point, {}, 5.f);
    world.Get<Light2DComponent>(lamp)->shadows = true;
    SpriteDrawList list;
    SpriteBuildOptions options;
    options.snapUnit = 0.01f;
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), options, list);
    CHECK(ctx, !list.vertices.empty() && list.shadowSegments.size() == 1u &&
               Near(list.shadowSegments.front().a.x, list.vertices.front().position.x) &&
               Near(list.shadowSegments.front().a.y, list.vertices.front().position.y));
    std::vector<WorldShape2D> physics;
    CHECK(ctx, BuildWorldShapes2D(world, box, TestLookup(), physics) && Near(physics.front().center.x, 2.004f));
    Collider2DShape circle;
    circle.type = Collider2DShapeType::Circle;
    world.Add<Collider2DComponent>(box).shapes.push_back(circle);
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), options, list);
    const auto before = list.shadowSegments;
    world.Get<WorldTransformComponent>(box)->matrix = math::Mat4::Translation({1.996f, -0.003f, 0.f});
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), options, list);
    CHECK(ctx, !before.empty() && before.size() == list.shadowSegments.size());
    for (size_t i = 0; i < std::min(before.size(), list.shadowSegments.size()); ++i)
        CHECK(ctx, (before[i].a - list.shadowSegments[i].a).LengthSq() == 0.f &&
                   (before[i].b - list.shadowSegments[i].b).LengthSq() == 0.f);
}

void TestPixelShadows(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    const auto box = AddSprite(world, "alpha.sprite", {0.f, 0.f, 0.f});
    world.Add<ShadowCaster2DComponent>(box);
    Collider2DShape pixel;
    pixel.type = Collider2DShapeType::Pixel;
    world.Add<Collider2DComponent>(box).shapes.push_back(pixel);
    // Two 4x4 frames. The first is empty. The second has a gap between two strips.
    SpritePicture picture;
    picture.width = 8u;
    picture.height = picture.sheet.frameWidth = picture.sheet.frameHeight = 4u;
    picture.sheet.pixelsPerUnit = 1.f;
    picture.sheet.image = "alpha.png";
    std::array<uint8_t, 8 * 4 * 4> rgba{};
    for (int y : {0, 2, 3})
        for (int x : {4, 5})
            rgba[4 * (y * 8 + x) + 3] = 255u;
    picture.mask = std::make_shared<SpriteAlphaMask>(BuildSpriteAlphaMask(8u, 4u, rgba.data()));
    const SpritePictureLookup lookup = [&](const std::string&) { return picture; };
    CHECK(ctx, !HasShadowCaster2D(world, lookup));
    world.Get<SpriteComponent>(box)->frame = 1u;
    const auto blocked = [&](math::Vec2 light, math::Vec2 point) {
        auto casters = CollectShadowCasters2D(world, lookup);
        std::vector<SpriteShadowSegment> edges;
        AppendShadowSegments2D(casters, light, 20.f, edges);
        return ShadowBlocked2D(edges, point, light);
    };
    CHECK(ctx, HasShadowCaster2D(world, lookup));
    CHECK(ctx, !blocked({-4.f, 0.5f}, {4.f, 0.5f}));
    CHECK(ctx, blocked({-4.f, 1.5f}, {4.f, 1.5f}));
    CHECK(ctx, !blocked({1.f, 4.f}, {1.f, -4.f}));
    world.Get<SpriteComponent>(box)->flipX = true;
    world.Get<SpriteComponent>(box)->flipY = true;
    CHECK(ctx, blocked({1.f, 4.f}, {1.f, -4.f}));
    CHECK(ctx, !blocked({4.f, -0.5f}, {-4.f, -0.5f}));
    world.Get<WorldTransformComponent>(box)->matrix = math::Mat4::Scaling({-1.f, 1.f, 1.f});
    CHECK(ctx, blocked({-1.f, 4.f}, {-1.f, 1.f}));  // ray ends inside the mirrored strip
    CHECK(ctx, !blocked({1.f, 4.f}, {1.f, -4.f}));
}

void TestCasterEligibility(test::TestContext& ctx)
{
    auto registry = MakeRegistry();
    ecs::World world(registry);
    const auto parent = world.CreateEntity();
    const auto box = world.CreateEntity();
    world.Add<WorldTransformComponent>(box).matrix = math::Mat4::Identity();
    world.Add<ParentComponent>(box).parent = parent;
    world.Add<ShadowCaster2DComponent>(box);
    CHECK(ctx, !HasShadowCaster2D(world, TestLookup()));
    world.Add<Collider2DComponent>(box).shapes.emplace_back();
    CHECK(ctx, HasShadowCaster2D(world, TestLookup()));
    world.Add<ActiveComponent>(parent).active = false;
    CHECK(ctx, !HasShadowCaster2D(world, TestLookup()) && CollectShadowCasters2D(world, TestLookup()).empty());
    world.Get<ActiveComponent>(parent)->active = true;
    world.Get<ShadowCaster2DComponent>(box)->enabled = false;
    CHECK(ctx, !HasShadowCaster2D(world, TestLookup()));
}

void TestShadows(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID lamp = AddLight(world, Light2DType::Point, {0.f, 0.f, 0.f}, 5.f);
    // A box 0.64 x 0.32 at x = 2 between the light and the right side.
    const EntityID box = AddSprite(world, "box.png", {2.f, 0.f, 0.f});
    const EntityID floor = AddSprite(world, "floor.png", {4.f, 0.f, 0.f});
    SpriteDrawList list;
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, list.shadowSegments.empty() && list.lights.size() == 1u && !list.lights[0].shadows);

    world.Get<Light2DComponent>(lamp)->shadows = true;
    world.Add<ShadowCaster2DComponent>(box);
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, list.lights.size() == 1u && list.lights[0].shadows && list.lights[0].shadowFirst == 0u);
    // Only the edges facing the light: the left side of the box (plus none of the others).
    CHECK_EQ(ctx, list.shadowSegments.size(), size_t{1});
    CHECK(ctx, list.lights.size() == 1u && list.lights[0].shadowCount == list.shadowSegments.size());
    CHECK(ctx, !list.shadowSegments.empty() && list.shadowSegments[0].caster == 1u &&
                   Near(list.shadowSegments[0].a.x, 1.68f) && Near(list.shadowSegments[0].b.x, 1.68f));
    CHECK(ctx, ShadowBlocked2D(list.shadowSegments, {4.f, 0.f}, {0.f, 0.f}));
    CHECK(ctx, !ShadowBlocked2D(list.shadowSegments, {4.f, 1.f}, {0.f, 0.f}));
    CHECK(ctx, !ShadowBlocked2D(list.shadowSegments, {1.f, 0.f}, {0.f, 0.f}));          // in front of it
    CHECK(ctx, !ShadowBlocked2D(list.shadowSegments, {2.f, 0.f}, {0.f, 0.f}, 1u));      // its own picture
    // The vertices of the box carry its caster id (own picture stays lit), the floor none.
    bool boxMarked = false, floorClear = true;
    for (const SpriteVertex& v : list.vertices)
    {
        if (Near(v.position.x, 2.32f) && Near(v.caster, 1.f)) boxMarked = true;
        if (v.position.x > 3.5f && v.caster != 0.f) floorClear = false;
    }
    CHECK(ctx, boxMarked && floorClear);
    // Self shadow: the box's own picture counts every edge.
    world.Get<ShadowCaster2DComponent>(box)->selfShadow = true;
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, std::all_of(list.vertices.begin(), list.vertices.end(), [](const SpriteVertex& v) { return v.caster == 0.f; }));
    // Out of reach, switched off or inactive: no edges.
    world.Get<Light2DComponent>(lamp)->radius = 1.f;
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, list.shadowSegments.empty() && list.lights.size() == 1u && list.lights[0].shadowCount == 0u);
    world.Get<Light2DComponent>(lamp)->radius = 5.f;
    world.Get<ShadowCaster2DComponent>(box)->enabled = false;
    BuildSpriteDrawList(world, SpriteLayers{}, TestLookup(), SpriteBuildOptions{}, list);
    CHECK(ctx, list.shadowSegments.empty());
    (void)floor;

    // Many casters: the nearest edges first, never more than the shader holds.
    std::vector<ShadowCaster2D> casters;
    for (uint32_t i = 0; i < 400u; ++i)
    {
        ShadowCaster2D caster;
        caster.id = i + 1u;
        const float x = 1.f + 0.01f * static_cast<float>(i);
        caster.edges.push_back({{x, 0.1f}, {x, -0.1f}});
        caster.bounds = {{x, -0.1f}, {x, 0.1f}};
        casters.push_back(caster);
    }
    std::vector<SpriteShadowSegment> segments;
    CHECK_EQ(ctx, AppendShadowSegments2D(casters, {0.f, 0.f}, 10.f, segments), kMaxShadowSegments);
    CHECK(ctx, segments.size() == kMaxShadowSegments && segments.front().caster == 1u);
}

void TestShadowSerializationAndScripts(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World first(registry);
    const EntityID lamp = AddLight(first, Light2DType::Point, {}, 2.f);
    Light2DComponent light = *first.Get<Light2DComponent>(lamp);
    light.shadows = true;
    light.shadowStrength = 0.4f;
    *first.Get<Light2DComponent>(lamp) = light;
    ShadowCaster2DComponent caster;
    caster.selfShadow = true;
    first.Add<ShadowCaster2DComponent>(lamp, caster);
    serialization::SceneSerializer serializer(first);
    RegisterSprite2DSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("S");
    ecs::World second(registry);
    serialization::SceneDeserializer deserializer(second);
    RegisterSprite2DDeserializationHandlers(deserializer);
    CHECK(ctx, deserializer.DeserializeFromJson(json).success);
    int found = 0;
    second.View<Light2DComponent>([&](EntityID e, const Light2DComponent& c) {
        const auto* loaded = second.Get<ShadowCaster2DComponent>(e);
        CHECK(ctx, c == light && loaded && *loaded == caster);
        ++found;
    });
    CHECK_EQ(ctx, found, 1);

    // Scripts: tile tools, solid test, shadows.
    ecs::World world(registry);
    const EntityID map = AddTilemap(world);
    world.Get<TilemapComponent>(map)->tileset = "tiles.sprite";
    const EntityID box = AddSprite(world, "box.png", {1.f, 0.f, 0.f});
    const EntityID lampB = AddLight(world, Light2DType::Point, {}, 3.f);
    Sprite2DScriptService service;
    service.SetWorld(&world);
    service.SetCollision(nullptr, TilesLookup());
    CHECK(ctx, service.FillTiles(map, 3u, 1u, 0u, 1u, 6));
    CHECK(ctx, world.Get<TilemapComponent>(map)->At(0u, 1u) == 6 && world.Get<TilemapComponent>(map)->At(3u, 1u) == 6);
    CHECK(ctx, !service.FillTiles(map, 9u, 0u, 7u, 0u, 1));
    CHECK(ctx, service.IsTileSolid(map, 0u, 2u) && !service.IsTileSolid(map, 2u, 2u) && !service.IsTileSolid(map, 2u, 0u));
    CHECK(ctx, service.PaintTerrain(map, 0u, 0u, "Wall") && world.Get<TilemapComponent>(map)->At(0u, 0u) == 100);
    CHECK(ctx, !service.PaintTerrain(map, 0u, 0u, "Nope") && service.PaintTerrain(map, 0u, 0u, ""));
    CHECK(ctx, world.Get<TilemapComponent>(map)->At(0u, 0u) == kTileEmpty);
    CHECK(ctx, service.SetLight2DShadows(lampB, true, 2.f));
    CHECK(ctx, world.Get<Light2DComponent>(lampB)->shadows && Near(world.Get<Light2DComponent>(lampB)->shadowStrength, 1.f));
    CHECK(ctx, !service.SetLight2DShadows(box, true, 1.f));
    CHECK(ctx, service.SetShadowCaster2D(box, true, false) && world.Get<ShadowCaster2DComponent>(box) != nullptr);
    CHECK(ctx, service.SetShadowCaster2D(box, false, true) && !world.Get<ShadowCaster2DComponent>(box)->enabled &&
                   world.Get<ShadowCaster2DComponent>(box)->selfShadow);
}

} // namespace

int RunSprite2DTests()
{
    test::TestSuite suite("Sprite2D");
    suite
        .Add("Sprite sheet frames", TestSheetFrames)
        .Add("Sprite sheet JSON round trip", TestSheetJson)
        .Add("Sprite quad, pivot, pixel snap and flip", TestQuad)
        .Add("Mirrored placement and inverse follow both scale signs and rotation", TestMirroredPlacement)
        .Add("Sprites sort by layer, Y and order and batch by texture", TestSortAndBatch)
        .Add("2D camera stretch modes and coordinates", TestCameraMath)
        .Add("Sprite and 2D camera serialization round trip", TestSerialization)
        .Add("Sprite view resolves sheets and remembers failures", TestViewResolvesSheets)
        .Add("Sprite animator plays clips, loops, ends and reports events", TestAnimator)
        .Add("Clip steps insert, move and remove with their events", TestClipSteps)
        .Add("Script service plays sprite animations", TestAnimationScriptService)
        .Add("Colour key makes pixels transparent", TestColorKey)
        .Add("Sprite shaders compile", TestShadersCompile)
        .Add("9-slice sprites keep their corners, shrink borders and collide at their size", TestSliced)
        .Add("Tilemaps draw their tiles and collide with filled cells", TestTilemap)
        .Add("2D light: ambient, strongest point lights, lit layers and normal maps", TestLights)
        .Add("Tilemap, 2D light and 9-slice serialization round trip", TestStep8Serialization)
        .Add("Script service sets tiles, 9-slice size and 2D light", TestStep8ScriptService)
        .Add("Tile set: passable and animated tiles, terrains and their JSON", TestTileInfos)
        .Add("Tile tools: rectangle, flood fill and auto-tile terrains", TestTileTools)
        .Add("Passable tiles leave the collision, animated tiles change frames", TestTileCollisionAndAnimation)
        .Add("Invalid tiles cannot create invisible collisions or shadows", TestInvalidTiles)
        .Add("Shadow edges snap with sprites while physics stays continuous", TestSnappedShadows)
        .Add("Pixel shadows follow frame masks, gaps and flips", TestPixelShadows)
        .Add("Inspector and renderer require active casters with usable shapes", TestCasterEligibility)
        .Add("2D shadows: light-facing edges, own picture, reach and limit", TestShadows)
        .Add("Shadow fields round trip and script tile and shadow calls", TestShadowSerializationAndScripts);
    return suite.Run();
}
