// =============================================================================
// KROM Engine - tests/test_ui.cpp
// Game UI: canvas and anchors at several resolutions, sizes, text layout, file
// format, draw list, components in scenes and prefabs, layouts of a running scene.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/prefab/Prefab.hpp"
#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiDrawList.hpp"
#include "addons/ui/UiEdit.hpp"
#include "addons/ui/UiLayout.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include "addons/ui/UiSerialization.hpp"
#include "addons/ui/UiSystem.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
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
                            R"([{"op":"add","type":"button"}])",
                            R"([{"op":"move","element":"Health","parent":"Bar"}])",
                            R"([{"op":"paint"}])"})
    {
        CHECK(ctx, !run(bad));
        CHECK(ctx, !error.empty() && created.empty());
        CHECK_EQ(ctx, WriteUiLayout(layout), before);
    }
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
        .Add("Editing: names, order, parents", TestEditStructure)
        .Add("Editing: place, align, distribute", TestEditGeometry)
        .Add("Editing: operations in JSON", TestEditOperations);
    return suite.Run();
}
