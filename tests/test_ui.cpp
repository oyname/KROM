// =============================================================================
// KROM Engine - tests/test_ui.cpp
// Game UI: canvas and anchors at several resolutions, sizes, text layout, file
// format, draw list, components in scenes and prefabs, layouts of a running scene,
// pictures, bars, buttons, menu input and the values scripts read and write.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/gameplay/GameSimulation.hpp"
#include "addons/prefab/Prefab.hpp"
#include "addons/script/ScriptList.hpp"
#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiDrawList.hpp"
#include "addons/ui/UiEdit.hpp"
#include "addons/ui/UiLayout.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include "addons/ui/UiSerialization.hpp"
#include "addons/ui/UiMenuControl.hpp"
#include "addons/ui/UiSystem.hpp"
#include "assets/examples/GameMenu.hpp"
#include "assets/examples/HudExample.hpp"
#include "assets/examples/NameEntry.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "platform/PlatformInput.hpp"
#include "scene/BoundsSystem.hpp"
#include "scene/TransformSystem.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace engine;
using namespace engine::addons::ui;
namespace text = engine::addons::text;

namespace {

bool Near(float a, float b, float eps = 0.01f) { return std::abs(a - b) <= eps; }

// Fonts of the system; without one the text tests are skipped.
bool SetupFonts(text::FontLibrary& fonts)
{
    fonts.SetDefaultCandidates(text::DefaultFontCandidates({}, {}));
    return fonts.Default() != nullptr;
}

UiElement Panel(const char* name, UiAnchor ax, float ox, float width, UiAnchor ay, float oy, float height)
{
    UiElement e;
    e.name = name;
    e.x.anchor = ax;
    e.x.offset = ox;
    e.x.size = width;
    e.y.anchor = ay;
    e.y.offset = oy;
    e.y.size = height;
    return e;
}

void TestCanvasAndAnchors(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    UiLayout layout;
    layout.elements.push_back(Panel("topLeft", UiAnchor::Start, 40.f, 200.f, UiAnchor::Start, 30.f, 100.f));
    layout.elements.push_back(Panel("center", UiAnchor::Center, 0.f, 200.f, UiAnchor::Center, 10.f, 100.f));
    layout.elements.push_back(Panel("bottomRight", UiAnchor::End, 40.f, 200.f, UiAnchor::End, 30.f, 100.f));

    struct Case { uint32_t w, h; float scale, canvasW, canvasH; };
    for (const Case& c : {Case{1280u, 720u, 2.f / 3.f, 1920.f, 1080.f}, Case{1920u, 1080u, 1.f, 1920.f, 1080.f},
                          Case{3840u, 2160u, 2.f, 1920.f, 1080.f}, Case{3440u, 1440u, 4.f / 3.f, 2580.f, 1080.f},
                          Case{1280u, 800u, 2.f / 3.f, 1920.f, 1200.f}})
    {
        const UiSolved s = SolveUiLayout(layout, {c.w, c.h}, fonts);
        CHECK(ctx, Near(s.canvas.scale, c.scale));
        CHECK(ctx, Near(s.canvas.width, c.canvasW));
        CHECK(ctx, Near(s.canvas.height, c.canvasH));
        CHECK_EQ(ctx, s.boxes.size(), size_t{3});
        CHECK(ctx, Near(s.boxes[0].rect.x, 40.f) && Near(s.boxes[0].rect.y, 30.f));
        CHECK(ctx, Near(s.boxes[1].rect.x, (c.canvasW - 200.f) * 0.5f) && Near(s.boxes[1].rect.y, (c.canvasH - 100.f) * 0.5f + 10.f));
        // The distance to the right and bottom edge is the same on every screen.
        CHECK(ctx, Near(c.canvasW - s.boxes[2].rect.Right(), 40.f) && Near(c.canvasH - s.boxes[2].rect.Bottom(), 30.f));
        for (const UiBox& box : s.boxes)
            CHECK(ctx, Near(box.rect.width, 200.f) && Near(box.rect.height, 100.f));
    }

    layout.limitAspect = true;
    const UiSolved wide = SolveUiLayout(layout, {3440u, 1440u}, fonts);
    CHECK(ctx, Near(wide.boxes[0].rect.x, 330.f + 40.f));
    CHECK(ctx, Near(wide.boxes[2].rect.Right(), 330.f + 1920.f - 40.f));

    // Another reference size (portrait).
    const UiSolved portrait = SolveUiLayout({}, {1080u, 2340u, 1080.f, 1920.f}, fonts);
    CHECK(ctx, Near(portrait.canvas.scale, 1.f) && Near(portrait.canvas.height, 2340.f));
}

void TestSizes(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    UiLayout layout;
    UiElement parent = Panel("parent", UiAnchor::Start, 100.f, 400.f, UiAnchor::Start, 50.f, 200.f);
    parent.padding = {10.f, 20.f, 30.f, 40.f};
    parent.opacity = 0.5f;
    UiElement percent = Panel("percent", UiAnchor::End, 0.f, 50.f, UiAnchor::Start, 0.f, 25.f);
    percent.x.mode = percent.y.mode = UiSizeMode::Percent;
    percent.opacity = 0.5f;
    UiElement stretch = Panel("stretch", UiAnchor::Start, 0.f, 0.f, UiAnchor::Start, 0.f, 0.f);
    stretch.x.mode = stretch.y.mode = UiSizeMode::Stretch;
    stretch.x.marginStart = 5.f;
    stretch.x.marginEnd = 15.f;
    UiElement limited = stretch;
    limited.name = "limited";
    limited.x.maxSize = 100.f;
    limited.x.anchor = UiAnchor::Center;
    UiElement hidden = percent;
    hidden.visible = false;
    parent.children = {percent, stretch, limited, hidden};
    layout.elements.push_back(parent);
    const UiSolved s = SolveUiLayout(layout, {}, fonts);
    CHECK_EQ(ctx, s.boxes.size(), size_t{4});   // the hidden one is left out
    // Inner area: 110,70 with 360 x 140.
    CHECK(ctx, Near(s.boxes[1].rect.width, 180.f) && Near(s.boxes[1].rect.x, 110.f + 180.f) && Near(s.boxes[1].rect.height, 35.f));
    CHECK(ctx, Near(s.boxes[1].opacity, 0.25f));
    CHECK_EQ(ctx, s.boxes[1].parent, 0);
    CHECK(ctx, Near(s.boxes[2].rect.x, 115.f) && Near(s.boxes[2].rect.width, 340.f) && Near(s.boxes[2].rect.height, 140.f));
    CHECK(ctx, Near(s.boxes[3].rect.width, 100.f) && Near(s.boxes[3].rect.x, 115.f + 120.f));

    // Content: as large as the children plus padding.
    UiLayout content;
    UiElement frame = Panel("frame", UiAnchor::Start, 0.f, 0.f, UiAnchor::Start, 0.f, 0.f);
    frame.x.mode = frame.y.mode = UiSizeMode::Content;
    frame.padding = {8.f, 8.f, 8.f, 8.f};
    frame.children.push_back(Panel("child", UiAnchor::Start, 10.f, 100.f, UiAnchor::Start, 20.f, 50.f));
    content.elements.push_back(frame);
    const UiSolved c = SolveUiLayout(content, {}, fonts);
    CHECK(ctx, Near(c.boxes[0].rect.width, 126.f) && Near(c.boxes[0].rect.height, 86.f));
}

void TestText(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    if (!SetupFonts(fonts))
        return;
    UiTextStyle style;
    style.size = 40.f;
    style.text = "Hello";
    const UiTextBlock one = LayoutUiText(style, fonts, 0.f, 0.f);
    CHECK_EQ(ctx, one.lines.size(), size_t{1});
    CHECK(ctx, one.width > 40.f && Near(one.height, 40.f) && !one.truncated);

    style.text = "one two three four";
    const float full = LayoutUiText(style, fonts, 0.f, 0.f).width;
    style.wrap = true;
    const UiTextBlock wrapped = LayoutUiText(style, fonts, full * 0.6f, 0.f);
    CHECK_EQ(ctx, wrapped.lines.size(), size_t{2});
    CHECK(ctx, wrapped.width <= full * 0.6f + 0.1f && !wrapped.truncated);
    // A text in a frame of exactly its own size stays on one line.
    CHECK_EQ(ctx, LayoutUiText(style, fonts, full, 0.f).lines.size(), size_t{1});

    style.wrap = false;
    style.fit = UiTextFit::Ellipsis;
    const UiTextBlock cut = LayoutUiText(style, fonts, full * 0.5f, 0.f);
    CHECK(ctx, cut.truncated && cut.width <= full * 0.5f + 0.1f);
    CHECK(ctx, cut.lines[0].text.ends_with("\xE2\x80\xA6"));
    // Cutting never splits a character.
    style.text = "\xC3\xA4\xC3\xB6\xC3\xBC\xC3\xA4\xC3\xB6\xC3\xBC\xC3\xA4\xC3\xB6\xC3\xBC";
    const float umlauts = LayoutUiText(style, fonts, 0.f, 0.f).width;
    const std::string shortened = LayoutUiText(style, fonts, umlauts * 0.6f, 0.f).lines[0].text;
    for (size_t i = 0; i < shortened.size();)
        CHECK_NE(ctx, text::DecodeUtf8(shortened, i), 0xFFFDu);
    CHECK(ctx, shortened.size() > 3u + 4u);

    style.text = "one two three four";
    style.fit = UiTextFit::Shrink;
    style.minSize = 10.f;
    const UiTextBlock small = LayoutUiText(style, fonts, full * 0.5f, 0.f);
    CHECK(ctx, !small.truncated && Near(small.size, 20.f, 0.5f) && small.width <= full * 0.5f + 0.1f);
    style.minSize = 30.f;
    CHECK(ctx, LayoutUiText(style, fonts, full * 0.5f, 0.f).truncated);

    // Line breaks do not depend on the resolution.
    UiLayout layout;
    UiElement e = Panel("text", UiAnchor::Start, 0.f, full * 0.6f, UiAnchor::Start, 0.f, 10.f);
    e.type = UiElementType::Text;
    e.y.mode = UiSizeMode::Content;
    e.text = style;
    e.text.wrap = true;
    e.text.fit = UiTextFit::Overflow;
    layout.elements.push_back(e);
    for (const UiScreen& screen : {UiScreen{1280u, 720u}, UiScreen{1920u, 1080u}, UiScreen{3840u, 2160u}})
    {
        const UiSolved s = SolveUiLayout(layout, screen, fonts);
        CHECK_EQ(ctx, s.boxes[0].text.lines.size(), size_t{2});
        CHECK(ctx, Near(s.boxes[0].rect.height, s.boxes[0].text.height));
    }

    // Problems: 16 units are under 11 pixels at 720p.
    layout.elements[0].text.size = 16.f;
    layout.elements[0].text.font = "fonts/missing.ttf";
    layout.elements[0].x.offset = -50.f;
    const UiSolved bad = SolveUiLayout(layout, {1280u, 720u}, fonts);
    CHECK_EQ(ctx, FindUiProblems(bad, fonts).size(), size_t{3});
}

void TestFileFormat(test::TestContext& ctx)
{
    UiLayout layout;
    layout.limitAspect = true;
    UiElement e = Panel("Punkte \"1\"", UiAnchor::End, 12.5f, 300.f, UiAnchor::Center, -4.f, 80.f);
    e.type = UiElementType::Text;
    e.opacity = 0.75f;
    e.x.mode = UiSizeMode::Stretch;
    e.x.marginEnd = 7.f;
    e.y.maxSize = 90.f;
    e.padding = {1.f, 2.f, 3.f, 4.f};
    e.fill.mode = UiFillMode::Corners;
    e.fill.colors = {math::Vec4{1.f, 0.f, 0.f, 1.f}, math::Vec4{0.f, 1.f, 0.f, 1.f}, math::Vec4{0.f, 0.f, 1.f, 1.f}, math::Vec4{0.f, 0.f, 0.f, 0.f}};
    e.text.text = "Z\xC3\xA4hler\n\xE2\x82\xAC";
    e.text.font = "Fonts/A.ttf";
    e.text.alignX = UiAnchor::End;
    e.text.fit = UiTextFit::Shrink;
    e.text.wrap = true;
    e.text.outlineWidth = 2.f;
    e.text.shadowOffset = {3.f, 4.f};
    UiElement panel = Panel("panel", UiAnchor::Start, 0.f, 10.f, UiAnchor::Start, 0.f, 10.f);
    panel.cornerRadius = 6.f;
    panel.borderWidth = 2.f;
    panel.children.push_back(e);
    layout.elements.push_back(panel);

    const std::string json = WriteUiLayout(layout);
    UiLayout loaded;
    std::string error;
    CHECK(ctx, ParseUiLayout(json, loaded, error));
    CHECK_EQ(ctx, WriteUiLayout(loaded), json);
    const UiElement& r = loaded.elements[0].children[0];
    CHECK(ctx, loaded.limitAspect && r.name == e.name && r.text.text == e.text.text && r.x.anchor == UiAnchor::End);
    CHECK(ctx, r.fill.colors[3].w == 0.f && r.fill.colors[2].z == 1.f && r.text.shadowOffset.y == 4.f);
    CHECK_EQ(ctx, loaded.elements[0].cornerRadius, 6.f);

    CHECK(ctx, !ParseUiLayout("{", loaded, error) && !error.empty());
    CHECK(ctx, !ParseUiLayout("{\"entities\":[]}", loaded, error) && !error.empty());
    // Odd values are limited, unknown keys ignored; a failed read keeps the old layout.
    CHECK_EQ(ctx, loaded.elements.size(), size_t{1});
    CHECK(ctx, ParseUiLayout(R"({"elements":[{"new":1,"opacity":7,"fill":{"colors":["#FF0000","red"]},"x":{"size":-5}}]})", loaded, error));
    CHECK(ctx, loaded.elements[0].opacity == 1.f && loaded.elements[0].x.size == 0.f && loaded.elements[0].fill.colors[0].y == 0.f);
}

void TestDrawList(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    if (!SetupFonts(fonts))
        return;
    UiLayout layout;
    UiElement line = Panel("line", UiAnchor::Start, 10.3f, 500.f, UiAnchor::Start, 10.3f, 0.5f);
    line.fill.mode = UiFillMode::Horizontal;
    line.fill.colors[1] = {0.f, 0.f, 0.f, 1.f};
    line.borderWidth = 0.1f;
    layout.elements.push_back(line);
    UiElement label = Panel("label", UiAnchor::Start, 0.f, 600.f, UiAnchor::Start, 50.f, 60.f);
    label.type = UiElementType::Text;
    label.text.text = "A B\xE2\x82\xAC";   // the space has no quad
    label.text.size = 30.f;
    layout.elements.push_back(label);

    text::GlyphAtlas atlas;
    atlas.BeginFrame(fonts.Generation());
    UiDrawList list;
    UiSolved solved = SolveUiLayout(layout, {1280u, 720u}, fonts);
    AppendUiLayout(solved, fonts, atlas, list);
    CHECK_EQ(ctx, list.shapes.size(), size_t{2});
    CHECK_EQ(ctx, list.vertices.size(), size_t{6u + 3u * 6u});
    const UiShape& shape = list.shapes[0];
    CHECK(ctx, shape.rect[0] == 7.f && shape.rect[3] - shape.rect[1] == 1.f);   // whole pixels, never thinner than one
    CHECK(ctx, shape.borderWidth == 1.f && shape.colors[0][0] == 1.f && shape.colors[1][0] == 0.f && shape.colors[3][0] == 0.f);
    for (size_t i = 6; i < list.vertices.size(); ++i)
    {
        const UiVertex& v = list.vertices[i];
        CHECK(ctx, v.x == std::floor(v.x) && v.y == std::floor(v.y));   // one texel per pixel
        CHECK(ctx, v.u <= static_cast<float>(atlas.Size()) && v.shape == 1.f);
    }

    // Shadow, outline and one gradient per letter.
    UiElement& e = layout.elements[1];
    e.text.shadowOffset = {2.f, 2.f};
    e.text.outlineWidth = 2.f;
    e.text.fillPerGlyph = true;
    list.Clear();
    solved = SolveUiLayout(layout, {1280u, 720u}, fonts);
    AppendUiLayout(solved, fonts, atlas, list);
    CHECK_EQ(ctx, list.shapes.size(), size_t{1u + 1u + 1u + 3u});
    CHECK_EQ(ctx, list.vertices.size(), size_t{6u + 9u * 6u});

    // Huge text is scaled up instead of filling the atlas.
    e.text.size = 2000.f;
    list.Clear();
    solved = SolveUiLayout(layout, {3840u, 2160u}, fonts);
    AppendUiLayout(solved, fonts, atlas, list);
    CHECK(ctx, !atlas.Overflowed());
}

void TestAtlasOverflow(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    if (!SetupFonts(fonts))
        return;
    text::GlyphAtlas atlas;
    atlas.BeginFrame(fonts.Generation());
    for (uint32_t size = 300u; size < 384u && !atlas.Overflowed(); ++size)
        for (uint32_t c = 'A'; c <= 'Z'; ++c)
            (void)atlas.Get(*fonts.Default(), c, static_cast<float>(size), 0.f);
    CHECK(ctx, atlas.Overflowed());
    CHECK_EQ(ctx, atlas.Size(), text::GlyphAtlas::kMaxSize);
    atlas.BeginFrame(fonts.Generation());
    CHECK(ctx, !atlas.Overflowed());
    CHECK(ctx, atlas.Get(*fonts.Default(), 'A', 300.f, 0.f) != nullptr);
}

ecs::ComponentMetaRegistry MakeRegistry()
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterUiComponents(registry);
    return registry;
}

void TestSceneAndPrefab(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID entity = world.CreateEntity();
    world.Add<NameComponent>(entity, NameComponent{"HUD"});
    world.Add<TransformComponent>(entity);
    const UiLayoutComponent component{"UI/HUD.kui", false, 3};
    world.Add<UiLayoutComponent>(entity, component);

    serialization::SceneSerializer serializer(world);
    serializer.RegisterDefaultHandlers();
    RegisterUiSerializationHandlers(serializer);
    ecs::World loadedWorld(registry);
    serialization::SceneDeserializer deserializer(loadedWorld);
    deserializer.RegisterDefaultHandlers();
    RegisterUiDeserializationHandlers(deserializer);
    CHECK(ctx, deserializer.DeserializeFromJson(serializer.SerializeToJson("Test")).success);
    size_t found = 0u;
    loadedWorld.View<UiLayoutComponent>([&](EntityID, UiLayoutComponent& c) { found += c == component ? 1u : 0u; });
    CHECK_EQ(ctx, found, size_t{1});

    assets::AssetRegistry assetRegistry;
    engine::addons::prefab::PrefabAsset prefab;
    prefab.name = "HUD";
    prefab.records.emplace_back();
    prefab.records[0].uiLayout = component;
    std::string error;
    engine::addons::prefab::PrefabAsset loaded;
    const std::string json = engine::addons::prefab::SerializePrefabToJson(prefab);
    CHECK(ctx, engine::addons::prefab::DeserializePrefabFromJson(json, assetRegistry, loaded, &error));
    ecs::World target(registry);
    const auto instance = engine::addons::prefab::InstantiatePrefab(target, loaded);
    const auto* c = target.Get<UiLayoutComponent>(instance.root);
    CHECK(ctx, c != nullptr && *c == component);
}

void TestUiSystem(test::TestContext& ctx)
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "krom_ui_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "UI", ec);
    const auto write = [&](const char* file, const std::string& content) {
        std::ofstream(root / "UI" / file, std::ios::binary) << content;
    };
    write("A.kui", R"({"elements":[{"name":"a"}]})");
    write("B.kui", R"({"elements":[{"name":"b"}]})");

    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    UiSystem system;
    system.SetAssetRoot(root);
    CHECK(ctx, !system.Update(world, 1280u, 720u).present);

    const EntityID first = world.CreateEntity();
    world.Add<UiLayoutComponent>(first, UiLayoutComponent{"UI/A.kui", true, 5});
    const EntityID second = world.CreateEntity();
    world.Add<UiLayoutComponent>(second, UiLayoutComponent{"UI/B.kui", true, 1});
    const UiFrame& frame = system.Update(world, 1280u, 720u);
    CHECK(ctx, frame.present);
    CHECK_EQ(ctx, frame.layouts.size(), size_t{2});
    CHECK_EQ(ctx, frame.layouts[0]->boxes[0].element->name, std::string("b"));   // lower order first
    CHECK_EQ(ctx, frame.layouts[1]->boxes[0].element->name, std::string("a"));

    uint64_t revision = frame.revision;
    (void)system.Update(world, 1280u, 720u);
    CHECK_EQ(ctx, frame.revision, revision);   // nothing changed: the picture is kept
    (void)system.Update(world, 1920u, 1080u);
    CHECK_NE(ctx, frame.revision, revision);
    revision = frame.revision;

    world.Get<UiLayoutComponent>(second)->visible = false;
    CHECK_EQ(ctx, system.Update(world, 1920u, 1080u).layouts.size(), size_t{1});
    world.Add<ActiveComponent>(first, ActiveComponent{false});
    CHECK_EQ(ctx, system.Update(world, 1920u, 1080u).layouts.size(), size_t{0});
    CHECK(ctx, frame.present && frame.revision != revision);
    world.Get<ActiveComponent>(first)->active = true;

    // A changed file shows up by itself; a broken one keeps the last good layout.
    const auto changeAndWait = [&](const std::string& content) {
        write("A.kui", content);
        std::filesystem::last_write_time(root / "UI" / "A.kui", std::filesystem::file_time_type::clock::now() + std::chrono::seconds(revision % 100 + 2), ec);
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        (void)system.Update(world, 1920u, 1080u);
        ++revision;
    };
    changeAndWait(R"({"elements":[{"name":"changed"}]})");
    CHECK_EQ(ctx, frame.layouts[0]->boxes[0].element->name, std::string("changed"));
    changeAndWait("{");
    CHECK_EQ(ctx, frame.layouts.size(), size_t{1});
    CHECK_EQ(ctx, frame.layouts[0]->boxes[0].element->name, std::string("changed"));
    std::filesystem::remove_all(root, ec);
}

UiRect RectOf(const UiLayout& layout, const std::string& path, const UiEditSpace& space)
{
    const UiSolved solved = SolveUiLayout(layout, space.screen, space.fonts);
    const std::vector<std::string> paths = UiBoxPaths(solved);
    for (size_t i = 0; i < paths.size(); ++i)
        if (paths[i] == path)
            return solved.boxes[i].rect;
    return {-1.f, -1.f, -1.f, -1.f};
}

bool SameRect(const UiRect& a, const UiRect& b)
{
    return Near(a.x, b.x) && Near(a.y, b.y) && Near(a.width, b.width) && Near(a.height, b.height);
}

void TestEditStructure(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    const UiEditSpace space{{}, fonts};
    UiLayout layout;
    CHECK_EQ(ctx, AddUiElement(layout, "", MakeUiElement(UiElementType::Panel)), std::string("Panel"));
    CHECK_EQ(ctx, AddUiElement(layout, "", MakeUiElement(UiElementType::Panel)), std::string("Panel 2"));
    CHECK_EQ(ctx, AddUiElement(layout, "Panel 2", Panel("a/b", UiAnchor::Start, 0.f, 50.f, UiAnchor::Start, 0.f, 50.f)), std::string("Panel 2/a-b"));
    CHECK_EQ(ctx, AddUiElement(layout, "none", MakeUiElement(UiElementType::Panel)), std::string());
    CHECK_EQ(ctx, ResolveUiPath(layout, "a-b"), std::string("Panel 2/a-b"));
    CHECK_EQ(ctx, RenameUiElement(layout, "Panel 2", "Panel"), std::string("Panel 2"));   // taken
    CHECK_EQ(ctx, RenameUiElement(layout, "Panel 2", "Box"), std::string("Box"));
    CHECK_EQ(ctx, DuplicateUiElement(layout, "Box/a-b"), std::string("Box/a-b 2"));
    CHECK_EQ(ctx, ResolveUiPath(layout, "nothing"), std::string());

    // Into another parent without moving on the screen, whatever the size mode.
    UiElement* box = FindUiElement(layout, "Box");
    box->x.offset = 300.f;
    box->y.offset = 200.f;
    box->padding = {10.f, 10.f, 10.f, 10.f};
    for (const UiSizeMode mode : {UiSizeMode::Fixed, UiSizeMode::Percent, UiSizeMode::Stretch})
        for (const UiAnchor anchor : {UiAnchor::Start, UiAnchor::Center, UiAnchor::End})
        {
            UiLayout work = layout;
            UiElement* child = FindUiElement(work, "Box/a-b");
            child->x = {anchor, 7.f, mode, 40.f, 0.f, 0.f, 5.f, 15.f};
            const UiRect before = RectOf(work, "Box/a-b", space);
            CHECK_EQ(ctx, MoveUiElement(work, "Box/a-b", "Panel", -1, &space), std::string("Panel/a-b"));
            CHECK(ctx, SameRect(before, RectOf(work, "Panel/a-b", space)));
        }
    CHECK_EQ(ctx, MoveUiElement(layout, "Box", "Box/a-b", -1, &space), std::string());   // into itself

    CHECK(ctx, OrderUiElement(layout, "Panel", UiOrder::Front));
    CHECK_EQ(ctx, layout.elements.back().name, std::string("Panel"));
    CHECK(ctx, OrderUiElement(layout, "Panel", UiOrder::Backward));
    CHECK_EQ(ctx, layout.elements.front().name, std::string("Panel"));
    CHECK_EQ(ctx, UiTopmostPaths(layout, {"Box/a-b", "Box", "gone"}).size(), size_t{1});
    CHECK(ctx, RemoveUiElement(layout, "Box") && !RemoveUiElement(layout, "Box"));

    layout.elements.assign(3u, MakeUiElement(UiElementType::Text));
    CHECK(ctx, MakeUiNamesUnique(layout) && !MakeUiNamesUnique(layout));
    CHECK_EQ(ctx, layout.elements[2].name, std::string("Text 3"));
}

void TestEditGeometry(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    // Also on a wide screen: the commands work on what is shown.
    for (const UiScreen& screen : {UiScreen{}, UiScreen{3440u, 1440u}})
    {
        const UiEditSpace space{screen, fonts};
        const float width = screen.width == 1920u ? 1920.f : 2580.f;
        UiLayout layout;
        layout.elements.push_back(Panel("a", UiAnchor::Start, 100.f, 100.f, UiAnchor::Start, 10.f, 40.f));
        layout.elements.push_back(Panel("b", UiAnchor::Center, 30.f, 200.f, UiAnchor::Center, 5.f, 60.f));
        layout.elements.push_back(Panel("c", UiAnchor::End, 50.f, 300.f, UiAnchor::End, 20.f, 80.f));

        // Any wanted place is reached, whatever the anchor and size mode.
        for (const UiSizeMode mode : {UiSizeMode::Fixed, UiSizeMode::Percent, UiSizeMode::Stretch, UiSizeMode::Content})
            for (const UiElement& e : layout.elements)
            {
                UiLayout work = layout;
                UiElement* element = FindUiElement(work, e.name);
                element->x.mode = element->y.mode = mode;
                const UiRect wanted{333.f, 222.f, 150.f, 90.f};
                PlaceUiElement(*element, {0.f, 0.f, width, 1080.f}, wanted, true, true);
                CHECK(ctx, SameRect(RectOf(work, e.name, space), wanted));
            }

        UiLayout one = layout;
        CHECK(ctx, AlignUiElements(one, {"a"}, UiAlign::Right, space) && AlignUiElements(one, {"a"}, UiAlign::CenterY, space));
        CHECK(ctx, one.elements[0].x.anchor == UiAnchor::End && one.elements[0].y.anchor == UiAnchor::Center);
        CHECK(ctx, SameRect(RectOf(one, "a", space), {width - 100.f, 520.f, 100.f, 40.f}));

        UiLayout several = layout;
        CHECK(ctx, AlignUiElements(several, {"a", "c", "b"}, UiAlign::Left, space));
        const float line = RectOf(layout, "b", space).x;
        CHECK(ctx, Near(RectOf(several, "a", space).x, line) && Near(RectOf(several, "c", space).x, line));
        CHECK(ctx, several.elements[2].x.anchor == UiAnchor::End);   // anchors stay

        UiLayout spread = layout;
        CHECK(ctx, DistributeUiElements(spread, {"c", "a", "b"}, UiDirection::Horizontal, space));
        const UiRect a = RectOf(spread, "a", space), b = RectOf(spread, "b", space), c = RectOf(spread, "c", space);
        CHECK(ctx, Near(b.x - a.Right(), c.x - b.Right()));
        CHECK(ctx, SameRect(a, RectOf(layout, "a", space)) && SameRect(c, RectOf(layout, "c", space)));
        CHECK(ctx, !DistributeUiElements(spread, {"a", "b"}, UiDirection::Horizontal, space));

        CHECK(ctx, MatchUiSizes(several, {"c", "a"}, UiDirection::Vertical, space));
        CHECK(ctx, Near(RectOf(several, "c", space).height, 40.f) && Near(RectOf(several, "c", space).Bottom(), 1060.f));

        // Another anchor or size mode does not move the element.
        UiAxis axis = layout.elements[0].x;
        SetUiAnchor(axis, UiAnchor::End, 0.f, 1000.f, 100.f, 100.f);
        CHECK(ctx, axis.anchor == UiAnchor::End && Near(axis.offset, 800.f));
        SetUiSizeMode(axis, UiSizeMode::Percent, 1000.f, 100.f);
        CHECK(ctx, Near(axis.size, 10.f));
    }
}

void TestButtonPicture(test::TestContext& ctx)
{
    // The first picture makes untouched colors light, chosen ones stay.
    UiElement button = MakeUiElement(UiElementType::Button);
    button.button.hover.colors.fill({1.f, 0.f, 0.f, 1.f});
    SetUiPicture(button, "UI/A.png");
    CHECK(ctx, button.fill.colors[0].x > 0.8f && button.button.hover.colors[0].y == 0.f);
    button.fill.colors.fill({0.f, 0.f, 0.f, 1.f});
    SetUiPicture(button, "UI/B.png");
    CHECK(ctx, button.fill.colors[0].x == 0.f && button.image.path == "UI/B.png");
    UiElement image = MakeUiElement(UiElementType::Image);
    SetUiPicture(image, "UI/A.png");
    CHECK(ctx, image.fill.colors[0].x == 1.f);

    text::FontLibrary fonts;
    UiLayout layout;
    std::vector<std::string> created;
    std::string error, parseError;
    const auto value = serialization::JsonParser::Parse(
        R"([{"op":"add","type":"button","name":"B","fields":{"image":{"path":"UI/A.png"}}}])", parseError);
    CHECK(ctx, ApplyUiOperations(layout, value, UiEditSpace{{}, fonts}, created, error));
    CHECK(ctx, layout.elements[0].fill.colors[0].x > 0.8f);
}

void TestEditOperations(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    const UiEditSpace space{{}, fonts};
    UiLayout layout;
    std::vector<std::string> created;
    std::string error;
    const auto run = [&](const char* json) {
        std::string parseError;
        const auto value = serialization::JsonParser::Parse(json, parseError);
        return parseError.empty() && ApplyUiOperations(layout, value, space, created, error);
    };
    CHECK(ctx, run(R"([
        {"op":"add","type":"panel","name":"Health","fields":{"x":{"offset":48,"size":460},"y":{"anchor":"bottom","offset":48}}},
        {"op":"add","type":"panel","name":"Bar","parent":"Health","fields":{"x":{"mode":"percent","size":75},"fill":{"mode":"horizontal","colors":["#D7263D","#FF8A3DFF"]}}},
        {"op":"duplicate","element":"Bar","name":"Back"},
        {"op":"order","element":"Back","to":"back"},
        {"op":"align","elements":["Health/Bar"],"to":"bottom"},
        {"op":"layout","limitAspect":true}])"));
    CHECK_EQ(ctx, created.size(), size_t{3});
    CHECK_EQ(ctx, created[2], std::string("Health/Back"));
    CHECK(ctx, layout.limitAspect && layout.elements[0].children[0].name == "Back");
    CHECK(ctx, layout.elements[0].children[1].y.anchor == UiAnchor::End);
    CHECK(ctx, layout.elements[0].children[1].fill.mode == UiFillMode::Horizontal);
    CHECK(ctx, Near(layout.elements[0].y.size, 120.f));   // not mentioned, so the default stays

    // An error undoes everything and says what is wrong.
    const std::string before = WriteUiLayout(layout);
    for (const char* bad : {R"([{"op":"remove","element":"Health"},{"op":"remove","element":"Health"}])",
                            R"([{"op":"set","element":"Bar","fields":{"x":{"anchor":"middle"}}}])",
                            R"([{"op":"set","element":"Bar","fields":{"colour":"#FFFFFF"}}])",
                            R"([{"op":"set","element":"Bar","fields":{"borderColor":"red"}}])",
                            R"([{"op":"rename","element":"Bar","name":"Back"}])",
                            R"([{"op":"add","type":"knob"}])",
                            R"([{"op":"move","element":"Health","parent":"Bar"}])",
                            R"([{"op":"paint"}])"})
    {
        CHECK(ctx, !run(bad));
        CHECK(ctx, !error.empty() && created.empty());
        CHECK_EQ(ctx, WriteUiLayout(layout), before);
    }
}

// An uncompressed TGA of one color.
void WritePicture(const std::filesystem::path& path, uint8_t width, uint8_t height, uint8_t alpha = 255u)
{
    std::filesystem::create_directories(path.parent_path());
    std::string data(18u, '\0');
    data[2] = 2;
    data[12] = static_cast<char>(width);
    data[14] = static_cast<char>(height);
    data[16] = 32;
    data[17] = 8;
    for (int i = 0; i < width * height; ++i)
        data.append({'\0', '\0', '\xff', static_cast<char>(alpha)});   // red
    std::ofstream(path, std::ios::binary) << data;
}

std::filesystem::path TestFolder(const char* name)
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / name;
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "UI", ec);
    return root;
}

void TestPictures(test::TestContext& ctx)
{
    const std::filesystem::path root = TestFolder("krom_ui_pictures");
    WritePicture(root / "UI" / "Frame.tga", 60u, 30u, 128u);
    text::FontLibrary fonts;
    UiImageLibrary images;
    images.SetAssetRoot(root);
    const UiImage* picture = images.Get("UI/Frame.tga");
    CHECK(ctx, picture && picture->width == 60u && picture->height == 30u);
    CHECK(ctx, !images.Get("UI/None.png") && !images.Get(""));
    if (!picture)
        return;
    // Premultiplied, down to one pixel.
    CHECK(ctx, picture->mips[0][0] == 128u && picture->mips[0][1] == 0u && picture->mips[0][3] == 128u);
    CHECK_EQ(ctx, picture->mips.back().size(), size_t{4});

    UiLayout layout;
    UiElement image = Panel("image", UiAnchor::Start, 10.f, 200.f, UiAnchor::Start, 20.f, 200.f);
    image.type = UiElementType::Image;
    image.image.path = "UI/Frame.tga";
    layout.elements.push_back(image);

    // As large as the picture; with its aspect ratio it follows the height.
    UiLayout content = layout;
    content.elements[0].x.mode = content.elements[0].y.mode = UiSizeMode::Content;
    UiRect rect = SolveUiLayout(content, {}, fonts, &images).boxes[0].rect;
    CHECK(ctx, Near(rect.width, 60.f) && Near(rect.height, 30.f));
    content.elements[0].image.keepAspect = true;
    content.elements[0].y.mode = UiSizeMode::Fixed;
    CHECK(ctx, Near(SolveUiLayout(content, {}, fonts, &images).boxes[0].rect.width, 400.f));

    const auto draw = [&](const UiLayout& l) {
        text::GlyphAtlas atlas;
        UiDrawList list;
        AppendUiLayout(SolveUiLayout(l, {}, fonts, &images), fonts, atlas, list, &images);
        return list;
    };
    const auto bounds = [](const UiDrawList& list) {
        UiRect r{1e9f, 1e9f, -1e9f, -1e9f};   // width, height = right, bottom
        for (const UiVertex& v : list.vertices)
            r = {std::min(r.x, v.x), std::min(r.y, v.y), std::max(r.width, v.x), std::max(r.height, v.y)};
        return r;
    };
    UiDrawList list = draw(layout);
    CHECK(ctx, !list.vertices.empty() && list.batches.back().image == picture && list.shapes[0].source == 2.f);

    // Keep aspect: centered in the rectangle.
    layout.elements[0].image.keepAspect = true;
    rect = bounds(draw(layout));
    CHECK(ctx, Near(rect.x, 10.f, 1.5f) && Near(rect.width, 210.f, 1.5f) && Near(rect.y, 70.f, 1.5f) && Near(rect.height, 170.f, 1.5f));

    // 9-slice: the borders keep their thickness.
    layout.elements[0].image.keepAspect = false;
    layout.elements[0].image.slice = {6.f, 3.f, 6.f, 3.f};
    list = draw(layout);
    CHECK_EQ(ctx, list.vertices.size(), size_t{9 * 6});
    CHECK(ctx, std::any_of(list.vertices.begin(), list.vertices.end(), [](const UiVertex& v) { return Near(v.x, 16.f) && Near(v.u, 0.1f, 0.001f); }));
    CHECK(ctx, std::any_of(list.vertices.begin(), list.vertices.end(), [](const UiVertex& v) { return Near(v.y, 217.f) && Near(v.v, 0.9f, 0.001f); }));

    layout.elements[0].image.path = "UI/None.png";
    const auto problems = FindUiProblems(SolveUiLayout(layout, {}, fonts, &images), fonts, &images);
    CHECK(ctx, problems.size() == 1u && problems[0].kind == UiProblemKind::ImageMissing);
    CHECK(ctx, draw(layout).vertices.empty());
}

void TestBars(test::TestContext& ctx)
{
    text::FontLibrary fonts;
    UiLayout layout;
    UiElement bar = Panel("bar", UiAnchor::Start, 100.f, 200.f, UiAnchor::Start, 100.f, 50.f);
    bar.type = UiElementType::Bar;
    bar.bar.value = 0.25f;
    layout.elements.push_back(bar);
    struct Case { UiBarDirection direction; float left, top, right, bottom; };
    for (const Case& c : {Case{UiBarDirection::Right, 100.f, 100.f, 150.f, 150.f}, Case{UiBarDirection::Left, 250.f, 100.f, 300.f, 150.f},
                          Case{UiBarDirection::Up, 100.f, 137.5f, 300.f, 150.f}, Case{UiBarDirection::Down, 100.f, 100.f, 300.f, 112.5f}})
    {
        layout.elements[0].bar.direction = c.direction;
        text::GlyphAtlas atlas;
        UiDrawList list;
        AppendUiLayout(SolveUiLayout(layout, {}, fonts), fonts, atlas, list);
        float left = 1e9f, top = 1e9f, right = 0.f, bottom = 0.f;
        // Two quads: the background and the growing part.
        CHECK_EQ(ctx, list.vertices.size(), size_t{12});
        for (size_t i = 6u; i < list.vertices.size(); ++i)
        {
            const UiVertex& v = list.vertices[i];
            left = std::min(left, v.x); top = std::min(top, v.y);
            right = std::max(right, v.x); bottom = std::max(bottom, v.y);
        }
        CHECK(ctx, Near(left, c.left, 1.5f) && Near(top, c.top, 1.5f) && Near(right, c.right, 1.5f) && Near(bottom, c.bottom, 1.5f));
    }
}

void TestNewElementsInFiles(test::TestContext& ctx)
{
    UiLayout layout;
    layout.cancelEvent = "Back";
    for (const UiElementType type : {UiElementType::Image, UiElementType::Bar, UiElementType::Button})
        layout.elements.push_back(MakeUiElement(type));
    layout.elements[0].image = {"UI/A.png", true, {1.f, 2.f, 3.f, 4.f}};
    layout.elements[1].bar.value = 0.5f;
    layout.elements[1].bar.direction = UiBarDirection::Up;
    layout.elements[1].bar.fill.mode = UiFillMode::Corners;
    layout.elements[2].button.event = "Start";
    layout.elements[2].button.enabled = false;
    layout.elements[2].button.hover.colors[0] = {1.f, 0.f, 0.f, 1.f};
    layout.elements[2].text.text = "Go";
    const std::string json = WriteUiLayout(layout);
    UiLayout read;
    std::string error;
    CHECK(ctx, ParseUiLayout(json, read, error));
    CHECK_EQ(ctx, WriteUiLayout(read), json);
    CHECK_EQ(ctx, read.cancelEvent, std::string("Back"));
    CHECK(ctx, read.elements.size() == 3u && read.elements[0].image.slice == layout.elements[0].image.slice);
    CHECK(ctx, read.elements[2].button.event == "Start" && !read.elements[2].button.enabled && read.elements[2].button.hover.colors[0].y == 0.f);
}

// Buttons A, B, C below each other, D right of B; a panel covers C's right half.
constexpr const char* kMenuFile = R"({"cancelEvent":"Back","elements":[
    {"name":"Title","type":"panel","x":{"offset":0,"size":50},"y":{"offset":0,"size":50}},
    {"name":"List","type":"panel","x":{"offset":100,"size":700},"y":{"offset":100,"size":500},"children":[
        {"name":"A","type":"button","x":{"offset":0,"size":200},"y":{"offset":0,"size":50}},
        {"name":"B","type":"button","x":{"offset":0,"size":200},"y":{"offset":100,"size":50},"button":{"event":"Second"}},
        {"name":"C","type":"button","x":{"offset":0,"size":200},"y":{"offset":200,"size":50}},
        {"name":"D","type":"button","x":{"offset":400,"size":200},"y":{"offset":100,"size":50}}]},
    {"name":"Cover","type":"panel","x":{"offset":210,"size":200},"y":{"offset":300,"size":50}},
    {"name":"Health","type":"bar","x":{"offset":900,"size":200},"y":{"offset":0,"size":50},"bar":{"value":0.5}},
    {"name":"Score","type":"text","x":{"offset":900,"size":200},"y":{"offset":100,"size":50},"text":{"text":"0"}}]})";

class PadInput final : public platform::StandardInput
{
public:
    bool GamepadDown(platform::GamepadButton b) const override { return b == pad; }
    platform::GamepadButton pad = platform::GamepadButton::None;
};

void TestMenuInput(test::TestContext& ctx)
{
    using platform::Key;
    using platform::MouseButton;
    const std::filesystem::path root = TestFolder("krom_ui_menu");
    std::ofstream(root / "UI" / "Menu.kui", std::ios::binary) << kMenuFile;
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID entity = world.CreateEntity();
    world.Add<UiLayoutComponent>(entity, UiLayoutComponent{"UI/Menu.kui", true, 0, true});

    UiSystem system;
    system.SetAssetRoot(root);
    UiMenuControl menu;
    PadInput input;
    std::vector<UiEvent> events;
    // The picture is half as large as the frame and starts at 50,20 in the window.
    const UiMouseArea area{50.f, 20.f, 960.f, 540.f};
    const auto frame = [&](auto&& act) {
        input.BeginFrame();
        act();
        events.clear();
        (void)system.Update(world, 1920u, 1080u);
        menu.Update(system, &input, area, events);
    };
    const auto move = [&](float x, float y) {
        input.OnMouseMoveEvent({static_cast<int32_t>(50.f + x * 0.5f), static_cast<int32_t>(20.f + y * 0.5f), 1, 1});
    };
    const auto mouse = [&](bool pressed) { input.OnMouseButtonEvent({MouseButton::Left, pressed, input.MouseX(), input.MouseY()}); };
    const auto key = [&](Key k) {
        frame([&] { input.OnKeyEvent({k, true, false}); });
        const std::vector<UiEvent> fired = events;
        frame([&] { input.OnKeyEvent({k, false, false}); });
        events = fired;
    };
    const auto stateOf = [&](size_t box) {
        (void)system.Update(world, 1920u, 1080u);
        return system.Frame().layouts[0]->boxes[box].state;
    };

    // Keys: the first one picks the first button, then around the end.
    frame([] {});
    CHECK(ctx, menu.MenuOpen() && menu.Chosen().empty());
    key(Key::Enter);
    CHECK(ctx, events.empty());
    key(Key::Down);
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/A"));
    CHECK(ctx, stateOf(2u) == UiButtonState::Hover && stateOf(3u) == UiButtonState::Normal);
    key(Key::Down);
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/B"));
    key(Key::Right);
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/D"));
    key(Key::Left);
    key(Key::Down);
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/C"));
    key(Key::Down);
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/A"));
    key(Key::Tab);
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/B"));
    key(Key::Enter);
    CHECK(ctx, events.size() == 1u && events[0].name == "Second" && events[0].element == "List/B" && events[0].entity == entity);
    key(Key::Escape);
    CHECK(ctx, events.size() == 1u && events[0].name == "Back" && events[0].element.empty());

    // Gamepad: one step per press.
    frame([&] { input.pad = platform::GamepadButton::DpadUp; });
    frame([] {});
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/A"));
    frame([&] { input.pad = platform::GamepadButton::South; });
    CHECK(ctx, events.size() == 1u && events[0].name == "A");
    frame([&] { input.pad = platform::GamepadButton::None; });

    // Mouse: press and release on the same button.
    frame([&] { move(150.f, 120.f); });
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/A"));
    frame([&] { mouse(true); });
    CHECK(ctx, events.empty() && stateOf(2u) == UiButtonState::Pressed);
    frame([&] { mouse(false); });
    CHECK(ctx, events.size() == 1u && events[0].name == "A" && stateOf(2u) == UiButtonState::Hover);
    frame([&] { mouse(true); });
    frame([&] { move(150.f, 220.f); });
    CHECK(ctx, stateOf(3u) != UiButtonState::Pressed);
    frame([&] { mouse(false); });
    CHECK(ctx, events.empty());
    frame([&] { move(150.f, 320.f); });
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/C"));
    frame([&] { move(250.f, 320.f); });   // covered there
    CHECK(ctx, menu.Chosen().empty());
    frame([&] { move(150.f, 120.f); });
    key(Key::Down);                        // a mouse at rest does not take the choice back
    frame([] {});
    CHECK_EQ(ctx, menu.Chosen(), std::string("List/B"));

    // A disabled button gets nothing and is left out.
    system.Element(world, entity, "B")->button.enabled = false;
    system.Changed(entity);
    frame([&] { move(150.f, 220.f); mouse(true); });
    frame([&] { mouse(false); });
    CHECK(ctx, events.empty() && menu.Chosen().empty() && stateOf(3u) == UiButtonState::Disabled);

    // Commands of tools do the same.
    std::string error;
    CHECK(ctx, !menu.Run(system, {UiMenuCommand::Kind::Click, "B"}, error) && !error.empty());
    CHECK(ctx, !menu.Run(system, {UiMenuCommand::Kind::Click, "Title"}, error));
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Click, "D"}, error));
    frame([] {});
    CHECK(ctx, events.size() == 1u && events[0].name == "D");

    // The game sees nothing while the menu is open, and a held key only after its release.
    frame([&] { input.OnKeyEvent({Key::W, true, false}); move(10.f, 10.f); mouse(true); });
    CHECK(ctx, !menu.GameInput()->KeyDown(Key::W) && !menu.GameInput()->KeyHit(Key::W) && menu.GameInput()->MouseDeltaX() == 0);
    world.Get<UiLayoutComponent>(entity)->visible = false;
    frame([] {});
    CHECK(ctx, !menu.MenuOpen() && !menu.GameInput()->KeyDown(Key::W));
    frame([&] { input.OnKeyEvent({Key::S, true, false}); });
    CHECK(ctx, !menu.GameInput()->KeyDown(Key::W) && menu.GameInput()->KeyHit(Key::S));
    // The release itself belongs to the press in the menu as well.
    frame([&] { input.OnKeyEvent({Key::W, false, false}); input.OnKeyEvent({Key::S, false, false}); mouse(false); });
    CHECK(ctx, !menu.GameInput()->KeyReleased(Key::W) && !menu.GameInput()->MouseButtonReleased(MouseButton::Left));
    CHECK(ctx, menu.GameInput()->KeyReleased(Key::S));
    frame([&] { input.OnKeyEvent({Key::W, true, false}); });
    CHECK(ctx, menu.GameInput()->KeyDown(Key::W) && menu.GameInput()->KeyHit(Key::W));
    frame([&] { input.OnKeyEvent({Key::W, false, false}); });
    CHECK(ctx, menu.GameInput()->KeyReleased(Key::W));
    CHECK(ctx, !menu.Run(system, {UiMenuCommand::Kind::Next}, error));
}

void TestScriptValues(test::TestContext& ctx)
{
    const std::filesystem::path root = TestFolder("krom_ui_script");
    std::ofstream(root / "UI" / "Menu.kui", std::ios::binary) << kMenuFile;

    struct Seen { std::vector<std::string> events; int starts = 0; bool keyW = false; } seen;
    class MenuScript final : public script::ComponentScript
    {
    public:
        MenuScript(test::TestContext& test, Seen& log) : m_test(test), m_log(log) {}
        void OnStart(script::IScriptContext& ctx) override
        {
            // Also while the layout is hidden, and readable at once.
            ++m_log.starts;
            CHECK(m_test, ctx.GetUiText("Score") == "0" && ctx.SetUiText("Score", "12") && ctx.GetUiText("Score") == "12");
            CHECK(m_test, ctx.GetUiValue("Health") == 0.5f && ctx.SetUiValue("Health", 7.f) && ctx.GetUiValue("Health") == 1.f);
            CHECK(m_test, ctx.SetUiVisible("Title", false) && !ctx.GetUiVisible("Title"));
            CHECK(m_test, ctx.SetUiOpacity("Title", 0.5f) && ctx.GetUiOpacity("Title") == 0.5f);
            CHECK(m_test, ctx.SetUiEnabled("List/C", false) && !ctx.GetUiEnabled("C") && ctx.GetUiEnabled("A"));
            CHECK(m_test, ctx.SetUiOffset("Title", {3.f, 4.f}) && ctx.GetUiOffset("Title").y == 4.f);
            CHECK(m_test, ctx.SetUiSize("Title", {30.f, 40.f}) && ctx.GetUiSize("Title").x == 30.f);
            CHECK(m_test, ctx.SetUiColor("Health", {1.f, 0.f, 0.f, 1.f}) && ctx.GetUiColor("Health").y == 0.f);
            CHECK(m_test, ctx.SetUiImage("A", "UI/X.png") && ctx.GetUiImage("A") == "UI/X.png");
            CHECK(m_test, !ctx.SetUiText("Nothing", "x") && !ctx.SetUiValue("Score", 1.f) && !ctx.SetUiText("Health", "x"));
            CHECK(m_test, !ctx.IsUiShown() && ctx.ShowUi() && ctx.IsUiShown());
            ctx.SetTimeScale(0.f);   // menus work while time stands still
        }
        void OnUpdate(script::IScriptContext& ctx) override { m_log.keyW = ctx.KeyDown(platform::Key::W); }
        void OnEvent(script::IScriptContext& ctx, const script::ScriptEvent& event) override
        {
            m_log.events.push_back(event.name + "|" + event.text);
            if (event.name == "Back")
            {
                ctx.ShowUi(false);
                ctx.QuitGame();
            }
        }

    private:
        test::TestContext& m_test;
        Seen& m_log;
    };

    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::RegisterComponent<script::ScriptList>(registry, "ScriptList");
    ecs::World world(registry);
    const EntityID entity = world.CreateEntity();
    world.Add<UiLayoutComponent>(entity, UiLayoutComponent{"UI/Menu.kui", false, 0, true});
    world.Add<script::ScriptList>(entity).Add("MenuScript", std::make_unique<MenuScript>(ctx, seen), entity);
    const EntityID other = world.CreateEntity();   // the same file, values of its own
    world.Add<UiLayoutComponent>(other, UiLayoutComponent{"UI/Menu.kui", true, -1});

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    game.SetAssetRoot(root);
    game.Text().SetViewport(1920u, 1080u);
    TransformSystem transforms;
    BoundsSystem bounds;
    gameplay::GameFrameSteps steps{};
    steps.transforms = &transforms;
    steps.bounds = &bounds;
    platform::StandardInput input;
    int quits = 0;
    gameplay::GameSimulationHooks hooks;
    hooks.quit = [&] { ++quits; };
    const auto frame = [&](platform::Key key = platform::Key::Unknown, bool pressed = true) {
        input.BeginFrame();
        if (key != platform::Key::Unknown)
            input.OnKeyEvent({key, pressed, false});
        (void)game.RunFrame(world, 0.016f, &input, hooks, steps);
    };
    frame();
    CHECK_EQ(ctx, seen.starts, 1);
    CHECK_EQ(ctx, game.Ui().Element(world, other, "Score")->text.text, std::string("0"));
    frame(platform::Key::Tab);
    frame(platform::Key::W);
    CHECK(ctx, !seen.keyW);
    frame(platform::Key::Enter);
    CHECK(ctx, seen.events.size() == 1u && seen.events[0] == "A|List/A");
    frame(platform::Key::Escape);
    CHECK(ctx, seen.events.size() == 2u && seen.events[1] == "Back|");
    frame();
    CHECK_EQ(ctx, quits, 1);
    CHECK(ctx, !game.Menu().MenuOpen() && !seen.keyW);
    frame(platform::Key::W, false);
    frame(platform::Key::W);
    CHECK(ctx, seen.keyW);

    // Stop and a change of the scene bring the values of the file back.
    CHECK_EQ(ctx, game.Ui().Element(world, entity, "Score")->text.text, std::string("12"));
    game.ResetForSceneChange();
    CHECK_EQ(ctx, game.Ui().Element(world, entity, "Score")->text.text, std::string("0"));
}

// hud.kui, main_menu.kui and pause_menu.kui with their scripts, as a user sets them up.
void TestExamples(test::TestContext& ctx)
{
    const std::filesystem::path root = TestFolder("krom_ui_examples");
    for (const char* name : {"hud.kui", "main_menu.kui", "pause_menu.kui", "name_entry.kui"})
    {
        std::filesystem::copy_file(std::filesystem::path(KROM_EXAMPLES_DIR) / name, root / "UI" / name,
                                   std::filesystem::copy_options::overwrite_existing);
        std::ifstream in(root / "UI" / name, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        UiLayout layout;
        std::string error;
        CHECK(ctx, ParseUiLayout(text, layout, error));
    }

    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::RegisterComponent<script::ScriptList>(registry, "ScriptList");
    ecs::World world(registry);
    const EntityID hud = world.CreateEntity();
    world.Add<UiLayoutComponent>(hud, UiLayoutComponent{"UI/hud.kui", true, 0});
    world.Add<script::ScriptList>(hud).Add("HudExample", std::make_unique<HudExample>(), hud);
    const EntityID pause = world.CreateEntity();
    world.Add<UiLayoutComponent>(pause, UiLayoutComponent{"UI/pause_menu.kui", false, 10, true});
    auto menu = std::make_unique<GameMenu>();
    menu->gameScene = "Scenes/Level.kscene";
    GameMenu& menuScript = *menu;
    world.Add<script::ScriptList>(pause).Add("GameMenu", std::move(menu), pause);

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    game.SetAssetRoot(root);
    game.Text().SetViewport(1920u, 1080u);
    TransformSystem transforms;
    BoundsSystem bounds;
    gameplay::GameFrameSteps steps{};
    steps.transforms = &transforms;
    steps.bounds = &bounds;
    platform::StandardInput input;
    int quits = 0;
    std::string loaded;
    gameplay::GameSimulationHooks hooks;
    hooks.quit = [&] { ++quits; };
    hooks.loadScene = [&](const script::SceneLoadRequest& request) { loaded = request.path; };
    const auto tap = [&](platform::Key key) {
        for (const bool down : {true, false})
        {
            input.BeginFrame();
            input.OnKeyEvent({key, down, false});
            (void)game.RunFrame(world, 0.016f, &input, hooks, steps);
        }
        input.BeginFrame();
        (void)game.RunFrame(world, 0.016f, &input, hooks, steps);
    };
    using platform::Key;
    const auto hudElement = [&](const char* name) { return game.Ui().Element(world, hud, name); };
    tap(Key::H);
    tap(Key::J);
    CHECK(ctx, std::abs(hudElement("HealthBar")->bar.value - 0.65f) < 1e-4f);
    CHECK_EQ(ctx, hudElement("HealthValue")->text.text, std::string("65"));
    CHECK_EQ(ctx, hudElement("ScoreText")->text.text, std::string("1"));

    // Escape opens and closes the pause menu; the HUD script gets no keys meanwhile.
    CHECK(ctx, !game.Menu().MenuOpen());
    tap(Key::Escape);
    CHECK(ctx, game.Menu().MenuOpen() && game.Clock().timeScale == 0.f);
    tap(Key::J);
    CHECK_EQ(ctx, hudElement("ScoreText")->text.text, std::string("1"));
    tap(Key::Escape);
    CHECK(ctx, !game.Menu().MenuOpen() && game.Clock().timeScale == 1.f);

    const auto click = [&](const char* button) {
        std::string error;
        const bool done = game.Menu().Run(game.Ui(), {UiMenuCommand::Kind::Click, button}, error);
        input.BeginFrame();
        (void)game.RunFrame(world, 0.016f, &input, hooks, steps);
        return done;
    };
    tap(Key::Escape);
    CHECK(ctx, !click("Main Menu"));   // no scene set
    CHECK(ctx, click("Continue") && game.Clock().timeScale == 1.f);
    tap(Key::Escape);
    CHECK(ctx, click("Restart") && loaded == "Scenes/Level.kscene" && game.Clock().timeScale == 1.f);
    CHECK(ctx, click("Quit") && quits == 1);

    // The main menu is open from the start.
    menuScript.pauseMenu = false;
    loaded.clear();
    world.Get<UiLayoutComponent>(pause)->layoutPath = "UI/main_menu.kui";
    world.Get<UiLayoutComponent>(pause)->visible = true;
    tap(Key::Escape);
    CHECK(ctx, game.Menu().MenuOpen());
    CHECK(ctx, click("Start") && loaded == "Scenes/Level.kscene");

    // The name entry: the field is chosen at once, OK only works with a name.
    world.Get<UiLayoutComponent>(pause)->visible = false;
    const EntityID names = world.CreateEntity();
    world.Add<UiLayoutComponent>(names, UiLayoutComponent{"UI/name_entry.kui", false, 20, true});
    auto entry = std::make_unique<NameEntry>();
    NameEntry& entryScript = *entry;
    world.Add<script::ScriptList>(names).Add("NameEntry", std::move(entry), names);
    tap(Key::Unknown);
    CHECK(ctx, game.Menu().MenuOpen() && game.Menu().Chosen() == "Dialog/Name");
    CHECK(ctx, !game.Ui().Element(world, names, "OK")->button.enabled);
    tap(Key::Enter);
    CHECK(ctx, entryScript.playerName.empty() && game.Menu().MenuOpen());
    std::string error;
    CHECK(ctx, game.Menu().Run(game.Ui(), {UiMenuCommand::Kind::Type, {}, 0, 0, "J\xC3\xBCrgen"}, error));
    tap(Key::Unknown);
    CHECK(ctx, game.Ui().Element(world, names, "OK")->button.enabled);
    CHECK(ctx, click("OK") && entryScript.playerName == "J\xC3\xBCrgen" && !world.Get<UiLayoutComponent>(names)->visible);
}


// Name (at most 8 characters), Age (numbers only), Pin (password) and a button, below each other.
constexpr const char* kFieldFile = R"({"cancelEvent":"Back","elements":[
    {"name":"Name","type":"textField","x":{"offset":100,"size":300},"y":{"offset":100,"size":60},
     "padding":{"left":10,"top":0,"right":10,"bottom":0},"text":{"text":"","size":40,"alignY":"center"},
     "textField":{"placeholder":"Your name","maxLength":8}},
    {"name":"Age","type":"textField","x":{"offset":100,"size":300},"y":{"offset":200,"size":60},
     "button":{"event":"AgeDone"},"textField":{"numbersOnly":true}},
    {"name":"Pin","type":"textField","x":{"offset":100,"size":300},"y":{"offset":300,"size":60},"textField":{"password":true}},
    {"name":"OK","type":"button","x":{"offset":100,"size":300},"y":{"offset":400,"size":60}}]})";

// Keys, characters and a clipboard of its own.
class TypingInput final : public platform::StandardInput
{
public:
    std::string ClipboardText() const override { return clipboard; }
    void SetClipboardText(std::string_view utf8) const override { clipboard = utf8; }
    void Type(std::u32string_view characters)
    {
        for (const char32_t c : characters)
            OnCharacter(static_cast<uint32_t>(c));
    }
    mutable std::string clipboard;
};

void TestTextInputPlatform(test::TestContext& ctx)
{
    using platform::Key;
    platform::StandardInput input;
    input.BeginFrame();
    // Umlauts, a character beyond the BMP; control characters (Backspace, Enter, Escape) are left out.
    for (const uint32_t c : {uint32_t{'J'}, 0xF6u, uint32_t{'r'}, uint32_t{'g'}, 0x1F600u, 0x08u, 0x0Du, 0x1Bu, 0x7Fu})
        input.OnCharacter(c);
    CHECK_EQ(ctx, std::string(input.TypedText()), std::string("J\xC3\xB6rg\xF0\x9F\x98\x80"));
    // Held keys repeat: every press counts, KeyHit only the first.
    input.OnKeyEvent({Key::Backspace, true, false});
    input.OnKeyEvent({Key::Backspace, true, true});
    input.OnKeyEvent({Key::Backspace, true, true});
    CHECK(ctx, input.KeyPresses(Key::Backspace) == 3u && input.KeyHit(Key::Backspace) && input.KeyPresses(Key::Delete) == 0u);
    input.BeginFrame();
    CHECK(ctx, input.TypedText().empty() && input.KeyPresses(Key::Backspace) == 0u && input.KeyDown(Key::Backspace));
    platform::NullInput none;
    CHECK(ctx, none.TypedText().empty() && none.ClipboardText().empty());
}

void TestTextFieldFile(test::TestContext& ctx)
{
    UiLayout layout;
    layout.elements.push_back(MakeUiElement(UiElementType::TextField));
    UiTextFieldStyle& style = layout.elements[0].textField;
    style.placeholder = "Search";
    style.maxLength = 12u;
    style.password = true;
    style.numbersOnly = true;
    style.caretColor = {1.f, 0.f, 0.f, 1.f};
    layout.elements[0].button.event = "Find";
    const std::string json = WriteUiLayout(layout);
    UiLayout read;
    std::string error;
    CHECK(ctx, ParseUiLayout(json, read, error));
    CHECK_EQ(ctx, WriteUiLayout(read), json);
    const UiElement& e = read.elements[0];
    CHECK(ctx, e.type == UiElementType::TextField && e.textField.placeholder == "Search" && e.textField.maxLength == 12u &&
               e.textField.password && e.textField.numbersOnly && e.textField.caretColor.y == 0.f && e.button.event == "Find");
    // Tools write the same keys, and only known ones.
    UiElement changed = MakeUiElement(UiElementType::TextField);
    CHECK(ctx, ApplyUiFields(serialization::JsonParser::Parse(R"({"textField":{"maxLength":3,"placeholder":"x"}})", error), changed, error));
    CHECK(ctx, changed.textField.maxLength == 3u && changed.textField.placeholder == "x");
    CHECK(ctx, !ApplyUiFields(serialization::JsonParser::Parse(R"({"textField":{"multiline":true}})", error), changed, error));

    // What a field shows and takes.
    UiElement field = MakeUiElement(UiElementType::TextField);
    field.text.text = "a\nb";
    CHECK_EQ(ctx, UiShownFieldText(field), std::string("a b"));
    field.textField.password = true;
    field.text.text = "\xC3\xA4x";
    CHECK_EQ(ctx, UiShownFieldText(field), std::string("\xE2\x80\xA2\xE2\x80\xA2"));
    field.textField = {};
    field.textField.numbersOnly = true;
    CHECK_EQ(ctx, FilterUiFieldText(field, "", 0u, "-1a2,5.3-"), std::string("-12.53"));
    CHECK_EQ(ctx, FilterUiFieldText(field, "7", 1u, "-4"), std::string("4"));   // a minus only at the start
    field.textField = {};
    field.textField.maxLength = 4u;
    CHECK_EQ(ctx, FilterUiFieldText(field, "ab", 2u, "\xC3\xB6\xC3\xBC\xC3\xA4"), std::string("\xC3\xB6\xC3\xBC"));
    CHECK_EQ(ctx, FilterUiFieldText(field, "", 0u, "a\tb\x01"), std::string("a b"));
}

void TestTextFieldInput(test::TestContext& ctx)
{
    using platform::Key;
    using platform::MouseButton;
    const std::filesystem::path root = TestFolder("krom_ui_fields");
    std::ofstream(root / "UI" / "Fields.kui", std::ios::binary) << kFieldFile;
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::World world(registry);
    const EntityID entity = world.CreateEntity();
    world.Add<UiLayoutComponent>(entity, UiLayoutComponent{"UI/Fields.kui", true, 0, true});

    UiSystem system;
    system.SetAssetRoot(root);
    system.SetDefaultFonts(text::DefaultFontCandidates({}, {}));
    const bool fonts = system.Fonts().Default() != nullptr;
    UiMenuControl menu;
    TypingInput input;
    std::vector<UiEvent> events;
    const UiMouseArea area{0.f, 0.f, 1920.f, 1080.f};
    const auto frame = [&](auto&& act) {
        input.BeginFrame();
        act();
        events.clear();
        (void)system.Update(world, 1920u, 1080u);
        menu.Update(system, &input, area, events);
    };
    const auto key = [&](Key k, std::initializer_list<Key> held = {}) {
        frame([&] {
            for (const Key h : held) input.OnKeyEvent({h, true, false});
            input.OnKeyEvent({k, true, false});
        });
        const std::vector<UiEvent> fired = events;
        frame([&] {
            input.OnKeyEvent({k, false, false});
            for (const Key h : held) input.OnKeyEvent({h, false, false});
        });
        events = fired;
    };
    const auto type = [&](std::u32string_view characters) { frame([&] { input.Type(characters); }); };
    const auto content = [&](const char* name) { return system.Element(world, entity, name)->text.text; };
    const auto cursor = [&] { return menu.FieldCursor(); };

    // Tab chooses the name field; characters go in, the game gets neither keys nor text.
    frame([] {});
    key(Key::Tab);
    CHECK_EQ(ctx, menu.Chosen(), std::string("Name"));
    frame([&] { input.OnKeyEvent({Key::W, true, false}); input.Type(U"J\u00F6rg"); });
    CHECK_EQ(ctx, content("Name"), std::string("J\xC3\xB6rg"));
    CHECK(ctx, !menu.GameInput()->KeyDown(Key::W) && menu.GameInput()->TypedText().empty());
    frame([&] { input.OnKeyEvent({Key::W, false, false}); });
    CHECK(ctx, cursor().caret == 4u && cursor().anchor == 4u);

    // Left and right move the caret and do not leave the field.
    key(Key::Left);
    key(Key::Left);
    CHECK(ctx, menu.Chosen() == "Name" && cursor().caret == 2u);
    key(Key::Backspace);
    CHECK(ctx, content("Name") == "Jrg" && cursor().caret == 1u);
    key(Key::Delete);
    CHECK(ctx, content("Name") == "Jg" && cursor().caret == 1u);
    // Held Backspace keeps deleting.
    key(Key::End);
    frame([&] {
        input.OnKeyEvent({Key::Backspace, true, false});
        input.OnKeyEvent({Key::Backspace, true, true});
    });
    frame([&] { input.OnKeyEvent({Key::Backspace, false, false}); });
    CHECK(ctx, content("Name").empty() && cursor().caret == 0u);

    // Selection: Shift with Home, typing replaces it; Ctrl+A, copy, cut and paste.
    type(U"Anna Maria");
    CHECK_EQ(ctx, content("Name"), std::string("Anna Mar"));   // at most 8 characters
    key(Key::Home, {Key::LeftShift});
    CHECK(ctx, cursor().caret == 0u && cursor().anchor == 8u);
    key(Key::Right);
    CHECK(ctx, cursor().caret == 8u && cursor().anchor == 8u);   // the selection collapses to its end
    key(Key::Left, {Key::LeftShift});
    key(Key::Left, {Key::LeftShift});
    key(Key::Left, {Key::LeftShift});
    key(Key::C, {Key::LeftCtrl});
    CHECK_EQ(ctx, input.clipboard, std::string("Mar"));
    type(U"Lu");
    CHECK_EQ(ctx, content("Name"), std::string("Anna Lu"));
    key(Key::A, {Key::LeftCtrl});
    key(Key::X, {Key::LeftCtrl});
    CHECK(ctx, content("Name").empty() && input.clipboard == "Anna Lu");
    key(Key::V, {Key::LeftCtrl});
    key(Key::V, {Key::LeftCtrl});
    CHECK_EQ(ctx, content("Name"), std::string("Anna LuA"));
    // Ctrl+Alt is AltGr: it types and is no shortcut.
    key(Key::A, {Key::LeftCtrl});
    frame([&] {
        input.OnKeyEvent({Key::LeftCtrl, true, false});
        input.OnKeyEvent({Key::LeftAlt, true, false});
        input.OnKeyEvent({Key::Q, true, false});
        input.Type(U"@");
    });
    frame([&] {
        input.OnKeyEvent({Key::Q, false, false});
        input.OnKeyEvent({Key::LeftAlt, false, false});
        input.OnKeyEvent({Key::LeftCtrl, false, false});
    });
    CHECK_EQ(ctx, content("Name"), std::string("@"));

    // Enter sends the event of the field; Down moves on, the next field starts at its end.
    key(Key::Enter);
    CHECK(ctx, events.size() == 1u && events[0].name == "Name" && events[0].element == "Name");
    key(Key::Down);
    CHECK_EQ(ctx, menu.Chosen(), std::string("Age"));
    type(U"-1a2,5.3");
    CHECK_EQ(ctx, content("Age"), std::string("-12.53"));
    key(Key::Enter);
    CHECK(ctx, events.size() == 1u && events[0].name == "AgeDone");

    // A password shows dots and is not copied.
    key(Key::Down);
    type(U"geheim");
    input.clipboard = "old";
    key(Key::A, {Key::LeftCtrl});
    key(Key::C, {Key::LeftCtrl});
    CHECK(ctx, content("Pin") == "geheim" && input.clipboard == "old");
    std::string dots;
    for (int i = 0; i < 6; ++i)
        dots += "\xE2\x80\xA2";
    CHECK_EQ(ctx, UiShownFieldText(*system.Element(world, entity, "Pin")), dots);

    // A disabled field takes nothing and is skipped.
    system.Element(world, entity, "Age")->button.enabled = false;
    system.Changed(entity);
    key(Key::Up);
    CHECK_EQ(ctx, menu.Chosen(), std::string("Name"));

    // Tools: type and keys into the chosen field.
    std::string error;
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Point, "Name"}, error));
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Key, {}, 0, 0, "home"}, error));
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Type, {}, 0, 0, "x"}, error));
    CHECK_EQ(ctx, content("Name"), std::string("x@"));
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Key, {}, 0, 0, "end", true}, error) && cursor().anchor == 1u && cursor().caret == 2u);
    // Typing nothing only reads the state: the selection stays.
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Type, {}, 0, 0, ""}, error) && cursor().anchor == 1u && cursor().caret == 2u);
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Key, {}, 0, 0, "backspace"}, error));
    CHECK_EQ(ctx, content("Name"), std::string("x"));
    CHECK(ctx, !menu.Run(system, {UiMenuCommand::Kind::Key, {}, 0, 0, "tab"}, error) && !error.empty());
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Click, "OK"}, error));   // a button fires
    CHECK(ctx, !menu.Run(system, {UiMenuCommand::Kind::Type, {}, 0, 0, "y"}, error));   // no field chosen
    CHECK(ctx, menu.Run(system, {UiMenuCommand::Kind::Click, "Name"}, error));    // a field is only chosen
    frame([] {});
    CHECK(ctx, events.size() == 1u && events[0].name == "OK");

    // The caret is drawn in the chosen field, blinking; other fields have none.
    (void)system.Update(world, 1920u, 1080u);
    const UiSolved& solved = *system.Frame().layouts[0];
    CHECK(ctx, solved.boxes[0].caretShown && !solved.boxes[2].caretShown && solved.boxes[0].state == UiButtonState::Hover);
    CHECK(ctx, !solved.boxes[0].placeholder && solved.boxes[2].text.lines.size() == 1u);

    // The mouse only moving away does not take the field; a click elsewhere does.
    frame([&] { input.OnMouseMoveEvent({1500, 900, 1, 1}); });
    CHECK_EQ(ctx, menu.Chosen(), std::string("Name"));
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, true, 1500, 900}); });
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, false, 1500, 900}); });
    CHECK(ctx, menu.Chosen().empty());

    if (!fonts)
        return;
    // Long text scrolls so the caret stays inside; the drawn glyphs stay inside the field.
    system.Element(world, entity, "Name")->textField.maxLength = 0u;
    system.Changed(entity);
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, true, 150, 130}); });
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, false, 150, 130}); });
    CHECK_EQ(ctx, menu.Chosen(), std::string("Name"));
    key(Key::End);
    type(U"a long name that does not fit");
    frame([] {});
    const UiSolved& scrolled = *system.Frame().layouts[0];
    const UiBox& field = scrolled.boxes[0];
    CHECK(ctx, field.textShift < 0.f && field.caretX <= field.rect.Right() - 10.f && field.caretX >= field.rect.x + 10.f);
    text::GlyphAtlas atlas;
    UiDrawList list;
    AppendUiLayout(scrolled, system.Fonts(), atlas, list);
    bool inside = true;
    for (const UiVertex& v : list.vertices)
        if (list.shapes[static_cast<size_t>(v.shape)].source == 1.f && v.y > 100.f && v.y < 160.f)   // glyphs of the name field
            inside &= v.x >= 110.f - 0.01f && v.x <= 390.f + 0.01f;
    CHECK(ctx, inside);
    // A click puts the caret near the click: at the start of the field it is near the
    // first visible characters, not at the end.
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, true, 112, 130}); });
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, false, 112, 130}); });
    const size_t length = content("Name").size();   // ASCII only
    CHECK(ctx, cursor().caret > 0u && cursor().caret < length && cursor().caret == cursor().anchor);
    // Dragging selects.
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, true, 120, 130}); });
    frame([&] { input.OnMouseMoveEvent({300, 130, 180, 0}); });
    frame([&] { input.OnMouseButtonEvent({MouseButton::Left, false, 300, 130}); });
    CHECK(ctx, cursor().caret > cursor().anchor);
    (void)system.Update(world, 1920u, 1080u);
    CHECK(ctx, system.Frame().layouts[0]->boxes[0].selectionEnd > system.Frame().layouts[0]->boxes[0].selectionStart);
    // Empty, the placeholder shows.
    key(Key::A, {Key::LeftCtrl});
    key(Key::Delete);
    (void)system.Update(world, 1920u, 1080u);
    CHECK(ctx, content("Name").empty() && system.Frame().layouts[0]->boxes[0].placeholder);
}

// As the plan's acceptance: a name with umlauts, the figure does not walk, Enter hands
// the name to a script, which chose the field with FocusUi.
void TestTextFieldScript(test::TestContext& ctx)
{
    const std::filesystem::path root = TestFolder("krom_ui_field_script");
    std::ofstream(root / "UI" / "Fields.kui", std::ios::binary) << kFieldFile;
    struct Seen { std::string name; bool walked = false; bool focus = false; } seen;
    class NameScript final : public script::ComponentScript
    {
    public:
        explicit NameScript(Seen& log) : m_log(log) {}
        void OnStart(script::IScriptContext& ctx) override
        {
            m_log.focus = ctx.FocusUi("Name") && !ctx.FocusUi("Nothing") && ctx.ShowUi();
            ctx.SetUiEnabled("Age", false);
        }
        void OnUpdate(script::IScriptContext& ctx) override { m_log.walked |= ctx.KeyDown(platform::Key::W); }
        void OnEvent(script::IScriptContext& ctx, const script::ScriptEvent& event) override
        {
            if (event.name == "Name")
                m_log.name = ctx.GetUiText("Name");
        }

    private:
        Seen& m_log;
    };
    ecs::ComponentMetaRegistry registry = MakeRegistry();
    ecs::RegisterComponent<script::ScriptList>(registry, "ScriptList");
    ecs::World world(registry);
    const EntityID entity = world.CreateEntity();
    world.Add<UiLayoutComponent>(entity, UiLayoutComponent{"UI/Fields.kui", false, 0, true});
    world.Add<script::ScriptList>(entity).Add("NameScript", std::make_unique<NameScript>(seen), entity);

    gameplay::GameSimulation game;
    game.SetAudioDevice(false);
    game.SetAssetRoot(root);
    game.Text().SetViewport(1920u, 1080u);
    TransformSystem transforms;
    BoundsSystem bounds;
    gameplay::GameFrameSteps steps{};
    steps.transforms = &transforms;
    steps.bounds = &bounds;
    TypingInput input;
    gameplay::GameSimulationHooks hooks;
    const auto frame = [&](auto&& act) {
        input.BeginFrame();
        act();
        (void)game.RunFrame(world, 0.016f, &input, hooks, steps);
    };
    frame([] {});
    frame([] {});
    CHECK(ctx, seen.focus && game.Menu().MenuOpen() && game.Menu().Chosen() == "Name");
    frame([&] { input.OnKeyEvent({platform::Key::W, true, false}); input.Type(U"W\u00FCrz\u00DF\u00E9"); });
    frame([&] { input.OnKeyEvent({platform::Key::W, false, false}); input.OnKeyEvent({platform::Key::Enter, true, false}); });
    frame([&] { input.OnKeyEvent({platform::Key::Enter, false, false}); });
    CHECK_EQ(ctx, seen.name, std::string("W\xC3\xBCrz\xC3\x9F\xC3\xA9"));
    CHECK(ctx, !seen.walked);
}

} // namespace

int RunUiTests()
{
    test::TestSuite suite("Game UI");
    suite
        .Add("Canvas and anchors at five resolutions", TestCanvasAndAnchors)
        .Add("Fixed, percent, stretch and content sizes", TestSizes)
        .Add("Text: wrap, ellipsis, shrink, problems", TestText)
        .Add("File format", TestFileFormat)
        .Add("Draw list", TestDrawList)
        .Add("Glyph atlas overflow", TestAtlasOverflow)
        .Add("Component in scenes and prefabs", TestSceneAndPrefab)
        .Add("Layouts of a running scene", TestUiSystem)
        .Add("Pictures: size, aspect ratio, 9-slice", TestPictures)
        .Add("Bars in four directions", TestBars)
        .Add("File format: image, bar, button", TestNewElementsInFiles)
        .Add("Menu: mouse, keys, gamepad, game input", TestMenuInput)
        .Add("Scripts read and write values", TestScriptValues)
        .Add("Example HUD and menus with their scripts", TestExamples)
        .Add("Text input of the platform", TestTextInputPlatform)
        .Add("Text field: file format, shown text, filters", TestTextFieldFile)
        .Add("Text field: typing, caret, selection, clipboard, scrolling", TestTextFieldInput)
        .Add("Text field: FocusUi and a name for a script", TestTextFieldScript)
        .Add("Editing: names, order, parents", TestEditStructure)
        .Add("Editing: place, align, distribute", TestEditGeometry)
        .Add("Editing: pictures on buttons", TestButtonPicture)
        .Add("Editing: operations in JSON", TestEditOperations);
    return suite.Run();
}
