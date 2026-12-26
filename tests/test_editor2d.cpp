// =============================================================================
// KROM Engine - tests/test_editor2d.cpp
// 2D part of the editor (addons/editor2d): creating 2D cameras and sprites,
// undo and play, the camera standing in front of the sprite plane, sorting
// layers file and the script service.
// =============================================================================
#include <algorithm>
#include "TestFramework.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorComponents.hpp"
#include "addons/editor/EditorExtension.hpp"
#include "addons/editor/EditorFeature.hpp"
#ifdef KROM_EDITOR_HAS_IMGUI
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#endif
#include "addons/editor2d/Editor2D.hpp"
#include "addons/editor2d/Editor2DInternal.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Sprite2DScriptService.hpp"
#include "addons/sprite2d/SpriteBatch.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "renderer/MaterialSystem.hpp"

#include <cmath>
#include <utility>

using namespace engine;
using namespace engine::ecs;
using namespace engine::renderer;
using namespace engine::renderer::addons::editor;

namespace {

struct Editor2DFixture
{
    ComponentMetaRegistry meta;
    std::unique_ptr<World> world;
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    std::unique_ptr<EditorFrameContext> editor;

    Editor2DFixture()
    {
        ClearEditorExtensions();
        RegisterEditor2D();
        RegisterCoreComponents(meta);
        RegisterEditorComponents(meta);
        RegisterLightingComponents(meta);
        RegisterCameraComponents(meta);
        RegisterEditorExtensionComponents(meta);
        world = std::make_unique<World>(meta);
        editor.reset(new EditorFrameContext{*world, materials, assets, state});
    }
    ~Editor2DFixture() { ClearEditorHistory(state); ClearEditorExtensions(); }

    const EditorCreateEntry* Entry(std::vector<EditorCreateEntry>& entries, std::string_view group)
    {
        entries.clear();
        for (const auto& extension : EditorExtensions())
            extension->AppendCreateEntries(entries);
        for (const EditorCreateEntry& entry : entries)
            if (entry.group == group)
                return &entry;
        return nullptr;
    }
};

const float* CameraZ(const World& world, EntityID id)
{
    const auto* transform = world.Get<TransformComponent>(id);
    return transform ? &transform->localPosition.z : nullptr;
}

// Hierarchy "Create > Camera > 2D Camera", also from the 2D view (z = 0 there):
// a main camera in front of the sprites with the start view, one undo step.
void TestCreate2DCamera(test::TestContext& ctx)
{
    Editor2DFixture f;
    f.state.viewport2D = true;
    std::vector<EditorCreateEntry> entries;
    const EditorCreateEntry* entry = f.Entry(entries, "camera");
    CHECK(ctx, entry != nullptr && entry->create);
    CHECK(ctx, f.Entry(entries, "2d") != nullptr);
    entry = f.Entry(entries, "camera");
    if (!entry || !entry->create)
        return;
    const EntityID camera = entry->create(*f.editor, NULL_ENTITY);
    CHECK(ctx, camera.IsValid());
    const auto* component = std::as_const(*f.world).Get<CameraComponent>(camera);
    const auto* camera2d = std::as_const(*f.world).Get<sprite2d::Camera2DComponent>(camera);
    CHECK(ctx, component && camera2d);
    if (!component || !camera2d)
        return;
    CHECK(ctx, component->isMainCamera);
    CHECK(ctx, component->projection == ProjectionType::Orthographic);
    const float* z = CameraZ(*f.world, camera);
    CHECK(ctx, z && *z > component->nearPlane);
    const math::Vec3 home = sprite2d::Camera2DHome(*camera2d);
    const auto* transform = std::as_const(*f.world).Get<TransformComponent>(camera);
    CHECK(ctx, transform && std::abs(transform->localPosition.x - home.x) < 1e-4f &&
                   std::abs(transform->localPosition.y - home.y) < 1e-4f);
    // The Camera section is replaced by Camera 2D.
    bool hidden = false;
    for (const auto& extension : EditorExtensions())
        hidden = hidden || extension->HidesCameraSection(*f.editor, camera);
    CHECK(ctx, hidden);
    CHECK(ctx, UndoEditorHistory(*f.editor));
    CHECK(ctx, !f.world->IsAlive(camera));
}

// "+ Add Component > Camera 2D" on a camera made in the 2D view (z = 0).
void TestAddCamera2DToCamera(test::TestContext& ctx)
{
    Editor2DFixture f;
    f.state.viewport2D = true;
    const EntityID camera = CreateCameraEntity(*f.editor);
    const float* z = CameraZ(*f.world, camera);
    CHECK(ctx, z && std::abs(*z) < 1e-6f);
    editor2d::Add2DCamera(*f.editor, camera);
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::Camera2DComponent>(camera) != nullptr);
    z = CameraZ(*f.world, camera);
    CHECK(ctx, z && *z > 1.f);
    CHECK(ctx, UndoEditorHistory(*f.editor));
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::Camera2DComponent>(camera) == nullptr);
}

// A 2D camera moved into the sprite plane (or behind it) shows nothing: the
// game view puts it back in front, x and y stay.
void TestCameraKeptInFrontOfSprites(test::TestContext& ctx)
{
    Editor2DFixture f;
    const EntityID camera = f.world->CreateEntity();
    TransformComponent transform;
    transform.localPosition = {1.f, 2.f, 0.f};
    f.world->Add<TransformComponent>(camera, transform);
    f.world->Add<CameraComponent>(camera);
    f.world->Add<sprite2d::Camera2DComponent>(camera);
    sprite2d::UpdateCameras2D(*f.world, 800u, 600u);
    const auto* moved = std::as_const(*f.world).Get<TransformComponent>(camera);
    CHECK(ctx, moved && moved->localPosition.z == sprite2d::kCamera2DDistance);
    CHECK(ctx, moved && moved->localPosition.x == 1.f && moved->localPosition.y == 2.f);
    const auto* component = std::as_const(*f.world).Get<CameraComponent>(camera);
    CHECK(ctx, component && component->projection == ProjectionType::Orthographic);

    // Tilted: only the turn around z stays.
    if (auto* edit = f.world->Get<TransformComponent>(camera))
        edit->localRotation = math::Quat::FromEulerDeg(30.f, 20.f, 45.f);
    sprite2d::UpdateCameras2D(*f.world, 800u, 600u);
    const auto* flat = std::as_const(*f.world).Get<TransformComponent>(camera);
    CHECK(ctx, flat && flat->localRotation.x == 0.f && flat->localRotation.y == 0.f &&
                   std::abs(flat->localRotation.z) > 0.1f);
}

// A sprite is drawn flat on z = 0: z and tilts of its transform are ignored,
// turn around z and scale in x/y stay (editor, scripts and the wrapper alike).
void TestSpriteStaysFlat(test::TestContext& ctx)
{
    sprite2d::SpriteComponent sprite;
    sprite2d::SpritePicture picture;
    picture.width = 100u;
    picture.height = 50u;
    picture.sheet.pixelsPerUnit = 100.f;
    sprite2d::SpriteQuad flat, tilted;
    const math::Mat4 plain = math::Mat4::TRS({2.f, 3.f, 0.f}, math::Quat::FromEulerDeg(0.f, 0.f, 30.f), {2.f, 1.f, 1.f});
    const math::Mat4 lifted = math::Mat4::TRS({2.f, 3.f, 7.f}, math::Quat::FromEulerDeg(40.f, 0.f, 30.f), {2.f, 1.f, 1.f});
    CHECK(ctx, sprite2d::BuildSpriteQuad(sprite, picture, plain, 0.f, flat));
    CHECK(ctx, sprite2d::BuildSpriteQuad(sprite, picture, lifted, 0.f, tilted));
    bool same = true;
    for (int i = 0; i < 4; ++i)
    {
        const math::Vec3 d = flat.corners[i] - tilted.corners[i];
        same = same && std::abs(d.x) < 1e-4f && std::abs(d.y) < 1e-4f && tilted.corners[i].z == 0.f;
    }
    CHECK(ctx, same);
    const math::Vec3 top = flat.corners[1] - flat.corners[0];
    CHECK(ctx, std::abs(top.Length() - 2.f) < 1e-4f);   // 100 px / 100 ppu * scale 2
}

// Sprites and 2D cameras come back unchanged after Play and after delete + undo.
void TestSpritesSurvivePlayAndUndo(test::TestContext& ctx)
{
    Editor2DFixture f;
    std::vector<EditorCreateEntry> entries;
    const EditorCreateEntry* entry = f.Entry(entries, "2d");
    CHECK(ctx, entry != nullptr);
    if (!entry)
        return;
    const EntityID sprite = entry->create(*f.editor, NULL_ENTITY);
    CHECK(ctx, sprite.IsValid());
    auto* component = f.world->Get<sprite2d::SpriteComponent>(sprite);
    CHECK(ctx, component != nullptr);
    if (!component)
        return;
    CHECK(ctx, IsPlanar2DEntity(*f.editor, sprite));   // Transform and gizmos: only z turns
    CHECK(ctx, !IsPlanar2DEntity(*f.editor, CreateEmptyEntity(*f.editor)));
    component = f.world->Get<sprite2d::SpriteComponent>(sprite);
    component->image = "art/ball.sprite";
    component->frame = 3u;
    component->sortingLayer = "Figures";
    component->order = 7;
    const sprite2d::SpriteComponent expected = *component;
    const auto stable = GetStableEditorEntityId(*f.editor, sprite);
    ClearEditorHistory(f.state);

    CHECK(ctx, BeginPlaySession(*f.editor));
    CHECK(ctx, EndPlaySession(*f.editor));
    EntityID current = ResolveEditorEntity(*f.editor, stable);
    const auto* restored = current.IsValid() ? std::as_const(*f.world).Get<sprite2d::SpriteComponent>(current) : nullptr;
    CHECK(ctx, restored && *restored == expected);

    f.state.selectedEntity = current;
    f.state.multiSelection.clear();
    CHECK(ctx, DestroySelectedEntityHierarchies(*f.editor));
    CHECK(ctx, UndoEditorHistory(*f.editor));
    current = ResolveEditorEntity(*f.editor, stable);
    restored = current.IsValid() ? std::as_const(*f.world).Get<sprite2d::SpriteComponent>(current) : nullptr;
    CHECK(ctx, restored && *restored == expected);

    // Duplicate copies the sprite.
    const EntityID copy = DuplicateEntity(*f.editor, current);
    const auto* copied = copy.IsValid() ? std::as_const(*f.world).Get<sprite2d::SpriteComponent>(copy) : nullptr;
    CHECK(ctx, copied && *copied == expected);
}

// Add Component > Sprite Animator: brings a sprite along when missing (one undo
// step); a duplicate gets the settings, not the running state.
void TestAddSpriteAnimator(test::TestContext& ctx)
{
    Editor2DFixture f;
    std::vector<EditorAddComponentEntry> entries;
    for (const auto& extension : EditorExtensions())
        extension->AppendAddComponentEntries(entries);
    const EditorAddComponentEntry* entry = nullptr;
    for (const EditorAddComponentEntry& candidate : entries)
        if (candidate.labelKey == "component.sprite_animator")
            entry = &candidate;
    CHECK(ctx, entry != nullptr);
    if (!entry)
        return;
    const EntityID id = CreateEmptyEntity(*f.editor);
    ClearEditorHistory(f.state);
    CHECK(ctx, !entry->has(*f.editor, id));
    entry->add(*f.editor, id);
    CHECK(ctx, entry->has(*f.editor, id));
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::SpriteComponent>(id) != nullptr);
    CHECK(ctx, UndoEditorHistory(*f.editor));
    CHECK(ctx, !std::as_const(*f.world).Get<sprite2d::SpriteAnimatorComponent>(id));
    CHECK(ctx, !std::as_const(*f.world).Get<sprite2d::SpriteComponent>(id));
    CHECK(ctx, RedoEditorHistory(*f.editor));
    auto* animator = f.world->Get<sprite2d::SpriteAnimatorComponent>(id);
    CHECK(ctx, animator != nullptr);
    if (!animator)
        return;
    animator->clip = "walk";
    animator->speed = 2.f;
    animator->playing = "walk";
    animator->step = 2u;
    const EntityID copy = DuplicateEntity(*f.editor, id);
    const auto* copied = copy.IsValid() ? std::as_const(*f.world).Get<sprite2d::SpriteAnimatorComponent>(copy) : nullptr;
    CHECK(ctx, copied && copied->clip == "walk" && copied->speed == 2.f && copied->playing.empty() && copied->step == 0u);
}

// Add Component > Collider 2D: with a sprite no shape (frame rectangle), without
// one a unit square; undo removes it, a duplicate keeps the shapes.
void TestAddCollider2D(test::TestContext& ctx)
{
    Editor2DFixture f;
    std::vector<EditorAddComponentEntry> entries;
    for (const auto& extension : EditorExtensions())
        extension->AppendAddComponentEntries(entries);
    const EditorAddComponentEntry* entry = nullptr;
    for (const EditorAddComponentEntry& candidate : entries)
        if (candidate.labelKey == "component.collider_2d")
            entry = &candidate;
    CHECK(ctx, entry != nullptr);
    if (!entry)
        return;
    const EntityID empty = CreateEmptyEntity(*f.editor);
    const EntityID sprite = CreateEmptyEntity(*f.editor);
    f.world->Add<sprite2d::SpriteComponent>(sprite);
    ClearEditorHistory(f.state);
    entry->add(*f.editor, empty);
    entry->add(*f.editor, sprite);
    const auto* onEmpty = std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(empty);
    const auto* onSprite = std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(sprite);
    // Both get a box at once (the sprite without a picture: the unit square).
    CHECK(ctx, onEmpty && onEmpty->shapes.size() == 1u && onSprite && onSprite->shapes.size() == 1u &&
                   onSprite->shapes[0].type == sprite2d::Collider2DShapeType::Rect);
    CHECK(ctx, UndoEditorHistory(*f.editor));
    CHECK(ctx, !std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(sprite));
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(empty) != nullptr);
    auto* collider = f.world->Get<sprite2d::Collider2DComponent>(empty);
    collider->trigger = true;
    collider->layer = 4u;
    const sprite2d::Collider2DComponent expected = *collider;
    const EntityID copy = DuplicateEntity(*f.editor, empty);
    const auto* copied = copy.IsValid() ? std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(copy) : nullptr;
    CHECK(ctx, copied && *copied == expected);
    CHECK(ctx, IsPlanar2DEntity(*f.editor, sprite));
}

// Add Component -> Rigidbody 2D: the body and a box collider in one undo step.
void TestAddRigidbody2D(test::TestContext& ctx)
{
    Editor2DFixture f;
    std::vector<EditorAddComponentEntry> entries;
    for (const auto& extension : EditorExtensions())
        extension->AppendAddComponentEntries(entries);
    const EditorAddComponentEntry* entry = nullptr;
    for (const EditorAddComponentEntry& candidate : entries)
        if (candidate.labelKey == "component.rigidbody_2d")
            entry = &candidate;
    CHECK(ctx, entry != nullptr);
    if (!entry)
        return;
    const EntityID e = CreateEmptyEntity(*f.editor);
    ClearEditorHistory(f.state);
    entry->add(*f.editor, e);
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::Rigidbody2DComponent>(e) != nullptr);
    const auto* collider = std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(e);
    CHECK(ctx, collider && collider->shapes.size() == 1u);
    CHECK(ctx, entry->has(*f.editor, e));
    CHECK(ctx, UndoEditorHistory(*f.editor));
    CHECK(ctx, !std::as_const(*f.world).Get<sprite2d::Rigidbody2DComponent>(e));
    CHECK(ctx, !std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(e));
    // A kept collider: only the body comes.
    f.world->Add<sprite2d::Collider2DComponent>(e).trigger = true;
    entry->add(*f.editor, e);
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::Collider2DComponent>(e)->trigger);
    const EntityID copy = DuplicateEntity(*f.editor, e);
    CHECK(ctx, copy.IsValid() && std::as_const(*f.world).Get<sprite2d::Rigidbody2DComponent>(copy) != nullptr);
}

// Tilemap and Light 2D from Add Component and the Create menu; undo and duplicate keep the tiles.
void TestAddTilemapAndLight(test::TestContext& ctx)
{
    Editor2DFixture f;
    std::vector<EditorAddComponentEntry> entries;
    for (const auto& extension : EditorExtensions())
        extension->AppendAddComponentEntries(entries);
    const auto find = [&](const char* key) -> const EditorAddComponentEntry* {
        for (const EditorAddComponentEntry& candidate : entries)
            if (candidate.labelKey == key)
                return &candidate;
        return nullptr;
    };
    const EditorAddComponentEntry* tilemap = find("component.tilemap");
    const EditorAddComponentEntry* light = find("component.light_2d");
    CHECK(ctx, tilemap && light);
    if (!tilemap || !light)
        return;
    const EntityID e = CreateEmptyEntity(*f.editor);
    ClearEditorHistory(f.state);
    tilemap->add(*f.editor, e);
    const auto* map = std::as_const(*f.world).Get<sprite2d::TilemapComponent>(e);
    CHECK(ctx, map && map->tiles.size() == static_cast<size_t>(map->columns) * map->rows && map->At(0u, 0u) == sprite2d::kTileEmpty);
    CHECK(ctx, tilemap->has(*f.editor, e));
    f.world->Get<sprite2d::TilemapComponent>(e)->Set(2u, 3u, 7);
    const EntityID copy = DuplicateEntity(*f.editor, e);
    const auto* copied = std::as_const(*f.world).Get<sprite2d::TilemapComponent>(copy);
    CHECK(ctx, copied && copied->At(2u, 3u) == 7);
    light->add(*f.editor, e);
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::Light2DComponent>(e) != nullptr);
    CHECK(ctx, UndoEditorHistory(*f.editor));
    CHECK(ctx, !std::as_const(*f.world).Get<sprite2d::Light2DComponent>(e));

    // Create menu: a tilemap, a point light and a global light (dimmer, as ambient).
    std::vector<EditorCreateEntry> creates;
    for (const auto& extension : EditorExtensions())
        extension->AppendCreateEntries(creates);
    int found = 0;
    for (const EditorCreateEntry& entry : creates)
    {
        if (entry.labelKey == "tilemap.create")
        {
            const EntityID created = entry.create(*f.editor, NULL_ENTITY);
            CHECK(ctx, std::as_const(*f.world).Get<sprite2d::TilemapComponent>(created) != nullptr);
            ++found;
        }
        if (entry.labelKey == "light2d.create_global")
        {
            const EntityID created = entry.create(*f.editor, NULL_ENTITY);
            const auto* global = std::as_const(*f.world).Get<sprite2d::Light2DComponent>(created);
            CHECK(ctx, global && global->type == sprite2d::Light2DType::Global && global->intensity < 1.f);
            // Lights have no picture: the scene view shows a clickable symbol for them.
            std::vector<EditorViewportIcon> icons;
            for (const auto& extension : EditorExtensions())
                extension->AppendViewportIcons(*f.editor, icons);
            const bool hasIcon = std::any_of(icons.begin(), icons.end(), [&](const EditorViewportIcon& icon) {
                return icon.id == created && icon.glyph != nullptr;
            });
            CHECK(ctx, hasIcon);
            ++found;
        }
        if (entry.labelKey == "light2d.create_point")
            ++found;
    }
    CHECK_EQ(ctx, found, 3);
}

#ifdef KROM_EDITOR_HAS_IMGUI
void TestShadowInspector(test::TestContext& ctx)
{
    Editor2DFixture f;
    const EntityID lamp = CreateEmptyEntity(*f.editor, "Lamp");
    const EntityID box = CreateEmptyEntity(*f.editor, "Caster");
    std::string error;
    CHECK(ctx, AddEditorComponent(*f.editor, lamp, "Light2DComponent", "", error));
    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 1080.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto draw = [&](EntityID selected) {
        f.state.selectedEntity = selected;
        f.state.selectionSource = SelectionSource::Viewport;
        ImGui::NewFrame();
        ImGui::LogToBuffer(0);
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({580.f, 1040.f});
        engine::renderer::addons::editor::detail::DrawInspector(*f.editor);
        const std::string text = gui->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        return text;
    };
    const std::string warning = Translate("light2d.status_no_caster");
    draw(lamp);
    // Extension sections start collapsed. Expand both in the inspector's
    // storage, using the same ID scope as DrawExtensionSections.
    auto* window = ImGui::FindWindowByName(TranslateLabel("panel.inspector", "Inspector##editor").c_str());
    CHECK(ctx, window != nullptr);
    if (!window)
    {
        ImGui::DestroyContext(gui);
        ImGui::SetCurrentContext(previous);
        return;
    }
    const auto expand = [&](EntityID entity, const char* key, const char* id) {
        const int stable = static_cast<int>(GetStableEditorEntityId(*f.editor, entity));
        const ImGuiID scope = ImHashStr("2d", 0, ImHashData(&stable, sizeof(stable), window->ID));
        window->StateStorage.SetInt(ImHashStr(TranslateLabel(key, id).c_str(), 0, scope), 1);
    };
    expand(lamp, "component.light_2d", "light2d_hdr");
    expand(box, "component.shadow_caster_2d", "shadow2d_hdr");
    CHECK(ctx, draw(lamp).find(warning) == std::string::npos);
    // Shadows is the last grid row until its strength control appears.
    const auto row = value_ui::LastRow();
    CHECK(ctx, row.frame == ImGui::GetFrameCount());
    io.AddMousePosEvent(row.max.x + ImGui::GetStyle().ItemSpacing.x + 5.f, (row.min.y + row.max.y) * 0.5f);
    draw(lamp);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    draw(lamp);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    draw(lamp);
    CHECK(ctx, f.world->Get<sprite2d::Light2DComponent>(lamp)->shadows);
    CHECK(ctx, draw(lamp).find(warning) != std::string::npos);
    CHECK(ctx, AddEditorComponent(*f.editor, box, "ShadowCaster2DComponent", "", error));
    CHECK(ctx, draw(lamp).find(warning) != std::string::npos);
    f.world->Add<sprite2d::Collider2DComponent>(box).shapes.emplace_back();
    CHECK(ctx, draw(lamp).find(warning) == std::string::npos);
    CHECK(ctx, draw(box).find(Translate("shadow2d.form_collider")) != std::string::npos);
    f.world->Get<sprite2d::ShadowCaster2DComponent>(box)->enabled = false;
    CHECK(ctx, draw(lamp).find(warning) != std::string::npos);
    f.world->Get<sprite2d::Light2DComponent>(lamp)->enabled = false;
    CHECK(ctx, draw(lamp).find(warning) == std::string::npos);
    CHECK(ctx, draw(box).find(Translate("shadow2d.status_no_light")) != std::string::npos);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}
#endif

// MCP component_add reaches the 2D components by their type names, one undo step each.
void TestAddByTypeName(test::TestContext& ctx)
{
    Editor2DFixture f;
    const std::vector<std::string> names = AddableEditorComponents();
    for (const char* type : {"SpriteComponent", "TilemapComponent", "Light2DComponent", "ShadowCaster2DComponent",
                             "Collider2DComponent", "Rigidbody2DComponent", "SpriteAnimatorComponent", "Camera2DComponent"})
        CHECK(ctx, std::find(names.begin(), names.end(), type) != names.end());
    const EntityID e = CreateEmptyEntity(*f.editor);
    ClearEditorHistory(f.state);
    std::string error;
    CHECK(ctx, AddEditorComponent(*f.editor, e, "ShadowCaster2DComponent", "", error));
    CHECK(ctx, std::as_const(*f.world).Get<sprite2d::ShadowCaster2DComponent>(e) != nullptr);
    CHECK(ctx, !AddEditorComponent(*f.editor, e, "ShadowCaster2DComponent", "", error) && !error.empty());
    CHECK(ctx, AddEditorComponent(*f.editor, e, "TilemapComponent", "", error));
    const auto* map = std::as_const(*f.world).Get<sprite2d::TilemapComponent>(e);
    CHECK(ctx, map && map->tiles.size() == static_cast<size_t>(map->columns) * map->rows);
    CHECK(ctx, RemoveEditorComponent(*f.editor, e, "TilemapComponent", error));
    CHECK(ctx, !std::as_const(*f.world).Get<sprite2d::TilemapComponent>(e));
    CHECK(ctx, UndoEditorHistory(*f.editor) && std::as_const(*f.world).Get<sprite2d::TilemapComponent>(e) != nullptr);
    CHECK(ctx, !AddEditorComponent(*f.editor, e, "NoSuchComponent", "", error));
}

// sorting_layers.json: round trip (with collision layer names), empty names and duplicates dropped.
void TestSortingLayersFile(test::TestContext& ctx)
{
    sprite2d::SpriteLayers layers;
    layers.layers = {{"Background", false, false}, {"Figures", true, true}, {"UI", false, false}};
    layers.collisionNames[3] = "Enemies";
    const std::string text = sprite2d::WriteSpriteLayers(layers);
    const auto read = sprite2d::ReadSpriteLayers(text);
    CHECK(ctx, read && *read == layers);
    const auto cleaned = sprite2d::ReadSpriteLayers(
        R"({"type":"SortingLayers","version":1,"layers":[{"name":""},{"name":"A","ySort":true},{"name":"A"}]})");
    CHECK(ctx, cleaned && cleaned->layers.size() == 1u && cleaned->layers[0].name == "A" && cleaned->layers[0].ySort);
    // Old files without collision names keep "Default" for layer 0.
    CHECK(ctx, cleaned && cleaned->collisionNames[0] == "Default" && cleaned->collisionNames[3].empty());
    CHECK(ctx, !sprite2d::ReadSpriteLayers("[1,2,3]"));
    CHECK_EQ(ctx, layers.IndexOf("Figures"), 1u);
    CHECK_EQ(ctx, layers.IndexOf("missing"), 0u);
}

// The scripts' 2D service: camera to 2D and back, sprite fields in virtual pixels.
void TestScriptService(test::TestContext& ctx)
{
    Editor2DFixture f;
    const EntityID camera = f.world->CreateEntity();
    f.world->Add<TransformComponent>(camera);
    CameraComponent main;
    main.isMainCamera = true;
    f.world->Add<CameraComponent>(camera, main);
    const EntityID sprite = f.world->CreateEntity();
    f.world->Add<TransformComponent>(sprite);
    f.world->Add<sprite2d::SpriteComponent>(sprite);

    sprite2d::Sprite2DScriptService service;
    service.SetWorld(f.world.get());
    service.SetViewport(640u, 480u);
    CHECK(ctx, !service.Is2DMode(camera));
    CHECK(ctx, service.Set2DMode(camera, 320u, 240u, 1, 16.f));
    CHECK(ctx, service.Is2DMode(camera));
    const float* z = CameraZ(*f.world, camera);
    CHECK(ctx, z && *z > 0.f);

    CHECK(ctx, service.SetPosition(sprite, {32.f, 48.f}));
    const math::Vec2 position = service.GetPosition(sprite);
    CHECK(ctx, std::abs(position.x - 32.f) < 1e-3f && std::abs(position.y - 48.f) < 1e-3f);
    CHECK(ctx, service.SetFrame(sprite, 5u));
    CHECK_EQ(ctx, service.GetFrame(sprite), 5u);
    CHECK(ctx, service.SetImage(sprite, "art/hero.sprite"));
    CHECK(ctx, service.GetImage(sprite) == "art/hero.sprite");
    CHECK(ctx, service.SetOrder(sprite, "Figures", 3));
    const auto* component = std::as_const(*f.world).Get<sprite2d::SpriteComponent>(sprite);
    CHECK(ctx, component && component->sortingLayer == "Figures" && component->order == 3);
    CHECK(ctx, !service.SetFrame(camera, 1u));   // no sprite

    CHECK(ctx, service.Set3DMode(camera, 60.f));
    CHECK(ctx, !service.Is2DMode(camera));
}

} // namespace

int RunEditor2DTests()
{
    test::TestSuite suite("Editor2D");
    suite
        .Add("2D camera from the Create menu: main camera in front of the sprites", TestCreate2DCamera)
        .Add("Camera 2D added to a camera of the 2D view", TestAddCamera2DToCamera)
        .Add("2D camera in the sprite plane is moved in front and kept level", TestCameraKeptInFrontOfSprites)
        .Add("Sprites stay flat on the 2D plane", TestSpriteStaysFlat)
        .Add("Sprites survive play, delete + undo and duplicate", TestSpritesSurvivePlayAndUndo)
        .Add("Sprite animator from Add Component, undo and duplicate", TestAddSpriteAnimator)
        .Add("Collider 2D from Add Component, undo and duplicate", TestAddCollider2D)
        .Add("Rigidbody 2D from Add Component, undo and duplicate", TestAddRigidbody2D)
        .Add("Tilemap and Light 2D from Add Component and the Create menu", TestAddTilemapAndLight)
#ifdef KROM_EDITOR_HAS_IMGUI
        .Add("Inspector: toggle shadows and validate light and caster warnings", TestShadowInspector)
#endif
        .Add("2D components by type name (MCP component_add)", TestAddByTypeName)
        .Add("Sorting layers file", TestSortingLayersFile)
        .Add("2D script service", TestScriptService);
    return suite.Run();
}
