#include <iostream>
#include "addons/animation/AnimationComponents.hpp"
#include "addons/animation/SkinningSystem.hpp"
#include "TestFramework.hpp"
#include <limits>



#include "addons/editor/EditorGraphCanvas.hpp"
#include "addons/editor/EditorExchange.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorFileHistory.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "addons/editor/EditorTheme.hpp"
#include "addons/editor/EditorSerialization.hpp"
#include "addons/editor/EditorAssetBrowser.hpp"
#include "addons/editor/EditorAnimationControllers.hpp"
#include "addons/editor/EditorUI.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorScriptAssets.hpp"
#include "addons/script/ScriptList.hpp"

#include "addons/editor/EditorMaterialLibrary.hpp"
#include "addons/editor/EditorMaterialGraph.hpp"
#include "addons/editor/EditorAnimationWindow.hpp"
#include "addons/editor/EditorControllerGraph.hpp"
#include "addons/editor/EditorUiWindow.hpp"
#include "addons/editor/EditorIcons.hpp"
#include "addons/editor/EditorParticleWindow.hpp"
#include "addons/editor/EditorParticleTemplates.hpp"
#include "addons/editor/EditorParticleCurves.hpp"
#include "NullDevice.hpp"
#include "addons/gameplay/MaterialParameterInstances.hpp"
#include "renderer/MaterialGraphBinding.hpp"
#include "addons/lit/LitMaterial.hpp"
#include "addons/pbr/PbrInstanceBuilder.hpp"
#include "addons/pbr/PbrMasterMaterial.hpp"
#include "addons/unlit/UnlitMaterial.hpp"
#include "assets/MaterialProperties.hpp"

#include "addons/mesh_renderer/MeshRendererComponents.hpp"

#include "addons/editor/EditorComponentClipboard.hpp"

#include "addons/editor/EditorValueClipboard.hpp"

#include "addons/editor/EditorThumbnailCache.hpp"
#include "addons/editor/EditorThumbnailFraming.hpp"
#include "addons/editor/EditorThumbnailRender.hpp"

#include "addons/audio/AudioComponents.hpp"

#include "addons/camera/CameraComponents.hpp"

#include "addons/particles/ParticleComponents.hpp"
#include "addons/particles/ParticleSystem.hpp"
#include "addons/probes/ProbeComponents.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"

#include "addons/prefab/Prefab.hpp"

#include "addons/prefab/PrefabInstanceComponent.hpp"

#include "core/PathUtf8.hpp"

#include "addons/editor/EditorComponents.hpp"
#include "addons/editor/EditorExtension.hpp"

#include "addons/lighting/LightingComponents.hpp"

#include "addons/physics/PhysicsComponents.hpp"

#include "assets/AssetRegistry.hpp"

#include "assets/AssetPipeline.hpp"

#include "ecs/Components.hpp"
#include "ecs/HierarchyState.hpp"

#include "ecs/World.hpp"
#include "serialization/SceneSerializer.hpp"

#include "renderer/MaterialSystem.hpp"



#include <filesystem>

#include <fstream>

#include <chrono>

#include <cmath>

#include "scene/TransformSystem.hpp"



using namespace engine;

using namespace engine::ecs;

using namespace engine::renderer;

using namespace engine::renderer::addons::editor;



namespace {



static ComponentMetaRegistry CreateEditorCommandsRegistry()

{

    ComponentMetaRegistry registry;

    RegisterCoreComponents(registry);

    RegisterEditorComponents(registry);

    RegisterLightingComponents(registry);

    return registry;

}



static EditorFrameContext CreateEditorContext(World& world,

                                              MaterialSystem& materials,

                                              assets::AssetRegistry& registry,

                                              EditorState& state)

{

    return EditorFrameContext{world, materials, registry, state};

}



static void TestDuplicateEntityCopiesHierarchy(test::TestContext& ctx)

{

    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();

    World world(componentRegistry);

    MaterialSystem materials;

    assets::AssetRegistry assetRegistry;

    EditorState state;

    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);



    const EntityID parent = world.CreateEntity();

    world.Add<NameComponent>(parent, NameComponent{"Parent"});

    world.Add<TransformComponent>(parent);

    world.Add<WorldTransformComponent>(parent);

    world.Add<ActiveComponent>(parent, ActiveComponent{true});

    world.Add<EditorHierarchyComponent>(parent, EditorHierarchyComponent{0u});



    const EntityID child = world.CreateEntity();

    world.Add<NameComponent>(child, NameComponent{"Child"});

    world.Add<TransformComponent>(child);

    world.Add<WorldTransformComponent>(child);

    world.Add<ActiveComponent>(child, ActiveComponent{true});

    world.Add<EditorHierarchyComponent>(child, EditorHierarchyComponent{0u});

    world.Add<ParentComponent>(child, ParentComponent{parent});

    world.Add<ChildrenComponent>(parent).Add(child);



    const EntityID grandChild = world.CreateEntity();

    world.Add<NameComponent>(grandChild, NameComponent{"GrandChild"});

    world.Add<TransformComponent>(grandChild);

    world.Add<WorldTransformComponent>(grandChild);

    world.Add<ActiveComponent>(grandChild, ActiveComponent{true});

    world.Add<EditorHierarchyComponent>(grandChild, EditorHierarchyComponent{0u});

    world.Add<ParentComponent>(grandChild, ParentComponent{child});

    world.Add<ChildrenComponent>(child).Add(grandChild);



    const EntityID parentCopy = DuplicateEntity(editor, parent);

    CHECK(ctx, parentCopy.IsValid());

    CHECK_NE(ctx, parentCopy, parent);



    EntityID childCopy = NULL_ENTITY;

    EntityID grandChildCopy = NULL_ENTITY;

    world.ForEachAlive([&](EntityID id) {

        if (id == parent || id == child || id == grandChild)

            return;



        const auto* name = world.Get<NameComponent>(id);

        const auto* parentComponent = world.Get<ParentComponent>(id);

        if (!name || !parentComponent)

            return;



        if (parentComponent->parent == parentCopy &&

            name->name.rfind("Child Kopie", 0u) == 0u)

        {

            childCopy = id;

        }

    });



    CHECK(ctx, childCopy.IsValid());

    CHECK_NE(ctx, childCopy, child);



    world.ForEachAlive([&](EntityID id) {

        if (id == parent || id == child || id == grandChild)

            return;



        const auto* name = world.Get<NameComponent>(id);

        const auto* parentComponent = world.Get<ParentComponent>(id);

        if (!name || !parentComponent)

            return;



        if (parentComponent->parent == childCopy &&

            name->name.rfind("GrandChild Kopie", 0u) == 0u)

        {

            grandChildCopy = id;

        }

    });



    CHECK(ctx, grandChildCopy.IsValid());

    CHECK_NE(ctx, grandChildCopy, grandChild);



    const auto* parentCopyChildren = world.Get<ChildrenComponent>(parentCopy);

    CHECK(ctx, parentCopyChildren != nullptr);

    CHECK(ctx, parentCopyChildren &&

                   std::find(parentCopyChildren->children.begin(),

                             parentCopyChildren->children.end(),

                             childCopy) != parentCopyChildren->children.end());



    const auto* childCopyChildren = world.Get<ChildrenComponent>(childCopy);

    CHECK(ctx, childCopyChildren != nullptr);

    CHECK(ctx, childCopyChildren &&

                   std::find(childCopyChildren->children.begin(),

                             childCopyChildren->children.end(),

                             grandChildCopy) != childCopyChildren->children.end());

}



} // namespace



static EntityID FindByName(World& world, const char* name)

{

    EntityID found = NULL_ENTITY;

    world.ForEachAlive([&](EntityID id) {

        if (const auto* n = world.Get<NameComponent>(id); n && n->name == name)

            found = id;

    });

    return found;

}



// MCP entity_set: merge fields into a component, one undo step, unknown fields reported.
static void TestSetComponentFields(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);

    const auto light = CreateLightEntity(editor, LightType::Point);
    CHECK(ctx, light.IsValid());
    const float before = world.Get<LightComponent>(light)->intensity;
    const math::Vec3 colorBefore = world.Get<LightComponent>(light)->color;
    ClearEditorHistory(state);

    const uint32_t lightType = FindComponentTypeId(world, "LightComponent");
    CHECK(ctx, lightType == ComponentTypeID<LightComponent>::Get());
    CHECK_EQ(ctx, FindComponentTypeId(world, "NoSuchComponent"), UINT32_MAX);

    std::string parseError, error;
    std::vector<std::string> ignored;
    const auto fields = serialization::JsonParser::Parse(R"({"intensity":80.5,"bogus":1,"type":"Other"})", parseError);
    CHECK(ctx, SetEditorComponentFields(editor, light, lightType, fields, error, ignored));
    CHECK_EQ(ctx, world.Get<LightComponent>(light)->intensity, 80.5f);
    CHECK(ctx, world.Get<LightComponent>(light)->color == colorBefore); // untouched fields stay
    CHECK_EQ(ctx, ignored, (std::vector<std::string>{"bogus"}));
    CHECK_EQ(ctx, GetUndoEditorHistoryLabel(state), std::string(Translate("history.ai_edit")));

    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<LightComponent>(light)->intensity, before);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<LightComponent>(light)->intensity, 80.5f);

    // A component the entity does not have.
    const uint32_t cameraType = ComponentTypeID<CameraComponent>::Get();
    CHECK(ctx, !SetEditorComponentFields(editor, light, cameraType, fields, error, ignored));
    CHECK(ctx, !error.empty());
}

// MCP component_add / component_remove: menu defaults, one undo step each.
static void TestAddRemoveEditorComponents(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterPhysicsComponents(meta);
    RegisterAudioComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto box = CreateEmptyEntity(editor, "Box");
    ClearEditorHistory(state);

    std::string error;
    CHECK(ctx, AddEditorComponent(editor, box, "RigidBodyComponent", "", error));
    CHECK(ctx, world.Has<RigidBodyComponent>(box));
    CHECK(ctx, world.Has<ColliderComponent>(box)); // like the menu: a box collider comes with it
    CHECK(ctx, !AddEditorComponent(editor, box, "RigidBodyComponent", "", error));
    CHECK(ctx, AddEditorComponent(editor, box, "ColliderComponent", "sphere", error));
    CHECK_EQ(ctx, world.Get<ColliderComponent>(box)->shapes.size(), size_t(2));
    CHECK(ctx, !AddEditorComponent(editor, box, "ColliderComponent", "cone", error));
    CHECK(ctx, !AddEditorComponent(editor, box, "TransformComponent", "", error));

    CHECK(ctx, UndoEditorHistory(editor)); // the sphere shape
    CHECK_EQ(ctx, world.Get<ColliderComponent>(box)->shapes.size(), size_t(1));
    CHECK(ctx, UndoEditorHistory(editor)); // rigidbody and its collider
    CHECK(ctx, !world.Has<RigidBodyComponent>(box) && !world.Has<ColliderComponent>(box));

    CHECK(ctx, AddEditorComponent(editor, box, "AudioSourceComponent", "", error));
    CHECK(ctx, RemoveEditorComponent(editor, box, "AudioSourceComponent", error));
    CHECK(ctx, !world.Has<AudioSourceComponent>(box));
    CHECK(ctx, !RemoveEditorComponent(editor, box, "TransformComponent", error));
    CHECK(ctx, world.Has<TransformComponent>(box));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, world.Has<AudioSourceComponent>(box));
}

struct TestExtensionComponent
{
    int value = 0;
};

// An addon that the editor knows only through IEditorExtension.
class TestEditorExtension final : public IEditorExtension
{
public:
    const char* Name() const override { return "test"; }
    void RegisterComponents(ComponentMetaRegistry& registry) override
    {
        engine::ecs::RegisterComponent<TestExtensionComponent>(registry, "TestExtensionComponent");
    }
    void RegisterSerialization(serialization::SceneSerializer& serializer) override
    {
        serializer.RegisterSerializer<TestExtensionComponent>(
            [](serialization::JsonWriter& w, const TestExtensionComponent& c) {
                w.BeginObject();
                w.WriteString("type", "TestExtensionComponent");
                w.WriteInt("value", c.value);
                w.EndObject();
            });
    }
    void RegisterDeserialization(serialization::SceneDeserializer& deserializer) override
    {
        deserializer.RegisterHandler<TestExtensionComponent>(
            [](const serialization::JsonValue& v, World& w, EntityID id) {
                TestExtensionComponent c{};
                if (const auto* value = v.Get("value")) c.value = value->AsInt();
                w.SetComponent(id, c);
            });
    }
    void DuplicateComponents(EditorFrameContext& editor, EntityID source, EntityID copy) override
    {
        if (const auto* c = std::as_const(editor.world).Get<TestExtensionComponent>(source))
            editor.world.Add<TestExtensionComponent>(copy, *c);
    }
    void AppendAddComponentEntries(std::vector<EditorAddComponentEntry>& entries) override
    {
        entries.push_back({"component.test", "Test", "",
            [](EditorFrameContext& editor, EntityID e) { return editor.world.Has<TestExtensionComponent>(e); },
            [](EditorFrameContext& editor, EntityID e) { editor.world.Add<TestExtensionComponent>(e); }});
    }
};

// Extension components and kept components of missing addons take part in
// undo of a delete, duplicate and play sessions, like the built-in ones.
static void TestEditorExtensionComponents(test::TestContext& ctx)
{
    ClearEditorExtensions();
    RegisterEditorExtension(std::make_unique<TestEditorExtension>());
    RegisterEditorExtension(std::make_unique<TestEditorExtension>());   // same name: ignored
    CHECK_EQ(ctx, EditorExtensions().size(), size_t{1});
    std::vector<EditorAddComponentEntry> entries;
    for (const auto& extension : EditorExtensions())
        extension->AppendAddComponentEntries(entries);
    CHECK_EQ(ctx, entries.size(), size_t{1});

    auto meta = CreateEditorCommandsRegistry();
    RegisterEditorExtensionComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);

    const EntityID entity = CreateEmptyEntity(editor, "Sprite");
    world.Add<TestExtensionComponent>(entity, TestExtensionComponent{42});
    UnknownComponentsComponent kept;
    kept.entries.push_back({"SpriteComponent", R"({"type":"SpriteComponent","frame":3})"});
    world.Add<UnknownComponentsComponent>(entity, kept);
    const auto stableId = GetStableEditorEntityId(editor, entity);
    ClearEditorHistory(state);

    // Duplicate copies both.
    const EntityID copy = DuplicateEntity(editor, entity);
    CHECK_VALID(ctx, copy);
    CHECK(ctx, world.Get<TestExtensionComponent>(copy) && world.Get<TestExtensionComponent>(copy)->value == 42);
    CHECK(ctx, world.Get<UnknownComponentsComponent>(copy) && *world.Get<UnknownComponentsComponent>(copy) == kept);

    // Play session restores the scene from a snapshot.
    CHECK(ctx, BeginPlaySession(editor));
    CHECK(ctx, EndPlaySession(editor));
    EntityID current = ResolveEditorEntity(editor, stableId);
    CHECK_VALID(ctx, current);
    CHECK(ctx, world.Get<TestExtensionComponent>(current) && world.Get<TestExtensionComponent>(current)->value == 42);
    CHECK(ctx, world.Get<UnknownComponentsComponent>(current) && *world.Get<UnknownComponentsComponent>(current) == kept);

    // Delete and undo.
    ClearEditorHistory(state);
    state.selectedEntity = current;
    state.multiSelection.clear();
    CHECK(ctx, DestroySelectedEntityHierarchies(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, stableId));
    CHECK(ctx, UndoEditorHistory(editor));
    current = ResolveEditorEntity(editor, stableId);
    CHECK_VALID(ctx, current);
    CHECK(ctx, world.Get<TestExtensionComponent>(current) && world.Get<TestExtensionComponent>(current)->value == 42);
    CHECK(ctx, world.Get<UnknownComponentsComponent>(current) && *world.Get<UnknownComponentsComponent>(current) == kept);

    ClearEditorExtensions();
}

// The assistant wraps one answer in a transaction: creating, editing and
// scene-snapshot changes in between undo as one step.
static void TestTransactionCollectsAllChanges(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto existing = CreateEmptyEntity(editor, "Existing");
    ClearEditorHistory(state);

    CHECK(ctx, BeginEditorTransaction(editor, "history.ai_request"));
    const auto light = CreateLightEntity(editor, LightType::Point);
    std::string parseError, error;
    std::vector<std::string> ignored;
    const auto fields = serialization::JsonParser::Parse(R"({"intensity":42})", parseError);
    CHECK(ctx, SetEditorComponentFields(editor, light, ComponentTypeID<LightComponent>::Get(), fields, error, ignored));
    auto* transform = world.Get<TransformComponent>(existing);
    CHECK(ctx, ExecuteSceneMutation(editor, "history.position", [&] { transform->localPosition.x = 7.f; }));
    CHECK(ctx, !CanUndoEditorHistory(state)); // nothing undoable while the answer runs
    CHECK(ctx, CommitEditorTransaction(editor));

    CHECK(ctx, CanUndoEditorHistory(state));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !CanUndoEditorHistory(state)); // one step for everything
    // A scene snapshot undo rebuilds entities; look them up again by name.
    size_t lights = 0u;
    world.ForEachAlive([&](EntityID id) { if (world.Has<LightComponent>(id)) ++lights; });
    CHECK_EQ(ctx, lights, size_t(0));
    const auto restored = FindByName(world, "Existing");
    CHECK(ctx, restored.IsValid() && world.Get<TransformComponent>(restored)->localPosition.x == 0.f);
    CHECK(ctx, RedoEditorHistory(editor));
    const auto redone = FindByName(world, "Existing");
    CHECK(ctx, redone.IsValid() && world.Get<TransformComponent>(redone)->localPosition.x == 7.f);
}

static void TestDuplicateSelectionHierarchies(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    CHECK(ctx, !DuplicateSelectedEntityHierarchies(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));

    const auto folder = CreateFolderEntity(editor, "Folder");
    const auto parent = CreateEmptyEntity(editor, "Parent", folder);
    const auto child = CreateEmptyEntity(editor, "Child", parent);
    const auto grandchild = CreateEmptyEntity(editor, "Grandchild", child);
    const auto other = CreateEmptyEntity(editor, "Other", folder);
    const auto untouched = CreateEmptyEntity(editor, "Untouched");
    world.Get<TransformComponent>(other)->localPosition = {3.f, 4.f, 5.f};
    world.Get<WorldTransformComponent>(parent)->position = {1.f, 0.f, 0.f};
    world.Get<WorldTransformComponent>(child)->position = {2.f, 0.f, 0.f};
    world.Get<WorldTransformComponent>(other)->position = {3.f, 0.f, 0.f};
    // The active descendant precedes its selected ancestor; copy the tree only once.
    state.selectedEntity = child;
    AddToMultiSelection(editor, other);
    AddToMultiSelection(editor, parent);
    ClearEditorHistory(state);

    CHECK(ctx, DuplicateSelectedEntityHierarchies(editor));
    const auto parentCopy = FindByName(world, "Parent Kopie");
    const auto childCopy = FindByName(world, "Child Kopie");
    const auto grandchildCopy = FindByName(world, "Grandchild Kopie");
    const auto otherCopy = FindByName(world, "Other Kopie");
    CHECK(ctx, parentCopy.IsValid() && childCopy.IsValid() && grandchildCopy.IsValid() && otherCopy.IsValid());
    CHECK_EQ(ctx, GetEntityParent(editor, parentCopy), folder);
    CHECK_EQ(ctx, GetEntityParent(editor, childCopy), parentCopy);
    CHECK_EQ(ctx, GetEntityParent(editor, grandchildCopy), childCopy);
    CHECK_EQ(ctx, GetEntityParent(editor, otherCopy), folder);
    CHECK_EQ(ctx, state.selectedEntity, childCopy);
    CHECK_EQ(ctx, GetSelectedEntities(editor), (std::vector<EntityID>{childCopy, otherCopy, parentCopy}));
    CHECK_EQ(ctx, state.multiSelectionPivot.x, 2.f);
    CHECK_EQ(ctx, world.Get<TransformComponent>(otherCopy)->localPosition.y, 4.f);
    size_t count = 0;
    world.ForEachAlive([&](EntityID) { ++count; });
    CHECK_EQ(ctx, count, 10u);

    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK(ctx, !world.IsAlive(parentCopy) && !world.IsAlive(childCopy) && !world.IsAlive(otherCopy));
    CHECK(ctx, !world.IsAlive(grandchildCopy));
    CHECK(ctx, world.IsAlive(untouched) && world.IsAlive(grandchild));
    CHECK_EQ(ctx, GetSelectedEntities(editor), (std::vector<EntityID>{child, other, parent}));
    CHECK_EQ(ctx, state.selectedEntity, child);

    CHECK(ctx, RedoEditorHistory(editor));
    const auto restoredParent = FindByName(world, "Parent Kopie");
    const auto restoredChild = FindByName(world, "Child Kopie");
    const auto restoredOther = FindByName(world, "Other Kopie");
    CHECK_EQ(ctx, GetEntityParent(editor, restoredChild), restoredParent);
    CHECK_EQ(ctx, GetEntityParent(editor, FindByName(world, "Grandchild Kopie")), restoredChild);
    CHECK_EQ(ctx, GetEntityParent(editor, restoredOther), folder);
    CHECK_EQ(ctx, GetSelectedEntities(editor), (std::vector<EntityID>{restoredChild, restoredOther, restoredParent}));
    CHECK_EQ(ctx, state.multiSelectionPivot.x, 2.f);
    count = 0;
    world.ForEachAlive([&](EntityID) { ++count; });
    CHECK_EQ(ctx, count, 10u);

    // A single selection still follows the existing duplicate path.
    ClearMultiSelection(editor);
    state.selectedEntity = untouched;
    ClearEditorHistory(state);
    CHECK(ctx, DuplicateSelectedEntityHierarchies(editor));
    CHECK_EQ(ctx, state.selectedEntity, FindByName(world, "Untouched Kopie"));
    CHECK(ctx, state.multiSelection.empty());
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, state.selectedEntity, untouched);
}

static void TestDuplicateSelectionContextMenus(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto first = CreateEmptyEntity(editor, "First");
    const auto second = CreateEmptyEntity(editor, "Second");
    const auto third = CreateEmptyEntity(editor, "Third");
    state.selectedEntity = first;
    AddToMultiSelection(editor, second);
    ClearEditorHistory(state);

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto title = TranslateLabel("menu.hierarchy", "Hierarchie##editor");
    EntityID openRow = NULL_ENTITY;
    bool openBackground = false;
    auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({400.f, 700.f});
        ImGui::Begin(title.c_str());
        if (openRow.IsValid())
        {
            const auto id = ImGui::GetID(reinterpret_cast<void*>(static_cast<uintptr_t>(GetStableEditorEntityId(editor, openRow))));
            ImGui::OpenPopupEx(id);
            openRow = NULL_ENTITY;
        }
        if (openBackground)
        {
            ImGui::OpenPopup("SceneCreateContext##editor");
            openBackground = false;
        }
        ImGui::End();
        engine::renderer::addons::editor::detail::DrawEntityList(editor);
        ImGui::Render();
    };
    auto duplicate = [&] {
        auto* popup = gui->OpenPopupStack.empty() ? nullptr : gui->OpenPopupStack.back().Window;
        CHECK(ctx, popup && popup->Active);
        if (popup && popup->Active)
        {
            ImGui::ActivateItemByID(popup->GetID(TranslateLabel("common.duplicate", "Duplizieren").c_str()));
            frame();
        }
    };
    frame();
    frame();
    openRow = second;
    frame();
    CHECK_EQ(ctx, GetSelectedEntities(editor), (std::vector<EntityID>{first, second}));
    frame(); // Keeping the context menu open must preserve the selection too.
    duplicate();
    CHECK_EQ(ctx, GetSelectedEntities(editor).size(), 2u);
    CHECK(ctx, FindByName(world, "First Kopie").IsValid() && FindByName(world, "Second Kopie").IsValid());
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));

    frame();
    openBackground = true;
    frame();
    duplicate();
    CHECK(ctx, FindByName(world, "First Kopie").IsValid() && FindByName(world, "Second Kopie").IsValid());
    CHECK(ctx, UndoEditorHistory(editor));

    frame();
    openRow = third;
    frame();
    CHECK_EQ(ctx, GetSelectedEntities(editor), (std::vector<EntityID>{third}));
    duplicate();
    CHECK_EQ(ctx, state.selectedEntity, FindByName(world, "Third Kopie"));
    CHECK(ctx, !FindByName(world, "First Kopie").IsValid() && !FindByName(world, "Second Kopie").IsValid());
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void RecordNameChange(test::TestContext& ctx, EditorFrameContext& editor, EntityID entity,
                             const std::string& after)
{
    const auto stableId = GetStableEditorEntityId(editor, entity);
    auto* name = editor.world.Get<NameComponent>(entity);
    const auto before = name->name;
    name->name = after;
    const auto apply = [stableId](EditorFrameContext& frame, const std::string& value) {
        auto* target = frame.world.Get<NameComponent>(ResolveEditorEntity(frame, stableId));
        if (!target)
            return false;
        target->name = value;
        return true;
    };
    CHECK(ctx, AddEditorTransactionOperation(editor, {
        [apply, before](EditorFrameContext& frame) { return apply(frame, before); },
        [apply, after](EditorFrameContext& frame) { return apply(frame, after); }
    }));
}

static void TestEditorTransactionGroupsOperationsAndSelection(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID first = world.CreateEntity();
    const EntityID second = world.CreateEntity();
    world.Add<NameComponent>(first, NameComponent{"First"});
    world.Add<NameComponent>(second, NameComponent{"Second"});
    state.selectedEntity = first;
    state.multiSelection = {first, second};
    state.multiSelectionPivot = {1.f, 2.f, 3.f};
    const uint64_t structure = world.StructureVersion();
    int sceneSyncs = 0;
    editor.syncSceneState = [&] { ++sceneSyncs; };

    CHECK(ctx, BeginEditorTransaction(editor, "Rename selection"));
    RecordNameChange(ctx, editor, first, "Interim");
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK(ctx, !UndoEditorHistory(editor));
    RecordNameChange(ctx, editor, first, "One");
    RecordNameChange(ctx, editor, second, "Two");
    ClearMultiSelection(editor);
    state.selectedEntity = second;
    CHECK(ctx, CommitEditorTransaction(editor));
    CHECK_EQ(ctx, GetUndoEditorHistoryLabel(state), "Rename selection");

    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, FindByName(world, "First"), first);
    CHECK_EQ(ctx, FindByName(world, "Second"), second);
    CHECK_EQ(ctx, state.selectedEntity, first);
    const std::vector<EntityID> selection{first, second};
    CHECK_EQ(ctx, state.multiSelection, selection);
    CHECK_EQ(ctx, state.multiSelectionPivot.x, 1.f);
    CHECK_EQ(ctx, GetRedoEditorHistoryLabel(state), "Rename selection");
    CHECK(ctx, !CanUndoEditorHistory(state));

    CHECK(ctx, BeginEditorTransaction(editor, "Empty"));
    CHECK(ctx, !CanRedoEditorHistory(state));
    CHECK(ctx, !RedoEditorHistory(editor));
    CHECK(ctx, !CommitEditorTransaction(editor));
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, FindByName(world, "One"), first);
    CHECK_EQ(ctx, FindByName(world, "Two"), second);
    CHECK_EQ(ctx, state.selectedEntity, second);
    CHECK(ctx, state.multiSelection.empty());
    CHECK(ctx, !CanRedoEditorHistory(state));
    CHECK_EQ(ctx, world.StructureVersion(), structure);
    CHECK_EQ(ctx, sceneSyncs, 0);
}

static void TestEditorTransactionSurvivesSnapshotRestore(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID original = CreateEmptyEntity(editor, "Original");
    const auto stableId = GetStableEditorEntityId(editor, original);

    CHECK(ctx, BeginEditorTransaction(editor, "Rename object"));
    RecordNameChange(ctx, editor, original, "Renamed");
    CHECK(ctx, CommitEditorTransaction(editor));
    CHECK(ctx, BeginPlaySession(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK(ctx, EndPlaySession(editor));
    const EntityID afterPlay = ResolveEditorEntity(editor, stableId);
    CHECK_VALID(ctx, afterPlay);
    CHECK_NE(ctx, original, afterPlay);

    state.selectedEntity = afterPlay;
    CHECK(ctx, DestroySelectedEntityHierarchies(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, stableId));
    CHECK(ctx, UndoEditorHistory(editor));
    const EntityID afterDelete = ResolveEditorEntity(editor, stableId);
    CHECK_VALID(ctx, afterDelete);
    CHECK_NE(ctx, afterPlay, afterDelete);
    CHECK_EQ(ctx, FindByName(world, "Renamed"), afterDelete);
    CHECK_EQ(ctx, state.selectedEntity, afterDelete);
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, FindByName(world, "Original"), afterDelete);
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, stableId));
    CHECK(ctx, RedoEditorHistory(editor));
    const EntityID afterCreate = ResolveEditorEntity(editor, stableId);
    CHECK_VALID(ctx, afterCreate);
    CHECK_EQ(ctx, FindByName(world, "Original"), afterCreate);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, FindByName(world, "Renamed"), afterCreate);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, stableId));
}

static void TestEditorStableIdSurvivesRuntimeIdWraparound(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID first = world.CreateEntity();
    const auto firstStable = GetStableEditorEntityId(editor, first);
    world.DestroyEntity(first);
    for (uint32_t i = 1; i < EntityID::GEN_MASK; ++i)
        world.DestroyEntity(world.CreateEntity());
    const EntityID reused = world.CreateEntity();
    CHECK_EQ(ctx, reused, first);
    const auto secondStable = GetStableEditorEntityId(editor, reused);
    CHECK_NE(ctx, secondStable, firstStable);
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, firstStable));
    CHECK_EQ(ctx, ResolveEditorEntity(editor, secondStable), reused);
}

static void TestEditorTransactionFailureAndHistoryLimit(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    bool canUndoFirst = false;
    int value = 2;
    CHECK(ctx, BeginEditorTransaction(editor, "Two operations"));
    CHECK(ctx, AddEditorTransactionOperation(editor, {
        [&](EditorFrameContext&) {
            if (!canUndoFirst)
                return false;
            --value;
            return true;
        },
        [&](EditorFrameContext&) { ++value; return true; }
    }));
    CHECK(ctx, AddEditorTransactionOperation(editor, {
        [&](EditorFrameContext&) { --value; return true; },
        [&](EditorFrameContext&) { ++value; return true; }
    }));
    CHECK(ctx, CommitEditorTransaction(editor));
    CHECK(ctx, !UndoEditorHistory(editor));
    CHECK_EQ(ctx, value, 2);
    CHECK(ctx, CanUndoEditorHistory(state));
    CHECK(ctx, !CanRedoEditorHistory(state));
    canUndoFirst = true;
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, value, 0);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, value, 2);

    ClearEditorHistory(state);
    value = 0;
    for (int i = 0; i < 65; ++i)
    {
        ++value;
        RecordEditorValueChange(editor, "Asset edit", [&] { --value; }, [&] { ++value; });
    }
    int undone = 0;
    while (UndoEditorHistory(editor))
        ++undone;
    CHECK_EQ(ctx, undone, 64);
    CHECK_EQ(ctx, value, 1);
    ++value;
    RecordEditorValueChange(editor, "New asset edit", [&] { --value; }, [&] { ++value; });
    CHECK(ctx, !CanRedoEditorHistory(state));
}

static void TestStructureHistoryRestoresSubtreeAndReferences(test::TestContext& ctx)
{
    struct ReferenceScript final : script::ComponentScript { EntityID target; };
    auto meta = CreateEditorCommandsRegistry();
    RegisterPrefabInstanceComponent(meta);
    RegisterProbeComponents(meta);
    RegisterComponent<script::ScriptList>(meta, "ScriptList");
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    script::ScriptRegistry registry;
    registry.Register<ReferenceScript>("ReferenceScript");
    registry.RegisterField<ReferenceScript>("ReferenceScript", "target", script::ScriptFieldType::Entity,
                                            &ReferenceScript::target);
    editor.scriptRegistry = &registry;

    const EntityID source = CreateEmptyEntity(editor, "Source");
    const EntityID destination = CreateEmptyEntity(editor, "Destination");
    const EntityID sibling = CreateEmptyEntity(editor, "Sibling", source);
    const EntityID root = CreateEmptyEntity(editor, "Root", source);
    const EntityID child = CreateEmptyEntity(editor, "Child", root);
    const EntityID anchor = CreateEmptyEntity(editor, "Anchor", destination);
    world.Get<TransformComponent>(source)->localPosition = {2.f, 0.f, 0.f};
    world.Get<TransformComponent>(destination)->localPosition = {10.f, 0.f, 0.f};
    world.Get<TransformComponent>(root)->localPosition.x = 1.25f;
    world.Add<GuidComponent>(child, GuidComponent{"child-ref"});
    world.Add<GuidComponent>(anchor, GuidComponent{"anchor-ref"});
    world.Add<EditorSceneTagComponent>(child, EditorSceneTagComponent{"Additive"});
    world.Add<PrefabSourceComponent>(child, PrefabSourceComponent{"child-record"});
    world.Add<ReflectionProbeComponent>(child).probeId = 12345;
    PrefabInstanceComponent link{"Prefabs/Fixture.prefab"};
    link.bindings.push_back({"child-record", "child-ref"});
    world.Add<PrefabInstanceComponent>(root, link);
    world.Add<PrefabInstanceComponent>(source, link);

    const auto addReference = [&](EntityID owner, EntityID target, const char* guid) {
        auto& list = world.Add<script::ScriptList>(owner);
        list.SetOwnerEntity(owner);
        list.Add("ReferenceScript", owner, registry);
        script::ScriptFieldValue value{};
        value.type = script::ScriptFieldType::Entity;
        value.stringValue = guid;
        value.entityValue = target;
        list.Instances_Mutable().front().fieldValues["target"] = value;
        list.ApplyStoredFieldValues(0, registry);
    };
    addReference(source, child, "child-ref");
    addReference(root, anchor, "anchor-ref");
    const auto checkReference = [&](EntityID owner, EntityID target, const char* guid) {
        const auto* list = world.Get<script::ScriptList>(owner);
        CHECK(ctx, list && !list->IsEmpty());
        if (!list || list->IsEmpty())
            return;
        const auto& instance = list->Instances().front();
        const auto field = instance.fieldValues.find("target");
        CHECK(ctx, field != instance.fieldValues.end());
        if (field != instance.fieldValues.end())
        {
            CHECK_EQ(ctx, field->second.entityValue, target);
            CHECK_EQ(ctx, field->second.stringValue, guid);
        }
        const auto* live = static_cast<const ReferenceScript*>(instance.script.get());
        CHECK(ctx, live && live->target == target);
    };
    const auto checkChild = [&](EntityID parent, EntityID part, bool expected) {
        const auto* children = world.Get<ChildrenComponent>(parent);
        const bool present = children && std::find(children->children.begin(), children->children.end(), part)
                                      != children->children.end();
        CHECK_EQ(ctx, present, expected);
    };
    const auto rootId = GetStableEditorEntityId(editor, root);
    const auto childId = GetStableEditorEntityId(editor, child);
    const auto originalOrder = GetEntityHierarchyOrder(editor, root);
    const auto anchorOrder = GetEntityHierarchyOrder(editor, anchor);
    const auto childOrder = GetEntityHierarchyOrder(editor, child);
    ClearEditorHistory(state);
    state.selectedEntity = root;
    TransformSystem transforms;
    transforms.Update(world);
    int fullSyncs = 0;
    editor.syncSceneState = [&] { ++fullSyncs; };

    CHECK(ctx, EditComponents<TransformComponent>(editor, "history.position", root, [&] {
        auto* transform = world.Get<TransformComponent>(root);
        transform->localPosition.x = 3.25f;
        transform->dirty = true;
    }));
    transforms.Update(world);
    CHECK(ctx, MoveEntityInHierarchy(editor, root, destination, anchor, false));
    transforms.Update(world);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(root)->position.x, 5.25f);
    CHECK(ctx, GetEntityHierarchyOrder(editor, root) < GetEntityHierarchyOrder(editor, anchor));
    const auto movedOrder = GetEntityHierarchyOrder(editor, root);
    const auto shiftedAnchorOrder = GetEntityHierarchyOrder(editor, anchor);
    state.multiSelection = {root, child};
    CHECK(ctx, DestroySelectedEntityHierarchies(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, rootId));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, childId));
    checkReference(source, NULL_ENTITY, "child-ref");
    checkChild(destination, root, false);
    std::vector<uint64_t> retainedProbeIds;
    AppendEditorHistoryProbeIds(state, retainedProbeIds);
    CHECK(ctx, std::find(retainedProbeIds.begin(), retainedProbeIds.end(), 12345) != retainedProbeIds.end());

    CHECK(ctx, UndoEditorHistory(editor));
    const EntityID restoredRoot = ResolveEditorEntity(editor, rootId);
    const EntityID restoredChild = ResolveEditorEntity(editor, childId);
    CHECK_VALID(ctx, restoredRoot);
    CHECK_VALID(ctx, restoredChild);
    if (!restoredRoot || !restoredChild)
        return;
    CHECK_NE(ctx, restoredRoot, root);
    CHECK_NE(ctx, restoredChild, child);
    CHECK_EQ(ctx, GetEntityParent(editor, restoredRoot), destination);
    CHECK_EQ(ctx, GetEntityParent(editor, restoredChild), restoredRoot);
    CHECK_EQ(ctx, GetEntityHierarchyOrder(editor, restoredRoot), movedOrder);
    CHECK_EQ(ctx, GetEntityHierarchyOrder(editor, restoredChild), childOrder);
    checkChild(destination, restoredRoot, true);
    checkChild(restoredRoot, restoredChild, true);
    CHECK_EQ(ctx, state.selectedEntity, restoredRoot);
    CHECK_EQ(ctx, state.multiSelection.size(), 2u);
    checkReference(source, restoredChild, "child-ref");
    checkReference(restoredRoot, anchor, "anchor-ref");
    const auto* restoredLink = world.Get<PrefabInstanceComponent>(restoredRoot);
    CHECK(ctx, restoredLink && restoredLink->bindings.front().entityGuid == "child-ref");
    const auto* liveLink = world.Get<PrefabInstanceComponent>(source);
    CHECK(ctx, liveLink && liveLink->bindings.front().entityGuid == "child-ref");
    const auto* identity = world.Get<PrefabSourceComponent>(restoredChild);
    CHECK(ctx, identity && identity->recordId == "child-record");
    const auto* tag = world.Get<EditorSceneTagComponent>(restoredChild);
    CHECK(ctx, tag && tag->sceneName == "Additive");
    const auto* probe = world.Get<ReflectionProbeComponent>(restoredChild);
    CHECK(ctx, probe && probe->probeId == 12345);

    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, GetEntityParent(editor, restoredRoot), source);
    CHECK_EQ(ctx, GetEntityHierarchyOrder(editor, restoredRoot), originalOrder);
    CHECK_EQ(ctx, GetEntityHierarchyOrder(editor, anchor), anchorOrder);
    CHECK_EQ(ctx, world.Get<TransformComponent>(restoredRoot)->localPosition.x, 3.25f);
    checkChild(destination, restoredRoot, false);
    checkChild(source, restoredRoot, true);
    checkReference(source, restoredChild, "child-ref");
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<TransformComponent>(restoredRoot)->localPosition.x, 1.25f);
    CHECK(ctx, !CanUndoEditorHistory(state));

    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<TransformComponent>(restoredRoot)->localPosition.x, 3.25f);
    CHECK(ctx, RedoEditorHistory(editor));
    transforms.Update(world);
    CHECK_EQ(ctx, GetEntityParent(editor, restoredRoot), destination);
    CHECK_EQ(ctx, GetEntityHierarchyOrder(editor, restoredRoot), movedOrder);
    CHECK_EQ(ctx, GetEntityHierarchyOrder(editor, anchor), shiftedAnchorOrder);
    CHECK_EQ(ctx, world.Get<WorldTransformComponent>(restoredRoot)->position.x, 5.25f);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, rootId));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, childId));
    checkChild(destination, restoredRoot, false);
    checkReference(source, NULL_ENTITY, "child-ref");
    CHECK(ctx, world.IsAlive(source) && world.IsAlive(destination) &&
               world.IsAlive(sibling) && world.IsAlive(anchor));
    CHECK_EQ(ctx, fullSyncs, 0);
    CHECK(ctx, !CanRedoEditorHistory(state));
    ClearEditorHistory(state);
    retainedProbeIds.clear();
    AppendEditorHistoryProbeIds(state, retainedProbeIds);
    CHECK(ctx, retainedProbeIds.empty());
}

static std::string ReadWholeFile(const std::filesystem::path& path);

static void TestPrefabStructureHistory(test::TestContext& ctx)
{
    using namespace engine::addons::prefab;
    auto meta = CreateEditorCommandsRegistry();
    RegisterPrefabInstanceComponent(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto path = std::filesystem::temp_directory_path() / ("krom-structure-" + suffix + ".prefab");
    PrefabAsset prefab;
    prefab.name = "Structure";
    prefab.records.resize(2);
    prefab.records[0].id = "root";
    prefab.records[0].name = "Prefab Root";
    prefab.records[1].id = "old";
    prefab.records[1].name = "Old node";
    prefab.records[1].parentIndex = 0;
    CHECK(ctx, SavePrefabToFile(prefab, path));
    const auto outside = CreateEmptyEntity(editor, "Outside");
    ClearEditorHistory(state);
    CHECK(ctx, engine::renderer::addons::editor::detail::SpawnPrefabAsset(editor, path, nullptr, outside));
    EntityID root = FindByName(world, "Prefab Root");
    EntityID child = FindByName(world, "Old node");
    const auto rootId = GetStableEditorEntityId(editor, root);
    const auto childId = GetStableEditorEntityId(editor, child);
    CHECK_EQ(ctx, GetEntityParent(editor, root), outside);
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, rootId));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, childId));
    CHECK(ctx, world.IsAlive(outside));
    CHECK(ctx, RedoEditorHistory(editor));
    root = ResolveEditorEntity(editor, rootId);
    child = ResolveEditorEntity(editor, childId);
    CHECK_VALID(ctx, root);
    CHECK_VALID(ctx, child);
    CHECK_EQ(ctx, GetEntityParent(editor, root), outside);
    CHECK_EQ(ctx, GetEntityParent(editor, child), root);

    {
        using namespace engine::addons::editor;
        auto* instance = world.Get<PrefabInstanceComponent>(root);
        instance->bindings.at(1).overriddenProperties.push_back("/name");
        OverridePreview equal;
        CHECK(ctx, InspectOverrides(editor, root, equal));
        auto retained = std::find_if(equal.fields.begin(), equal.fields.end(), [&](const auto& field) {
            return field.path == "/name" && field.entity == child;
        });
        CHECK(ctx, retained != equal.fields.end());
        if (retained != equal.fields.end())
        {
            CHECK(ctx, EditOverrides(editor, root, equal, int(retained - equal.fields.begin()), false));
            CHECK(ctx, UndoEditorHistory(editor));
            CHECK(ctx, !world.Get<PrefabInstanceComponent>(root)->bindings.at(1).overriddenProperties.empty());
            CHECK(ctx, RedoEditorHistory(editor));
            auto newer = prefab;
            newer.records[1].name = "Inherited";
            CHECK(ctx, SynchronizePrefabInstance(world, root, newer, assets));
            CHECK_EQ(ctx, world.Get<NameComponent>(child)->name, std::string("Inherited"));
            CHECK(ctx, SynchronizePrefabInstance(world, root, prefab, assets));
        }
        world.Get<NameComponent>(child)->name = "Edited";
        world.Get<TransformComponent>(root)->localPosition.x = 33.f;
        world.Get<TransformComponent>(child)->localScale.x = 3.f;
        OverridePreview preview;
        CHECK(ctx, InspectOverrides(editor, root, preview));
        auto row = std::find_if(preview.fields.begin(), preview.fields.end(), [&](const auto& field) {
            return field.path == "/name" && field.entity == child;
        });
        CHECK(ctx, row != preview.fields.end());
        if (row != preview.fields.end())
        {
            auto concurrent = prefab;
            concurrent.records[1].name = "Concurrent";
            CHECK(ctx, SavePrefabToFile(concurrent, path));
            CHECK(ctx, !EditOverrides(editor, root, preview, -1, true));
            OverridePreview stale;
            CHECK(ctx, InspectOverrides(editor, root, stale));
            CHECK(ctx, std::any_of(stale.fields.begin(), stale.fields.end(), [&](const auto& field) {
                return field.entity == child && field.path == "/name" && field.conflict;
            }));
            CHECK(ctx, !EditOverrides(editor, root, stale, -1, false));
            CHECK_EQ(ctx, world.Get<NameComponent>(child)->name, std::string("Edited"));
            CHECK(ctx, SavePrefabToFile(prefab, path));
            CHECK(ctx, EditOverrides(editor, root, preview, int(row - preview.fields.begin()), true));
            CHECK(ctx, ReadWholeFile(path).find("Edited") != std::string::npos);
            CHECK(ctx, UndoEditorHistory(editor));
            CHECK(ctx, ReadWholeFile(path).find("Edited") == std::string::npos);
            CHECK(ctx, RedoEditorHistory(editor) && UndoEditorHistory(editor));
            CHECK(ctx, InspectOverrides(editor, root, preview));
            CHECK(ctx, EditOverrides(editor, root, preview, -1, false));
            CHECK_EQ(ctx, world.Get<NameComponent>(child)->name, std::string("Old node"));
            CHECK_EQ(ctx, world.Get<TransformComponent>(root)->localPosition.x, 33.f);
            CHECK(ctx, UndoEditorHistory(editor));
            CHECK_EQ(ctx, world.Get<NameComponent>(child)->name, std::string("Edited"));
            CHECK(ctx, RedoEditorHistory(editor));
        }
    }

    CHECK(ctx, ReparentEntity(editor, child, outside));
    const auto local = CreateEmptyEntity(editor, "Local node", child);
    ClearEditorHistory(state);
    prefab.records[1].id = "new";
    prefab.records[1].name = "New node";
    CHECK(ctx, SavePrefabToFile(prefab, path));
    CHECK(ctx, engine::addons::editor::ResetPrefabInstanceOverrides(editor, root));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, childId));
    const auto newChild = FindByName(world, "New node");
    const auto newChildId = GetStableEditorEntityId(editor, newChild);
    CHECK_VALID(ctx, newChild);
    CHECK_EQ(ctx, GetEntityParent(editor, local), root);
    CHECK_EQ(ctx, GetEntityParent(editor, newChild), root);
    CHECK(ctx, UndoEditorHistory(editor));
    child = ResolveEditorEntity(editor, childId);
    CHECK_VALID(ctx, child);
    CHECK_EQ(ctx, GetEntityParent(editor, child), outside);
    CHECK_EQ(ctx, GetEntityParent(editor, local), child);
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, newChildId));
    CHECK_EQ(ctx, ResolveEditorEntity(editor, rootId), root);
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_INVALID(ctx, ResolveEditorEntity(editor, childId));
    CHECK_EQ(ctx, GetEntityParent(editor, ResolveEditorEntity(editor, newChildId)), root);
    CHECK_EQ(ctx, GetEntityParent(editor, local), root);
    CHECK(ctx, world.IsAlive(outside));
    std::filesystem::remove(path);
}

static void TestComponentHistoryPreservesOtherEntities(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    std::vector<EntityID> scene;
    for (size_t i = 0; i < 4096; ++i)
    {
        const EntityID entity = world.CreateEntity();
        world.Add<TransformComponent>(entity).localPosition.x = static_cast<float>(i) + 0.25f;
        world.Add<WorldTransformComponent>(entity);
        scene.push_back(entity);
    }
    const EntityID target = scene.front();
    auto* transform = world.Get<TransformComponent>(target);
    const float original = 0.123456791f;
    const float changed = 0.123456798f;
    transform->localPosition.x = original;
    transform->inheritParentScale = false;
    state.selectedEntity = target;
    TransformSystem transforms;
    transforms.Update(world);
    const auto structure = world.StructureVersion();
    int sceneSyncs = 0;
    editor.syncSceneState = [&] { ++sceneSyncs; };

    CHECK(ctx, EditComponents<TransformComponent>(editor, "history.position", target, [&] {
        transform->localPosition.x = changed;
        transform->inheritParentScale = true;
    }));
    const auto start = std::chrono::steady_clock::now();
    const bool undone = UndoEditorHistory(editor);
    const auto transactionTime = std::chrono::steady_clock::now() - start;
    CHECK(ctx, undone);
    CHECK_EQ(ctx, world.Get<TransformComponent>(target), transform);
    CHECK_EQ(ctx, transform->localPosition.x, original);
    CHECK(ctx, !transform->inheritParentScale);
    CHECK_EQ(ctx, world.StructureVersion(), structure);
    CHECK_EQ(ctx, sceneSyncs, 0);
    transforms.Update(world);
    CHECK_EQ(ctx, transforms.UpdateCount(), 1u);
    bool unrelatedUnchanged = true;
    for (size_t i = 1; i < scene.size(); ++i)
    {
        const auto* other = world.Get<TransformComponent>(scene[i]);
        unrelatedUnchanged &= other && other->localPosition.x == static_cast<float>(i) + 0.25f &&
                              other->worldVersion == 1u;
    }
    CHECK(ctx, unrelatedUnchanged);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, transform->localPosition.x, changed);
    CHECK(ctx, transform->inheritParentScale);
    CHECK_EQ(ctx, state.selectedEntity, target);

    CHECK(ctx, ExecuteSceneMutation(editor, "history.position", [&] { transform->localPosition.x = 2.f; }));
    const auto snapshotStart = std::chrono::steady_clock::now();
    const bool snapshotUndone = UndoEditorHistory(editor);
    const auto snapshotTime = std::chrono::steady_clock::now() - snapshotStart;
    CHECK(ctx, snapshotUndone);
    CHECK_EQ(ctx, sceneSyncs, 1);
    using Milliseconds = std::chrono::duration<double, std::milli>;
    std::printf("# 4096 entities, undo time %.3f ms by component, %.3f ms by snapshot\n",
                Milliseconds(transactionTime).count(), Milliseconds(snapshotTime).count());
}

static void TestInspectorMultiEditCopiesChangedFields(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterPhysicsComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID first = world.CreateEntity();
    const EntityID second = world.CreateEntity();
    const EntityID third = world.CreateEntity();
    world.Add<RigidBodyComponent>(first).friction = 0.5f;
    world.Add<RigidBodyComponent>(second).friction = 0.7f;
    world.Get<RigidBodyComponent>(second)->mass = 2.f;
    world.Add<RigidBodyComponent>(third).friction = 0.9f;

    const std::vector<EntityID> peers = {second, third};
    const uint32_t types[] = {ComponentTypeID<RigidBodyComponent>::Get()};
    const std::string key = MakeEditHistoryKey(first, "rigidbody");

    // A drag over two frames, like ComponentUndoScope in the inspector.
    for (const float mass : {5.f, 6.f})
    {
        BeginInspectorMultiEdit(editor, first, peers, types);
        const RigidBodyComponent before = *world.Get<RigidBodyComponent>(first);
        world.Get<RigidBodyComponent>(first)->mass = mass;
        BeginPendingComponentEdit<RigidBodyComponent>(editor, key, "history.edit_rigidbody", first, &before);
        if (mass == 6.f)
            CHECK(ctx, CommitPendingComponentEdit(editor, key));
        EndInspectorMultiEdit(editor);
        CHECK_EQ(ctx, world.Get<RigidBodyComponent>(second)->mass, mass);
        CHECK_EQ(ctx, world.Get<RigidBodyComponent>(third)->mass, mass);
    }
    // Fields the user did not touch keep each entity's own value.
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(second)->friction, 0.7f);
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(third)->friction, 0.9f);

    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(first)->mass, 1.f);
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(second)->mass, 2.f);
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(third)->mass, 1.f);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(second)->mass, 6.f);

    // Removing the component from the primary removes it from all, in one step.
    BeginInspectorMultiEdit(editor, first, peers, types);
    CHECK(ctx, EditComponents<RigidBodyComponent>(editor, "history.remove_component", first,
        [&] { world.Remove<RigidBodyComponent>(first); }));
    EndInspectorMultiEdit(editor);
    CHECK(ctx, !world.Has<RigidBodyComponent>(second) && !world.Has<RigidBodyComponent>(third));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, world.Has<RigidBodyComponent>(first) && world.Has<RigidBodyComponent>(second) &&
               world.Has<RigidBodyComponent>(third));
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(third)->friction, 0.9f);

    // Outside a multi-edit only the edited entity changes.
    CHECK(ctx, EditComponents<RigidBodyComponent>(editor, "history.edit_rigidbody", first,
        [&] { world.Get<RigidBodyComponent>(first)->mass = 9.f; }));
    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(second)->mass, 6.f);

    // Range selection keeps the active entity first.
    const EntityID range[] = {first, second, third};
    SetMultiSelection(editor, range, third);
    CHECK_EQ(ctx, state.selectedEntity, third);
    CHECK(ctx, state.multiSelection.size() == 3u && state.multiSelection[0] == third);
}

static void TestSceneExchange(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.currentEditorSceneName = "Room";
    auto id = CreateEmptyEntity(editor, "Desk");
    world.SetComponent(id, GuidComponent{"shared-desk"});
    auto base = exchange::Capture(editor);
    world.Get<NameComponent>(id)->name = "Oak";
    world.Get<TransformComponent>(id)->localPosition.x += 3.f;
    auto patch = exchange::Export(base, exchange::Capture(editor));
    CHECK(ctx, !patch.empty());
    world.Get<NameComponent>(id)->name = "Desk";
    world.Get<TransformComponent>(id)->localPosition.x -= 3.f;
    world.Get<TransformComponent>(id)->localScale.y = 2.f;
    ClearEditorHistory(state);
    std::vector<exchange::Change> preview;
    CHECK(ctx, exchange::Preview(exchange::Capture(editor), patch, preview));
    CHECK_EQ(ctx, preview.size(), 2u);
    world.Get<NameComponent>(id)->name = "Cherry";
    CHECK(ctx, !exchange::Apply(editor, patch, preview));
    world.Get<NameComponent>(id)->name = "Desk";
    CHECK(ctx, exchange::Apply(editor, patch, preview));
    CHECK_EQ(ctx, world.Get<NameComponent>(id)->name, std::string("Oak"));
    CHECK_EQ(ctx, world.Get<TransformComponent>(id)->localScale.y, 2.f);
    CHECK(ctx, UndoEditorHistory(editor) && !CanUndoEditorHistory(state));
    CHECK_EQ(ctx, world.Get<NameComponent>(id)->name, std::string("Desk"));
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK(ctx, exchange::Preview(exchange::Capture(editor), patch, preview) && preview.empty());
    editor.currentEditorSceneName = "Other";
    CHECK(ctx, !exchange::Preview(exchange::Capture(editor), patch, preview));
}

static void TestSharedNodeFraming(test::TestContext& ctx)
{
    graph_canvas::NodeBounds bounds;
    bounds.Include({-200,-100}, {100, 50});
    bounds.Include({300, 100}, {100, 100});
    ImVec2 pan;
    float zoom = 1.f;
    bounds.Fit({600, 400}, pan, zoom, .35f, 2.f);
    graph_canvas::View view{{}, {600,400}, pan, zoom};
    CHECK(ctx, std::abs(view.ToScreen({100,50}).x - 300.f) < .001f);
    CHECK(ctx, view.ToScreen(bounds.min).x > 0 && view.ToScreen(bounds.max).y < 400);
}

static void TestCameraActions(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterCameraComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto one = CreateCameraEntity(editor);
    const auto two = CreateCameraEntity(editor);
    auto actions = EditorActions(editor);
    ClearEditorHistory(state);
    world.Get<CameraComponent>(one)->isMainCamera = true;
    world.Get<CameraComponent>(two)->isMainCamera = false;
    CHECK(ctx, actions.MainCamera(two, true));
    CHECK(ctx, !world.Get<CameraComponent>(one)->isMainCamera && world.Get<CameraComponent>(two)->isMainCamera);
    CHECK(ctx, actions.Undo());
    CHECK(ctx, world.Get<CameraComponent>(one)->isMainCamera && !world.Get<CameraComponent>(two)->isMainCamera);
    CHECK(ctx, actions.Redo());
    state.editorCamera.position = {7.f, 8.f, 13.f};
    CHECK(ctx, actions.AlignToView(two));
    state.editorCamera.position = {};
    CHECK(ctx, actions.LookThrough(two));
    CHECK_EQ(ctx, state.editorCamera.position.x, 7.f);
    CHECK(ctx, actions.Back());
    CHECK_EQ(ctx, state.editorCamera.position.x, 0.f);
}

static void TestEditorRenderSchedule(test::TestContext& ctx)
{
    ViewSchedule schedule;
    CHECK(ctx, !schedule.Reuse(1, 0, false, false));
    schedule.enabled = true;
    CHECK(ctx, !schedule.Reuse(2, 1, false, false));
    CHECK(ctx, schedule.Reuse(2.4, 1, false, false));
    CHECK(ctx, !schedule.Reuse(2.5, 2, false, false));
    CHECK(ctx, !schedule.Reuse(3, 2, true, false));
    CHECK(ctx, !schedule.Reuse(4, 2, false, true));
    CHECK(ctx, schedule.activity == ViewActivity::Realtime);
}

static void TestMaterialDropReplacesSlotMaterials(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterMeshRendererComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    EditorActions actions(editor);
    const auto oldView = state.editorCamera;
    auto view = oldView;
    view.position.x = 14.f;
    CHECK(ctx, actions.Navigate(view) && actions.Back());
    CHECK_EQ(ctx, state.editorCamera.position.x, oldView.position.x);
    CHECK(ctx, !CanUndoEditorHistory(state));
    const EntityID first = world.CreateEntity();
    const EntityID second = world.CreateEntity();
    for (const EntityID entity : {first, second})
    {
        world.Add<MeshComponent>(entity);
        MaterialComponent material;
        material.materialAssetPath = "Materials/old.mat";
        world.Add<MaterialComponent>(entity, material);
    }
    MaterialComponent::SlotOverride slot;
    slot.submeshIndex = 0u;
    slot.materialAssetPath = "Materials/slot.mat";
    world.Get<MaterialComponent>(first)->slotOverrides.push_back(slot);

    const EntityID targets[] = {first, second};
    auto mesh = std::make_unique<assets::MeshAsset>();
    mesh->submeshes.resize(2);
    world.Get<MeshComponent>(first)->mesh = assets.GetOrAddMesh("two.mesh", std::move(mesh));
    CHECK(ctx, !AssignMaterialAssetToEntities(editor, targets, "Materials/other.mat", 1u));
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK(ctx, AssignMaterialAssetToEntities(editor, {&first, 1}, "Materials/other.mat", 1u));
    CHECK_EQ(ctx, world.Get<MaterialComponent>(first)->slotOverrides.size(), 2u);
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<MaterialComponent>(first)->slotOverrides.size(), 1u);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK(ctx, world.Get<MaterialComponent>(first)->FindSlotOverride(1u) != nullptr);
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, AssignMaterialAssetToEntities(editor, targets, "Materials/new.mat"));
    for (const EntityID entity : targets)
    {
        const auto* material = world.Get<MaterialComponent>(entity);
        CHECK(ctx, material->slotOverrides.empty());
        CHECK(ctx, material->materialAssetPath.find("new.mat") != std::string::npos);
    }

    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));
    const auto* restored = world.Get<MaterialComponent>(first);
    CHECK(ctx, restored->slotOverrides.size() == 1u &&
               restored->slotOverrides[0].materialAssetPath == "Materials/slot.mat");
    CHECK_EQ(ctx, world.Get<MaterialComponent>(second)->materialAssetPath, std::string("Materials/old.mat"));
}

static void TestComponentHistoryGroupsAddRemoveAndSelection(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterPhysicsComponents(meta);
    RegisterMeshRendererComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID first = world.CreateEntity();
    const EntityID second = world.CreateEntity();
    world.Add<TransformComponent>(first);
    world.Add<WorldTransformComponent>(first);
    world.Add<TransformComponent>(second);
    world.Add<WorldTransformComponent>(second);
    state.selectedEntity = first;
    state.multiSelection = {first, second};
    const std::string key = "selection.drag";
    for (const float x : {1.f, 2.f, 3.f})
    {
        BeginPendingSelectionComponentEdit<TransformComponent>(editor, key, "history.position");
        world.Get<TransformComponent>(first)->localPosition.x = x;
        world.Get<TransformComponent>(second)->localPosition.x = -x;
    }
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK(ctx, CommitPendingComponentEdit(editor, key));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK_EQ(ctx, world.Get<TransformComponent>(first)->localPosition.x, 0.f);
    CHECK_EQ(ctx, world.Get<TransformComponent>(second)->localPosition.x, 0.f);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<TransformComponent>(first)->localPosition.x, 3.f);
    CHECK_EQ(ctx, world.Get<TransformComponent>(second)->localPosition.x, -3.f);

    CHECK(ctx, (EditComponents<OBBComponent, RigidBodyComponent>(editor, "history.add_rigidbody", first, [&] {
        world.Add<OBBComponent>(first).halfExtents.x = 2.f;
        world.Add<RigidBodyComponent>(first).mass = 3.f;
    })));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !world.Has<OBBComponent>(first) && !world.Has<RigidBodyComponent>(first));
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK(ctx, world.Has<OBBComponent>(first) && world.Has<RigidBodyComponent>(first));
    CHECK(ctx, EditComponents<RigidBodyComponent>(editor, "history.remove_component", first,
        [&] { world.Remove<RigidBodyComponent>(first); }));
    CHECK(ctx, !world.Has<RigidBodyComponent>(first));
    CHECK(ctx, UndoEditorHistory(editor));
    const auto* restoredBody = world.Get<RigidBodyComponent>(first);
    CHECK(ctx, restoredBody && restoredBody->mass == 3.f);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK(ctx, !world.Has<RigidBodyComponent>(first));
    CHECK(ctx, world.IsAlive(first) && world.IsAlive(second));

    const auto mesh = MeshHandle::Make(1, 1);
    CHECK(ctx, EditComponents<MeshComponent>(editor, "history.add_component", first,
        [&] { world.Add<MeshComponent>(first, MeshComponent{mesh}); }));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !world.Has<MeshComponent>(first));
    CHECK(ctx, RedoEditorHistory(editor));
    const auto* restoredMesh = world.Get<MeshComponent>(first);
    CHECK(ctx, restoredMesh && restoredMesh->mesh == mesh && restoredMesh->meshAssetPath.empty());
}

// Ablauf wie im Inspector: Komponente per ExecuteSceneMutation hinzufuegen,

// Feld-Aenderung per Begin/CommitPendingSceneEdit (ComponentUndoScope).

static void TestComponentAddAndFieldEditAreUndoable(test::TestContext& ctx)

{

    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();

    RegisterPhysicsComponents(componentRegistry);

    World world(componentRegistry);

    MaterialSystem materials;

    assets::AssetRegistry assetRegistry;

    EditorState state;

    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);



    const EntityID crate = world.CreateEntity();

    world.Add<NameComponent>(crate, NameComponent{"Crate"});

    world.Add<TransformComponent>(crate);

    world.Add<WorldTransformComponent>(crate);

    world.Add<ActiveComponent>(crate, ActiveComponent{true});

    world.Add<EditorHierarchyComponent>(crate, EditorHierarchyComponent{0u});



    CHECK(ctx, ExecuteSceneMutation(editor, "Komponente hinzugefuegt", [&]() {

        world.Add<RigidBodyComponent>(crate, RigidBodyComponent{});

    }));

    CHECK(ctx, UndoEditorHistory(editor));

    CHECK(ctx, !world.Has<RigidBodyComponent>(FindByName(world, "Crate")));

    CHECK(ctx, RedoEditorHistory(editor));

    EntityID restored = FindByName(world, "Crate");

    CHECK(ctx, world.Has<RigidBodyComponent>(restored));



    // Feld-Aenderung: Schnappschuss mit altem Wert, neuer Wert, Abschluss.

    const std::string key = MakeEditHistoryKey(restored, "rigidbody");

    BeginPendingSceneEdit(editor, key, "Rigidbody geaendert");

    world.Get<RigidBodyComponent>(restored)->mass = 5.f;

    CommitPendingSceneEdit(editor, key);

    CHECK(ctx, UndoEditorHistory(editor));

    restored = FindByName(world, "Crate");

    const auto* rb = world.Get<RigidBodyComponent>(restored);

    CHECK(ctx, rb && rb->mass == 1.f);

}



// Duplizieren kopiert alle Komponenten; Zwischenablage kopiert/fuegt einzelne ein.

static void TestDuplicateAndComponentClipboard(test::TestContext& ctx)

{

    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();

    RegisterParticleComponents(componentRegistry);

    RegisterPhysicsComponents(componentRegistry);

    RegisterAudioComponents(componentRegistry);

    RegisterCameraComponents(componentRegistry);

    World world(componentRegistry);

    MaterialSystem materials;

    assets::AssetRegistry assetRegistry;

    EditorState state;

    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);



    const EntityID source = world.CreateEntity();

    world.Add<NameComponent>(source, NameComponent{"Funken"});

    world.Add<TransformComponent>(source);

    world.Add<WorldTransformComponent>(source);

    world.Add<ActiveComponent>(source, ActiveComponent{true});

    world.Add<EditorHierarchyComponent>(source, EditorHierarchyComponent{0u});

    ParticleEmitterComponent emitter{};

    emitter.burstCount = 77u;

    world.Add<ParticleEmitterComponent>(source, emitter);

    OBBComponent obb{};

    obb.halfExtents = {2.f, 3.f, 4.f};

    world.Add<OBBComponent>(source, obb);

    AudioSourceComponent audio{};

    audio.volume = 0.25f;

    world.Add<AudioSourceComponent>(source, audio);



    const EntityID dup = DuplicateEntity(editor, source);

    CHECK(ctx, dup.IsValid() && dup != source);

    CHECK(ctx, world.Get<ParticleEmitterComponent>(dup) && world.Get<ParticleEmitterComponent>(dup)->burstCount == 77u);

    CHECK(ctx, world.Get<OBBComponent>(dup) && world.Get<OBBComponent>(dup)->halfExtents.y == 3.f);

    CHECK(ctx, world.Get<AudioSourceComponent>(dup) && world.Get<AudioSourceComponent>(dup)->volume == 0.25f);



    // Kopieren -> als neue Komponente einfuegen -> Werte einfuegen.

    const EntityID target = world.CreateEntity();

    world.Add<TransformComponent>(target);

    CopyComponentToClipboard<ParticleEmitterComponent>(editor, source, "Partikel-Emitter");

    CHECK(ctx, ClipboardHolds<ParticleEmitterComponent>());

    CHECK(ctx, !ComponentClipboard().apply(editor, target, false));   // fehlt am Ziel

    CHECK(ctx, ComponentClipboard().presentOn && !ComponentClipboard().presentOn(editor, target));

    CHECK(ctx, ComponentClipboard().apply(editor, target, true));

    CHECK(ctx, world.Get<ParticleEmitterComponent>(target)->burstCount == 77u);

    world.Get<ParticleEmitterComponent>(source)->burstCount = 5u;

    CHECK(ctx, ComponentClipboard().apply(editor, target, false));    // Kopie von vorher

    CHECK(ctx, world.Get<ParticleEmitterComponent>(target)->burstCount == 77u);



    // Transform: Werte einfuegen markiert die Transform als geaendert.

    world.Get<TransformComponent>(source)->localPosition = {1.f, 2.f, 3.f};

    CopyComponentToClipboard<TransformComponent>(editor, source, "Transform");

    world.Get<TransformComponent>(target)->dirty = false;

    CHECK(ctx, ComponentClipboard().apply(editor, target, false));

    CHECK(ctx, world.Get<TransformComponent>(target)->localPosition.z == 3.f);

    CHECK(ctx, world.Get<TransformComponent>(target)->dirty);



    // Kamera: Hauptkamera-Kennung bleibt am Ziel, wie sie war.

    CameraComponent mainCam{};

    mainCam.isMainCamera = true;

    world.Add<CameraComponent>(source, mainCam);

    CopyComponentToClipboard<CameraComponent>(editor, source, "Kamera");

    CHECK(ctx, ComponentClipboard().apply(editor, target, true));

    CHECK(ctx, !world.Get<CameraComponent>(target)->isMainCamera);

}



// A thumbnail is only ready when no shader is pending and its objects were drawn.
static void TestAssetThumbnailRenderOutcome(test::TestContext& ctx)
{
    using renderer::OffscreenRenderResult;
    const auto result = [](bool pending, uint32_t drawn, uint32_t skipped) {
        OffscreenRenderResult out{};
        out.rendered = true;
        out.shadersPending = pending;
        out.draws = {drawn, skipped};
        return out;
    };

    // Compiling can take any number of frames and does not use up the retries,
    // also when a fallback variant was drawn meanwhile.
    uint32_t renders = 0u;
    for (int i = 0; i < 100; ++i)
    {
        CHECK(ctx, EvaluateThumbnailRender(result(true, 0u, 1u), true, renders) == ThumbnailOutcome::Retry);
        CHECK(ctx, EvaluateThumbnailRender(result(true, 1u, 0u), true, renders) == ThumbnailOutcome::Retry);
        CHECK(ctx, EvaluateThumbnailRender(OffscreenRenderResult{}, true, renders) == ThumbnailOutcome::Retry);
    }
    CHECK_EQ(ctx, renders, 0u);
    CHECK(ctx, EvaluateThumbnailRender(result(false, 1u, 0u), true, renders) == ThumbnailOutcome::Complete);

    // The shader finished in the same frame, after the view had skipped it.
    CHECK(ctx, EvaluateThumbnailRender(result(false, 0u, 1u), true, renders) == ThumbnailOutcome::Retry);
    CHECK(ctx, EvaluateThumbnailRender(result(false, 1u, 0u), true, renders) == ThumbnailOutcome::Complete);

    const auto lastOutcome = [&](const OffscreenRenderResult& repeated) {
        uint32_t count = 0u;
        for (uint32_t i = 1u; i < kMaxIncompleteThumbnailRenders; ++i)
            CHECK(ctx, EvaluateThumbnailRender(repeated, true, count) == ThumbnailOutcome::Retry);
        return EvaluateThumbnailRender(repeated, true, count);
    };
    CHECK(ctx, lastOutcome(result(false, 0u, 1u)) == ThumbnailOutcome::Failed);     // broken shader
    CHECK(ctx, lastOutcome(result(false, 0u, 0u)) == ThumbnailOutcome::Failed);     // mesh missing
    CHECK(ctx, lastOutcome(result(false, 3u, 1u)) == ThumbnailOutcome::Incomplete); // one broken part

    // A prefab without meshes has nothing to draw.
    CHECK(ctx, EvaluateThumbnailRender(result(false, 0u, 0u), false, renders) == ThumbnailOutcome::Complete);
}

// Vorschaubilder auf der Platte: ein Bild je Asset, Stand, Umbenennen, Aufraeumen.

static void TestAssetThumbnailMeshFraming(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterMeshRendererComponents(meta);
    World world(meta);
    assets::AssetRegistry registry;
    auto asset = std::make_unique<assets::MeshAsset>();
    asset->submeshes.emplace_back().positions = {
        -0.75f, 0.f, -0.75f, 0.75f, 4.5f, 0.75f};
    const auto mesh = registry.GetOrAddMesh("thumbnail-column", std::move(asset));

    const EntityID root = world.CreateEntity();
    world.Add<TransformComponent>(root);
    world.Add<WorldTransformComponent>(root);
    const EntityID child = world.CreateEntity();
    world.Add<TransformComponent>(child);
    world.Add<WorldTransformComponent>(child);
    world.Add<ParentComponent>(child, ParentComponent{root});
    world.Add<MeshComponent>(child, MeshComponent{mesh});
    // No serialized BoundsComponent: the actual mesh must still be framed.
    const EntityID group = world.CreateEntity();
    world.Add<TransformComponent>(group).localPosition = {10000.f, 10000.f, 10000.f};
    world.Add<WorldTransformComponent>(group);
    const std::vector<EntityID> entities{root, child, group};
    TransformSystem transforms;
    transforms.Update(world);
    math::Vec3 center{};
    math::Vec3 eyeOffset{};
    const float tanHalfFov = std::tan(kAssetThumbnailFov * 0.5f);
    const auto checkFraming = [&](std::initializer_list<EntityID> meshes) {
        const math::Mat4 view = math::Mat4::LookAtRH(center + eyeOffset, center, math::Vec3::Up());
        float coverage = 0.f;
        for (EntityID entity : meshes)
            for (float x : {-0.75f, 0.75f})
                for (float y : {0.f, 4.5f})
                    for (float z : {-0.75f, 0.75f})
                    {
                        const math::Vec3 p = world.Get<WorldTransformComponent>(entity)
                            ->matrix.TransformPoint({x, y, z});
                        const math::Vec3 cameraPoint = view.TransformPoint(p);
                        CHECK(ctx, cameraPoint.z < 0.f);
                        coverage = std::max(coverage, std::max(std::abs(cameraPoint.x), std::abs(cameraPoint.y))
                            / (-cameraPoint.z * tanHalfFov));
                    }
        CHECK(ctx, coverage > 0.85f && coverage < 0.90f);
    };

    CHECK(ctx, FitAssetThumbnailCamera(world, registry, entities, {}, center, eyeOffset));
    CHECK(ctx, eyeOffset.x > 0.f && eyeOffset.y > 0.f && eyeOffset.z > 0.f);
    const float oldRadius = math::Vec3{0.75f, 2.25f, 0.75f}.Length();
    CHECK(ctx, eyeOffset.Length() < oldRadius * 1.35f / tanHalfFov);
    checkFraming({child});

    auto* parentTransform = world.Get<TransformComponent>(root);
    parentTransform->localPosition = {10.f, -2.f, 5.f};
    parentTransform->localScale = {-2.f, 3.f, 0.5f};
    parentTransform->localRotation = math::Quat::FromEulerDeg(0.f, 90.f, 0.f);
    parentTransform->dirty = true;
    auto* childTransform = world.Get<TransformComponent>(child);
    childTransform->localPosition = {1.f, 2.f, -3.f};
    childTransform->dirty = true;
    transforms.Update(world);
    const math::Vec3 origin = parentTransform->localPosition;
    CHECK(ctx, FitAssetThumbnailCamera(world, registry, entities, origin, center, eyeOffset));
    checkFraming({child});

    // A second, distant mesh must expand the union; empty groups still do not.
    world.Add<MeshComponent>(root, MeshComponent{mesh});
    CHECK(ctx, FitAssetThumbnailCamera(world, registry, entities, origin, center, eyeOffset));
    checkFraming({root, child});
    world.Get<MeshComponent>(root)->visible = false;
    world.Add<ActiveComponent>(child, ActiveComponent{false});
    CHECK(ctx, !FitAssetThumbnailCamera(world, registry, entities, origin, center, eyeOffset));
}

// Mixamo/Blender rigs: the armature object is scaled by 0.01 and the inverse bind matrices
// by 100. The model is drawn at full size, so it must be framed like the plain mesh.
static void TestAssetThumbnailSkinnedFraming(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterMeshRendererComponents(meta);
    RegisterAnimationComponents(meta);
    World world(meta);
    assets::AssetRegistry registry;
    auto asset = std::make_unique<assets::MeshAsset>();
    asset->submeshes.emplace_back().positions = {-0.75f, 0.f, -0.75f, 0.75f, 4.5f, 0.75f};
    const auto mesh = registry.GetOrAddMesh("thumbnail-rigged-column", std::move(asset));
    auto skeleton = std::make_unique<assets::SkeletonAsset>();
    auto& bone = skeleton->bones.emplace_back();
    bone.name = "Hips";
    bone.inverseBindMatrix = math::Mat4::Scaling(math::Vec3{100.f, 100.f, 100.f});
    const SkeletonHandle skeletonHandle = registry.skeletons.Add(std::move(skeleton));

    const auto add = [&](const char* name, EntityID parent) {
        const EntityID entity = world.CreateEntity();
        world.Add<NameComponent>(entity).name = name;
        world.Add<TransformComponent>(entity);
        world.Add<WorldTransformComponent>(entity);
        if (parent.IsValid())
            world.Add<ParentComponent>(entity, ParentComponent{parent});
        return entity;
    };
    const EntityID armature = add("Armature", NULL_ENTITY);
    world.Get<TransformComponent>(armature)->localScale = {0.01f, 0.01f, 0.01f};
    (void)add("Hips", armature);
    const EntityID body = add("Body", armature);
    world.Add<MeshComponent>(body, MeshComponent{mesh});
    world.Add<engine::SkinComponent>(body).skeleton = skeletonHandle;
    const EntityID plain = add("Plain", NULL_ENTITY);
    world.Add<MeshComponent>(plain, MeshComponent{mesh});

    TransformSystem transforms;
    transforms.Update(world);
    renderer::null_backend::NullDevice device;
    engine::addons::animation::SkinningSystem skinning(device, &registry);
    skinning.Upload(world);

    math::Vec3 center{}, eye{}, plainCenter{}, plainEye{};
    CHECK(ctx, FitAssetThumbnailCamera(world, registry, std::vector<EntityID>{plain}, {}, plainCenter, plainEye));
    CHECK(ctx, FitAssetThumbnailCamera(world, registry, std::vector<EntityID>{armature, body}, {}, center, eye));
    CHECK(ctx, (center - plainCenter).Length() < 0.01f);
    CHECK(ctx, (eye - plainEye).Length() < 0.01f);
}

static std::string ReadWholeFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

static void TestAssetReferenceRelocation(test::TestContext& ctx)
{
    using Result = std::optional<std::string>;
    const AssetPathRelocation material{"Materials/Gr\xC3\xBCn.mat", "Materials/Blau \xC3\xA4.mat", false};
    CHECK(ctx, RelocateAssetReference("Materials/Gr\xC3\xBCn.mat", material) == Result("Materials/Blau \xC3\xA4.mat"));
    CHECK(ctx, RelocateAssetReference("Materials\\Gr\xC3\xBCn.mat", material) == Result("Materials/Blau \xC3\xA4.mat"));
    CHECK(ctx, !RelocateAssetReference("Materials/Gr\xC3\xBCn.mats", material));
    CHECK(ctx, !RelocateAssetReference("Other/Materials/Gr\xC3\xBCn.mat", material));

    const AssetPathRelocation model{"Models/W\xC3\xBCrfel.glb", "Models/Kugel.glb", false};
    CHECK(ctx, RelocateAssetReference("Models/W\xC3\xBCrfel.glb#mesh/0", model) == Result("Models/Kugel.glb#mesh/0"));
    CHECK(ctx, !RelocateAssetReference("Models/W\xC3\xBCrfel.glb.clips", model));
    CHECK(ctx, !RelocateAssetReference("Models/W\xC3\xBCrfel.glb/x", model));

    const AssetPathRelocation folder{"Models", "Modelle \xC3\xBC", true};
    CHECK(ctx, RelocateAssetReference("Models/sub/a.glb#mesh/1", folder) == Result("Modelle \xC3\xBC/sub/a.glb#mesh/1"));
    CHECK(ctx, RelocateAssetReference("Models", folder) == Result("Modelle \xC3\xBC"));
    CHECK(ctx, !RelocateAssetReference("Models2/a.glb", folder));

    // Unrelated bytes (spacing, number formatting, unknown keys) stay as written;
    // a prefab baseline stored as a JSON string is rewritten inside.
    const std::string json =
        "{\n  \"mesh\":\"Models/W\xC3\xBCrfel.glb#mesh/0\",  \"keep\": [1, 2.50, \"x\"],\n"
        "  \"baseline\": \"{\\n  \\\"mesh\\\": \\\"Models/W\xC3\xBCrfel.glb#mesh/0\\\"\\n}\"\n}";
    const std::string expected =
        "{\n  \"mesh\":\"Models/Kugel.glb#mesh/0\",  \"keep\": [1, 2.50, \"x\"],\n"
        "  \"baseline\": \"{\\n  \\\"mesh\\\": \\\"Models/Kugel.glb#mesh/0\\\"\\n}\"\n}";
    CHECK(ctx, RelocateJsonAssetReferences(json, model) == Result(expected));
    CHECK(ctx, !RelocateJsonAssetReferences("{\"mesh\":\"Models/Other.glb\"}", model));
    CHECK(ctx, !RelocateJsonAssetReferences("Models/W\xC3\xBCrfel.glb is not JSON", model));
}

static void TestAssetFileHistory(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path project = fs::absolute("out/asset-file-history");
    fs::remove_all(project);
    const fs::path assets = project / "Assets";
    const std::string green = "Materials/Gr\xC3\xBCn.mat";
    const std::string blue = "Materials/Blau \xC3\xA4.mat";
    const std::string cube = "Models/W\xC3\xBCrfel.glb";
    const std::string sphere = "Models/Kugel.glb";
    const std::string tone = "Audio/T\xC3\xB6n.wav";
    const std::string sounds = "Kl\xC3\xA4nge";
    const auto at = [&](const std::string& rel) { return assets / PathFromUtf8(rel); };
    const auto write = [&](const std::string& rel, const std::string& text) {
        fs::create_directories(at(rel).parent_path());
        std::ofstream(at(rel), std::ios::binary) << text;
    };
    const auto read = [&](const std::string& rel) { return ReadWholeFile(at(rel)); };
    const auto exists = [&](const std::string& rel) { return fs::exists(at(rel)); };
    const auto has = [](const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; };

    write(green, "{\"type\":\"material\"}");
    write(cube, "glb");
    write(cube + ".clips", "{\"kromclips\":1}");
    write(tone, "wav");
    const std::string scene =
        "{\n  \"material\": \"" + green + "\",\n  \"mesh\": \"" + cube + "#mesh/0\",\n"
        "  \"baseline\": \"{\\n  \\\"mesh\\\": \\\"" + cube + "#mesh/0\\\"\\n}\",\n  \"value\": 1.50\n}\n";
    write("Scenes/Level.json", scene);
    const std::string prefab = "{\"material\":\"" + green + "\"}";
    write("Prefabs/Teil.prefab", prefab);

    auto meta = CreateEditorCommandsRegistry();
    RegisterMeshRendererComponents(meta);
    RegisterAudioComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(assets);
    EditorState state;
    AssetBrowserState browser;
    state.assetBrowser = &browser;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.assetPipeline = &pipeline;
    editor.currentProjectRoot = PathToUtf8(project);
    state.selectedMaterialAssetPath = green;
    browser.selectedPath = at(green);
    const EntityID speaker = world.CreateEntity();
    AudioSourceComponent audio{};
    audio.clipPath = tone;
    world.Add<AudioSourceComponent>(speaker, audio);

    write("Scenes/Other.kscene", R"({"prefab":"Prefabs/Teil.prefab","clip":"Audio/Missing.wav"})");
    write("Audio/Second.wav", "sound");
    write("Audio/Test.json", R"({"clip":"Audio/Second.wav","other":")" + tone + R"("})");
    const auto usage = InspectReferences(editor, at(green));
    CHECK(ctx, usage.references.contains("Scenes/Other.kscene"));
    CHECK(ctx, !usage.missing.empty());
    const auto preview = InspectReferences(editor, at(tone), "Audio/Second.wav");
    CHECK_EQ(ctx, preview.live.size(), 1u);
    CHECK(ctx, ReplaceReferences(editor, preview));
    CHECK_EQ(ctx, world.Get<AudioSourceComponent>(speaker)->clipPath, std::string("Audio/Second.wav"));
    CHECK(ctx, !has(read("Audio/Test.json"), tone));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<AudioSourceComponent>(speaker)->clipPath, tone);
    CHECK(ctx, has(read("Audio/Test.json"), tone) && has(read("Audio/Test.json"), "Second.wav"));
    CHECK(ctx, RedoEditorHistory(editor) && UndoEditorHistory(editor));
    ClearEditorHistory(state);
    write("Audio/Test.json", "{}");
    CHECK(ctx, !ReplaceReferences(editor, preview));
    CHECK_EQ(ctx, read("Audio/Test.json"), std::string("{}"));

    write("Textures/old mask.png", "a");
    write("Textures/new mask.png", "b");
    const std::string originalMaterial =
        "# original\r\ntemplate custom\r\nbaseColorTexture Textures/old mask.png  \r\n"
        "texture sample Textures/old mask.png\r\n"
        "graphNode 7 0 0 0 1 1 1 0 0 \"Textures/old mask.png\" 0 1 1\r\n";
    write("Materials/Live.mat", originalMaterial);
    state.selectedMaterialAssetPath = "Materials/Live.mat";
    state.selectedMaterialAssetLoaded = state.selectedMaterialAssetDirty = true;
    state.selectedMaterialAssetData.normalTexture.path = "Textures/old mask.png";
    state.selectedMaterialAssetData.roughnessFactor = 0.37f;
    const auto unbound = world.CreateEntity();
    world.Add<MeshComponent>(unbound, MeshComponent{});
    state.environmentTexturePath = "Textures/old mask.png";
    auto replace = InspectReferences(editor, at("Textures/old mask.png"), "Textures/new mask.png");
    CHECK(ctx, ReplaceReferences(editor, replace));
    CHECK(ctx, !world.Has<MaterialComponent>(unbound));
    CHECK_EQ(ctx, state.environmentTexturePath, std::string("Textures/new mask.png"));
    state.environmentTexturePath = "Textures/other.png";
    CHECK(ctx, !UndoEditorHistory(editor));
    CHECK_EQ(ctx, state.environmentTexturePath, std::string("Textures/other.png"));
    state.environmentTexturePath = "Textures/new mask.png";
    const auto replacedBytes = read("Materials/Live.mat");
    write("Materials/Live.mat", replacedBytes + "# other editor");
    CHECK(ctx, !UndoEditorHistory(editor));
    CHECK_EQ(ctx, read("Materials/Live.mat"), replacedBytes + "# other editor");
    CHECK_EQ(ctx, state.environmentTexturePath, std::string("Textures/new mask.png"));
    write("Materials/Live.mat", replacedBytes);
    CHECK(ctx, !has(read("Materials/Live.mat"), "old mask"));
    CHECK_EQ(ctx, state.selectedMaterialAssetData.normalTexture.path, std::string("Textures/new mask.png"));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, state.environmentTexturePath, std::string("Textures/old mask.png"));
    state.environmentTexturePath.clear();
    CHECK_EQ(ctx, read("Materials/Live.mat"), originalMaterial);
    CHECK(ctx, state.selectedMaterialAssetDirty && state.selectedMaterialAssetData.roughnessFactor == 0.37f);
    CHECK_EQ(ctx, state.selectedMaterialAssetData.normalTexture.path, std::string("Textures/old mask.png"));
    state.selectedMaterialAssetLoaded = state.selectedMaterialAssetDirty = false;
    state.selectedMaterialAssetPath = green;
    ClearEditorHistory(state);
    const auto demo = fs::path(__FILE__).parent_path().parent_path() / "projects/DemoProject/Assets";
    if (fs::exists(demo / "Materials/AlphaCut.mat"))
    {
        pipeline.SetAssetRoot(demo);
        auto sample = InspectReferences(editor, "Textures/alpha_mask.png");
        CHECK(ctx, sample.references.contains("Materials/AlphaCut.mat"));
        for (const auto& failed : sample.unreadable) std::cerr << failed << "\n";
        CHECK(ctx, sample.unreadable.empty());
        pipeline.SetAssetRoot(assets);
    }

    // Invalid preparation cannot move files or leave a partial history entry.
    const fs::path outside = project / "outside.mat";
    CHECK(ctx, !MoveEditorAssetPath(editor, at(green), assets / ".." / "outside.mat"));
    CHECK(ctx, exists(green) && !fs::exists(outside));
    CHECK_EQ(ctx, read("Scenes/Level.json"), scene);
    CHECK_EQ(ctx, state.selectedMaterialAssetPath, green);
    CHECK(ctx, !CanUndoEditorHistory(state) && !CanRedoEditorHistory(state));
    CHECK(ctx, !editor.lastFileMessage.empty());
    std::ofstream(outside, std::ios::binary) << "outside";
    CHECK(ctx, !MoveEditorAssetPath(editor, outside, at("Materials/Outside.mat")));
    CHECK(ctx, fs::exists(outside) && !exists("Materials/Outside.mat"));
    CHECK(ctx, !CanUndoEditorHistory(state) && !CanRedoEditorHistory(state));

    // Rename: scene, prefab, selection and browser follow; undo restores the bytes.
    CHECK(ctx, MoveEditorAssetPath(editor, at(green), at(blue), "history.rename_asset"));
    CHECK(ctx, !exists(green) && exists(blue));
    CHECK(ctx, has(read("Scenes/Level.json"), blue) && !has(read("Scenes/Level.json"), green));
    CHECK_EQ(ctx, read("Prefabs/Teil.prefab"), "{\"material\":\"" + blue + "\"}");
    CHECK_EQ(ctx, state.selectedMaterialAssetPath, blue);
    CHECK(ctx, browser.selectedPath == at(blue));
    CHECK_EQ(ctx, GetUndoEditorHistoryLabel(state), std::string(Translate("history.rename_asset")));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, exists(green) && !exists(blue));
    CHECK_EQ(ctx, read("Scenes/Level.json"), scene);
    CHECK_EQ(ctx, read("Prefabs/Teil.prefab"), prefab);
    CHECK_EQ(ctx, state.selectedMaterialAssetPath, green);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK(ctx, !exists(green) && exists(blue) && has(read("Prefabs/Teil.prefab"), blue));

    // A taken destination changes nothing and records nothing.
    write("Materials/Rot.mat", "rot");
    editor.lastFileMessage.clear();
    CHECK(ctx, !MoveEditorAssetPath(editor, at(blue), at("Materials/Rot.mat"), "history.rename_asset"));
    CHECK(ctx, exists(blue) && read("Materials/Rot.mat") == "rot" && has(read("Prefabs/Teil.prefab"), blue));
    CHECK(ctx, !editor.lastFileMessage.empty());
    CHECK(ctx, !CanRedoEditorHistory(state));
    CHECK(ctx, UndoEditorHistory(editor) && exists(green));
    CHECK(ctx, RedoEditorHistory(editor) && exists(blue));

    // A model takes its clip settings along; references keep their fragment.
    CHECK(ctx, MoveEditorAssetPath(editor, at(cube), at(sphere)));
    CHECK(ctx, exists(sphere) && exists(sphere + ".clips") && !exists(cube) && !exists(cube + ".clips"));
    CHECK(ctx, has(read("Scenes/Level.json"), "\"mesh\": \"" + sphere + "#mesh/0\""));
    CHECK(ctx, has(read("Scenes/Level.json"), "\\\"" + sphere + "#mesh/0\\\""));

    // Folder move: live component paths are part of the same undo step.
    CHECK(ctx, MoveEditorAssetPath(editor, assets / "Audio" / ".", at(sounds)));
    CHECK(ctx, exists(sounds + "/T\xC3\xB6n.wav") && !exists("Audio"));
    CHECK_EQ(ctx, world.Get<AudioSourceComponent>(speaker)->clipPath, sounds + "/T\xC3\xB6n.wav");
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, exists(tone) && !exists(sounds));
    CHECK_EQ(ctx, world.Get<AudioSourceComponent>(speaker)->clipPath, tone);
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<AudioSourceComponent>(speaker)->clipPath, sounds + "/T\xC3\xB6n.wav");

    // Delete keeps the folder in the trash until the history entry is released.
    const fs::path trash = project / "editor" / ".history-trash";
    CHECK(ctx, DeleteEditorAssetPath(editor, assets / "Prefabs"));
    CHECK(ctx, !exists("Prefabs") && fs::exists(trash) && !fs::is_empty(trash));
    CHECK(ctx, UndoEditorHistory(editor) && has(read("Prefabs/Teil.prefab"), blue));
    CHECK(ctx, RedoEditorHistory(editor) && !exists("Prefabs"));
    write("Prefabs/Teil.prefab", "neu");
    CHECK(ctx, !UndoEditorHistory(editor));
    CHECK(ctx, CanUndoEditorHistory(state) && read("Prefabs/Teil.prefab") == "neu");
    fs::remove_all(at("Prefabs"));
    CHECK(ctx, UndoEditorHistory(editor) && has(read("Prefabs/Teil.prefab"), blue));
    CHECK(ctx, RedoEditorHistory(editor) && !exists("Prefabs"));

    ClearEditorHistory(state);
    CHECK(ctx, !fs::exists(trash));
    CHECK(ctx, !exists("Prefabs") && exists(blue) && exists(sphere));
    fs::remove_all(project);
}

static void TestThumbnailDiskCache(test::TestContext& ctx)

{

    const std::filesystem::path project = std::filesystem::temp_directory_path() / "krom_thumbnail_test";

    std::error_code ec;

    std::filesystem::remove_all(project, ec);

    std::filesystem::create_directories(project / "Assets" / "Materials", ec);

    auto touch = [&](const char* rel) {

        std::ofstream(project / "Assets" / rel) << "x";

    };

    touch("Materials/rot.mat");

    touch("Materials/blau.mat");



    std::vector<uint8_t> pixels(4u * 4u * 4u, 0u);

    for (size_t i = 0u; i < pixels.size(); ++i)

        pixels[i] = static_cast<uint8_t>(i);



    // Old lighting and camera settings and images saved before their shaders were
    // compiled are invalid even when the source asset did not change.
    for (const char* path : {"Materials/rot.mat", "tower.prefab", "tower.glb", "tower.gltf"})
    {
        CHECK(ctx, SaveCachedThumbnail(project, path, 111u, 4u, 4u, pixels));
        std::fstream old(ThumbnailCacheFile(project, path), std::ios::binary | std::ios::in | std::ios::out);
        const uint32_t oldVersion = std::string_view(path).starts_with("tower") ? 6u : 5u;
        old.seekp(4);
        old.write(reinterpret_cast<const char*>(&oldVersion), sizeof(oldVersion));
        old.close();
        uint32_t oldWidth = 0u, oldHeight = 0u;
        std::vector<uint8_t> oldPixels;
        CHECK(ctx, !LoadCachedThumbnail(project, path, 111u, oldWidth, oldHeight, oldPixels));
    }
    RemoveCachedThumbnail(project, "tower.prefab");
    RemoveCachedThumbnail(project, "tower.glb");
    RemoveCachedThumbnail(project, "tower.gltf");
    CHECK(ctx, SaveCachedThumbnail(project, "Materials/rot.mat", 111u, 4u, 4u, pixels));

    CHECK(ctx, !SaveCachedThumbnail(project, "Materials/rot.mat", 111u, 4u, 5u, pixels));   // Groesse passt nicht

    uint32_t w = 0u, h = 0u;

    std::vector<uint8_t> loaded;

    CHECK(ctx, LoadCachedThumbnail(project, "Materials/rot.mat", 111u, w, h, loaded));

    CHECK(ctx, w == 4u && h == 4u && loaded == pixels);

    CHECK(ctx, !LoadCachedThumbnail(project, "Materials/rot.mat", 222u, w, h, loaded));    // Asset geaendert

    CHECK(ctx, !LoadCachedThumbnail(project, "Materials/blau.mat", 111u, w, h, loaded));   // nie gespeichert



    // Geaendertes Asset ueberschreibt sein Bild (keine zweite Datei).

    CHECK(ctx, SaveCachedThumbnail(project, "Materials/rot.mat", 222u, 4u, 4u, pixels));

    size_t files = 0u;

    for (const auto& entry : std::filesystem::directory_iterator(ThumbnailCacheDir(project), ec))

        files += entry.path().extension() == ".kthumb" ? 1u : 0u;

    CHECK_EQ(ctx, files, 1u);



    // Umbenennen nimmt das Bild mit, Loeschen entfernt es.

    RenameCachedThumbnail(project, "Materials/rot.mat", "Materials/gruen.mat");

    CHECK(ctx, !std::filesystem::exists(ThumbnailCacheFile(project, "Materials/rot.mat")));

    CHECK(ctx, LoadCachedThumbnail(project, "Materials/gruen.mat", 222u, w, h, loaded));

    RemoveCachedThumbnail(project, "Materials/gruen.mat");

    CHECK(ctx, !std::filesystem::exists(ThumbnailCacheFile(project, "Materials/gruen.mat")));



    // Aufraeumen: Bild ohne Asset fliegt, Bild mit Asset bleibt.

    CHECK(ctx, SaveCachedThumbnail(project, "Materials/blau.mat", 5u, 4u, 4u, pixels));

    CHECK(ctx, SaveCachedThumbnail(project, "Materials/weg.mat", 5u, 4u, 4u, pixels));

    CHECK_EQ(ctx, CleanupThumbnailCache(project), 1u);

    CHECK(ctx, std::filesystem::exists(ThumbnailCacheFile(project, "Materials/blau.mat")));

    CHECK(ctx, !std::filesystem::exists(ThumbnailCacheFile(project, "Materials/weg.mat")));



    // Obergrenze: zu klein -> auch gueltige Bilder werden entfernt.

    CHECK_EQ(ctx, CleanupThumbnailCache(project, 10u), 1u);

    CHECK(ctx, !std::filesystem::exists(ThumbnailCacheFile(project, "Materials/blau.mat")));



    // Verkleinern: 2x2-Bloecke werden gemittelt.

    const std::vector<uint8_t> small = DownscaleRgba(std::vector<uint8_t>{

        0, 0, 0, 255,   100, 0, 0, 255,

        0, 0, 0, 255,   100, 0, 0, 255}, 2u, 2u, 2u);

    CHECK(ctx, small.size() == 4u && small[0] == 50u && small[3] == 255u);

    std::filesystem::remove_all(project, ec);

}



static void TestParticlePrefabLiveLink(test::TestContext& ctx)

{

    auto components = CreateEditorCommandsRegistry();

    RegisterParticleComponents(components);

    RegisterPrefabInstanceComponent(components);

    World world(components);

    MaterialSystem materials;

    assets::AssetRegistry registry;

    EditorState state;

    auto editor = CreateEditorContext(world, materials, registry, state);

    const auto directory = std::filesystem::temp_directory_path() /

        ("krom-prefab-link-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    std::filesystem::create_directories(directory);

    const auto path = directory / "Particles.prefab";

    const EntityID root = world.CreateEntity();

    world.Add<NameComponent>(root, NameComponent{"PlacedParticles"});

    world.Add<TransformComponent>(root);

    world.Get<TransformComponent>(root)->localPosition = {4, 2, 7};

    world.Add<WorldTransformComponent>(root);

    world.Add<EditorHierarchyComponent>(root, EditorHierarchyComponent{0});

    world.Add<EditorSceneTagComponent>(root, EditorSceneTagComponent{"TestScene"});

    ParticleEmitterComponent emitter{};

    emitter.burstCount = 10;

    world.Add<ParticleEmitterComponent>(root, emitter);

    const auto prefab = engine::addons::prefab::BuildPrefabFromWorldEntity(world, root, "Particles", &registry);

    std::string error;

    CHECK(ctx, engine::addons::prefab::SavePrefabToFile(prefab, path, &error));

    world.Add<PrefabInstanceComponent>(root, PrefabInstanceComponent{PathToUtf8(path), true});

    state.selectedEntity = root;

    // Undo/Redo snapshots must preserve the live link as well.

    BeginPendingSceneEdit(editor, "particle-test", "Particle edit");

    world.Get<ParticleEmitterComponent>(root)->burstCount = 11;

    CommitPendingSceneEdit(editor, "particle-test");

    CHECK(ctx, UndoEditorHistory(editor));

    CHECK(ctx, EnterPrefabMode(editor, path));

    const EntityID editingRoot = PrefabModeRootEntity(editor);

    CHECK(ctx, editingRoot.IsValid());

    if (auto* editing = world.Get<ParticleEmitterComponent>(editingRoot))

        editing->burstCount = 77;

    else CHECK(ctx, false);

    CHECK(ctx, ExitPrefabMode(editor));

    unsigned instances = 0;

    world.ForEachAlive([&](EntityID entity) {

        const auto* link = world.Get<PrefabInstanceComponent>(entity);

        if (!link) return;

        ++instances;

        CHECK(ctx, link->prefabAssetPath == PathToUtf8(path));

        const auto* updated = world.Get<ParticleEmitterComponent>(entity);

        CHECK(ctx, updated && updated->burstCount == 77);

        const auto* transform = world.Get<TransformComponent>(entity);

        CHECK(ctx, transform && transform->localPosition.x == 4 && transform->localPosition.z == 7);

        const auto* tag = world.Get<EditorSceneTagComponent>(entity);

        CHECK(ctx, tag && tag->sceneName == "TestScene");

        const auto* hierarchy = world.Get<EditorHierarchyComponent>(entity);

        CHECK(ctx, hierarchy && hierarchy->order == 0);

        CHECK(ctx, state.selectedEntity == entity);

    });

    CHECK_EQ(ctx, instances, 1u);

    std::error_code ec;

    std::filesystem::remove_all(directory, ec);

}



static void TestTransformClipboardCoordinateSpaces(test::TestContext& ctx)

{

    auto meta = CreateEditorCommandsRegistry(); World world(meta);

    MaterialSystem materials; assets::AssetRegistry assets; EditorState state;

    auto editor = CreateEditorContext(world, materials, assets, state);

    ClearEditorHistory(state);

    auto make = [&](const char* name, EntityID parent, math::Vec3 position, math::Vec3 scale) {

        const auto entity = world.CreateEntity();

        world.Add<NameComponent>(entity, NameComponent{name});

        TransformComponent t; t.localPosition = position; t.localScale = scale;

        world.Add<TransformComponent>(entity, t); world.Add<WorldTransformComponent>(entity);

        world.Add<EditorHierarchyComponent>(entity);

        if (parent.IsValid()) world.Add<ParentComponent>(entity, ParentComponent{parent});

        return entity;

    };

    const auto parentA = make("ParentA", NULL_ENTITY, {10.f, 2.f, 3.f}, {2.f, 3.f, 4.f});

    const auto parentB = make("ParentB", NULL_ENTITY, {-5.f, -7.f, 4.f}, {3.f, 4.f, 5.f});

    world.Get<TransformComponent>(parentA)->localRotation = math::Quat::FromEulerDeg(0.f, 90.f, 0.f);

    world.Get<TransformComponent>(parentB)->localRotation = math::Quat::FromEulerDeg(0.f, -30.f, 0.f);

    const auto source = make("Source", parentA, {1.f, 2.f, 3.f}, {1.f, 2.f, 3.f});

    const auto target = make("Target", parentB, {4.f, 5.f, 6.f}, {.5f, .75f, 1.25f});

    world.Get<TransformComponent>(source)->localRotation = math::Quat::FromEulerDeg(0.f, 0.f, 45.f);

    world.Get<TransformComponent>(target)->localRotation = math::Quat::FromEulerDeg(20.f, 0.f, 0.f);

    TransformSystem transforms; transforms.Update(world);

    auto near = [](float a, float b) { return std::fabs(a-b) < 0.0001f; };

    auto sameVector = [&](math::Vec3 a, math::Vec3 b) { return near(a.x,b.x) && near(a.y,b.y) && near(a.z,b.z); };

    const auto originalLocal = *world.Get<TransformComponent>(target);

    const auto sourceWorld = *world.Get<WorldTransformComponent>(source);

    // Copy directly after an edit, before the render-frame world cache updates.

    world.Get<TransformComponent>(source)->localPosition.x += 1.f;

    const auto parentWorld = *world.Get<WorldTransformComponent>(parentA);

    const auto localPosition = world.Get<TransformComponent>(source)->localPosition;

    const auto freshPosition = parentWorld.position + parentWorld.rotation.Rotate(

        {localPosition.x*parentWorld.scale.x, localPosition.y*parentWorld.scale.y, localPosition.z*parentWorld.scale.z});

    state.transformSpace = EditorTransformSpace::World;

    CHECK(ctx, CopyTransformToClipboard(editor, source, TransformClipboardPart::Position));

    state.transformSpace = EditorTransformSpace::Local;

    CHECK(ctx, CopyTransformToClipboard(editor, source, TransformClipboardPart::Scale));

    CHECK(ctx, PasteTransformFromClipboard(editor, target, TransformClipboardPart::Position));

    transforms.Update(world);

    CHECK(ctx, sameVector(world.Get<WorldTransformComponent>(target)->position, freshPosition));

    CHECK(ctx, sameVector(world.Get<TransformComponent>(target)->localScale, originalLocal.localScale));

    CHECK(ctx, sameVector(world.Get<TransformComponent>(target)->localRotation.Rotate({1.f,0.f,0.f}), originalLocal.localRotation.Rotate({1.f,0.f,0.f})));

    // Position and scale retain separate copy-time coordinate spaces.

    state.transformSpace = EditorTransformSpace::World;

    CHECK(ctx, PasteTransformFromClipboard(editor, target, TransformClipboardPart::Scale));

    CHECK(ctx, sameVector(world.Get<TransformComponent>(target)->localScale, world.Get<TransformComponent>(source)->localScale));

    CHECK(ctx, CopyTransformToClipboard(editor, source, TransformClipboardPart::Rotation));

    state.transformSpace = EditorTransformSpace::Local;

    CHECK(ctx, PasteTransformFromClipboard(editor, target, TransformClipboardPart::Rotation));

    transforms.Update(world);

    CHECK(ctx, sameVector(world.Get<WorldTransformComponent>(target)->rotation.Rotate({1.f,0.f,0.f}), sourceWorld.rotation.Rotate({1.f,0.f,0.f})));

    // Full component copy uses World as well and remains a snapshot.

    state.transformSpace = EditorTransformSpace::World;

    world.Get<TransformComponent>(source)->dirty = true; transforms.Update(world);

    const auto expected = *world.Get<WorldTransformComponent>(source);

    CopyComponentToClipboard<TransformComponent>(editor, source, "Transform");

    world.Get<TransformComponent>(source)->localPosition.x += 100.f;

    state.transformSpace = EditorTransformSpace::Local;

    CHECK(ctx, PasteTransformFromClipboard(editor, target));

    transforms.Update(world);

    const auto pasted = *world.Get<WorldTransformComponent>(target);

    CHECK(ctx, sameVector(pasted.position, expected.position));

    CHECK(ctx, sameVector(pasted.scale, expected.scale));

    CHECK(ctx, sameVector(pasted.rotation.Rotate({0.f,0.f,1.f}), expected.rotation.Rotate({0.f,0.f,1.f})));

    // Explicit Local copying stays relative to the destination's own parent.

    const auto beforeLocalPaste = world.Get<TransformComponent>(target)->localPosition;

    CHECK(ctx, CopyTransformToClipboard(editor, source, TransformClipboardPart::Position));

    state.transformSpace = EditorTransformSpace::World;

    CHECK(ctx, PasteTransformFromClipboard(editor, target, TransformClipboardPart::Position));

    CHECK(ctx, sameVector(world.Get<TransformComponent>(target)->localPosition, world.Get<TransformComponent>(source)->localPosition));

    CHECK(ctx, UndoEditorHistory(editor));

    const auto restored = FindByName(world, "Target");

    CHECK(ctx, restored.IsValid());

    CHECK(ctx, sameVector(world.Get<TransformComponent>(restored)->localPosition, beforeLocalPaste));

    CHECK(ctx, RedoEditorHistory(editor));

    CHECK(ctx, sameVector(world.Get<TransformComponent>(FindByName(world, "Target"))->localPosition,

                          world.Get<TransformComponent>(FindByName(world, "Source"))->localPosition));

}



static void TestTypedPropertyClipboardAndUndo(test::TestContext& ctx)

{

    auto meta = CreateEditorCommandsRegistry(); RegisterPhysicsComponents(meta);

    World world(meta); MaterialSystem materials; assets::AssetRegistry assets; EditorState state;

    auto editor = CreateEditorContext(world, materials, assets, state); ClearEditorHistory(state);

    const auto entity = world.CreateEntity(); world.Add<NameComponent>(entity, NameComponent{"PropertyTarget"});

    world.Add<TransformComponent>(entity); world.Add<RigidBodyComponent>(entity).mass = 2.f;

    const float copied = 7.f; value_ui::Copy("float", &copied, sizeof(copied));

    bool boolean = false;

    CHECK(ctx, !value_ui::Paste("bool", &boolean, sizeof(boolean)));

    CHECK(ctx, !boolean);

    std::array<float,4> color{.1f,.2f,.3f,.4f}, destination{};

    value_ui::Copy("color4", color.data(), sizeof(color));

    CHECK(ctx, !value_ui::Paste("float4", destination.data(), sizeof(destination)));

    CHECK(ctx, value_ui::Paste("color4", destination.data(), sizeof(destination)));

    CHECK(ctx, destination == color);

    value_ui::CopyText("asset-texture", "Textures/test.png");

    std::string reference = "Textures/old.png";

    CHECK(ctx, !value_ui::PasteText("asset-material", reference));

    CHECK(ctx, value_ui::PasteText("asset-texture", reference));

    CHECK_EQ(ctx, reference, std::string("Textures/test.png"));

    value_ui::Copy("float", &copied, sizeof(copied));

    int before = 0, after = 0;

    const auto key = MakeEditHistoryKey(entity, "property.paste");

    {

        value_ui::Scope scope([&] { ++before; BeginPendingSceneEdit(editor,key,"Wert eingefuegt"); },

                              [&] { ++after; CommitPendingSceneEdit(editor,key); });

        CHECK(ctx, value_ui::Paste("float", &world.Get<RigidBodyComponent>(entity)->mass, sizeof(float)));

    }

    CHECK_EQ(ctx, before, 1); CHECK_EQ(ctx, after, 1);

    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(entity)->mass, 7.f);

    CHECK(ctx, UndoEditorHistory(editor));

    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(FindByName(world,"PropertyTarget"))->mass, 2.f);

    CHECK(ctx, RedoEditorHistory(editor));

    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(FindByName(world,"PropertyTarget"))->mass, 7.f);

    ClearEditorHistory(state);

    const auto current = FindByName(world,"PropertyTarget");

    world.Get<RigidBodyComponent>(current)->mass = 2.f;

    const auto nativeKey = MakeEditHistoryKey(current,"native.mass");

    float editedMass = 2.f;

    value_ui::Copy("float", &copied, sizeof(copied));

    {

        value_ui::Scope scope([&] { BeginPendingSceneEdit(editor,key,"Wert eingefuegt"); },

                              [&] { CommitPendingSceneEdit(editor,key); });

        CHECK(ctx, value_ui::Paste("float",&editedMass,sizeof(float)));

        BeginPendingSceneEdit(editor,nativeKey,"Masse geaendert");

        world.Get<RigidBodyComponent>(current)->mass = editedMass;

        CommitPendingSceneEdit(editor,nativeKey);

    }

    CHECK(ctx, UndoEditorHistory(editor));

    CHECK_EQ(ctx, world.Get<RigidBodyComponent>(FindByName(world,"PropertyTarget"))->mass, 2.f);

    CHECK(ctx, !CanUndoEditorHistory(state));

    ClearEditorHistory(state);

    const math::Vec4 oldColor{.2f,.3f,.4f,1.f}, newColor{.6f,.7f,.8f,.5f};

    state.selectedMaterialAssetData.baseColorFactor = newColor;

    RecordEditorValueChange(editor,"Materialwert eingefuegt",

        [&] { state.selectedMaterialAssetData.baseColorFactor = oldColor; },

        [&] { state.selectedMaterialAssetData.baseColorFactor = newColor; });

    CHECK(ctx, UndoEditorHistory(editor)); CHECK(ctx, state.selectedMaterialAssetData.baseColorFactor == oldColor);

    CHECK(ctx, RedoEditorHistory(editor)); CHECK(ctx, state.selectedMaterialAssetData.baseColorFactor == newColor);

    ClearEditorHistory(state);

}



static void TestPropertyLabelContextMenu(test::TestContext& ctx)

{

    auto* previous = ImGui::GetCurrentContext();

    auto* gui = ImGui::CreateContext();

    auto& io = ImGui::GetIO(); io.DisplaySize = {640.f,480.f}; io.DeltaTime = 1.f/60.f;

    unsigned char* pixels = nullptr; int width = 0, height = 0;

    io.Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);

    io.IniFilename = nullptr;

    float source = 8.f, target = .2f;

    ImVec2 sourceLabel{}, targetLabel{}, sourceColorLabel{}, targetColorLabel{};

    std::array<float,4> sourceColor{.1f,.2f,.3f,.4f}, targetColor{.9f,.8f,.7f,1.f};

    int before = 0, after = 0;

    auto frame = [&]() {

        ImGui::NewFrame();

        {

            value_ui::Scope scope([&] { ++before; }, [&] { ++after; });

            ImGui::SetNextWindowPos({0.f,0.f}); ImGui::SetNextWindowSize({500.f,400.f});

            ImGui::Begin("Property label test",nullptr,ImGuiWindowFlags_NoSavedSettings);

            value_ui::TextUnformatted("Source");

            sourceLabel = ImGui::GetItemRectMin(); sourceLabel.x += 12.f; sourceLabel.y += 6.f;

            ImGui::SameLine(100.f); value_ui::DragFloat("##source",&source,1.f,0.f,10.f);

            value_ui::TextUnformatted("Target");

            targetLabel = ImGui::GetItemRectMin(); targetLabel.x += 12.f; targetLabel.y += 6.f;

            ImGui::SameLine(100.f); value_ui::DragFloat("##target",&target,1.f,0.f,5.f);

            value_ui::ColorEdit4("Base Color",sourceColor.data());

            sourceColorLabel = {ImGui::GetItemRectMax().x-ImGui::CalcTextSize("Base Color").x*.5f,

                                ImGui::GetItemRectMin().y+ImGui::GetFrameHeight()*.5f};

            value_ui::ColorEdit4("Other Color",targetColor.data());

            targetColorLabel = {ImGui::GetItemRectMax().x-ImGui::CalcTextSize("Other Color").x*.5f,

                                ImGui::GetItemRectMin().y+ImGui::GetFrameHeight()*.5f};

            ImGui::End();

        }

        ImGui::Render();

    };

    auto click = [&](ImVec2 point, int button) {

        io.AddMousePosEvent(point.x,point.y); frame();

        io.AddMouseButtonEvent(button,true); frame();

        io.AddMouseButtonEvent(button,false); frame();

    };

    frame(); frame();

    click(sourceLabel,ImGuiMouseButton_Right);

    CHECK(ctx, gui->OpenPopupStack.Size == 1);

    if (gui->OpenPopupStack.Size == 1 && gui->OpenPopupStack[0].Window)

    {

        const auto start = gui->OpenPopupStack[0].Window->DC.CursorStartPos;

        click({start.x+35.f,start.y+ImGui::GetFontSize()*.5f},ImGuiMouseButton_Left);

        CHECK(ctx, value_ui::Compatible("float",sizeof(float)));

        float snapshot = 0.f;

        if (value_ui::Compatible("float",sizeof(float))) std::memcpy(&snapshot,value_ui::Clipboard().bytes.data(),sizeof(float));

        CHECK_EQ(ctx, snapshot, 8.f);

        CHECK_EQ(ctx, before, 0);

        click(targetLabel,ImGuiMouseButton_Right);

        CHECK(ctx, gui->OpenPopupStack.Size == 1);

        if (gui->OpenPopupStack.Size == 1 && gui->OpenPopupStack[0].Window)

        {

            const auto destination = gui->OpenPopupStack[0].Window->DC.CursorStartPos;

            click({destination.x+35.f,destination.y+ImGui::GetTextLineHeightWithSpacing()+ImGui::GetFontSize()*.5f},ImGuiMouseButton_Left);

            CHECK_EQ(ctx, target, 5.f); // Target limit is respected on paste.

            CHECK_EQ(ctx, before, 1); CHECK_EQ(ctx, after, 1);

        }

    }

    click(sourceColorLabel,ImGuiMouseButton_Right);

    CHECK(ctx, gui->OpenPopupStack.Size == 1);

    if (gui->OpenPopupStack.Size == 1 && gui->OpenPopupStack[0].Window)

    {

        const auto start = gui->OpenPopupStack[0].Window->DC.CursorStartPos;

        click({start.x+35.f,start.y+ImGui::GetFontSize()*.5f},ImGuiMouseButton_Left);

        CHECK(ctx, value_ui::Compatible("color4",sizeof(sourceColor)));

        click(targetColorLabel,ImGuiMouseButton_Right);

        CHECK(ctx, gui->OpenPopupStack.Size == 1);

        if (gui->OpenPopupStack.Size == 1 && gui->OpenPopupStack[0].Window)

        {

            const auto destination = gui->OpenPopupStack[0].Window->DC.CursorStartPos;

            click({destination.x+35.f,destination.y+ImGui::GetTextLineHeightWithSpacing()+ImGui::GetFontSize()*.5f},ImGuiMouseButton_Left);

            CHECK(ctx, targetColor == sourceColor);

            CHECK_EQ(ctx, before, 2); CHECK_EQ(ctx, after, 2);

        }

    }

    ImGui::DestroyContext(gui); ImGui::SetCurrentContext(previous);

}



static void TestIndependentMaterialInstances(test::TestContext& ctx)

{

    auto meta = CreateEditorCommandsRegistry(); RegisterMeshRendererComponents(meta);

    World world(meta); MaterialSystem materials; assets::AssetRegistry registry; EditorState state;

    auto editor = CreateEditorContext(world, materials, registry, state);

    const auto first = world.CreateEntity(), second = world.CreateEntity();

    for (auto entity : {first, second})

    {

        world.Add<TransformComponent>(entity);

        world.Add<MeshComponent>(entity);

        MaterialComponent c; c.materialAssetPath = "shared.kmat";

        MaterialComponent::SlotOverride slot; slot.submeshIndex = 1; slot.materialAssetPath = "shared.kmat";

        c.slotOverrides.push_back(slot); world.Add<MaterialComponent>(entity, c);

    }

    assets::MaterialAsset asset; asset.uvScale = {5.f, 3.f}; asset.uvOffset = {.2f, .4f};
    asset.boxProjection = true;
    asset.boxTileSize = 0.5f;
    asset.clearcoatFactor = 0.75f;
    asset.normalScale = 1.5f;
    asset.normalMapOpenGL = true;
    asset.clearcoatRoughness = 0.25f;

    state.selectedMaterialAssetData = asset;

    CHECK(ctx, SetEntityMaterialOverride(editor, second, -1, asset));
    CHECK(ctx, !world.Get<MaterialComponent>(second)->materialOverrideSource.empty());
    ResetEntityMaterialOverride(editor, second, -1, "shared.kmat");
    CHECK(ctx, world.Get<MaterialComponent>(second)->materialOverrideSource.empty());

    CHECK(ctx, SetEntityMaterialOverride(editor, first, -1, asset));

    const auto source = world.Get<MaterialComponent>(first)->materialOverrideSource;

    CHECK(ctx, source.find("uvScale 5 3") != std::string::npos);

    assets::AssetPipeline pipeline(registry);

    const auto parsed = pipeline.LoadMaterialSource(source);

    CHECK(ctx, parsed.IsValid());

    CHECK_EQ(ctx, registry.materials.Get(parsed)->uvScale.x, 5.f);

    CHECK_EQ(ctx, registry.materials.Get(parsed)->uvScale.y, 3.f);

    CHECK(ctx, registry.materials.Get(parsed)->boxProjection);
    CHECK_EQ(ctx, registry.materials.Get(parsed)->BoxProjectionTileSize(), 0.5f);
    CHECK_EQ(ctx, registry.materials.Get(parsed)->ClearcoatStrength(), 0.75f);
    CHECK_EQ(ctx, registry.materials.Get(parsed)->ClearcoatRoughness(), 0.25f);

    const auto other = pipeline.LoadMaterialSource("template pbr-lit\nuvScale 2 2\n");

    CHECK_NE(ctx, parsed, other);

    CHECK_EQ(ctx, registry.materials.Get(parsed)->uvScale.x, 5.f);

    CHECK_EQ(ctx, registry.materials.Get(other)->uvScale.x, 2.f);

    CHECK(ctx, !registry.materials.Get(other)->boxProjection);
    // OpenGL normal maps reach the shaders as a negative strength; DirectX is the default and not written.
    CHECK(ctx, registry.materials.Get(parsed)->normalMapOpenGL);
    CHECK_EQ(ctx, registry.materials.Get(parsed)->PbrNormalStrength(), -1.5f);
    CHECK(ctx, !registry.materials.Get(other)->normalMapOpenGL);
    CHECK_EQ(ctx, registry.materials.Get(other)->PbrNormalStrength(), 1.f);
    CHECK(ctx, assets::SerializeMaterialProperties(*registry.materials.Get(other)).find("normalMapFormat") == std::string::npos);
    // No clear coat keys: no layer, and a material without one writes none.
    CHECK_EQ(ctx, registry.materials.Get(other)->ClearcoatStrength(), 0.f);
    CHECK(ctx, assets::SerializeMaterialProperties(*registry.materials.Get(other)).find("clearcoat") == std::string::npos);
    assets::MaterialAsset outOfRange;
    outOfRange.clearcoatFactor = 3.f;
    outOfRange.clearcoatRoughness = -1.f;
    CHECK_EQ(ctx, outOfRange.ClearcoatStrength(), 1.f);
    CHECK_EQ(ctx, outOfRange.ClearcoatRoughness(), 0.f);
    CHECK_EQ(ctx, registry.materials.Get(other)->BoxProjectionTileSize(), 0.f);

    CHECK(ctx, world.Get<MaterialComponent>(second)->materialOverrideSource.empty());

    CHECK_EQ(ctx, world.Get<MaterialComponent>(first)->materialAssetPath, std::string("shared.kmat"));

    CHECK(ctx, !state.selectedMaterialAssetDirty);

    CHECK(ctx, UndoEditorHistory(editor));

    EntityID a{}, b{};

    world.ForEachAlive([&](EntityID e) { if (!a.IsValid()) a=e; else b=e; });

    CHECK(ctx, world.Get<MaterialComponent>(a)->materialOverrideSource.empty());

    CHECK(ctx, world.Get<MaterialComponent>(b)->materialOverrideSource.empty());

    CHECK(ctx, RedoEditorHistory(editor));

    world.ForEachAlive([&](EntityID e) { if (!world.Get<MaterialComponent>(e)->materialOverrideSource.empty()) a=e; else b=e; });

    CHECK_EQ(ctx, world.Get<MaterialComponent>(a)->materialOverrideSource, source);

    CHECK(ctx, world.Get<MaterialComponent>(b)->materialOverrideSource.empty());

    asset.uvScale = {2.f, 7.f};

    CHECK(ctx, SetEntityMaterialOverride(editor, b, 1, asset));

    CHECK(ctx, world.Get<MaterialComponent>(b)->materialOverrideSource.empty());

    CHECK(ctx, world.Get<MaterialComponent>(b)->FindSlotOverride(1)->materialOverrideSource.find("uvScale 2 7") != std::string::npos);

    CHECK(ctx, world.Get<MaterialComponent>(a)->FindSlotOverride(1)->materialOverrideSource.empty());

    const auto copy = DuplicateEntity(editor, a);

    CHECK(ctx, copy.IsValid());

    asset.uvScale = {9.f, 9.f};

    CHECK(ctx, SetEntityMaterialOverride(editor, copy, -1, asset));

    CHECK_EQ(ctx, world.Get<MaterialComponent>(a)->materialOverrideSource, source);

}



static void TestAssetFolderTileNavigation(test::TestContext& ctx)
{
    const auto root=std::filesystem::absolute("out/asset-folder-click/fixture");
    std::filesystem::create_directories(root / "Child" / "Nested");
    auto meta=CreateEditorCommandsRegistry(); World world(meta); MaterialSystem materials;
    assets::AssetRegistry registry; EditorState state; auto editor=CreateEditorContext(world,materials,registry,state);
    AssetBrowserState browser; browser.initialized=true; browser.currentDir=root;
    auto* previous=ImGui::GetCurrentContext(); auto* gui=ImGui::CreateContext();
    auto& io=ImGui::GetIO(); io.IniFilename=nullptr; io.DisplaySize={1280.f,900.f}; io.DeltaTime=1.f/60.f;
    io.Fonts->AddFontDefault(); unsigned char* pixels; int width,height; io.Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
    // Ohne Dockspace: Assets-Panel so platzieren, wie es im Editor unten angedockt ist.
    auto frame=[&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f,640.f}); ImGui::SetNextWindowSize({1280.f,260.f});
        DrawAssetBrowser(editor,browser); ImGui::Render();
    };
    auto tile=[&] {
        ImVec2 result{};
        for (auto* window : gui->Windows)
            if (std::strstr(window->Name,"##content_panel")) result={window->DC.CursorStartPos.x+40.f,window->DC.CursorStartPos.y+35.f};
        return result;
    };
    frame(); frame(); const auto point=tile(); CHECK(ctx,point.x>0.f && point.y>0.f);
    io.AddMousePosEvent(point.x,point.y); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,true); frame();
    CHECK_EQ(ctx,browser.currentDir,root);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,false); frame();
    CHECK_EQ(ctx,browser.currentDir,root);
    CHECK_EQ(ctx,browser.selectedPath,root / "Child");
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,true); frame();
    CHECK_EQ(ctx,browser.currentDir,root);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,false); frame();
    CHECK_EQ(ctx,browser.currentDir,root / "Child");
    frame(); const auto nested=tile();
    io.AddMousePosEvent(nested.x,nested.y); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,true); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,false); frame();
    CHECK_EQ(ctx,browser.currentDir,root / "Child");
    CHECK_EQ(ctx,browser.selectedPath,root / "Child" / "Nested");
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,true); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,false); frame();
    CHECK_EQ(ctx,browser.currentDir,root / "Child" / "Nested");
    browser.currentDir=root; frame(); frame(); const auto drag=tile();
    io.AddMousePosEvent(drag.x,drag.y); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,true); frame();
    io.AddMousePosEvent(drag.x+90.f,drag.y+5.f); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,false); frame();
    CHECK_EQ(ctx,browser.currentDir,root);
    ImGui::DestroyContext(gui); ImGui::SetCurrentContext(previous);
}

static void TestAssetTileSelectionFrame(test::TestContext& ctx)
{
    const auto root = std::filesystem::absolute("out/asset-tile-selection");
    const char* filenames[] = {
        "scene.json", "material.mat", "animation.anim", "controller.animctrl",
        "shader.vs", "sound.wav", "script.cpp", "model.glb", "prefab.prefab", "texture.png"
    };
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    AssetBrowserState browser;
    browser.initialized = true;
    browser.currentDir = root;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800.f, 500.f};
    io.DeltaTime = 0.1f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize(io.DisplaySize);
        DrawAssetBrowser(editor, browser);
        ImGui::Render();
    };

    frame();
    ImGuiWindow* content = nullptr;
    for (auto* window : gui->Windows)
        if (std::strstr(window->Name, "##content_panel"))
            content = window;
    CHECK(ctx, content != nullptr);
    if (content)
    {
        for (const char* filename : filenames)
        {
            const auto path = root / filename / filename;
            std::filesystem::create_directories(path.parent_path());
            std::ofstream(path) << "{}";
            browser.currentDir = path.parent_path();
            frame();

            const float y = path.extension() == ".png"
                ? content->DC.CursorMaxPos.y - ImGui::GetFontSize() * 0.5f
                : content->DC.CursorStartPos.y + 35.f;
            io.AddMousePosEvent(content->DC.CursorStartPos.x + 40.f, y);
            frame();
            for (ImGuiMouseButton button : {ImGuiMouseButton_Left, ImGuiMouseButton_Right})
            {
                browser.selectedPath.clear();
                io.AddMouseButtonEvent(button, true);
                frame();
                CHECK_EQ(ctx, browser.selectedPath, path);
                const auto& vertices = content->DrawList->VtxBuffer;
                CHECK(ctx, std::any_of(vertices.begin(), vertices.end(),
                    [](const ImDrawVert& vertex) { return vertex.col == IM_COL32(160, 200, 245, 255); }));
                io.AddMouseButtonEvent(button, false);
                frame();
            }
            constexpr ImGuiPopupFlags anyPopup = ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel;
            CHECK(ctx, ImGui::IsPopupOpen(nullptr, anyPopup));
            io.AddKeyEvent(ImGuiKey_Escape, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Escape, false);
            frame();
        }
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestViewportMiddleMousePan(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    state.gizmoMode = GizmoMode::Select;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.currentProjectName = "Viewport pan test";
    editor.gamePanelVisible = false;
    editor.hierarchyPanelVisible = false;
    editor.inspectorPanelVisible = false;
    editor.sceneSettingsPanelVisible = false;
    editor.consolePanelVisible = false;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&] {
        editor.renderViewX = editor.sceneViewX;
        editor.renderViewY = editor.sceneViewY;
        editor.renderViewWidth = editor.sceneViewWidth;
        editor.renderViewHeight = editor.sceneViewHeight;
        ImGui::NewFrame();
        DrawEditorPanels(editor);
        ImGui::Render();
    };

    frame();
    frame();
    CHECK(ctx, editor.sceneViewVisible);
    const ImVec2 center(editor.sceneViewX + editor.sceneViewWidth * 0.5f,
                        editor.sceneViewY + editor.sceneViewHeight * 0.5f);
    for (bool orthographic : {false, true})
    {
        state.viewportOrthographic = orthographic;
        state.viewportOrthoDistance = 600.f;
        state.editorCamera.pitchDeg = 0.f;
        state.editorCamera.yawDeg = 0.f;
        state.editorCamera.fovDeg = orthographic ? 1.f : 60.f;
        io.AddMousePosEvent(center.x, center.y);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Middle, true);
        frame();
        const auto before = state.editorCamera.position;
        io.AddMousePosEvent(center.x + 20.f, center.y + 10.f);
        frame();
        CHECK(ctx, state.editorCamera.position.x < before.x);
        CHECK(ctx, state.editorCamera.position.y > before.y);
        CHECK(ctx, std::abs(state.editorCamera.position.z - before.z) < 0.001f);
        CHECK_EQ(ctx, state.editorCamera.pitchDeg, 0.f);
        CHECK_EQ(ctx, state.editorCamera.yawDeg, 0.f);
        io.AddMouseButtonEvent(ImGuiMouseButton_Middle, false);
        frame();
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestControllerClipLabel(test::TestContext& ctx)
{
    const auto root = std::filesystem::absolute("out/controller-clip-label");
    std::filesystem::create_directories(root);
    std::ofstream(root / "Character.anim") <<
        "kromanim 2\nclip Idle Pose\nduration 1\nlooping 1\n"
        "clip Walk Cycle\nduration 1\nlooping 1\n";

    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(root);
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.assetPipeline = &pipeline;

    CHECK_EQ(ctx, EditorClipLabel(editor, "Character.anim"), std::string("Idle Pose"));
    CHECK_EQ(ctx, EditorClipLabel(editor, "Character.anim#Walk Cycle"), std::string("Walk Cycle"));
    CHECK_EQ(ctx, EditorClipLabel(editor, "Missing.anim"), std::string("Missing"));
}

static void TestInspectorEmptyControllerStateIsNeutral(test::TestContext& ctx)
{
    namespace anim = engine::addons::animation;
    const auto root = std::filesystem::absolute("out/controller-state-inspector");
    std::filesystem::create_directories(root);
    anim::AnimationControllerAsset controller;
    controller.entryState = "s1";
    controller.states.push_back({"s1", "Waiting", anim::AnimationStateKind::Clip, {}});
    std::ofstream(root / "Empty.animctrl") << anim::SerializeAnimationController(controller);
    controller.states.front().clipAssetPath = "Missing.anim#Clip";
    std::ofstream(root / "Missing.animctrl") << anim::SerializeAnimationController(controller);

    auto meta = CreateEditorCommandsRegistry();
    RegisterAnimationComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(root);
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.assetPipeline = &pipeline;
    state.selectedEntity = world.CreateEntity();
    auto& player = world.Add<AnimationPlayerComponent>(state.selectedEntity);
    player.controllerAssetPath = "Empty.animctrl";

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800.f, 700.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&] {
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({540.f, 640.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        const std::string text = gui->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        return text;
    };
    auto hasErrorColor = [&] {
        const auto* inspector = ImGui::FindWindowByName(TranslateLabel("panel.inspector", "Inspector##editor").c_str());
        const auto& vertices = inspector->DrawList->VtxBuffer;
        const ImU32 danger = ImGui::GetColorU32(theme::kDanger);
        return std::any_of(vertices.begin(), vertices.end(),
            [danger](const ImDrawVert& vertex) { return vertex.col == danger; });
    };

    const auto emptyText = frame();
    CHECK(ctx, emptyText.find("Waiting") != std::string::npos);
    CHECK(ctx, emptyText.find(Translate("controller.no_clip")) != std::string::npos);
    CHECK(ctx, !hasErrorColor());
    player.controllerAssetPath = "Missing.animctrl";
    const auto missingText = frame();
    CHECK(ctx, missingText.find("Missing.anim#Clip") != std::string::npos);
    CHECK(ctx, hasErrorColor());

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestAnimationGizmoZoomKeepsViewportScale(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterMeshRendererComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.assetPipeline = &pipeline;

    for (const char* mesh : {"editor/arrow.glb#mesh/0", "editor/dpad_sphere.glb#mesh/0"})
        CHECK(ctx, registry.GetOrAddMesh(mesh, std::make_unique<assets::MeshAsset>()).IsValid());

    const auto gizmoScale = [&](uint32_t layer) {
        float scale = 0.f;
        world.View<EditorDpadGizmoComponent, MeshComponent, TransformComponent>(
            [&](EntityID, const EditorDpadGizmoComponent& gizmo, const MeshComponent& mesh,
                const TransformComponent& transform) {
                if (gizmo.axis == -1 && mesh.layerMask == layer)
                    scale = transform.localScale.x;
            });
        return scale;
    };

    state.selectedEntity = world.CreateEntity();
    world.Add<WorldTransformComponent>(state.selectedEntity);
    state.editorCamera.position = {0.f, 0.f, 10.f};
    engine::renderer::addons::editor::detail::DrawTransformGizmo(editor);
    const float viewportScale = gizmoScale(LAYER_EDITOR_GIZMO);
    CHECK_GT(ctx, viewportScale, 0.f);

    editor.drawingAnimationPreviewGizmos = true;
    state.editorCamera.position = {0.f, 0.f, 4.f};
    engine::renderer::addons::editor::detail::DrawTransformGizmo(editor);
    const float previewScale = gizmoScale(LAYER_EDITOR_ANIMATION_GIZMO);
    CHECK_GT(ctx, previewScale, 0.f);
    state.editorCamera.position = {0.f, 0.f, 8.f};
    engine::renderer::addons::editor::detail::DrawTransformGizmo(editor);
    CHECK_GT(ctx, gizmoScale(LAYER_EDITOR_ANIMATION_GIZMO), previewScale);
    CHECK_EQ(ctx, gizmoScale(LAYER_EDITOR_GIZMO), viewportScale);
}

// Angedocktes Assets-Panel laesst sich am Dock-Reiter herausziehen.
static void TestDockedAssetsPanelCanUndock(test::TestContext& ctx)
{
    const auto root=std::filesystem::absolute("out/asset-folder-click/dock");
    std::filesystem::create_directories(root);
    auto meta=CreateEditorCommandsRegistry(); World world(meta); MaterialSystem materials;
    assets::AssetRegistry registry; EditorState state; auto editor=CreateEditorContext(world,materials,registry,state);
    AssetBrowserState browser; browser.initialized=true; browser.currentDir=root;
    auto* previous=ImGui::GetCurrentContext(); auto* gui=ImGui::CreateContext();
    auto& io=ImGui::GetIO(); io.IniFilename=nullptr; io.DisplaySize={1280.f,900.f}; io.DeltaTime=1.f/60.f;
    io.ConfigFlags|=ImGuiConfigFlags_DockingEnable;
    io.Fonts->AddFontDefault(); unsigned char* pixels; int width,height; io.Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
    auto frame=[&] { ImGui::NewFrame(); DrawEditorDockSpace(editor); DrawAssetBrowser(editor,browser); ImGui::Render(); };
    frame(); frame();
    ImGuiWindow* assets=ImGui::FindWindowByName("Assets##editor");
    CHECK(ctx,assets!=nullptr && assets->DockIsActive);
    if (!assets || !assets->DockNode || !assets->DockNode->TabBar) { ImGui::DestroyContext(gui); ImGui::SetCurrentContext(previous); return; }

    // Am Dock-Reiter herausziehen.
    const ImRect bar=assets->DockNode->TabBar->BarRect;
    const ImVec2 grab{bar.Min.x+20.f,(bar.Min.y+bar.Max.y)*.5f};
    io.AddMousePosEvent(grab.x,grab.y); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,true); frame();
    for (int i=1;i<=10;++i) { io.AddMousePosEvent(grab.x+20.f*i,grab.y-40.f*i); frame(); }
    io.AddMouseButtonEvent(ImGuiMouseButton_Left,false); frame(); frame();
    CHECK(ctx,!assets->DockIsActive);
    ImGui::DestroyContext(gui); ImGui::SetCurrentContext(previous);
}

static void TestSceneSettingsDockTab(test::TestContext& ctx)
{
    using namespace engine::renderer::addons::editor::detail;

    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&](bool openViewMenu = false) {
        ImGui::NewFrame();
        if (openViewMenu && ImGui::BeginMainMenuBar())
        {
            ImGui::OpenPopup("###menu.view");
            ImGui::EndMainMenuBar();
        }
        DrawFileMenuBar(editor);
        DrawEditorDockSpace(editor);
        if (editor.inspectorPanelVisible)
            DrawInspector(editor);
        if (editor.sceneSettingsPanelVisible)
            DrawSceneSettingsPanel(editor);
        ImGui::Render();
    };

    frame();
    frame();
    const auto* inspector = ImGui::FindWindowByName("Inspector##editor");
    const auto* scene = ImGui::FindWindowByName("Scene##editor");
    auto* bar = scene && scene->DockNode ? scene->DockNode->TabBar : nullptr;
    const auto* sceneTab = bar ? ImGui::TabBarFindTabByID(bar, scene->TabId) : nullptr;
    CHECK(ctx, inspector && sceneTab && inspector->DockNode == scene->DockNode);
    if (sceneTab)
    {
        io.AddMousePosEvent(bar->BarRect.Min.x + sceneTab->Offset + sceneTab->Width * 0.5f,
                            bar->BarRect.GetCenter().y);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Middle, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Middle, false);
        frame();
        CHECK(ctx, !editor.sceneSettingsPanelVisible);
        CHECK(ctx, editor.inspectorPanelVisible);

        frame(true);
        frame();
        auto* viewMenu = gui->OpenPopupStack.empty() ? nullptr : gui->OpenPopupStack.back().Window;
        CHECK(ctx, viewMenu);
        if (viewMenu)
        {
            ImGui::ActivateItemByID(viewMenu->GetID("###panel.scene"));
            frame();
            frame();
            CHECK(ctx, editor.sceneSettingsPanelVisible);
            CHECK(ctx, scene->DockTabIsVisible);
            CHECK(ctx, inspector && inspector->DockNode == scene->DockNode);
        }
    }

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestSceneHdrPreviewAndRemove(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    null_backend::NullDevice device;
    CHECK(ctx, device.Initialize({}));
    assets::AssetPipeline pipeline(registry, &device);
    AssetBrowserState browser;
    EditorState state;
    state.assetBrowser = &browser;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.assetPipeline = &pipeline;
    const auto hdr = std::filesystem::temp_directory_path() /
        ("krom-scene-hdr-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".hdr");
    {
        std::ofstream out(hdr, std::ios::binary);
        out << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
        const char pixels[] = "\x80\x50\x20\x81\x20\x50\x80\x81";
        out.write(pixels, sizeof(pixels) - 1);
    }
    pipeline.SetAssetRoot(hdr.parent_path());
    state.environmentTexturePath = PathToUtf8(hdr.filename());
    void* textureId = reinterpret_cast<void*>(uintptr_t{901});
    editor.editorTextureId = [textureId](TextureHandle) { return textureId; };
    int clears = 0;
    editor.clearEditorEnvironment = [&] { ++clears; };

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {900.f, 700.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    io.Fonts->SetTexID(ImTextureID{1u});
    const auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({400.f, 650.f});
        engine::renderer::addons::editor::detail::DrawSceneSettingsPanel(editor);
        ImGui::Render();
    };
    frame();
    frame();
    const auto title = TranslateLabel("panel.scene", "Scene##editor");
    auto* window = ImGui::FindWindowByName(title.c_str());
    CHECK(ctx, window != nullptr);
    if (window)
    {
        const auto& commands = window->DrawList->CmdBuffer;
        CHECK(ctx, std::any_of(commands.begin(), commands.end(), [textureId](const ImDrawCmd& command) {
            return command.GetTexID() == reinterpret_cast<ImTextureID>(textureId) && command.ElemCount > 0;
        }));
        ImGui::ActivateItemByID(window->GetID(ICON_LC_TRASH_2 "##remove_environment_hdr"));
        frame();
        frame();
        CHECK(ctx, state.environmentTexturePath.empty());
        CHECK_EQ(ctx, clears, 1);
        CHECK(ctx, std::filesystem::is_regular_file(hdr));
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    std::error_code ec;
    std::filesystem::remove(hdr, ec);
}

static void TestMaterialGraphNormalBlend(test::TestContext& ctx)
{
    using Node = assets::MaterialNodeType;
    assets::MaterialAsset material;
    auto& graph = material.graph;
    graph.nodes = {
        {1, Node::Texture, 0, 0, {}, {}, "Textures/base_nor_dx.png"},
        {2, Node::Texture, 0, 0, {}, {}, "Textures/detail.png"},
        {3, Node::NormalBlend, 1, 2, {0.75f, 0.4f, 1.f}},
    };
    graph.nodes[1].uvScale = {8.f, 8.f};
    graph.normal = 3;
    auto compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.Active()); // A normal-only graph must activate the shader variant.
    CHECK_EQ(ctx, compiled.normalOutput, 2);
    CHECK_EQ(ctx, compiled.instructions[0].w, 17.f);
    CHECK_EQ(ctx, compiled.instructions[1].w, 17.f);
    CHECK_EQ(ctx, compiled.instructions[2].w, 16.f);
    CHECK_EQ(ctx, compiled.instructions[2].x, 65.f);
    CHECK_EQ(ctx, compiled.instructions[2].y, 0.75f);
    CHECK_EQ(ctx, compiled.instructions[2].z, 0.4f);
    CHECK(ctx, compiled.textureNormal[0] && compiled.textureNormal[1]);
    CHECK_EQ(ctx, compiled.textureUV[1].x, 8.f);
    CHECK(ctx, !assets::IsMaterialUVSource(graph, 3));

    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    const auto handle = pipeline.LoadMaterialSource(assets::SerializeMaterialProperties(material));
    const auto* loaded = registry.materials.Get(handle);
    CHECK(ctx, loaded != nullptr);
    if (loaded)
    {
        CHECK_EQ(ctx, loaded->graph.normal, 3u);
        const auto* blend = loaded->graph.Find(3);
        CHECK(ctx, blend && blend->type == Node::NormalBlend && blend->a == 1 && blend->b == 2);
        CHECK(ctx, blend && blend->value.y == 0.4f);
        CHECK_EQ(ctx, assets::CompileMaterialGraph(loaded->graph).normalOutput, 2);
    }

    // Reusing a texture as color must not reuse its sRGB sampling for normals.
    graph.baseColor = 1;
    compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.Active());
    CHECK_EQ(ctx, compiled.normalOutput, 3);
    CHECK(ctx, !compiled.textureNormal[0] && compiled.textureNormal[1] && compiled.textureNormal[2]);
    CHECK_EQ(ctx, compiled.textures[0], compiled.textures[1]);
    CHECK_EQ(ctx, compiled.instructions[0].w, 1.f);
    CHECK_EQ(ctx, compiled.instructions[1].w, 17.f);

    MaterialSystem materials;
    renderer::lit::LitMaterialCreateInfo info{};
    info.materialGraph = true;
    const auto runtimeMaterial = renderer::lit::LitMaterial::Register(materials, info);
    renderer::SetMaterialGraph(materials, runtimeMaterial, compiled, std::array<TextureHandle, assets::kMaterialGraphMaxTextures>{});
    const auto& cb = materials.GetCBData(runtimeMaterial);
    math::Vec4 normalBinding{};
    const auto offset = materials.GetCBLayout(runtimeMaterial).GetOffset("graphUV7");
    CHECK(ctx, offset + sizeof(normalBinding) <= cb.size());
    if (offset + sizeof(normalBinding) <= cb.size())
        std::memcpy(&normalBinding, cb.data() + offset, sizeof(normalBinding));
    CHECK_EQ(ctx, normalBinding.z, 4.f); // index + 1, without changing the CB layout.

    // Mix/Math outputs can feed Normal too; masks still sample linear data.
    graph.baseColor = 0;
    graph.Find(3)->type = Node::Mix;
    graph.nodes.push_back({4, Node::Texture, 0, 0, {}, {}, "Textures/mask.png"});
    graph.Find(3)->c = 4;
    compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.Active());
    CHECK(ctx, !compiled.textureNormal[2] && compiled.textureLinear[2]);
    graph.Find(3)->type = Node::NormalBlend;
    graph.Find(3)->a = 3;
    CHECK(ctx, !assets::CompileMaterialGraph(graph).valid);
    graph.Find(3)->a = 99;
    CHECK(ctx, !assets::CompileMaterialGraph(graph).valid);
    graph.Find(3)->a = graph.Find(3)->b = 0;
    CHECK(ctx, assets::CompileMaterialGraph(graph).Active()); // Unconnected layers are flat.
    graph.Find(3)->a = 1;
    graph.Find(1)->texturePath.clear();
    compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.Active());
    CHECK(ctx, compiled.instructions[0].x == 0.5f && compiled.instructions[0].z == 1.f);

    // Existing single-map materials keep their dedicated texture/UV path.
    graph.normal = 2;
    compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.Active() && compiled.normalOutput == -1);
    CHECK_EQ(ctx, compiled.instructions[0].w, 15.f);

    assets::MaterialGraph sharedParameter;
    sharedParameter.nodes = {{1, Node::Parameter, 0, 0, {0.5f, 0.5f, 1.f}, {}, "NormalColor"},
                             {2, Node::NormalBlend, 1}};
    sharedParameter.baseColor = 1;
    sharedParameter.normal = 2;
    compiled = assets::CompileMaterialGraph(sharedParameter);
    CHECK(ctx, compiled.Active());
    CHECK_EQ(ctx, compiled.normalOutput, 1);
    CHECK_EQ(ctx, compiled.parameters.size(), size_t(1)); // A single script alias drives both outputs.
}

static void TestMaterialGraphRoundTrip(test::TestContext& ctx)
{
    using Node = assets::MaterialNodeType;
    assets::MaterialAsset material;
    material.graph.nodes = {
        {5, Node::Add, 4, 3},
        {4, Node::Multiply, 1, 2},
        {3, Node::Value, 0, 0, {0.1f, 0.f, 0.f}},
        {2, Node::Color, 0, 0, {0.5f, 0.25f, 1.f}},
        {1, Node::Texture, 0, 0, {}, {23.f, 54.f}, "Textures/base color.png"},
    };
    material.graph.baseColor = 5;
    material.graph.emissive = 4;
    material.graph.normal = 1;
    material.graph.orm = 1;
    material.graph.metallic = 3;
    material.graph.roughness = 3;
    material.graph.normalStrength = 3;
    material.graph.occlusion = 3;
    material.roughnessFactor = 0.6f;
    material.normalTexture.path = "Textures/original.png";
    material.emissiveFactor = {0.2f, 0.4f, 0.f};
    material.emissiveStrength = 5.f;
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    const auto handle = pipeline.LoadMaterialSource(assets::SerializeMaterialProperties(material));
    const auto* loaded = registry.materials.Get(handle);
    CHECK(ctx, loaded != nullptr);
    if (!loaded)
        return;
    CHECK_EQ(ctx, loaded->emissiveStrength, 5.f);
    CHECK_EQ(ctx, loaded->RuntimeEmissive().x, 5.f); // Linked graph: strength only.
    assets::MaterialAsset plainEmissive = material;
    plainEmissive.graph = {};
    CHECK_EQ(ctx, plainEmissive.RuntimeEmissive().y, 2.f); // Color times strength.
    assets::MaterialAsset linkedStrength = material;
    linkedStrength.graph.nodes.push_back({9, Node::Value, 0, 0, {7.f, 0.f, 0.f}});
    linkedStrength.graph.emissiveStrength = 9;
    CHECK_EQ(ctx, linkedStrength.RuntimeEmissive().x, 7.f);
    std::ostringstream writtenOutputs;
    linkedStrength.graph.Write(writtenOutputs);
    assets::MaterialGraph readOutputs;
    std::istringstream outputLines(writtenOutputs.str());
    for (std::string line; std::getline(outputLines, line);)
        readOutputs.Read(line);
    CHECK_EQ(ctx, readOutputs.emissiveStrength, 9u);
    auto graph = loaded->graph;
    const auto compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.Active());
    CHECK_EQ(ctx, compiled.textures[0], std::string("Textures/base color.png"));
    CHECK_EQ(ctx, compiled.outputs.x, 4.f);
    CHECK_EQ(ctx, compiled.outputs.y, 2.f);
    CHECK_EQ(ctx, compiled.outputs.z, 7.f); // + op 15 for the normal and the ORM node's own UV
    CHECK(ctx, compiled.instructions[5].w == 15.f && compiled.instructions[6].w == 15.f);
    CHECK_EQ(ctx, compiled.instructions[2].w, 3.f);
    CHECK_EQ(ctx, compiled.instructions[4].w, 2.f);
    CHECK_EQ(ctx, graph.nodes.back().position.y, 54.f);
    CHECK_EQ(ctx, loaded->PbrMetallic(), 0.1f);
    CHECK_EQ(ctx, loaded->PbrRoughness(), 0.1f);
    CHECK_EQ(ctx, loaded->PbrNormalStrength(), 0.1f);
    CHECK_EQ(ctx, loaded->PbrOcclusion(), 0.1f);
    CHECK_EQ(ctx, loaded->PbrNormalPath(), std::string("Textures/base color.png"));
    CHECK_EQ(ctx, loaded->PbrOrmPath(), std::string("Textures/base color.png"));
    CHECK_EQ(ctx, graph.ResolveValue(2, material.roughnessFactor, 1.f), 0.6f);
    graph.normal = 0;
    CHECK_EQ(ctx, graph.ResolveTexture(graph.normal, material.normalTexture.path), std::string("Textures/original.png"));

    assets::MaterialGraph oldGraph;
    oldGraph.Read("graphOutputs 5 4");
    CHECK_EQ(ctx, oldGraph.baseColor, 5u);
    CHECK_EQ(ctx, oldGraph.emissive, 4u);
    CHECK_EQ(ctx, oldGraph.metallic, 0u);

    assets::MaterialGraph emptyTexture;
    emptyTexture.nodes.push_back({1, Node::Texture});
    emptyTexture.baseColor = 1;
    const auto compiledEmpty = assets::CompileMaterialGraph(emptyTexture);
    CHECK(ctx, compiledEmpty.Active());
    CHECK(ctx, compiledEmpty.textures[0].empty());
    CHECK_EQ(ctx, compiledEmpty.instructions[0].x, 1.f);
    CHECK_EQ(ctx, compiledEmpty.instructions[0].w, 0.f);

    assets::MaterialGraph strengthGraph;
    strengthGraph.nodes.push_back({1, Node::Texture, 0, 0, {}, {}, "Textures/a.png"});
    strengthGraph.nodes.push_back({2, Node::Color, 0, 0, {0.2f, 0.3f, 0.4f}});
    strengthGraph.nodes.push_back({3, Node::Multiply, 1, 2, {0.5f, 0.25f, 1.f}});
    strengthGraph.baseColor = 3;
    const auto compiledStrength = assets::CompileMaterialGraph(strengthGraph);
    CHECK_EQ(ctx, compiledStrength.instructions[2].y, 0.5f); // Scales the linked texture.
    CHECK_EQ(ctx, compiledStrength.instructions[2].z, 1.f);  // A linked color is edited at its node.

    assets::MaterialGraph mixGraph;
    mixGraph.nodes.push_back({1, Node::Texture, 0, 0, {}, {}, "Textures/a.png"});
    mixGraph.nodes.push_back({2, Node::Separate, 1, 0, {2.f, 1.f, 1.f}});
    mixGraph.nodes.push_back({3, Node::Color, 0, 0, {0.2f, 0.3f, 0.4f}});
    mixGraph.nodes.push_back({4, Node::Mix, 3, 1, {1.f, 1.f, 0.25f}});
    mixGraph.nodes.back().c = 2;
    mixGraph.baseColor = 4;
    mixGraph.roughness = 2;
    const auto compiledMix = assets::CompileMaterialGraph(mixGraph);
    CHECK(ctx, compiledMix.Active());
    CHECK_EQ(ctx, compiledMix.outputs.z, 4.f);
    CHECK_EQ(ctx, compiledMix.outputs.w, 96.f); // Roughness reads instruction 2.
    CHECK_EQ(ctx, compiledMix.instructions[2].w, 5.f);
    CHECK_EQ(ctx, compiledMix.instructions[2].y, 2.f);
    CHECK_EQ(ctx, compiledMix.instructions[3].x, 3137.f);
    CHECK(ctx, std::floor(compiledMix.instructions[3].w) == 4.f);
    CHECK(ctx, compiledMix.instructions[3].w > 4.99f); // The stored 0.25 is ignored with a mask.
    CHECK(ctx, !compiledMix.textureLinear[0]); // Also used as color.

    std::ostringstream writtenGraph;
    mixGraph.Write(writtenGraph);
    assets::MaterialGraph readGraph;
    std::istringstream graphLines(writtenGraph.str());
    for (std::string line; std::getline(graphLines, line);)
        readGraph.Read(line);
    CHECK(ctx, readGraph.Find(4) != nullptr && readGraph.Find(4)->c == 2u);
    CHECK(ctx, readGraph.Find(4) != nullptr && readGraph.Find(4)->type == Node::Mix);

    assets::MaterialGraph dataGraph;
    dataGraph.nodes.push_back({1, Node::Texture, 0, 0, {}, {}, "Textures/rough.png"});
    dataGraph.metallic = 1;
    const auto compiledData = assets::CompileMaterialGraph(dataGraph);
    CHECK(ctx, compiledData.Active());
    CHECK_EQ(ctx, compiledData.outputs.w, 1.f);
    CHECK(ctx, compiledData.textureLinear[0]);

    assets::MaterialGraph uvGraph;
    uvGraph.nodes.push_back({1, Node::Texture, 0, 0, {}, {}, "Textures/a.png"});
    uvGraph.nodes.push_back({2, Node::Texture, 0, 0, {}, {}, "Textures/a.png"});
    uvGraph.nodes.push_back({3, Node::Multiply, 1, 2});
    uvGraph.nodes[1].uvScale = {4.f, 2.f};
    uvGraph.nodes[1].uvOffset = {0.5f, 0.25f};
    uvGraph.baseColor = 3;
    const auto compiledUV = assets::CompileMaterialGraph(uvGraph);
    CHECK_EQ(ctx, compiledUV.textures[1], std::string("Textures/a.png")); // Other UVs, own slot.
    CHECK_EQ(ctx, compiledUV.textureUV[0].x, 1.f);
    CHECK_EQ(ctx, compiledUV.textureUV[1].x, 4.f);
    CHECK_EQ(ctx, compiledUV.textureUV[1].w, 0.25f);
    uvGraph.nodes[1].uvScale = {1.f, 1.f};
    uvGraph.nodes[1].uvOffset = {0.f, 0.f};
    CHECK(ctx, assets::CompileMaterialGraph(uvGraph).textures[1].empty()); // Same UVs share a slot.

    uvGraph.nodes[1].uvScale = {3.f, 5.f};
    std::ostringstream writtenUV;
    uvGraph.Write(writtenUV);
    assets::MaterialGraph readUV;
    std::istringstream uvLines(writtenUV.str());
    for (std::string line; std::getline(uvLines, line);)
        readUV.Read(line);
    CHECK(ctx, readUV.Find(2) != nullptr && readUV.Find(2)->uvScale.y == 5.f);
    assets::MaterialGraph oldFormat;
    oldFormat.Read("graphNode 1 0 0 0 1 1 1 0 0 \"Textures/a.png\"");
    CHECK(ctx, oldFormat.Find(1) != nullptr && oldFormat.Find(1)->uvScale.x == 1.f && oldFormat.Find(1)->c == 0u);

    assets::MaterialGraph mathGraph;
    mathGraph.nodes.push_back({1, Node::Time, 0, 0, {2.f, 1.f, 1.f}});
    mathGraph.nodes.push_back({2, Node::Sine, 1});
    mathGraph.nodes.push_back({3, Node::Remap, 2, 7, {1.f, 0.25f, 0.75f}}); // Unused B is ignored.
    mathGraph.nodes.push_back({4, Node::Invert, 3});
    mathGraph.nodes.push_back({5, Node::Subtract, 4, 0, {1.f, 0.5f, 1.f}});
    mathGraph.baseColor = 5;
    const auto compiledMath = assets::CompileMaterialGraph(mathGraph);
    CHECK(ctx, compiledMath.Active());
    CHECK_EQ(ctx, compiledMath.instructions[0].w, 12.f);
    CHECK_EQ(ctx, compiledMath.instructions[0].y, 2.f);
    CHECK_EQ(ctx, compiledMath.instructions[1].w, 11.f);
    CHECK_EQ(ctx, compiledMath.instructions[2].w, 10.f);
    CHECK_EQ(ctx, compiledMath.instructions[2].y, 0.25f);
    CHECK_EQ(ctx, compiledMath.instructions[3].w, 8.f);
    CHECK_EQ(ctx, compiledMath.instructions[4].w, 6.f);

    assets::MaterialGraph textureLimit;
    uint32_t chainId = 100;
    for (uint32_t i = 1; i <= 5; ++i)
    {
        textureLimit.nodes.push_back({i, Node::Texture, 0, 0, {}, {}, "Textures/t" + std::to_string(i) + ".png"});
    }
    textureLimit.nodes.push_back({chainId, Node::Add, 1, 2});
    textureLimit.nodes.push_back({chainId + 1, Node::Add, chainId, 3});
    textureLimit.nodes.push_back({chainId + 2, Node::Add, chainId + 1, 4});
    textureLimit.baseColor = chainId + 2;
    const auto compiledFour = assets::CompileMaterialGraph(textureLimit);
    CHECK(ctx, compiledFour.Active());
    CHECK_EQ(ctx, compiledFour.textures[3], std::string("Textures/t4.png"));
    textureLimit.nodes.push_back({chainId + 3, Node::Add, chainId + 2, 5});
    textureLimit.baseColor = chainId + 3;
    CHECK(ctx, !assets::CompileMaterialGraph(textureLimit).valid); // A fifth texture is refused.

    assets::MaterialGraph mixCycle = mixGraph;
    mixCycle.Find(1)->type = Node::Multiply;
    mixCycle.Find(1)->a = 4;
    CHECK(ctx, !assets::CompileMaterialGraph(mixCycle).valid);

    assets::MaterialAsset customAsset;
    customAsset.baseColorTexture.path = "Textures/direct.png";
    customAsset.emissiveTexture.path = "Textures/emissive.png";
    customAsset.graph.nodes.push_back({1, Node::Texture, 0, 0, {}, {}, "Textures/node.png"});
    customAsset.graph.baseColor = 1;
    const auto customResolved = customAsset.WithGraphTextures();
    CHECK_EQ(ctx, customResolved.baseColorTexture.path, std::string("Textures/node.png"));
    CHECK_EQ(ctx, customResolved.emissiveTexture.path, std::string("Textures/emissive.png"));
    CHECK(ctx, customResolved.graph.nodes.empty());

    {
        // PerMaterial ends at 64 in the Lit and Unlit shaders; the graph block follows it.
        MaterialSystem graphMaterials;
        renderer::unlit::UnlitMaterialCreateInfo unlitInfo{};
        unlitInfo.materialGraph = true;
        const auto unlitMaterial = renderer::unlit::UnlitMaterial::Register(graphMaterials, unlitInfo);
        CHECK_EQ(ctx, graphMaterials.GetCBLayout(unlitMaterial).GetOffset("graphOutputs"), 64u);
        CHECK_EQ(ctx, graphMaterials.GetCBLayout(unlitMaterial).GetOffset("graphNode7"), 192u);
        renderer::lit::LitMaterialCreateInfo litInfo{};
        litInfo.materialGraph = true;
        const auto litMaterial = renderer::lit::LitMaterial::Register(graphMaterials, litInfo);
        CHECK_EQ(ctx, graphMaterials.GetCBLayout(litMaterial).GetOffset("graphOutputs"), 64u);
        CHECK_EQ(ctx, graphMaterials.GetCBLayout(litMaterial).GetOffset("graphNode7"), 192u);
    }

    graph.nodes[1].a = 5;
    CHECK(ctx, !assets::CompileMaterialGraph(graph).valid);
}

// UV, Position and Vector2 nodes: encoding, a texture sampled at a linked UV,
// UV links of the normal and ORM maps, files with the new types, cycles.
static void TestMaterialGraphUVNodes(test::TestContext& ctx)
{
    using Node = assets::MaterialNodeType;
    assets::MaterialGraph graph;
    graph.nodes = {
        {1, Node::UV, 0, 0, {4.f, 2.f, 1.f}},
        {2, Node::Vector2, 0, 0, {0.5f, 0.25f, 0.f}},
        {3, Node::Add, 1, 2},
        {4, Node::Texture, 3, 0, {}, {}, "Textures/a.png"},
        {5, Node::Position, 0, 0, {0.1f, 2.f, 0.f}},
        {6, Node::Texture, 5, 0, {}, {}, "Textures/normal.png"},
        {7, Node::Texture, 0, 0, {}, {}, "Textures/a.png"},
    };
    graph.nodes[6].uvScale = {3.f, 3.f};
    graph.baseColor = 4;
    graph.emissive = 7;
    graph.normal = 6;
    const auto compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.valid && compiled.Active());
    // Order: UV, Vector2, Add, Texture (base), Texture (emissive), Position (normal UV).
    CHECK_EQ(ctx, compiled.instructions[0].w, 13.f);
    CHECK(ctx, compiled.instructions[0].x == 4.f && compiled.instructions[0].y == 2.f);
    CHECK(ctx, compiled.instructions[1].w == 0.f && compiled.instructions[1].x == 0.5f && compiled.instructions[1].y == 0.25f);
    CHECK_EQ(ctx, compiled.instructions[3].w, 1.f);
    CHECK_EQ(ctx, compiled.instructions[3].y, 3.f); // linked UV = instruction 2, stored + 1
    CHECK(ctx, compiled.textureUV[0].x == 1.f && compiled.textureUV[0].z == 0.f); // linked: identity transform
    // The same file unlinked with its own tiling needs a slot of its own.
    CHECK_EQ(ctx, compiled.instructions[4].y, 0.f);
    CHECK_EQ(ctx, compiled.instructions[4].x, 1.f);
    CHECK_EQ(ctx, compiled.textureUV[1].x, 3.f);
    CHECK(ctx, compiled.instructions[5].w == 14.f && compiled.instructions[5].y == 2.f && compiled.instructions[5].x == 0.1f);
    const int bits = static_cast<int>(compiled.outputs.w);
    CHECK_EQ(ctx, (bits >> 10) & 31, 6); // normal-map UV = instruction 5, stored + 1
    CHECK_EQ(ctx, (bits >> 15) & 31, 0); // ORM map: mesh UV
    CHECK_EQ(ctx, (bits >> 5) & 31, 0);  // roughness unaffected

    // A normal map without a UV link uses its node's own scale/offset/scroll: a slot
    // without a texture carries the transform, op 15 applies it to the mesh UV.
    {
        assets::MaterialGraph own;
        own.nodes = {{1, Node::Texture, 0, 0, {}, {}, "Textures/normal.png"},
                     {2, Node::Texture, 0, 0, {}, {}, "Textures/orm.png"}};
        own.nodes[0].uvScale = {4.f, 2.f};
        own.nodes[0].uvOffset = {0.5f, 0.f};
        own.nodes[0].uvScroll = {0.1f, 0.f};
        own.normal = 1;
        own.orm = 2; // identity transform: still the node's plain mesh UV (op 15, own slot)
        const auto c = assets::CompileMaterialGraph(own);
        CHECK(ctx, c.valid && c.Active());
        CHECK_EQ(ctx, c.outputs.z, 2.f);
        CHECK(ctx, c.instructions[0].w == 15.f && c.instructions[0].x == 0.f);
        CHECK(ctx, c.textures[0].empty() && c.textureUV[0].x == 4.f && c.textureUV[0].y == 2.f &&
                       c.textureUV[0].z == 0.5f && c.textureScroll[0].x == 0.1f);
        CHECK(ctx, c.instructions[1].w == 15.f && c.instructions[1].x == 1.f && c.textureUV[1].x == 1.f);
        const int ownBits = static_cast<int>(c.outputs.w);
        CHECK_EQ(ctx, (ownBits >> 10) & 31, 1); // normal-map UV = instruction 0, stored + 1
        CHECK_EQ(ctx, (ownBits >> 15) & 31, 2);
    }

    // Older files: the material UV transform moves into the graph's nodes once.
    {
        assets::MaterialGraph old;
        old.Read("graphOutputs 1 0 0 0 0 0 0 0 0"); // no trailing flag
        old.nodes = {{1, Node::Texture, 0, 0, {}, {}, "Textures/a.png"}, {2, Node::UV, 0, 0, {2.f, 3.f, 1.f}},
                     {3, Node::Texture, 2, 0, {}, {}, "Textures/b.png"}};
        old.nodes[0].uvScale = {2.f, 1.f};
        old.nodes[0].uvOffset = {0.1f, 0.f};
        CHECK(ctx, !old.rawMeshUV);
        old.AdoptMaterialUV({4.f, 5.f}, {0.5f, 0.25f});
        CHECK(ctx, old.rawMeshUV);
        CHECK(ctx, old.nodes[0].uvScale.x == 8.f && old.nodes[0].uvScale.y == 5.f);
        CHECK(ctx, std::fabs(old.nodes[0].uvOffset.x - 1.1f) < 1e-5f && old.nodes[0].uvOffset.y == 0.25f);
        CHECK(ctx, old.nodes[1].value.x == 8.f && old.nodes[1].value.y == 15.f);
        CHECK(ctx, old.nodes[2].uvScale.x == 1.f); // linked: its UV comes from the UV node
        old.AdoptMaterialUV({4.f, 5.f}, {0.5f, 0.25f}); // only once
        CHECK_EQ(ctx, old.nodes[0].uvScale.x, 8.f);
        std::ostringstream out;
        old.Write(out);
        assets::MaterialGraph again;
        std::istringstream in(out.str());
        for (std::string line; std::getline(in, line);)
            again.Read(line);
        CHECK(ctx, again.rawMeshUV); // written files carry the flag
    }

    // Files: the new types and the texture's UV link survive a round trip.
    std::ostringstream written;
    graph.Write(written);
    assets::MaterialGraph read;
    std::istringstream lines(written.str());
    for (std::string line; std::getline(lines, line);)
        read.Read(line);
    CHECK_EQ(ctx, read.nodes.size(), graph.nodes.size());
    if (read.nodes.size() == graph.nodes.size())
    {
        CHECK(ctx, read.nodes[0].type == Node::UV && read.nodes[4].type == Node::Position && read.nodes[1].type == Node::Vector2);
        CHECK_EQ(ctx, read.nodes[3].a, 3u);
        CHECK_EQ(ctx, read.normal, 6u);
    }
    // An unknown, newer type is skipped instead of misread.
    assets::MaterialGraph future;
    future.Read("graphNode 1 99 0 0 1 1 1 0 0 \"\"");
    CHECK(ctx, future.nodes.empty());

    // A texture whose UV comes from itself is a cycle.
    assets::MaterialGraph cycle;
    cycle.nodes = {{1, Node::Texture, 2, 0, {}, {}, "Textures/a.png"}, {2, Node::Add, 1, 0}};
    cycle.baseColor = 1;
    CHECK(ctx, !assets::CompileMaterialGraph(cycle).valid);

    // The editor draws the new nodes and the texture's UV socket (also zoomed).
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    assets::MaterialAsset material;
    material.graph = graph;
    // Value nodes on card fields take the field's range: what the node shows is what the material uses.
    material.graph.nodes.push_back({8, Node::Value, 0, 0, {3.f, 1.f, 1.f}, {0.f, 400.f}});
    material.graph.nodes.push_back({9, Node::Value, 0, 0, {7.f, 1.f, 1.f}, {0.f, 480.f}});
    material.graph.roughness = 8;
    material.graph.normalStrength = 9;
    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1000.f, 800.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    bool drawn = true;
    for (int frame = 0; frame < 4; ++frame)
    {
        if (frame == 2)
            io.AddMouseWheelEvent(0.f, -2.f); // zoom out while hovering nothing in particular
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(10.f, 10.f));
        ImGui::SetNextWindowSize(ImVec2(950.f, 700.f));
        ImGui::Begin("UV graph test");
        DrawMaterialGraph(editor, material, EditorMaterialTemplate::PbrLit);
        ImGui::End();
        ImGui::Render();
        drawn = drawn && ImGui::GetDrawData() != nullptr;
    }
    CHECK(ctx, drawn && material.graph.nodes.size() == graph.nodes.size() + 2 && material.graph.nodes[3].a == 3u);
    CHECK_EQ(ctx, material.graph.nodes[7].value.x, 1.f); // roughness: 0..1
    CHECK_EQ(ctx, material.graph.nodes[8].value.x, 4.f); // normal strength: 0..4
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestMaterialGraphUVTransforms(test::TestContext& ctx)
{
    using Node = assets::MaterialNodeType;
    assets::MaterialGraph graph;
    graph.nodes = {
        {1, Node::Vector2, 0, 0, {4.f, 2.f, 0.f}},
        {2, Node::Parameter, 0, 0, {0.1f, 0.2f, 0.f}, {}, "Scroll"},
        {3, Node::UV},
        {4, Node::Texture, 3, 0, {}, {}, "Textures/sample.png"},
        {5, Node::Texture, 3, 0, {}, {}, "Textures/sample.png"},
        {6, Node::Texture, 3, 0, {}, {}, "Textures/normal.png"},
        {7, Node::Value, 0, 0, {0.25f, 0.f, 0.f}},
        {8, Node::Color},
        {9, Node::Add, 1, 7},
    };
    graph.Find(4)->uvScaleLink = 1;
    graph.Find(4)->uvOffsetLink = 7;
    graph.Find(4)->uvScrollLink = 2;
    graph.Find(5)->uvScaleLink = 1;
    graph.Find(6)->uvScaleLink = 1;
    graph.uvScaleLink = 9;
    graph.uvOffsetLink = 7;
    graph.baseColor = 4;
    graph.emissive = 5;
    graph.normal = 6;
    graph.orm = 6;

    // Normal and ORM each use a linked transform. Four slots are sufficient.
    const auto compiled = assets::CompileMaterialGraph(graph);
    CHECK(ctx, compiled.valid && compiled.Active());
    if (!compiled.Active())
        return;
    const auto instruction = compiled.instructions[static_cast<int>(compiled.outputs.x)];
    CHECK_EQ(ctx, instruction.w, 1.f);
    CHECK_EQ(ctx, instruction.y, 1.f); // Mesh UV node
    CHECK_EQ(ctx, static_cast<int>(instruction.z) & 31, 2); // Vector2 scale
    CHECK_EQ(ctx, (static_cast<int>(instruction.z) >> 5) & 31, 3); // Scalar offset
    CHECK_EQ(ctx, static_cast<int>(instruction.z) >> 10, 4); // Parameter scroll
    CHECK_EQ(ctx, compiled.instructions[2].y, 0.25f); // Scalar broadcasts to both axes.
    CHECK_EQ(ctx, compiled.instructions[static_cast<int>(compiled.outputs.y)].x, 1.f);
    const int outputs = static_cast<int>(compiled.outputs.w);
    const auto normal = compiled.instructions[((outputs >> 10) & 31) - 1];
    CHECK_EQ(ctx, normal.w, 15.f);
    CHECK_EQ(ctx, normal.y, 1.f);
    CHECK_EQ(ctx, normal.z, 2.f);
    CHECK_EQ(ctx, compiled.instructions[((outputs >> 15) & 31) - 1].w, 15.f);
    CHECK_EQ(ctx, compiled.instructions[static_cast<int>(compiled.directUVLinks.x) - 1].w, 2.f);
    CHECK_EQ(ctx, compiled.directUVLinks.y, 3.f);
    CHECK_EQ(ctx, compiled.parameters.front().instruction, 3u);

    std::ostringstream out;
    graph.Write(out);
    assets::MaterialGraph read;
    std::istringstream in(out.str());
    for (std::string line; std::getline(in, line);)
        read.Read(line + " future_field");
    CHECK_EQ(ctx, read.uvScaleLink, 9u);
    CHECK_EQ(ctx, read.uvOffsetLink, 7u);
    CHECK(ctx, read.Find(4) && read.Find(4)->uvScaleLink == 1 && read.Find(4)->uvOffsetLink == 7 && read.Find(4)->uvScrollLink == 2);
    CHECK(ctx, assets::CompileMaterialGraph(read).valid);

    assets::MaterialGraph old;
    old.Read("graphOutputs 4 0 0 0 0 0 0 0 0 1");
    old.Read("graphNode 4 0 0 0 1 1 1 0 0 \"Textures/sample.png\" 0 4 2 0.5 0.25 0.1 0");
    old.Read("graphNode 5 0 3 0 1 1 1 0 0 \"Textures/sample.png\" 0 4 2 0.5 0.25 0.1 0");
    CHECK(ctx, old.uvScaleLink == 0 && old.uvOffsetLink == 0 && old.rawMeshUV);
    CHECK(ctx, old.Find(4) && old.Find(4)->uvScale.x == 4.f && old.Find(4)->uvScrollLink == 0);
    CHECK(ctx, old.Find(5) && old.Find(5)->a == 3 && old.Find(5)->uvScale.x == 1.f && old.Find(5)->uvScroll.x == 0.f);

    graph.Find(9)->b = 8; // Color makes the result of Add unsuitable for UV.
    CHECK(ctx, assets::CompileMaterialGraph(graph).error == assets::MaterialGraphError::UVSource);
    graph.Find(9)->b = 7;
    graph.Find(4)->uvScaleLink = 8;
    CHECK(ctx, assets::CompileMaterialGraph(graph).error == assets::MaterialGraphError::UVSource);
    graph.Find(4)->uvScaleLink = 1;
    graph.nodes.push_back({10, Node::Texture, 0, 0, {}, {}, "Textures/fifth.png"});
    graph.nodes.push_back({11, Node::Add, 5, 10});
    graph.emissive = 11;
    CHECK(ctx, assets::CompileMaterialGraph(graph).error == assets::MaterialGraphError::TextureLimit);

    assets::MaterialGraph full;
    full.nodes.push_back({1, Node::Value});
    for (uint32_t id = 2; id < assets::kMaterialGraphMaxNodes; ++id)
        full.nodes.push_back({id, Node::Invert, id - 1});
    full.nodes.push_back({16, Node::Texture, 0, 0, {}, {}, "Textures/normal.png"});
    full.baseColor = 16;
    full.emissive = 15;
    CHECK(ctx, assets::CompileMaterialGraph(full).valid);
    full.normal = 16; // The additional UV operation cannot fit after the 16 reachable nodes.
    CHECK(ctx, assets::CompileMaterialGraph(full).error == assets::MaterialGraphError::InstructionLimit);
}

static void TestMaterialGraphUVSockets(test::TestContext& ctx)
{
    using Node = assets::MaterialNodeType;
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    assets::MaterialAsset material;
    auto& graph = material.graph;
    graph.nodes = {{1, Node::Vector2, 0, 0, {4.125f, 2.375f, 0.f}, {14.f, 14.f}},
                   {2, Node::Color, 0, 0, {1.f, 0.f, 0.f}, {14.f, 94.f}},
                   {3, Node::Texture, 0, 0, {}, {225.f, 14.f}, "Textures/a.png"}};
    graph.baseColor = 3;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1000.f, 800.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    ImVec2 scaleRow, offsetRow;
    const auto frame = [&](std::string* log = nullptr) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({10.f, 10.f});
        ImGui::SetNextWindowSize({950.f, 740.f});
        ImGui::Begin("UV sockets");
        if (log)
            ImGui::LogToBuffer(0);
        DrawMaterialGraph(editor, material, EditorMaterialTemplate::PbrLit, {},
            [&](EditorMaterialTemplate, const DrawMaterialUVInput& drawInput) {
                scaleRow = ImGui::GetCursorScreenPos();
                const bool scale = drawInput("UV Scale", material.uvScale, graph.uvScaleLink, -16.f, 16.f);
                offsetRow = ImGui::GetCursorScreenPos();
                return drawInput("UV Offset", material.uvOffset, graph.uvOffsetLink, -1.f, 1.f) || scale;
            });
        if (log)
        {
            *log = gui->LogBuffer.c_str();
            ImGui::LogFinish();
        }
        ImGui::End();
        ImGui::Render();
    };
    frame();
    frame();
    ImGuiWindow* canvas = nullptr;
    for (auto* window : gui->Windows)
        if (std::strstr(window->Name, "##material_graph_canvas"))
            canvas = window;
    CHECK(ctx, canvas != nullptr);
    if (canvas)
    {
        const ImVec2 origin = canvas->DC.CursorStartPos;
        const float step = ImGui::GetFrameHeightWithSpacing();
        const ImVec2 source(origin.x + 195.f, origin.y + 14.f + 1.5f * step);
        const float textureX = origin.x + 228.f;
        const float textureY = origin.y + 14.f;
        const float cardX = origin.x + canvas->StateStorage.GetFloat(canvas->GetID("##card_x")) + 3.f;
        const float mid = ImGui::GetFrameHeight() * 0.5f;
        const auto mouse = [&](ImVec2 pos) { io.AddMousePosEvent(pos.x, pos.y); frame(); };
        const auto click = [&](ImGuiMouseButton button, bool down) { io.AddMouseButtonEvent(button, down); frame(); };
        const auto drag = [&](ImVec2 from, ImVec2 to) {
            mouse(from);
            click(ImGuiMouseButton_Left, true);
            mouse(to);
            frame();
            click(ImGuiMouseButton_Left, false);
        };
        drag(source, {textureX, textureY + 3.3f * step});
        drag(source, {textureX, textureY + 4.3f * step});
        drag(source, {textureX, textureY + 5.3f * step});
        drag(source, {cardX, scaleRow.y + mid});
        drag(source, {cardX, offsetRow.y + mid});
        const auto& texture = graph.nodes.back();
        CHECK(ctx, texture.uvScaleLink == 1 && texture.uvOffsetLink == 1 && texture.uvScrollLink == 1);
        CHECK(ctx, graph.uvScaleLink == 1 && graph.uvOffsetLink == 1);
        CHECK(ctx, texture.uvScale.x == 1.f && material.uvOffset.x == 0.f);
        std::string log;
        frame(&log);
        CHECK(ctx, log.find("4.125") < log.rfind("4.125") && log.find("2.375") < log.rfind("2.375"));
        drag({source.x, source.y + 80.f}, {textureX, textureY + 3.3f * step});
        CHECK_EQ(ctx, texture.uvScaleLink, 1u);
        CHECK(ctx, !gui->OpenPopupStack.empty());
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestMaterialGraphSockets(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    assets::MaterialAsset material;
    material.baseColorTexture.path = "Textures/original.png";
    material.normalTexture.path = "Textures/normal.png";
    auto& graph = material.graph;
    graph.nodes.push_back({1, assets::MaterialNodeType::Value, 0, 0, {}, {14.f, 14.f}});

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1000.f, 800.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto materialType = EditorMaterialTemplate::PbrLit;
    const auto frame = [&](const char* texture = nullptr, std::string* drawnText = nullptr) {
        ImGui::NewFrame();
        if (texture && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern))
        {
            ImGui::SetDragDropPayload("KROM_ASSET_TEXTURE", texture, std::strlen(texture) + 1);
            ImGui::EndDragDropSource();
        }
        ImGui::SetNextWindowPos(ImVec2(10.f, 10.f));
        ImGui::SetNextWindowSize(ImVec2(850.f, 620.f));
        ImGui::Begin("Graph test");
        if (drawnText)
            ImGui::LogToBuffer(0);
        DrawMaterialGraph(editor, material, materialType);
        if (drawnText)
        {
            *drawnText = gui->LogBuffer.c_str();
            ImGui::LogFinish();
        }
        ImGui::End();
        ImGui::Render();
    };
    frame();
    frame();
    const ImGuiWindow* canvas = nullptr;
    for (auto* window : gui->Windows)
        if (std::strstr(window->Name, "##material_graph_canvas"))
            canvas = window;
    CHECK(ctx, canvas != nullptr);
    if (canvas)
    {
        const ImVec2 origin = canvas->DC.CursorStartPos;
        const float step = ImGui::GetFrameHeightWithSpacing();
        const float y = origin.y + 14.f + 1.5f * step;
        // The material card has a title row above its inputs.
        const float cardY = y + step;
        const float outputX = origin.x + 14.f + 181.f;
        const float inputX = std::max(origin.x + 220.f, canvas->ContentRegionRect.Max.x - 329.f) + 3.f;
        const auto link = [&](float inputY) {
            io.AddMousePosEvent(outputX, y);
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            frame();
            io.AddMousePosEvent(inputX, inputY);
            frame();
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            frame();
        };
        const auto rightClick = [&](float x, float atY) {
            io.AddMousePosEvent(x, atY);
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
            frame();
        };
        link(cardY);
        CHECK_EQ(ctx, graph.baseColor, 1u);
        std::string linkedColorText;
        frame(nullptr, &linkedColorText);
        CHECK(ctx, linkedColorText.find("Alpha") != std::string::npos);
        rightClick(inputX, cardY);
        CHECK_EQ(ctx, graph.baseColor, 0u);
        frame(nullptr, &linkedColorText);
        CHECK(ctx, linkedColorText.find("Alpha") == std::string::npos);
        CHECK_EQ(ctx, material.baseColorTexture.path, std::string("Textures/original.png"));
        CHECK(ctx, gui->OpenPopupStack.empty());

        io.AddMousePosEvent(inputX + 308.f - ImGui::GetFrameHeight() * 0.5f, cardY + step);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
        CHECK(ctx, material.normalTexture.path.empty());

        io.AddMousePosEvent(inputX + 40.f, cardY + step);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame("Textures/replacement.png");
        frame("Textures/replacement.png");
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame("Textures/replacement.png");
        CHECK_EQ(ctx, material.normalTexture.path, std::string("Textures/replacement.png"));
        CHECK_EQ(ctx, graph.nodes.size(), size_t(1));

        graph.nodes[0].type = assets::MaterialNodeType::NormalBlend;
        link(cardY + step);
        CHECK_EQ(ctx, graph.normal, 1u);
        CHECK(ctx, assets::CompileMaterialGraph(graph).normalOutput >= 0);
        rightClick(inputX, cardY + step);
        CHECK_EQ(ctx, graph.normal, 0u);
        CHECK(ctx, gui->OpenPopupStack.empty());
        graph.nodes[0].type = assets::MaterialNodeType::Value;

        link(cardY + 5.f * step);
        CHECK_EQ(ctx, graph.metallic, 1u);
        link(cardY + 6.f * step);
        CHECK_EQ(ctx, graph.roughness, 1u);
        std::string drawnText;
        frame(nullptr, &drawnText);
        const std::string linkedTitle = std::string(Translate("material.metallic")) + " / " +
                                        Translate("material.roughness");
        CHECK(ctx, drawnText.find(linkedTitle) != std::string::npos);
        rightClick(inputX, cardY + 5.f * step);
        CHECK_EQ(ctx, graph.metallic, 0u);
        CHECK_EQ(ctx, graph.roughness, 1u);
        CHECK(ctx, gui->OpenPopupStack.empty());

        io.AddMousePosEvent(inputX, cardY + 6.f * step);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMousePosEvent(origin.x + 230.f, origin.y + 100.f);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
        CHECK_EQ(ctx, graph.roughness, 0u);
        frame(nullptr, &drawnText);
        CHECK(ctx, drawnText.find(linkedTitle) == std::string::npos);
        CHECK(ctx, drawnText.find(Translate("material.graph_value")) != std::string::npos);

        rightClick(origin.x + 230.f, origin.y + 100.f);
        CHECK(ctx, !gui->OpenPopupStack.empty());
        frame();
        if (!gui->OpenPopupStack.empty())
        {
            const auto* popup = gui->OpenPopupStack.back().Window;
            CHECK(ctx, popup != nullptr);
            if (popup)
            {
                const ImVec2 start = popup->DC.CursorStartPos;
                const float addY = start.y + ImGui::GetTextLineHeightWithSpacing() + step + ImGui::GetFrameHeight() * 0.5f;
                io.AddMousePosEvent(start.x + 10.f, addY);
                frame();
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                frame();
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                frame();
                CHECK_EQ(ctx, graph.nodes.size(), size_t(2));
                if (graph.nodes.size() == 2)
                {
                    // Placed where the canvas was clicked, snapped to the 20-unit grid.
                    CHECK_EQ(ctx, graph.nodes.back().position.x, 240.f);
                    CHECK_EQ(ctx, graph.nodes.back().position.y, 100.f);
                }
            }
        }

        for (auto type : {EditorMaterialTemplate::Unlit, EditorMaterialTemplate::LegacyLit, EditorMaterialTemplate::Custom})
        {
            materialType = type;
            frame();
            CHECK(ctx, gui->OpenPopupStack.empty());
            rightClick(origin.x + 230.f, origin.y + 420.f);
            CHECK(ctx, !gui->OpenPopupStack.empty());
            io.AddMousePosEvent(origin.x + 5.f, origin.y + 5.f);
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            frame();
        }
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestMaterialParameterPerObject(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterMeshRendererComponents(meta);
    World world(meta);
    MaterialSystem materials;
    renderer::unlit::UnlitMaterialCreateInfo info{};
    info.materialGraph = true;
    const auto base = renderer::unlit::UnlitMaterial::Register(materials, info);

    assets::MaterialGraph graph;
    graph.nodes.push_back({1, assets::MaterialNodeType::Parameter, 0, 0, {1.f, 0.f, 0.f}, {}, "Glow"});
    graph.baseColor = 1;
    const auto compiled = assets::CompileMaterialGraph(graph);
    CHECK_EQ(ctx, compiled.parameters.size(), size_t(1));
    renderer::SetMaterialGraph(materials, base, compiled, std::array<TextureHandle, assets::kMaterialGraphMaxTextures>{});

    const auto nodeValue = [&](MaterialHandle handle) {
        const auto* instance = materials.GetInstance(handle);
        for (const auto& param : instance->parameterOverrides)
            if (param.name == "graphNode0")
                return param.value.f[0];
        return -1.f;
    };
    const EntityID a = world.CreateEntity();
    const EntityID b = world.CreateEntity();
    world.Add<MaterialComponent>(a).material = base;
    world.Add<MaterialComponent>(b).material = base;

    gameplay::MaterialParameterInstances instances;
    CHECK(ctx, instances.Set(materials, world, a, "Glow", {5.f, 5.f, 5.f}));
    const MaterialHandle own = world.Get<MaterialComponent>(a)->material;
    CHECK(ctx, own != base);
    CHECK(ctx, world.Get<MaterialComponent>(b)->material == base);
    CHECK_EQ(ctx, nodeValue(own), 5.f);
    CHECK_EQ(ctx, nodeValue(base), 1.f); // Other objects keep the shared value.

    CHECK(ctx, instances.Set(materials, world, a, "Glow", {2.f, 2.f, 2.f}));
    CHECK(ctx, world.Get<MaterialComponent>(a)->material == own);
    CHECK_EQ(ctx, nodeValue(own), 2.f);
    CHECK_EQ(ctx, instances.Count(), size_t(1));
    CHECK(ctx, !instances.Set(materials, world, a, "Unknown", {1.f, 1.f, 1.f}));
    CHECK_EQ(ctx, instances.Count(), size_t(1));

    world.DestroyEntity(a);
    instances.CollectDestroyed(world);
    CHECK_EQ(ctx, instances.Count(), size_t(0));
    CHECK(ctx, materials.GetInstance(own) == nullptr);

    auto pbr = renderer::pbr::PbrMasterMaterial::Create(materials, {});
    const MaterialHandle direct = pbr.CreateInstance("Direct UV").Build();
    world.Get<MaterialComponent>(b)->material = direct;
    const EntityID c = world.CreateEntity();
    world.Add<MaterialComponent>(c).material = direct;
    gameplay::MaterialScriptService materialService(instances, materials, world);
    script::ScriptServices services;
    services.materials = &materialService;
    script::ScriptFrameContext scriptContext(0.f, b, services);
    CHECK(ctx, scriptContext.SetMaterialUV(NULL_ENTITY, {3.f, 2.f}, {0.25f, 0.5f}));
    const MaterialHandle directOverride = world.Get<MaterialComponent>(b)->material;
    CHECK(ctx, directOverride != direct && world.Get<MaterialComponent>(c)->material == direct);
    CHECK_EQ(ctx, materials.GetCBLayout(directOverride).GetOffset("graphOutputs"), UINT32_MAX);
    auto* directInstance = materials.GetInstance(directOverride);
    auto* sharedInstance = materials.GetInstance(direct);
    CHECK(ctx, directInstance && sharedInstance);
    if (directInstance && sharedInstance)
    {
        const auto* changed = directInstance->GetFloatPtr("uvScale");
        const auto* unchanged = sharedInstance->GetFloatPtr("uvScale");
        CHECK(ctx, changed && changed[0] == 3.f && changed[1] == 2.f);
        CHECK(ctx, unchanged && unchanged[0] == 1.f && unchanged[1] == 1.f);
        const auto* offset = directInstance->GetFloatPtr("uvOffset");
        CHECK(ctx, offset && offset[0] == 0.25f && offset[1] == 0.5f);
    }
    instances.Release();
}

static void CheckEditorWindowMaximize(test::TestContext& ctx, const std::string& title,
                                      bool EditorState::*open, void (*draw)(EditorFrameContext&))
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    state.*open = true;
    assets::AssetPipeline pipeline(registry);
    editor.assetPipeline = &pipeline;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {2560.f, 1600.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        ImGui::NewFrame();
        draw(editor);
        ImGui::Render();
    };
    frame();
    if (draw == DrawAnimationWindow)
        ImGui::SetWindowPos(TranslateLabel("animation.timeline", "Timeline##editor").c_str(), ImVec2(60.f, 800.f));
    frame();
    const auto* window = ImGui::FindWindowByName(title.c_str());
    CHECK(ctx, window != nullptr);
    if (window)
    {
        const auto clickSizeButton = [&] {
            const auto& style = ImGui::GetStyle();
            const auto titleBar = window->TitleBarRect();
            const float fontSize = ImGui::GetFontSize();
            io.AddMousePosEvent(titleBar.Max.x - window->WindowBorderSize - style.FramePadding.x -
                                   1.5f * fontSize - style.ItemInnerSpacing.x,
                               titleBar.GetCenter().y);
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            frame();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            frame();
            frame();
        };
        const ImVec2 normalPos = window->Pos;
        const ImVec2 normalSize = window->Size;
        clickSizeButton();
        const auto* viewport = ImGui::GetMainViewport();
        CHECK_EQ(ctx, window->Pos.x, viewport->WorkPos.x);
        CHECK_EQ(ctx, window->Pos.y, viewport->WorkPos.y);
        CHECK_EQ(ctx, window->Size.x, viewport->WorkSize.x);
        CHECK_EQ(ctx, window->Size.y, viewport->WorkSize.y);

        io.DisplaySize = {1920.f, 1080.f};
        frame();
        CHECK_EQ(ctx, window->Size.x, viewport->WorkSize.x);
        CHECK_EQ(ctx, window->Size.y, viewport->WorkSize.y);
        clickSizeButton();
        CHECK_EQ(ctx, window->Pos.x, normalPos.x);
        CHECK_EQ(ctx, window->Pos.y, normalPos.y);
        CHECK_EQ(ctx, window->Size.x, normalSize.x);
        CHECK_EQ(ctx, window->Size.y, normalSize.y);
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestEditorWindowMaximize(test::TestContext& ctx)
{
    CheckEditorWindowMaximize(ctx, TranslateLabel("material.title", "Materialeditor##editor"),
                              &EditorState::materialWindowOpen, DrawMaterialLibrary);
    CheckEditorWindowMaximize(ctx, TranslateLabel("animation.title", "Animation##editor"),
                              &EditorState::animationWindowOpen, DrawAnimationWindow);
    CheckEditorWindowMaximize(ctx, TranslateLabel("controller.title", "Controller##editor"),
                              &EditorState::controllerWindowOpen, DrawControllerGraphWindow);
    CheckEditorWindowMaximize(ctx, TranslateLabel("ui_editor.title", "UI##editor_ui"),
                              &EditorState::uiWindowOpen, DrawUiWindow);
}

static void TestUiWindowDocuments(test::TestContext& ctx)
{
    namespace ui = engine::addons::ui;
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    ClearEditorHistory(state);
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto root = std::filesystem::absolute("out/ui-window/" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(root);
    editor.assetPipeline = &pipeline;
    ui::UiSystem system;
    system.SetAssetRoot(root);
    editor.gameUi = &system;

    const std::string path = CreateUiLayoutAsset(editor, root / "UI");
    CHECK_EQ(ctx, path, std::string("UI/NewLayout.kui"));
    CHECK(ctx, OpenUiLayout(editor, path) && state.uiWindowOpen);
    CHECK(ctx, OpenUiLayoutCopy(path) && !UiLayoutDirty(path));
    CHECK(ctx, !OpenUiLayout(editor, "UI/none.kui"));

    const auto add = [&](const char* name) {
        return EditOpenUiLayout(editor, path, [&](ui::UiLayout& layout) {
            ui::UiElement element = ui::MakeUiElement(ui::UiElementType::Text);
            element.name = name;
            element.text.font = "Fonts/a.ttf";
            return !ui::AddUiElement(layout, "", element).empty();
        });
    };
    const auto count = [&] { return OpenUiLayoutCopy(path)->elements.size(); };
    CHECK(ctx, add("One") && add("Two"));
    CHECK(ctx, !EditOpenUiLayout(editor, path, [](ui::UiLayout& layout) { layout.elements.clear(); return false; }));
    CHECK_EQ(ctx, count(), size_t{2});
    SelectUiElements(path, {"Two", "gone"});
    CHECK_EQ(ctx, SelectedUiElements(path).size(), size_t{1});

    // One undo step per edit; the selection loses what is gone.
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, count(), size_t{1});
    CHECK(ctx, SelectedUiElements(path).empty());
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, count(), size_t{2});

    CHECK(ctx, SaveOpenUiLayoutsIfChanged(editor) && !UiLayoutDirty(path));
    ui::UiLayout read;
    std::string error;
    CHECK(ctx, system.LoadLayout(path, read, error) && read.elements.size() == 2u);

    // A renamed file and moved fonts are followed, also with unsaved changes.
    CHECK(ctx, add("Three"));
    RelocateOpenUiLayouts({"Fonts", "Type", true});
    CHECK_EQ(ctx, OpenUiLayoutCopy(path)->elements[0].text.font, std::string("Type/a.ttf"));
    CHECK(ctx, MoveEditorAssetPath(editor, root / "UI/NewLayout.kui", root / "UI/HUD.kui", "history.rename_asset"));
    CHECK(ctx, !OpenUiLayoutCopy(path) && OpenUiLayoutCopy("UI/HUD.kui"));
    CHECK(ctx, SaveOpenUiLayoutsIfChanged(editor));
    CHECK(ctx, !std::filesystem::exists(root / "UI/NewLayout.kui"));
    CHECK(ctx, system.LoadLayout("UI/HUD.kui", read, error) && read.elements.size() == 3u);
    state.uiWindowOpen = false;
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// The canvas with a real mouse and keyboard, frame by frame.
static void TestUiWindowCanvas(test::TestContext& ctx)
{
    namespace ui = engine::addons::ui;
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    ClearEditorHistory(state);
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto root = std::filesystem::absolute("out/ui-canvas/" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(root);
    editor.assetPipeline = &pipeline;
    ui::UiSystem system;
    system.SetAssetRoot(root);
    editor.gameUi = &system;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.DisplaySize = {2560.f, 1600.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        io.DeltaTime = 0.5f;   // no double clicks by accident
        ImGui::NewFrame();
        DrawUiWindow(editor);
        ImGui::Begin("Inspector");
        (void)DrawUiElementCard(editor);
        ImGui::End();
        ImGui::Render();
    };

    const std::string path = CreateUiLayoutAsset(editor, root);
    CHECK(ctx, OpenUiLayout(editor, path));
    CHECK(ctx, EditOpenUiLayout(editor, path, [](ui::UiLayout& layout) {
        ui::UiElement a = ui::MakeUiElement(ui::UiElementType::Panel);
        a.name = "A";
        a.x = {ui::UiAnchor::Start, 400.f, ui::UiSizeMode::Fixed, 200.f};
        a.y = {ui::UiAnchor::Start, 300.f, ui::UiSizeMode::Fixed, 100.f};
        ui::UiElement child = a;
        child.name = "Child";
        child.x = {ui::UiAnchor::Start, 10.f, ui::UiSizeMode::Fixed, 50.f};
        child.y = {ui::UiAnchor::Start, 10.f, ui::UiSizeMode::Fixed, 50.f};
        a.children.push_back(child);
        ui::UiElement b = ui::MakeUiElement(ui::UiElementType::Panel);
        b.name = "B";
        b.x = {ui::UiAnchor::End, 500.f, ui::UiSizeMode::Fixed, 120.f};   // 1300 to 1420
        b.y = {ui::UiAnchor::End, 200.f, ui::UiSizeMode::Fixed, 80.f};    // 800 to 880
        layout.elements = {a, b};
        return true;
    }));
    for (int i = 0; i < 4; ++i)
        frame();
    ImGui::SetWindowSize(TranslateLabel("ui_editor.title", "UI##editor_ui").c_str(), ImVec2(1800.f, 1100.f));
    ImGui::SetWindowPos("Inspector", ImVec2(1950.f, 60.f));
    frame();
    io.AddKeyEvent(ImGuiKey_F, true);    // whole screen in view
    frame();
    io.AddKeyEvent(ImGuiKey_F, false);
    frame();
    frame();

    const auto element = [&](const char* name) -> const ui::UiElement& { return *ui::FindUiElement(*OpenUiLayoutCopy(path), name); };
    const auto near = [](float a, float b) { return std::abs(a - b) < 0.02f; };
    const auto mouse = [&](float x, float y) {
        float sx = 0.f, sy = 0.f;
        CHECK(ctx, UiCanvasToScreen(x, y, sx, sy));
        io.AddMousePosEvent(sx, sy);
        frame();
    };
    const auto button = [&](bool down) {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        frame();
        frame();
    };
    const auto drag = [&](float x0, float y0, float x1, float y1) {
        mouse(x0, y0);
        button(true);
        mouse((x0 + x1) * 0.5f, (y0 + y1) * 0.5f);
        mouse(x1, y1);
        button(false);
    };
    const auto key = [&](ImGuiKey k) {
        io.AddKeyEvent(k, true);
        frame();
        io.AddKeyEvent(k, false);
        frame();
        frame();
    };

    // A click selects the topmost element, a drag moves it along the grid.
    mouse(550.f, 350.f);
    button(true);
    button(false);
    CHECK(ctx, SelectedUiElements(path) == std::vector<std::string>{"A"});
    drag(550.f, 350.f, 603.f, 377.f);
    CHECK(ctx, near(element("A").x.offset, 450.f) && near(element("A").y.offset, 330.f));
    CHECK(ctx, UndoEditorHistory(editor));   // the whole drag is one step
    CHECK(ctx, near(element("A").x.offset, 400.f) && near(element("A").y.offset, 300.f));
    frame();

    // Inside a selected element the drag takes the whole, a click picks the child.
    drag(430.f, 330.f, 480.f, 330.f);
    CHECK(ctx, near(element("A").x.offset, 450.f) && near(element("A/Child").x.offset, 10.f));
    mouse(480.f, 330.f);
    button(true);
    button(false);
    CHECK(ctx, SelectedUiElements(path) == std::vector<std::string>{"A/Child"});

    // Edges of siblings win over the grid: B's top comes to A's top, anchored at the bottom.
    drag(1360.f, 840.f, 1360.f, 343.f);
    CHECK(ctx, near(element("B").y.offset, 1080.f - 300.f - 80.f) && element("B").y.anchor == ui::UiAnchor::End);
    // Alt places freely.
    io.AddKeyEvent(ImGuiMod_Alt, true);
    drag(1360.f, 340.f, 1363.f, 443.f);
    io.AddKeyEvent(ImGuiMod_Alt, false);
    frame();
    CHECK(ctx, std::abs(element("B").x.offset - 497.f) < 1.5f && std::abs(element("B").y.offset - 597.f) < 1.5f);

    // Handle in the middle of the right edge: only the width, the left edge stays.
    const float right = 1920.f - element("B").x.offset, left = right - 120.f;
    const float middle = 1080.f - element("B").y.offset - 40.f;
    drag(right, middle, right + 61.f, middle);
    const float newRight = 1920.f - element("B").x.offset;
    CHECK(ctx, near(newRight - element("B").x.size, left) && near(std::round(newRight / 10.f) * 10.f, newRight));
    CHECK(ctx, near(element("B").y.size, 80.f));

    // Rubber band around both, then arrow keys.
    drag(300.f, 200.f, 1700.f, 900.f);
    CHECK_EQ(ctx, SelectedUiElements(path).size(), size_t{2});
    const float ax = element("A").x.offset, bx = element("B").x.offset;
    key(ImGuiKey_RightArrow);
    CHECK(ctx, near(element("A").x.offset, ax + 1.f) && near(element("B").x.offset, bx - 1.f));

    // Copy, paste, delete.
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    key(ImGuiKey_D);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frame();
    CHECK_EQ(ctx, OpenUiLayoutCopy(path)->elements.size(), size_t{4});
    key(ImGuiKey_Delete);
    CHECK_EQ(ctx, OpenUiLayoutCopy(path)->elements.size(), size_t{2});
    for (int i = 0; i < 3; ++i)
        CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, near(element("A").x.offset, ax));

    // The picture for the app, in the size of its target.
    frame();
    const ui::UiFrame* picture = UiWindowFrame(editor, 960u, 540u);
    CHECK(ctx, picture && picture->layouts.size() == 1u && near(picture->layouts[0]->canvas.scale, 0.5f));
    CHECK(ctx, picture && UiWindowFrame(editor, 960u, 540u)->revision == picture->revision);

    (void)SaveOpenUiLayoutsIfChanged(editor);
    state.uiWindowOpen = false;
    frame();
    CHECK_EQ(ctx, editor.uiWindowRequestWidth, 0u);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// The particle window: hidden copy, a timeline that always shows the same
// picture at the same time, inspector edits as undo steps, saving the prefab.
static void TestParticleWindow(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterParticleComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    ClearEditorHistory(state);
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto root = std::filesystem::absolute("out/particle-window/" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(root);
    editor.assetPipeline = &pipeline;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1600.f, 1000.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    bool cardShown = false;
    const auto frame = [&] {
        io.DeltaTime = 0.25f;
        ImGui::NewFrame();
        DrawParticleWindow(editor);
        ImGui::Begin("Inspector");
        cardShown = DrawParticleEffectCard(editor);
        ImGui::End();
        ImGui::Render();
    };
    const auto copyEmitters = [&] {
        std::vector<EntityID> found;
        world.View<ParticleEmitterComponent>([&](EntityID id, ParticleEmitterComponent&) {
            if (world.Has<EditorRuntimeGizmoTag>(id))
                found.push_back(id);
        });
        return found;
    };

    const std::string path = CreateParticleEffectAsset(editor, root / "Effects");
    CHECK_EQ(ctx, path, std::string("Effects/NewEffect.prefab"));
    CHECK(ctx, IsParticleEffectFile(root / path));
    CHECK(ctx, OpenParticleEffect(editor, path) && state.particleWindowOpen);
    CHECK(ctx, !OpenParticleEffect(editor, "Effects/none.prefab"));
    for (int i = 0; i < 4; ++i)
        frame();
    CHECK_EQ(ctx, ActiveParticleEffect(), path);
    CHECK_EQ(ctx, ParticleWindowObjects().size(), size_t{1});
    CHECK_EQ(ctx, SelectedParticleWindowObject(), 0);
    CHECK(ctx, cardShown && state.particlePreviewActive);
    CHECK_EQ(ctx, copyEmitters().size(), size_t{1});
    CHECK(ctx, ParticleWindowPlaying() && ParticleWindowTime() > 0.f && ParticleWindowParticleCount() > 0u);
    CHECK(ctx, ParticleWindowSystem() != nullptr);

    // Same time, same picture: forwards, back and forwards again.
    SetParticleWindowTime(1.f);
    frame();
    const uint32_t atOne = ParticleWindowParticleCount();
    const auto positions = [&] {
        std::vector<float> xs;
        for (const EntityID id : copyEmitters())
            if (const auto* list = ParticleWindowSystem()->Particles(id))
                for (const auto& particle : *list)
                    xs.push_back(particle.position.x + particle.position.y * 3.f + particle.position.z * 7.f);
        return xs;
    };
    const std::vector<float> first = positions();
    SetParticleWindowTime(0.2f);
    frame();
    CHECK(ctx, ParticleWindowParticleCount() < atOne);
    SetParticleWindowTime(1.f);
    frame();
    CHECK_EQ(ctx, ParticleWindowParticleCount(), atOne);
    CHECK(ctx, positions() == first);
    CHECK(ctx, !ParticleWindowPlaying());

    // A steady effect plays on over the end of the timeline instead of starting empty.
    SetParticleWindowPlaying(true);
    float before = ParticleWindowTime();
    int turns = 0;
    uint32_t fewest = UINT32_MAX;
    for (int i = 0; i < 400 && turns < 2; ++i)
    {
        frame();
        if (ParticleWindowTime() < before)
            ++turns;
        before = ParticleWindowTime();
        fewest = std::min(fewest, ParticleWindowParticleCount());
    }
    CHECK_EQ(ctx, turns, 2);
    CHECK(ctx, fewest + 10u >= atOne);
    // Going to a time still shows the picture of the first run.
    SetParticleWindowTime(1.f);
    frame();
    CHECK_EQ(ctx, ParticleWindowParticleCount(), atOne);
    CHECK(ctx, positions() == first);

    // An edit in the card is one undo step of the window, saved into the prefab.
    CHECK(ctx, !CanUndoEditorHistory(state));
    world.Get<ParticleEmitterComponent>(copyEmitters().front())->emitRate = 5.f;
    frame();
    CHECK(ctx, CanUndoEditorHistory(state));
    CHECK_EQ(ctx, GetUndoEditorHistoryLabel(state), std::string(Translate("history.edit_particle_effect")));
    CHECK(ctx, ParticleWindowParticleCount() < atOne);   // paused: simulated again with the new rate
    (void)SaveOpenParticleEffectsIfChanged(editor);       // saved automatically already, or now
    CHECK(ctx, !ParticleEffectDirty(path));
    engine::addons::prefab::PrefabAsset saved;
    std::string error;
    CHECK(ctx, engine::addons::prefab::LoadPrefabFromFile(root / path, registry, saved, &error));
    CHECK(ctx, saved.records.size() == 1u && saved.records[0].particleEmitter &&
               saved.records[0].particleEmitter->emitRate == 5.f);
    CHECK(ctx, UndoEditorHistory(editor));
    for (int i = 0; i < 3; ++i)
        frame();
    CHECK_EQ(ctx, copyEmitters().size(), size_t{1});
    CHECK(ctx, world.Get<ParticleEmitterComponent>(copyEmitters().front())->emitRate == 50.f);

    // Building an effect: a template, then copy, rename, move, hide, delete, offset.
    (void)SaveOpenParticleEffectsIfChanged(editor);
    ClearEditorHistory(state);
    const std::string fire = CreateParticleEffectAsset(editor, root / "Effects", ParticleTemplate::Fire);
    CHECK(ctx, !fire.empty() && IsParticleEffectFile(root / fire));
    CHECK(ctx, OpenParticleEffect(editor, fire));
    for (int i = 0; i < 4; ++i)
        frame();
    CHECK_EQ(ctx, ActiveParticleEffect(), fire);
    const std::vector<std::string> original = ParticleWindowObjects();
    CHECK_EQ(ctx, original.size(), size_t{3});   // root, flames, embers
    CHECK_EQ(ctx, ParticleWindowSimulatedEmitters(), 2u);
    CHECK_EQ(ctx, SelectedParticleWindowObject(), 1);
    CHECK(ctx, ParticleWindowParticleCount() > 0u);

    CHECK(ctx, DuplicateParticleWindowObject(editor));
    frame();
    frame();
    std::vector<std::string> objects = ParticleWindowObjects();
    CHECK_EQ(ctx, objects.size(), size_t{4});
    CHECK(ctx, objects.size() == 4u && objects[2] == original[1] + " 2");   // right after the original
    CHECK_EQ(ctx, SelectedParticleWindowObject(), 2);
    CHECK_EQ(ctx, ParticleWindowSimulatedEmitters(), 3u);

    CHECK(ctx, RenameParticleWindowObject(editor, "Big Flames"));
    frame();
    CHECK(ctx, ParticleWindowObjects().size() == 4u && ParticleWindowObjects()[2] == "Big Flames");

    CHECK(ctx, MoveParticleWindowObject(editor, 3, 1));   // embers before the flames
    frame();
    frame();
    objects = ParticleWindowObjects();
    CHECK(ctx, objects.size() == 4u && objects[1] == original[2] && objects[2] == original[1] && objects[3] == "Big Flames");
    CHECK(ctx, !MoveParticleWindowObject(editor, 0, 1));  // the root stays

    SetParticleWindowObjectHidden(1, true);
    frame();
    CHECK_EQ(ctx, ParticleWindowSimulatedEmitters(), 2u);
    SetParticleWindowObjectHidden(0, true);               // the root hides everything below it
    frame();
    CHECK_EQ(ctx, ParticleWindowSimulatedEmitters(), 0u);
    SetParticleWindowObjectHidden(0, false);
    SetParticleWindowObjectHidden(1, false);
    frame();
    CHECK_EQ(ctx, ParticleWindowSimulatedEmitters(), 3u);

    SelectParticleWindowObject(0);
    CHECK(ctx, !DeleteParticleWindowObject(editor) && !DuplicateParticleWindowObject(editor));
    SelectParticleWindowObject(3);
    CHECK(ctx, DeleteParticleWindowObject(editor));
    frame();
    frame();
    CHECK_EQ(ctx, ParticleWindowObjects().size(), size_t{3});

    // The gizmo moves the copy; the offset goes into the prefab.
    SelectParticleWindowObject(2);
    EntityID moved = NULL_ENTITY;
    world.View<NameComponent>([&](EntityID id, NameComponent& name) {
        if (world.Has<EditorRuntimeGizmoTag>(id) && name.name == original[1])
            moved = id;
    });
    CHECK(ctx, moved.IsValid());
    if (auto* transform = moved.IsValid() ? world.Get<TransformComponent>(moved) : nullptr)
    {
        transform->localPosition = {1.f, 2.f, 3.f};
        transform->dirty = true;
    }
    frame();
    (void)SaveOpenParticleEffectsIfChanged(editor);
    engine::addons::prefab::PrefabAsset built;
    CHECK(ctx, engine::addons::prefab::LoadPrefabFromFile(root / fire, registry, built, &error));
    CHECK_EQ(ctx, built.records.size(), size_t{3});
    if (built.records.size() == 3u)
    {
        CHECK(ctx, built.records[built.rootIndex].parentIndex < 0);
        CHECK(ctx, built.records[1].name == original[2] && built.records[2].name == original[1]);
        CHECK(ctx, built.records[1].parentIndex == static_cast<int32_t>(built.rootIndex) &&
                   built.records[2].parentIndex == static_cast<int32_t>(built.rootIndex));
        CHECK(ctx, (built.records[2].localPosition - math::Vec3{1.f, 2.f, 3.f}).Length() < 1e-5f);
        CHECK(ctx, !built.records[1].id.empty() && built.records[1].id != built.records[2].id);
    }

    // Every change was one step: undo leads back to the template.
    int undone = 0;
    while (CanUndoEditorHistory(state) && undone < 10)
    {
        CHECK(ctx, UndoEditorHistory(editor));
        ++undone;
        frame();
    }
    frame();
    CHECK_EQ(ctx, undone, 5);   // copy, rename, move, delete, offset
    CHECK(ctx, ParticleWindowObjects() == original);
    CHECK_EQ(ctx, ParticleWindowSimulatedEmitters(), 2u);

    // Time 0 is the start as in the scene: a prewarmed effect is already there
    // (it blinked empty when the timeline looped).
    for (const EntityID id : copyEmitters())
    {
        auto* emitter = world.Get<ParticleEmitterComponent>(id);
        emitter->looping = emitter->prewarm = true;
    }
    frame();
    SetParticleWindowTime(0.f);
    frame();
    CHECK(ctx, ParticleWindowParticleCount() > 0u);

    // At the end of a pass the playhead goes back to 0 and the effect starts again.
    const float length = ParticleWindowLength();
    SetParticleWindowTime(length - 0.1f);
    SetParticleWindowPlaying(true);
    for (int i = 0; i < 3; ++i)
        frame();   // 0.1 s per frame at most
    CHECK(ctx, ParticleWindowPlaying() && ParticleWindowTime() < 0.5f);
    CHECK(ctx, ParticleWindowParticleCount() > 0u);
    SetParticleWindowPlaying(false);

    // Closing the window removes the copy.
    (void)SaveOpenParticleEffectsIfChanged(editor);
    state.particleWindowOpen = false;
    frame();
    CHECK(ctx, copyEmitters().empty() && !cardShown && ParticleWindowSystem() == nullptr);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

static void TestMaterialGraphUndo(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    ClearEditorHistory(state);
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto root = std::filesystem::absolute("out/material-graph-undo/" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(root);
    editor.assetPipeline = &pipeline;

    state.materialWindowOpen = true;
    state.selectedMaterialAssetLoaded = true;
    state.selectedMaterialAssetPath = PathToUtf8(root / "test.mat");
    auto& asset = state.selectedMaterialAssetData;
    asset.graph.nodes.push_back({1, assets::MaterialNodeType::Value, 0, 0, {}, {14.f, 14.f}});

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1600.f, 900.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        ImGui::NewFrame();
        DrawMaterialLibrary(editor);
        ImGui::Render();
    };
    frame();
    frame();
    ImGuiWindow* canvas = nullptr;
    for (auto* window : gui->Windows)
        if (std::strstr(window->Name, "##material_graph_canvas"))
            canvas = window;
    CHECK(ctx, canvas != nullptr);
    if (canvas)
    {
        const ImVec2 origin = canvas->DC.CursorStartPos;
        const float titleY = origin.y + 14.f + ImGui::GetFrameHeight() * 0.5f;
        io.AddMousePosEvent(origin.x + 40.f, titleY);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        for (int i = 1; i <= 3; ++i)
        {
            io.AddMousePosEvent(origin.x + 40.f + 20.f * static_cast<float>(i), titleY);
            frame();
        }
        CHECK(ctx, !CanUndoEditorHistory(state)); // Still dragging.
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
        frame();
        CHECK(ctx, asset.graph.nodes[0].position.x > 14.f);
        const float moved = asset.graph.nodes[0].position.x;

        CHECK(ctx, UndoEditorHistory(editor));
        CHECK_EQ(ctx, asset.graph.nodes[0].position.x, 14.f);
        CHECK(ctx, !CanUndoEditorHistory(state)); // The whole drag was one step.
        CHECK(ctx, RedoEditorHistory(editor));
        CHECK_EQ(ctx, asset.graph.nodes[0].position.x, moved);
        CHECK(ctx, UndoEditorHistory(editor));
        frame();

        io.AddMousePosEvent(origin.x + 14.f + 184.f - 13.f, titleY);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
        frame();
        CHECK(ctx, asset.graph.nodes.empty());
        CHECK(ctx, UndoEditorHistory(editor));
        CHECK_EQ(ctx, asset.graph.nodes.size(), size_t(1));
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    ClearEditorHistory(state);
}

static void TestCustomMaterialGraph(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const auto root = std::filesystem::absolute("out/custom-material-graph/" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    assets::AssetPipeline pipeline(registry);
    pipeline.SetAssetRoot(root);
    editor.assetPipeline = &pipeline;
    editor.engineAssetRoot = PathToUtf8(PathFromUtf8(KROM_SOURCE_DIR) / "shaders");
    const std::string shaderFile = PathToUtf8(root / "existing.vs.hlsl");
    const std::string oldSource = "float4 main(float3 p : POSITION) : SV_Position { return float4(p, 1); }";
    std::ofstream(PathFromUtf8(shaderFile)) << oldSource;

    state.materialWindowOpen = true;
    state.selectedMaterialAssetLoaded = true;
    state.selectedMaterialAssetPath = PathToUtf8(root / "test.mat");
    auto& asset = state.selectedMaterialAssetData;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1600.f, 900.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&](const char* file = nullptr) {
        ImGui::NewFrame();
        if (file && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern |
                                                ImGuiDragDropFlags_SourceNoPreviewTooltip))
        {
            ImGui::SetDragDropPayload("KROM_MOVE_FILE", file, std::strlen(file) + 1u);
            ImGui::EndDragDropSource();
        }
        DrawMaterialLibrary(editor);
        ImGui::Render();
    };
    const auto click = [&](ImVec2 pos) {
        io.AddMousePosEvent(pos.x, pos.y);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
    };

    frame();
    frame();
    ImGuiWindow* canvas = nullptr;
    for (auto* window : gui->Windows)
        if (std::strstr(window->Name, "##material_graph_canvas"))
            canvas = window;
    CHECK(ctx, canvas != nullptr);
    if (canvas)
    {
        const ImGuiID typeId = canvas->GetID("##material_type");
        ImGui::ActivateItemByID(typeId);
        frame();
        frame();
        CHECK(ctx, !gui->OpenPopupStack.empty());
        if (!gui->OpenPopupStack.empty() && gui->OpenPopupStack.back().Window)
        {
            const ImVec2 comboStart = gui->OpenPopupStack.back().Window->DC.CursorStartPos;
            click({comboStart.x + 12.f, comboStart.y + 3.f * ImGui::GetTextLineHeightWithSpacing() +
                                                       ImGui::GetTextLineHeight() * 0.5f});
        }
        CHECK_EQ(ctx, asset.templateName, std::string("custom"));
        frame();
        CHECK(ctx, canvas->Active);
        CHECK_EQ(ctx, canvas->GetID("##material_type"), typeId);

        const ImVec2 origin = canvas->DC.CursorStartPos;
        const float step = ImGui::GetFrameHeightWithSpacing();
        io.AddMousePosEvent(origin.x + 48.f, origin.y + 14.f + 1.5f * step);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame(shaderFile.c_str());
        frame(shaderFile.c_str());
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame(shaderFile.c_str());
        CHECK_EQ(ctx, PathFromUtf8(asset.vertexShaderPath).filename(), PathFromUtf8("existing.vs.hlsl"));
        const auto* vertex = registry.shaders.Get(asset.vertexShader);
        CHECK(ctx, vertex && vertex->stage == assets::ShaderStage::Vertex);

        const ImGuiID stageId = canvas->GetID("material.graph_pixel_shader");
        ImGui::ActivateItemByID(ImHashStr(Translate("material.graph_shader_text"), 0, stageId));
        frame();
        frame();
        CHECK(ctx, !gui->OpenPopupStack.empty());
        if (!gui->OpenPopupStack.empty() && gui->OpenPopupStack.back().Window)
        {
            CHECK(ctx, state.materialShaderDraft.starts_with("#include \"krom_platform.hlsl\""));
            CHECK(ctx, state.materialShaderDraft.find("cbuffer PerMaterial") != std::string::npos);
            const std::string code = "float4 main() : SV_Target { return float4(1, 0, 0, 1); }";
            state.materialShaderDraft = code;
            state.materialShaderDraftLanguage = 0;
            auto* modal = gui->OpenPopupStack.back().Window;
            ImGui::ActivateItemByID(modal->GetID(Translate("material.graph_shader_save")));
            frame();
            frame();
            CHECK_EQ(ctx, PathFromUtf8(asset.fragmentShaderPath).filename(), PathFromUtf8("test.ps.hlsl"));
            const auto* pixel = registry.shaders.Get(asset.fragmentShader);
            CHECK(ctx, pixel && pixel->stage == assets::ShaderStage::Fragment);
            std::ifstream saved(root / "test.ps.hlsl", std::ios::binary);
            const std::string savedCode((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());
            CHECK_EQ(ctx, savedCode, code);
            std::ifstream original(PathFromUtf8(shaderFile), std::ios::binary);
            const std::string originalCode((std::istreambuf_iterator<char>(original)), std::istreambuf_iterator<char>());
            CHECK_EQ(ctx, originalCode, oldSource);
        }
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestMaterialPropertyWidthStaysFixed(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    state.materialWindowOpen = true;
    state.selectedMaterialAssetLoaded = true;
    state.selectedMaterialAssetPath = "out/material-property-width/test.mat";
    auto& material = state.selectedMaterialAssetData;
    material.metallicFactor = 0.7f;
    material.graph.nodes.push_back({1, assets::MaterialNodeType::Value, 0, 0, {0.8f, 0.f, 0.f}});
    material.graph.metallic = 1;

    const bool autoSave = GetEditorPreferences().autoSaveEditors;
    SetAutoSaveEditorsForSession(false);
    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.DeltaTime = 1.f / 60.f;
    io.IniFilename = nullptr;
    io.DisplaySize = {1800.f, 1100.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        ImGui::NewFrame();
        DrawMaterialLibrary(editor);
        ImGui::Render();
    };
    frame();
    frame();

    auto* window = ImGui::FindWindowByName("Materialeditor##editor");
    ImGuiWindow* graph = nullptr;
    bool oldPanelVisible = false;
    for (auto* child : gui->Windows)
    {
        if (std::strstr(child->Name, "##material_graph_canvas"))
            graph = child;
        oldPanelVisible |= child->Active && (std::strstr(child->Name, "##material_properties_pane") ||
                                             std::strstr(child->Name, "##material_texture_cards"));
    }
    CHECK(ctx, window && graph);
    CHECK(ctx, !oldPanelVisible);
    if (window && graph)
    {
        const ImGuiID field = ImHashStr("##value", 0, graph->GetID("material.metallic"));
        const auto fieldWidth = [&](float windowWidth) {
            ImGui::SetWindowSize(window->Name, ImVec2(windowWidth, 900.f));
            ImGui::ActivateItemByID(field);
            frame();
            CHECK_EQ(ctx, gui->NavId, field);
            return graph->NavRectRel[ImGuiNavLayer_Main].GetWidth();
        };
        material.graph.metallic = 0;
        const float normal = fieldWidth(980.f);
        const float wide = fieldWidth(1480.f);
        CHECK_GT(ctx, normal, 0.f);
        CHECK(ctx, wide < 400.f);
        CHECK_EQ(ctx, wide, normal);

        const auto mouseButton = [&](bool down) {
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
            frame();
        };
        const auto doubleClick = [&](ImVec2 pos) {
            io.AddMousePosEvent(pos.x, pos.y);
            for (int tick = 0; tick < 24; ++tick)
                frame();
            mouseButton(true);
            mouseButton(false);
            mouseButton(true);
            mouseButton(false);
        };
        const auto key = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true);
            frame();
            io.AddKeyEvent(key, false);
            frame();
        };
        const auto fieldCenter = [&](ImGuiID id) {
            ImGui::ActivateItemByID(id);
            frame();
            CHECK_EQ(ctx, gui->NavId, id);
            return ImGui::WindowRectRelToAbs(graph, graph->NavRectRel[ImGuiNavLayer_Main]).GetCenter();
        };
        const auto canvasPoint = graph->InnerClipRect.GetCenter();
        io.AddMousePosEvent(canvasPoint.x, canvasPoint.y);
        frame();
        io.AddMouseWheelEvent(0.f, -2.f);
        frame();
        CHECK_GT(ctx, 1.f, graph->StateStorage.GetFloat(graph->GetID("##canvas_zoom"), 1.f));
        const ImVec2 card = fieldCenter(field);
        doubleClick(card);
        CHECK(ctx, ImGui::TempInputIsActive(field));
        io.AddInputCharactersUTF8("9");
        frame();
        key(ImGuiKey_Enter);
        CHECK_EQ(ctx, material.metallicFactor, 1.f);

        material.graph.metallic = 1;
        const ImGuiID node = ImHashStr("##value", 0, ImHashData(&material.graph.nodes.front().id, sizeof(uint32_t), graph->ID));
        const ImVec2 nodeField = fieldCenter(node);
        doubleClick(nodeField);
        CHECK(ctx, ImGui::TempInputIsActive(node));
        io.AddInputCharactersUTF8("7");
        frame();
        key(ImGuiKey_Enter);
        CHECK_EQ(ctx, material.graph.nodes.front().value.x, 1.f);
        CHECK(ctx, !ImGui::TempInputIsActive(node));

        doubleClick(nodeField);
        CHECK(ctx, ImGui::TempInputIsActive(node));
        io.AddInputCharactersUTF8("0.25");
        frame();
        key(ImGuiKey_Escape);
        CHECK_EQ(ctx, material.graph.nodes.front().value.x, 1.f);

        doubleClick(card);
        CHECK(ctx, !ImGui::TempInputIsActive(field));
        CHECK_EQ(ctx, material.graph.nodes.front().value.x, 1.f);
        CHECK_EQ(ctx, material.metallicFactor, 1.f);

        material.graph.metallic = 0;
        doubleClick(card);
        CHECK(ctx, ImGui::TempInputIsActive(field));
        key(ImGuiKey_Escape);
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        mouseButton(true);
        mouseButton(false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        frame();
        CHECK(ctx, ImGui::TempInputIsActive(field));
    }

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    SetAutoSaveEditorsForSession(autoSave);
}

static void TestMaterialPreviewMouseWheel(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    state.materialWindowOpen = true;
    state.selectedMaterialAssetLoaded = true;
    state.selectedMaterialAssetPath = "out/material-preview-scroll/test.mat";
    state.selectedMaterialAssetData.graph.nodes.push_back(
        {1, assets::MaterialNodeType::Value, 0, 0, {}, {14.f, 650.f}});

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1600.f, 540.f}; // A node lies below the visible area.
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        ImGui::NewFrame();
        DrawMaterialLibrary(editor);
        ImGui::Render();
    };
    frame();
    frame();

    const ImGuiWindow* preview = nullptr;
    const ImGuiWindow* board = nullptr;
    for (auto* child : gui->Windows)
    {
        if (std::strstr(child->Name, "##material_preview_pane"))
            preview = child;
        if (std::strstr(child->Name, "##material_graph_canvas"))
            board = child;
    }
    CHECK(ctx, preview && board);
    if (preview && board)
    {
        CHECK(ctx, preview->Pos.x < board->Pos.x);
        const float boardBottom = board->Pos.y + board->Size.y;
        CHECK_GT(ctx, 2.f, std::abs(boardBottom - (preview->Pos.y + preview->Size.y)));
        const float initialDistance = state.materialPreviewDistance;
        io.AddMousePosEvent(preview->DC.CursorStartPos.x + 40.f, preview->Pos.y + 100.f);
        frame();
        io.AddMouseWheelEvent(0.f, -1.f);
        frame();
        CHECK_GT(ctx, state.materialPreviewDistance, initialDistance);
        CHECK_EQ(ctx, board->Scroll.y, 0.f);

        // Over the graph the wheel zooms the graph (it never scrolls), not the preview.
        const float zoomedDistance = state.materialPreviewDistance;
        auto* boardWindow = const_cast<ImGuiWindow*>(board);
        const ImGuiID zoomId = boardWindow->GetID("##canvas_zoom");
        io.AddMousePosEvent(board->DC.CursorStartPos.x + 40.f, board->InnerRect.Max.y - 12.f);
        frame();
        io.AddMouseWheelEvent(0.f, -1.f);
        frame();
        CHECK_GT(ctx, 1.f, boardWindow->StateStorage.GetFloat(zoomId, 1.f));
        CHECK_EQ(ctx, board->Scroll.y, 0.f);
        CHECK_EQ(ctx, state.materialPreviewDistance, zoomedDistance);
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestScriptsAreReadFromDeclarations(test::TestContext& ctx)
{
    using script::ScriptFieldType;
    const auto root = std::filesystem::absolute("out/script-declarations/" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto scripts = root / "Assets" / "Scripts";
    std::filesystem::create_directories(scripts);
    {
        std::ofstream out(scripts / "Auto.hpp");
        out << R"cpp(#pragma once
#include "krom.h"
#define NOT_CODE class Fake : public engine::script::ComponentScript {};

class Helper;                       // forward declaration
enum class Mode : int { A, B };
/* class Commented : public engine::script::ComponentScript { public: float x; }; */
namespace detail { class Hidden : public engine::script::ComponentScript { public: float x; }; }
class NotAScript { public: float value = 1.f; };

class Auto final : public engine::script::ComponentScript
{
public:
    float speed = 15.0f;   // text with ; and { in a comment
    int   count = 3;
    bool  enabled = true;
    engine::math::Vec3 axis{ 0.f, 1.f, 0.f };
    std::string label = "a;b{c";
    KROM_PREFAB std::string effect = "Prefabs/Dust.prefab";
    engine::EntityID target{};

    KROM_HIDE float hidden = 1.f;
    static constexpr float kLimit = 2.f;
    const float fixed = 1.f;
    float* pointer = nullptr;
    float a = 1.f, b = 2.f;
    double unsupported = 0.0;
    std::vector<int> list;
    struct Nested { float inner = 0.f; };
    enum class Kind { One, Two };

    Auto() : count(4) {}
    void OnUpdate(engine::script::IScriptContext& ctx) override { if (enabled) { speed += 1.f; } }
    float Helper(float value = 1.f) const;
    bool operator==(const Auto& other) const { return count == other.count; }

    float afterFunctions = 0.5f;

protected:
    float protectedValue = 0.f;
private:
    float privateValue = 0.f;
public:
    float last = 2.f;
};

struct AutoStruct : engine::script::ComponentScript
{
    float open = 1.f;
private:
    float closed = 1.f;
};
)cpp";
    }
    {
        // A class with marker comments keeps exactly the fields its markers list.
        std::ofstream out(scripts / "Marked.hpp");
        out << R"cpp(class Marked final : public engine::script::ComponentScript
{
public:
    float listed = 1.f;
    float notListed = 2.f;
};
// KROM_SCRIPT(Marked)
// KROM_FIELD(Marked, listed, Float)
)cpp";
    }

    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.currentProjectRoot = PathToUtf8(root);

    const std::vector<std::string> classes = FindCppScriptClassNames(editor);
    CHECK_EQ(ctx, classes.size(), size_t{3});
    if (classes.size() == 3u)
    {
        CHECK_EQ(ctx, classes[0], std::string("Auto"));
        CHECK_EQ(ctx, classes[1], std::string("AutoStruct"));
        CHECK_EQ(ctx, classes[2], std::string("Marked"));
    }

    const auto fields = FindCppScriptFields(editor, "Auto");
    const std::pair<const char*, ScriptFieldType> expected[] = {
        {"speed", ScriptFieldType::Float}, {"count", ScriptFieldType::Int},
        {"enabled", ScriptFieldType::Bool}, {"axis", ScriptFieldType::Vec3},
        {"label", ScriptFieldType::String}, {"effect", ScriptFieldType::Prefab},
        {"target", ScriptFieldType::Entity}, {"afterFunctions", ScriptFieldType::Float},
        {"last", ScriptFieldType::Float} };
    CHECK_EQ(ctx, fields.size(), std::size(expected));
    for (size_t i = 0; i < std::min(fields.size(), std::size(expected)); ++i)
    {
        CHECK_EQ(ctx, fields[i].name, std::string(expected[i].first));
        CHECK(ctx, fields[i].type == expected[i].second);
    }
    if (fields.size() == std::size(expected))
    {
        CHECK(ctx, fields[0].hasDefaultValue && fields[0].defaultValue.floatValue == 15.0f);
        CHECK(ctx, fields[3].hasDefaultValue && fields[3].defaultValue.vec3Value == math::Vec3(0.f, 1.f, 0.f));
        CHECK(ctx, fields[5].hasDefaultValue && fields[5].defaultValue.stringValue == "Prefabs/Dust.prefab");
    }

    const auto structFields = FindCppScriptFields(editor, "AutoStruct");
    CHECK_EQ(ctx, structFields.size(), size_t{1});
    if (!structFields.empty())
        CHECK_EQ(ctx, structFields[0].name, std::string("open"));

    const auto markedFields = FindCppScriptFields(editor, "Marked");
    CHECK_EQ(ctx, markedFields.size(), size_t{1});
    if (!markedFields.empty())
        CHECK_EQ(ctx, markedFields[0].name, std::string("listed"));

    // The generated bindings register the same classes and fields.
    const EditorScriptAssetResult bindings = GenerateCppScriptBindings(editor);
    CHECK(ctx, bindings.ok);
    std::ifstream in(bindings.primaryPath, std::ios::binary);
    const std::string generated((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(ctx, generated.find("registry.Register<Auto>(\"Auto\");") != std::string::npos);
    CHECK(ctx, generated.find("\"effect\", engine::script::ScriptFieldType::Prefab, &Auto::effect") != std::string::npos);
    CHECK(ctx, generated.find("&Auto::hidden") == std::string::npos);
    CHECK(ctx, generated.find("&Marked::notListed") == std::string::npos);
    CHECK(ctx, generated.find("Hidden") == std::string::npos);
}

static void TestInspectorRevealsScriptAsset(test::TestContext& ctx)
{
    const auto root = std::filesystem::absolute("out/script-reveal/" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto scripts = root / "Assets" / "Scripts" / PathFromUtf8("Steuerung ä");
    std::filesystem::create_directories(scripts);
    // Dateiname und Instanzname unterscheiden sich bewusst von der Klasse.
    const auto source = scripts / "Movement.cpp";
    const auto header = scripts / "Movement.hpp";
    for (int i = 0; i < 30; ++i)
    {
        std::ofstream out(scripts / ("A" + std::to_string(i) + ".cpp"));
        out << "// Other asset\n";
    }
    { std::ofstream out(header); out << "// KROM_SCRIPT(PlayerController)\n"; }
    { std::ofstream out(source); out << "#include \"Movement.hpp\"\n"; }
    { std::ofstream out(scripts / "Inline.h"); out << "// KROM_SCRIPT(InlineController)\n"; }

    auto meta = CreateEditorCommandsRegistry();
    RegisterComponent<script::ScriptList>(meta, "ScriptList");
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.currentProjectRoot = PathToUtf8(root);
    AssetBrowserState browser;
    state.assetBrowser = &browser;
    CHECK_EQ(ctx, FindCppScriptAssetPath(editor, "PlayerController"), source);
    CHECK_EQ(ctx, FindCppScriptAssetPath(editor, "InlineController"), scripts / "Inline.h");
    CHECK(ctx, FindCppScriptAssetPath(editor, "MissingController").empty());
    const auto entity = world.CreateEntity();
    world.Add<script::ScriptList>(entity).Instances_Mutable().emplace_back(
        "PlayerController", "Custom instance", nullptr);
    state.selectedEntity = entity;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&]() {
        ImGui::NewFrame();
        if (editor.assetsPanelVisible)
        {
            ImGui::SetNextWindowPos({500.f, 0.f});
            ImGui::SetNextWindowSize({780.f, 300.f});
            DrawAssetBrowser(editor, browser);
        }
        ImGui::SetNextWindowPos({500.f, 320.f});
        ImGui::SetNextWindowSize({780.f, 250.f});
        DrawEditorConsole(editor);
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({480.f, 850.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        ImGui::Render();
    };
    frame(); frame();
    auto* inspector = ImGui::FindWindowByName("Inspector##editor");
    const ImGuiID entityScope = inspector->GetID(static_cast<int>(GetStableEditorEntityId(editor, entity)));
    const ImGuiID sectionScope = ImHashStr("ScriptSection", 0, entityScope);
    const int instanceIndex = 0;
    const ImGuiID instanceScope = ImHashData(&instanceIndex, sizeof(instanceIndex), sectionScope);
    const ImGuiID treeId = ImHashStr("Custom instance##si0", 0, instanceScope);
    const ImGuiID linkId = ImHashStr("PlayerController", 0, treeId);

    // Auch bei verstecktem Panel wird der Browser wieder eingeblendet.
    editor.assetsPanelVisible = false;
    ImGui::ActivateItemByID(linkId);
    frame();
    CHECK(ctx, editor.assetsPanelVisible);
    CHECK_EQ(ctx, browser.highlightPath, source);
    CHECK_EQ(ctx, gui->NavId, linkId);
    const ImRect linkRect = ImGui::WindowRectRelToAbs(inspector, inspector->NavRectRel[ImGuiNavLayer_Main]);
    // The script's header bar is somewhere above the class row (other rows may sit between).
    ImVec2 headerPoint{linkRect.Min.x, linkRect.Min.y};
    for (float y = linkRect.Min.y - 1.f; y > linkRect.Min.y - 200.f; y -= 2.f)
    {
        io.AddMousePosEvent(linkRect.Min.x, y);
        frame();
        if (gui->HoveredId == treeId)
        {
            headerPoint.y = y;
            break;
        }
    }
    frame(); frame();
    CHECK_EQ(ctx, browser.currentDir, scripts);
    CHECK_EQ(ctx, browser.selectedPath, source);
    CHECK(ctx, browser.highlightPath.empty());
    CHECK(ctx, browser.expandedDirs.count(PathToUtf8(scripts.parent_path())) > 0);
    CHECK_EQ(ctx, state.selectedEntity, entity);
    for (auto* window : gui->Windows)
        if (std::strstr(window->Name, "##content_panel"))
            CHECK_GT(ctx, window->Scroll.y, 0.f);

    // Klick auf den Instanznamen fuehrt ebenfalls zum Script und klappt es nicht ein.
    io.AddMousePosEvent(headerPoint.x, headerPoint.y);
    frame();
    CHECK_EQ(ctx, gui->HoveredId, treeId);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    CHECK_EQ(ctx, browser.highlightPath, source);
    CHECK_EQ(ctx, inspector->StateStorage.GetInt(treeId, 1), 1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame(); frame();

    // Showing the same asset moves focus from the separate console to Assets.
    state.consoleFocusRequest = true;
    frame(); frame();
    const auto* consoleWindow = ImGui::FindWindowByName("Console##editor");
    CHECK(ctx, consoleWindow && gui->NavWindow == consoleWindow);
    ImGui::ActivateItemByID(linkId);
    frame(); frame(); frame();
    const auto* assetsWindow = ImGui::FindWindowByName("Assets##editor");
    CHECK(ctx, assetsWindow && gui->NavWindow == assetsWindow);
    CHECK_EQ(ctx, browser.selectedPath, source);
    // Nach dem Sprung kann der Nutzer wieder frei navigieren.
    browser.currentDir = root;
    frame();
    CHECK_EQ(ctx, browser.currentDir, root);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestInspectorScriptFieldAcceptsScene(test::TestContext& ctx)
{
    struct Menu final : script::ComponentScript { std::string scene; std::string effect; };
    auto meta = CreateEditorCommandsRegistry();
    RegisterComponent<script::ScriptList>(meta, "ScriptList");
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    script::ScriptRegistry registry;
    registry.Register<Menu>("Menu");
    registry.RegisterField<Menu>("Menu", "scene", script::ScriptFieldType::String, &Menu::scene);
    registry.RegisterField<Menu>("Menu", "effect", script::ScriptFieldType::Prefab, &Menu::effect);
    editor.scriptRegistry = &registry;
    const EntityID entity = world.CreateEntity();
    auto& scripts = world.Add<script::ScriptList>(entity);
    scripts.Add("Menu", entity, registry);
    state.selectedEntity = entity;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&](const char* file = nullptr) {
        ImGui::NewFrame();
        if (file && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern |
                                                ImGuiDragDropFlags_SourceNoPreviewTooltip))
        {
            ImGui::SetDragDropPayload("KROM_MOVE_FILE", file, std::strlen(file) + 1u);
            ImGui::EndDragDropSource();
        }
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({480.f, 850.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        ImGui::Render();
    };
    frame(); frame();
    auto* inspector = ImGui::FindWindowByName("Inspector##editor");
    const ImGuiID entityScope = inspector->GetID(static_cast<int>(GetStableEditorEntityId(editor, entity)));
    const ImGuiID sectionScope = ImHashStr("ScriptSection", 0, entityScope);
    const int index = 0;
    const ImGuiID instanceScope = ImHashData(&index, sizeof(index), sectionScope);
    const ImGuiID treeId = ImHashStr("Menu##si0", 0, instanceScope);
    const auto fieldValue = [&](const char* name) {
        const auto& values = scripts.Instances()[0].fieldValues;
        const auto it = values.find(name);
        return it == values.end() ? std::string{} : it->second.stringValue;
    };
    // Drops a file on the text box of one field, like the Asset Browser does.
    const auto drop = [&](const char* field, const std::string& file) {
        const ImGuiID textId = ImHashStr("##value", 0, ImHashStr(field, 0, treeId));
        ImGui::ActivateItemByID(textId);
        frame();
        CHECK_EQ(ctx, gui->NavId, textId);
        const ImRect rect = ImGui::WindowRectRelToAbs(inspector, inspector->NavRectRel[ImGuiNavLayer_Main]);
        ImGui::ClearActiveID();
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        const ImVec2 point = rect.GetCenter();
        io.AddMousePosEvent(point.x, point.y);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame(file.c_str());
        frame(file.c_str());
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame(file.c_str());
        frame();
    };

    const std::string scene = PathToUtf8(std::filesystem::absolute("Assets/Scenes/Level 1.json"));
    drop("scene", scene);
    CHECK_EQ(ctx, fieldValue("scene"), std::string("Level 1"));
    // Files that are not scenes leave the text alone.
    drop("scene", PathToUtf8(std::filesystem::absolute("Assets/Textures/Stone.png")));
    CHECK_EQ(ctx, fieldValue("scene"), std::string("Level 1"));
    // A prefab field takes prefabs only.
    drop("effect", scene);
    CHECK(ctx, fieldValue("effect").empty());
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestInspectorRevealsEntityReference(test::TestContext& ctx)
{
    struct References final : script::ComponentScript { EntityID door{}; };
    auto meta = CreateEditorCommandsRegistry();
    RegisterComponent<script::ScriptList>(meta, "ScriptList");
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    script::ScriptRegistry registry;
    registry.Register<References>("References");
    registry.RegisterField<References>("References", "door", script::ScriptFieldType::Entity, &References::door);
    editor.scriptRegistry = &registry;
    const EntityID source = world.CreateEntity();
    for (int i = 0; i < 45; ++i)
        world.Add<NameComponent>(world.CreateEntity(), NameComponent{"Other object"});
    const EntityID parent = world.CreateEntity();
    const EntityID target = world.CreateEntity();
    const EntityID replacement = world.CreateEntity();
    world.Add<NameComponent>(parent, NameComponent{"Closed parent"});
    world.Add<NameComponent>(target, NameComponent{"Gate"});
    world.Add<NameComponent>(replacement, NameComponent{"Replacement"});
    world.Add<GuidComponent>(target, GuidComponent{"gate-guid"});
    world.Add<ParentComponent>(target, ParentComponent{parent});
    auto& scripts = world.Add<script::ScriptList>(source);
    scripts.Add("References", source, registry);
    script::ScriptFieldValue reference;
    reference.type = script::ScriptFieldType::Entity;
    reference.stringValue = "gate-guid"; // Referenz nach dem Laden, noch ohne EntityID.
    scripts.Instances_Mutable()[0].fieldValues["door"] = reference;
    state.selectedEntity = source;
    state.selectionSource = SelectionSource::Viewport;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&]() {
        ImGui::NewFrame();
        if (editor.hierarchyPanelVisible)
        {
            ImGui::SetNextWindowPos({500.f, 0.f});
            ImGui::SetNextWindowSize({380.f, 300.f});
            engine::renderer::addons::editor::detail::DrawEntityList(editor);
        }
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({480.f, 850.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        ImGui::Render();
    };
    frame(); frame();
    auto* inspector = ImGui::FindWindowByName("Inspector##editor");
    auto* hierarchy = ImGui::FindWindowByName("Hierarchie##editor");
    const auto parentKey = static_cast<uintptr_t>(GetStableEditorEntityId(editor, parent));
    const ImGuiID parentId = hierarchy->GetID(reinterpret_cast<void*>(parentKey));
    hierarchy->StateStorage.SetInt(parentId, 0);
    const ImGuiID entityScope = inspector->GetID(static_cast<int>(GetStableEditorEntityId(editor, source)));
    const ImGuiID sectionScope = ImHashStr("ScriptSection", 0, entityScope);
    const int index = 0;
    const ImGuiID instanceScope = ImHashData(&index, sizeof(index), sectionScope);
    const ImGuiID treeId = ImHashStr("References##si0", 0, instanceScope);
    const ImGuiID fieldScope = ImHashStr("door", 0, treeId);
    // DrawEntityField: the field shows the object, the icon beside it opens the list.
    const ImGuiID entityFieldScope = ImHashStr("##entity_value", 0, fieldScope);
    const ImGuiID linkId = ImHashStr("###entity_field", 0, entityFieldScope);
    const ImGuiID comboId = ImHashStr("###entity_pick", 0, entityFieldScope);

    editor.hierarchyPanelVisible = false;
    ImGui::ActivateItemByID(linkId);
    frame();
    CHECK(ctx, editor.hierarchyPanelVisible);
    CHECK_EQ(ctx, state.hierarchyRevealEntity, target);
    frame(); frame();
    CHECK_EQ(ctx, state.selectedEntity, source);
    CHECK_EQ(ctx, state.selectionSource, SelectionSource::Viewport);
    CHECK_EQ(ctx, state.hierarchyHighlightedEntity, target);
    CHECK(ctx, !state.hierarchyRevealEntity.IsValid());
    CHECK_EQ(ctx, hierarchy->StateStorage.GetInt(parentId), 1);
    CHECK_GT(ctx, hierarchy->Scroll.y, 0.f);
    CHECK_EQ(ctx, scripts.Instances()[0].fieldValues.at("door").stringValue, std::string("gate-guid"));

    // Den sichtbaren Rahmen anklicken und damit erst jetzt die Auswahl wechseln.
    const ImU32 highlightColor = ImGui::GetColorU32(theme::kAccentHover);
    ImRect highlightRect(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (const auto& vertex : hierarchy->DrawList->VtxBuffer)
        if (vertex.col == highlightColor)
            highlightRect.Add(vertex.pos);
    CHECK(ctx, !highlightRect.IsInverted());
    if (!highlightRect.IsInverted())
    {
        const ImVec2 click = highlightRect.GetCenter();
        io.AddMousePosEvent(click.x, click.y);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
    }
    CHECK_EQ(ctx, state.selectedEntity, target);
    CHECK_EQ(ctx, state.selectionSource, SelectionSource::Outliner);
    CHECK(ctx, !state.hierarchyHighlightedEntity.IsValid());

    // Der Pfeil oeffnet weiterhin die Zuweisung, ohne zum Objekt zu navigieren.
    state.selectedEntity = source;
    frame();
    ImGui::ActivateItemByID(comboId);
    frame(); frame();
    CHECK_EQ(ctx, state.selectedEntity, source);
    CHECK(ctx, !state.hierarchyRevealEntity.IsValid());
    ImGuiWindow* popup = nullptr;
    for (auto* window : gui->Windows)
        if (window->Active && std::strstr(window->Name, "##Popup_")) popup = window;
    CHECK(ctx, popup != nullptr);
    if (popup)
    {
        const auto label = "Replacement #" + std::to_string(replacement.value);
        ImGui::ActivateItemByID(popup->GetID(label.c_str()));
        frame(); frame();
        CHECK_EQ(ctx, scripts.Instances()[0].fieldValues.at("door").entityValue, replacement);
        CHECK_EQ(ctx, state.selectedEntity, source);
        CHECK(ctx, !state.hierarchyRevealEntity.IsValid());
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestHierarchyMarksCarriedPersistentObjects(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const EntityID light = world.CreateEntity();
    world.Add<NameComponent>(light, NameComponent{"Directional Light"});
    world.Add<EditorSceneTagComponent>(light, EditorSceneTagComponent{"Room 2"});
    world.Add<EditorPersistentComponent>(light);

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto hasMarker = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({380.f, 300.f});
        engine::renderer::addons::editor::detail::DrawEntityList(editor);
        ImGui::Render();
        const auto* hierarchy = ImGui::FindWindowByName("Hierarchie##editor");
        const ImU32 marker = ImGui::GetColorU32(theme::kWarning);
        return hierarchy && std::any_of(hierarchy->DrawList->VtxBuffer.begin(),
            hierarchy->DrawList->VtxBuffer.end(), [marker](const ImDrawVert& vertex) {
                return vertex.col == marker;
            });
    };

    editor.currentEditorSceneName = "Room 2";
    editor.loadedEditorScenes = {"Room 2"};
    CHECK(ctx, !hasMarker());
    editor.currentEditorSceneName = "Car";
    editor.loadedEditorScenes = {"Car"};
    CHECK(ctx, hasMarker());
    editor.loadedEditorScenes.push_back("Room 2");
    CHECK(ctx, !hasMarker());
    editor.loadedEditorScenes.pop_back();
    world.Remove<EditorPersistentComponent>(light);
    CHECK(ctx, !hasMarker());

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestHierarchyFoldoutsSurvivePlay(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID root = world.CreateEntity();
    const EntityID branch = world.CreateEntity();
    const EntityID leaf = world.CreateEntity();
    world.Add<ParentComponent>(branch, ParentComponent{root});
    world.Add<ParentComponent>(leaf, ParentComponent{branch});
    state.selectedEntity = branch;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&]() {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({380.f, 300.f});
        engine::renderer::addons::editor::detail::DrawEntityList(editor);
        ImGui::Render();
    };
    frame();
    auto* hierarchy = ImGui::FindWindowByName("Hierarchie##editor");
    const auto rootKey = static_cast<uintptr_t>(GetStableEditorEntityId(editor, root));
    const auto branchKey = static_cast<uintptr_t>(GetStableEditorEntityId(editor, branch));
    const ImGuiID rootId = ImHashData(&rootKey, sizeof(rootKey), hierarchy->ID);
    const ImGuiID branchId = ImHashData(&branchKey, sizeof(branchKey), rootId);
    auto toggle = [&](ImGuiID id, int expectedOpen) {
        ImGui::ActivateItemByID(id);
        frame();
        CHECK_EQ(ctx, hierarchy->StateStorage.GetInt(id, -1), expectedOpen);
    };

    // Rows start closed (as in Unity): open both first.
    toggle(rootId, 1);
    toggle(branchId, 1);
    CHECK(ctx, BeginPlaySession(editor));
    CHECK(ctx, EndPlaySession(editor));
    CHECK(ctx, state.selectedEntity.IsValid() && state.selectedEntity != branch);
    toggle(branchId, 0); // The restored branch was visible and still open.

    toggle(rootId, 0);
    CHECK(ctx, BeginPlaySession(editor));
    CHECK(ctx, EndPlaySession(editor));
    toggle(rootId, 1);
    toggle(branchId, 1); // Hidden during Play, restored as closed.

    ClearEditorHistory(state);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestHierarchyFoldoutsSurviveRestart(test::TestContext& ctx)
{
    std::string savedScene, savedHierarchy;
    auto session = [&](int run) {
        const bool reopening = run > 0;
        auto meta = CreateEditorCommandsRegistry();
        World world(meta);
        MaterialSystem materials;
        assets::AssetRegistry assets;
        EditorState state;
        auto editor = CreateEditorContext(world, materials, assets, state);
        editor.currentEditorSceneName = "Main";
        EntityID root, branch;
        if (reopening)
        {
            // A fresh world allocates different EntityIDs; only GUIDs are persistent.
            CHECK(ctx, world.CreateEntity().IsValid());
            state.nextStableEntityId = 100;
            serialization::SceneDeserializer loader(world);
            loader.RegisterDefaultHandlers();
            CHECK(ctx, loader.DeserializeFromJson(savedScene).success);
            world.View<GuidComponent>([&](EntityID id, const GuidComponent& guid) {
                if (guid.guid == "root") root = id;
                if (guid.guid == "branch") branch = id;
            });
            std::string error;
            const auto settings = serialization::JsonParser::Parse(savedHierarchy, error);
            CHECK(ctx, error.empty());
            DeserializeEditorHierarchyState(settings, state);
        }
        else
        {
            root = world.CreateEntity();
            branch = world.CreateEntity();
            const EntityID leaf = world.CreateEntity();
            world.Add<GuidComponent>(root, GuidComponent{"root"});
            world.Add<GuidComponent>(branch, GuidComponent{"branch"});
            world.Add<ParentComponent>(branch, ParentComponent{root});
            world.Add<ParentComponent>(leaf, ParentComponent{branch});
            serialization::SceneSerializer writer(world);
            writer.RegisterDefaultHandlers();
            savedScene = writer.SerializeToJson();
            // Same GUID in another scene must keep its own state.
            state.hierarchyOpenStates["Other"]["branch"] = true;
        }
        int saves = 0;
        editor.saveEditorSettings = [&] {
            ++saves;
            savedHierarchy = SerializeEditorHierarchyState(state);
            return true;
        };

        auto* previous = ImGui::GetCurrentContext();
        auto* gui = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1280.f, 900.f};
        io.DeltaTime = 1.f / 60.f;
        unsigned char* pixels;
        int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        auto frame = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0.f, 0.f});
            ImGui::SetNextWindowSize({380.f, 300.f});
            engine::renderer::addons::editor::detail::DrawEntityList(editor);
            ImGui::Render();
        };
        const auto rootKey = static_cast<uintptr_t>(GetStableEditorEntityId(editor, root));
        const auto branchKey = static_cast<uintptr_t>(GetStableEditorEntityId(editor, branch));
        frame();
        auto* hierarchy = ImGui::FindWindowByName("Hierarchie##editor");
        const ImGuiID rootId = ImHashData(&rootKey, sizeof(rootKey), hierarchy->ID);
        const ImGuiID branchId = ImHashData(&branchKey, sizeof(branchKey), rootId);
        auto toggle = [&](ImGuiID id, int open) {
            ImGui::ActivateItemByID(id);
            frame();
            CHECK_EQ(ctx, hierarchy->StateStorage.GetInt(id, -1), open);
        };
        CHECK_EQ(ctx, saves, 0);
        if (run == 2)
        {
            CHECK_EQ(ctx, hierarchy->StateStorage.GetInt(rootId, -1), 1);
            CHECK_EQ(ctx, hierarchy->StateStorage.GetInt(branchId, -1), 1);
        }
        else if (reopening)
        {
            CHECK_EQ(ctx, hierarchy->StateStorage.GetInt(rootId, -1), 0);
            toggle(rootId, 1);
            // The rows are rebuilt on the next frame: the branch shows from then on.
            frame();
            // The branch was hidden on startup but must still restore as closed.
            CHECK_EQ(ctx, hierarchy->StateStorage.GetInt(branchId, -1), 0);
            toggle(branchId, 1);
        }
        else
        {
            // Rows start closed: open both, then close them again, so the saved
            // states are explicit.
            toggle(rootId, 1);
            toggle(branchId, 1);
            toggle(branchId, 0);
            toggle(rootId, 0);
        }
        const int expectedSaves = run == 0 ? 4 : (run == 1 ? 2 : 0);
        CHECK_EQ(ctx, saves, expectedSaves);
        frame();
        CHECK_EQ(ctx, saves, expectedSaves); // No disk writes on unchanged frames.
        CHECK(ctx, state.hierarchyOpenStates["Other"]["branch"]);
        ImGui::DestroyContext(gui);
        ImGui::SetCurrentContext(previous);
    };
    session(0);
    session(1);
    session(2); // Explicitly opened nodes also survive another restart.

    EditorState state;
    state.hierarchyOpenStates["Previous project"]["root"] = false;
    std::string error;
    DeserializeEditorHierarchyState(serialization::JsonParser::Parse(
        R"({"Main":{"closed":false,"open":true,"invalid":0,"":true},"invalid":[],"":{}})", error), state);
    CHECK(ctx, error.empty());
    CHECK_EQ(ctx, state.hierarchyOpenStates.size(), size_t{1});
    CHECK_EQ(ctx, state.hierarchyOpenStates["Main"].size(), size_t{2});
    CHECK(ctx, !state.hierarchyOpenStates["Main"]["closed"]);
    CHECK(ctx, state.hierarchyOpenStates["Main"]["open"]);
}

static void TestInspectorComponentStaysOpenAcrossPlayAndPrefabEdit(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterPhysicsComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID entity = CreateEmptyEntity(editor);
    world.Add<RigidBodyComponent>(entity);
    state.selectedEntity = entity;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&]() {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({480.f, 850.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        ImGui::Render();
    };
    frame();
    frame();

    auto* inspector = ImGui::FindWindowByName("Inspector##editor");
    const ImGuiID entityScope = inspector->GetID(static_cast<int>(GetStableEditorEntityId(editor, entity)));
    const ImGuiID headerId = ImHashStr("Rigidbody##rb_hdr", 0, entityScope);
    const ImGuiID enabledId = ImHashStr("Aktiv##rb_enabled", 0, entityScope);
    ImGui::ActivateItemByID(headerId);
    frame();
    CHECK_EQ(ctx, inspector->StateStorage.GetInt(headerId), 1);

    CHECK(ctx, BeginPlaySession(editor));
    frame();
    CHECK(ctx, EndPlaySession(editor));
    CHECK(ctx, state.selectedEntity.IsValid() && state.selectedEntity != entity);
    frame();
    // Das Feld ist nur dann anklickbar, wenn der Abschnitt weiterhin offen ist.
    ImGui::ActivateItemByID(enabledId);
    frame();
    const auto* body = world.Get<RigidBodyComponent>(state.selectedEntity);
    CHECK(ctx, body && !body->enabled);

    CHECK(ctx, BeginPlaySession(editor));
    ImGui::ActivateItemByID(headerId);
    frame();
    CHECK_EQ(ctx, inspector->StateStorage.GetInt(headerId), 0);
    CHECK(ctx, EndPlaySession(editor));
    frame();
    ImGui::ActivateItemByID(headerId);
    frame();
    CHECK_EQ(ctx, inspector->StateStorage.GetInt(headerId), 1);

    const auto prefabPath = std::filesystem::temp_directory_path() /
        ("krom-inspector-foldout-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".prefab");
    const auto prefab = engine::addons::prefab::BuildPrefabFromWorldEntity(
        world, state.selectedEntity, "Foldout", &assets);
    CHECK(ctx, engine::addons::prefab::SavePrefabToFile(prefab, prefabPath));
    CHECK(ctx, EnterPrefabMode(editor, prefabPath));
    const EntityID editingEntity = state.selectedEntity;
    const ImGuiID prefabScope = ImHashStr(prefab.records.front().id.c_str(), 0,
        inspector->GetID(state.prefabModePath.c_str()));
    const ImGuiID prefabHeaderId = ImHashStr("Rigidbody##rb_hdr", 0, prefabScope);
    const ImGuiID prefabEnabledId = ImHashStr("Aktiv##rb_enabled", 0, prefabScope);
    frame();
    ImGui::ActivateItemByID(prefabHeaderId);
    frame();
    CHECK_EQ(ctx, inspector->StateStorage.GetInt(prefabHeaderId), 1);
    CHECK(ctx, ExitPrefabMode(editor));
    frame();
    CHECK(ctx, EnterPrefabMode(editor, prefabPath));
    CHECK(ctx, state.selectedEntity.IsValid() && state.selectedEntity != editingEntity);
    frame();
    const auto* prefabBody = world.Get<RigidBodyComponent>(state.selectedEntity);
    CHECK(ctx, prefabBody && !prefabBody->enabled);
    ImGui::ActivateItemByID(prefabEnabledId);
    frame();
    prefabBody = world.Get<RigidBodyComponent>(state.selectedEntity);
    CHECK(ctx, prefabBody && prefabBody->enabled);
    CHECK(ctx, ExitPrefabMode(editor));
    std::error_code ec;
    std::filesystem::remove(prefabPath, ec);

    ClearEditorHistory(state);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

// Play/Stop restores the edit scene from a serialized snapshot: skin and player
// must survive it (asset paths and playback settings; handles resolve on sync).
static void TestPlaySnapshotKeepsSkinAndAnimation(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterAnimationComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID rig = CreateEmptyEntity(editor);
    SkinComponent skin{};
    skin.skeletonAssetPath = "Models/rig.glb#skeleton/0";
    world.Add<SkinComponent>(rig, skin);
    AnimationPlayerComponent player{};
    player.clipAssetPath = "Models/rig.glb#animation/0";
    player.playing = true;
    player.looping = true;
    world.Add<AnimationPlayerComponent>(rig, player);

    CHECK(ctx, BeginPlaySession(editor));
    CHECK(ctx, EndPlaySession(editor));

    uint32_t found = 0u;
    world.View<SkinComponent>([&](EntityID id, SkinComponent& restored) {
        const auto* restoredPlayer = world.Get<AnimationPlayerComponent>(id);
        if (restored.skeletonAssetPath == "Models/rig.glb#skeleton/0" && restoredPlayer &&
            restoredPlayer->clipAssetPath == "Models/rig.glb#animation/0" &&
            restoredPlayer->playing && restoredPlayer->looping)
            ++found;
    });
    CHECK(ctx, found == 1u);
    ClearEditorHistory(state);
}

// A new empty entity has no rotation and sits in front of the editor camera,
// not at its position with its view direction.
static void TestEmptyEntityPlacedUprightInFrontOfCamera(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    state.editorCamera.position = {1.f, 2.f, 3.f};
    state.editorCamera.pitchDeg = -30.f;
    state.editorCamera.yawDeg = 45.f;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID entity = CreateEmptyEntity(editor);
    const auto* transform = world.Get<TransformComponent>(entity);
    CHECK(ctx, transform != nullptr);
    if (!transform)
        return;
    const math::Quat identity = math::Quat::Identity();
    CHECK(ctx, transform->localRotation.x == identity.x && transform->localRotation.y == identity.y &&
               transform->localRotation.z == identity.z && transform->localRotation.w == identity.w);
    const math::Vec3 forward = math::Quat::FromEulerDeg(-30.f, 45.f, 0.f).Rotate({0.f, 0.f, -1.f});
    const math::Vec3 expected = state.editorCamera.position + forward * 5.f;
    const math::Vec3 d = transform->localPosition - expected;
    CHECK(ctx, std::abs(d.x) < 1e-4f && std::abs(d.y) < 1e-4f && std::abs(d.z) < 1e-4f);
    ClearEditorHistory(state);
}

// Opening a prefab during Play must be refused: otherwise Stop restores the edit
// scene into the prefab mode and the prefab root swallows the whole scene.
static void TestPrefabModeBlockedDuringPlay(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    const EntityID a = CreateEmptyEntity(editor);
    (void)CreateEmptyEntity(editor);
    (void)CreateEmptyEntity(editor);

    const auto countRoots = [&world]() {
        uint32_t entities = 0u, roots = 0u;
        world.ForEachAlive([&](EntityID id) {
            ++entities;
            if (!world.Has<ParentComponent>(id)) ++roots;
        });
        return std::pair<uint32_t, uint32_t>{entities, roots};
    };
    const auto before = countRoots();

    const auto prefabPath = std::filesystem::temp_directory_path() /
        ("krom-play-prefab-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".prefab");
    const auto prefab = engine::addons::prefab::BuildPrefabFromWorldEntity(world, a, "PlayGuard", &assets);
    CHECK(ctx, engine::addons::prefab::SavePrefabToFile(prefab, prefabPath));
    std::error_code ec;
    const auto prefabSize = std::filesystem::file_size(prefabPath, ec);

    CHECK(ctx, BeginPlaySession(editor));
    CHECK(ctx, !EnterPrefabMode(editor, prefabPath));
    CHECK(ctx, !IsInPrefabMode(state));
    CHECK(ctx, !editor.lastFileMessage.empty());
    CHECK(ctx, EndPlaySession(editor));

    CHECK(ctx, !IsInPrefabMode(state));
    CHECK(ctx, countRoots() == before);
    CHECK(ctx, std::filesystem::file_size(prefabPath, ec) == prefabSize);

    // After Stop the prefab opens normally again.
    CHECK(ctx, EnterPrefabMode(editor, prefabPath));
    CHECK(ctx, ExitPrefabMode(editor));
    CHECK(ctx, countRoots() == before);
    std::filesystem::remove(prefabPath, ec);
    ClearEditorHistory(state);
}

static void TestParticleAtlasDragAndUndo(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterParticleComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    EditorState state;
    AssetBrowserState browser;
    state.assetBrowser = &browser;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.assetPipeline = &pipeline;
    void* textureID = reinterpret_cast<void*>(uintptr_t(901u));
    editor.editorTextureId = [textureID](TextureHandle) { return textureID; };
    const auto image = std::filesystem::temp_directory_path() /
        ("krom-atlas-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".png");
    { std::ofstream file(image); file << "cached thumbnail"; }
    pipeline.SetAssetRoot(image.parent_path());
    const uint64_t stamp = static_cast<uint64_t>(std::filesystem::last_write_time(image).time_since_epoch().count());
    browser.textureThumbnails[PathToGenericUtf8(image.lexically_normal())] = {TextureHandle{1u}, textureID, stamp, 1.f, 128u, 128u};
    const auto entity = CreateEmptyEntity(editor);
    ParticleEmitterComponent emitter;
    emitter.texturePath = PathToUtf8(image.filename());
    emitter.flipbookColumns = emitter.flipbookRows = 2u;
    world.Add<ParticleEmitterComponent>(entity, emitter);
    state.selectedEntity = entity;
    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1200.f, 1800.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    io.Fonts->SetTexID(ImTextureID(1u));
    auto frame = [&]() {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({600.f, 1750.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        ImGui::Render();
    };
    frame(); frame();
    auto* inspector = ImGui::FindWindowByName("Inspector##editor");
    const ImGuiID scope = inspector->GetID(static_cast<int>(GetStableEditorEntityId(editor, entity)));
    ImGui::ActivateItemByID(ImHashStr("Partikel-Emitter##particles_hdr", 0, scope));
    frame();
    ImGui::ActivateItemByID(ImHashStr("Atlas Frames##pe_frames", 0, scope));
    frame(); frame();
    ImVec4 atlas{};
    for (const auto& command : inspector->DrawList->CmdBuffer)
        if (command.GetTexID() == reinterpret_cast<ImTextureID>(textureID) &&
            std::abs(command.ClipRect.z - command.ClipRect.x - 128.f) < 1.f)
        {
            atlas = command.ClipRect;
            break;
        }
    CHECK(ctx, atlas.z > atlas.x && atlas.w > atlas.y);
    if (atlas.z > atlas.x)
    {
        io.AddMousePosEvent(atlas.x + 12.f, atlas.y + 12.f);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMousePosEvent(atlas.x + 22.f, atlas.y + 18.f);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
        const auto* edited = world.Get<ParticleEmitterComponent>(state.selectedEntity);
        CHECK_EQ(ctx, edited->frames.size(), size_t(4));
        if (edited->frames.size() == 4u)
        {
            CHECK(ctx, edited->frames.front().x == 10u && edited->frames.front().y == 6u);
            CHECK(ctx, edited->frames.front().width == 64u && edited->frames.front().height == 64u);
            CHECK_EQ(ctx, edited->frames[1].x, 64u);
            CHECK(ctx, UndoEditorHistory(editor));
            CHECK(ctx, world.Get<ParticleEmitterComponent>(state.selectedEntity)->frames.empty());
        }
        frame();
        const ImGuiID atlasScope = ImHashStr("Atlas Frames##pe_frames", 0, scope);
        const ImGuiID clipsScope = ImHashStr("Clips##pe_clips", 0, atlasScope);
        ImGui::ActivateItemByID(clipsScope);
        frame();
        ImGui::ActivateItemByID(ImHashStr("+ Add Clip##add", 0, clipsScope));
        frame(); frame();
        auto* clips = &world.Get<ParticleEmitterComponent>(state.selectedEntity)->clips;
        CHECK_EQ(ctx, clips->size(), size_t(1));
        if (clips->size() == 1u)
        {
            const int zero = 0, one = 1;
            const ImGuiID rowZero = ImHashData(&zero, sizeof(zero), clipsScope);
            ImGui::ActivateItemByID(ImHashStr(ICON_LC_COPY "##duplicate", 0, rowZero));
            frame(); frame();
            CHECK_EQ(ctx, clips->size(), size_t(2));
            if (clips->size() == 2u)
            {
                const std::string duplicateName = clips->back().name;
                CHECK_NE(ctx, clips->front().name, duplicateName);
                const ImGuiID rowOne = ImHashData(&one, sizeof(one), clipsScope);
                ImGui::ActivateItemByID(ImHashStr(ICON_LC_CHEVRON_UP "##up", 0, rowOne));
                frame(); frame();
                CHECK_EQ(ctx, clips->front().name, duplicateName);
                CHECK_EQ(ctx, inspector->StateStorage.GetInt(ImHashStr("##preview_source", 0, atlasScope), -1), 0);
                const auto beforePreview = *world.Get<ParticleEmitterComponent>(state.selectedEntity);
                ImGui::ActivateItemByID(ImHashStr("Play / Pause##play_pause", 0, atlasScope));
                frame(); frame();
                CHECK(ctx, *world.Get<ParticleEmitterComponent>(state.selectedEntity) == beforePreview);
                ImGui::ActivateItemByID(ImHashStr(ICON_LC_TRASH_2 "##delete", 0, rowZero));
                frame(); frame();
                CHECK_EQ(ctx, clips->size(), size_t(1));
                CHECK(ctx, UndoEditorHistory(editor));
                CHECK_EQ(ctx, world.Get<ParticleEmitterComponent>(state.selectedEntity)->clips.size(), size_t(2));
            }
        }
    }
    ClearEditorHistory(state);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    std::error_code ec;
    std::filesystem::remove(image, ec);
}

static void TestAddParticleModelFiles(test::TestContext& ctx)
{
    // Each file once; a part of a file counts as the file, an empty line goes away.
    ParticleEmitterComponent emitter;
    emitter.models = {{"", 1.f}, {"a.glb#mesh/2", 3.f}};
    engine::renderer::addons::editor::detail::AddParticleModelFiles(emitter, {"a.glb", "b.glb", "b.glb", "a.gl"});
    CHECK(ctx, (emitter.models == std::vector<ParticleModel>{{"a.glb#mesh/2", 3.f}, {"b.glb", 1.f}, {"a.gl", 1.f}}));
}

static void TestInspectorCameraDeleteConfirmation(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    RegisterCameraComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const EntityID camera = CreateCameraEntity(editor);
    const std::string undoBefore = GetUndoEditorHistoryLabel(state);

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&]() {
        ImGui::NewFrame();
        engine::renderer::addons::editor::detail::DrawDeleteConfirmDialog(editor);
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({480.f, 750.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        ImGui::Render();
    };
    frame();
    frame();
    auto* inspector = ImGui::FindWindowByName("Inspector##editor");
    CHECK(ctx, inspector != nullptr);
    if (inspector)
    {
        // Delete is requested from the hierarchy context menu, which only sets the flag.
        state.deleteConfirmOpen = true;
        frame();
        CHECK(ctx, world.IsAlive(camera));
        CHECK_EQ(ctx, GetUndoEditorHistoryLabel(state), undoBefore);
        frame();
        auto* popup = ImGui::FindWindowByName("Objekt löschen?##editor");
        CHECK(ctx, popup != nullptr && popup->Active);
        CHECK(ctx, world.IsAlive(camera));
        if (popup && popup->Active)
        {
            CHECK(ctx, popup->Size.x <= 28.f * ImGui::GetFontSize());   // a small question, not a page
            ImGui::ActivateItemByID(popup->GetID("Abbrechen"));
            frame();
            frame();
            CHECK(ctx, world.IsAlive(camera));
            CHECK(ctx, world.Has<CameraComponent>(camera));
            CHECK_EQ(ctx, state.selectedEntity, camera);
            CHECK_EQ(ctx, GetUndoEditorHistoryLabel(state), undoBefore);

            state.deleteConfirmOpen = true;
            frame();
            frame();
            CHECK(ctx, world.IsAlive(camera));
            ImGui::ActivateItemByID(popup->GetID("Löschen"));
            frame();
            CHECK(ctx, !world.IsAlive(camera));
            CHECK(ctx, !state.selectedEntity.IsValid());
            CHECK(ctx, UndoEditorHistory(editor));
            CHECK(ctx, state.selectedEntity.IsValid() && world.Has<CameraComponent>(state.selectedEntity));
        }
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestTransformInspectorSelectionSource(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const EntityID parent = CreateEmptyEntity(editor, "Parent");
    const EntityID child = CreateEmptyEntity(editor, "Child");
    CHECK(ctx, ReparentEntity(editor, child, parent));
    state.selectedEntity = child;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    auto draw = [&](SelectionSource source) {
        state.selectionSource = source;
        ImGui::NewFrame();
        ImGui::LogToBuffer(0);
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({480.f, 850.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        const std::string text = gui->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        return text;
    };

    draw(SelectionSource::Viewport);
    const std::string viewport = draw(SelectionSource::Viewport);
    const std::string hierarchy = draw(SelectionSource::Outliner);
    CHECK_EQ(ctx, viewport, hierarchy);
    CHECK(ctx, viewport.find(ICON_LC_LOCATE_FIXED "  " + std::string(Translate("transform.local"))) != std::string::npos);
    CHECK(ctx, viewport.find(ICON_LC_EARTH "  " + std::string(Translate("transform.world"))) != std::string::npos);

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    ClearEditorHistory(state);
}

static void TestLocalTransformFieldUndo(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    state.selectedEntity = CreateEmptyEntity(editor, "Transform");
    world.Get<TransformComponent>(state.selectedEntity)->localPosition = {};
    ClearEditorHistory(state);

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({500.f, 850.f});
        engine::renderer::addons::editor::detail::DrawInspector(editor);
        ImGui::Render();
    };
    frame();

    auto* inspector = ImGui::FindWindowByName(TranslateLabel("panel.inspector", "Inspector##editor").c_str());
    CHECK(ctx, inspector != nullptr);
    if (inspector)
    {
        const auto edit = [&](const char* field, math::Vec3 TransformComponent::* value) {
            const math::Vec3 before = world.Get<TransformComponent>(state.selectedEntity)->*value;
            const int entityId = static_cast<int>(GetStableEditorEntityId(editor, state.selectedEntity));
            const int x = 0;
            const ImGuiID fieldId = ImHashStr(field, 0, inspector->GetID(entityId));
            const ImGuiID axis = ImHashData(&x, sizeof(x), fieldId);
            const ImGuiID input = ImHashStr("##axis", 0, axis);
            ImGui::ActivateItemByID(input);
            gui->NavNextActivateFlags = ImGuiActivateFlags_PreferInput;
            frame();
            CHECK(ctx, ImGui::TempInputIsActive(input));
            io.AddInputCharactersUTF8("2");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            frame();

            const auto read = [&] { return world.Get<TransformComponent>(state.selectedEntity)->*value; };
            CHECK_EQ(ctx, read().x, 2.f);
            CHECK(ctx, UndoEditorHistory(editor));
            CHECK(ctx, read() == before && !CanUndoEditorHistory(state));
            CHECK(ctx, RedoEditorHistory(editor));
            CHECK_EQ(ctx, read().x, 2.f);
            ClearEditorHistory(state);
        };
        edit("##pos", &TransformComponent::localPosition);
        edit("##scl", &TransformComponent::localScale);
    }

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
    ClearEditorHistory(state);
}

static void TestViewportDragUndo(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    editor.currentProjectName = "Viewport drag undo test";
    editor.gamePanelVisible = false;
    editor.hierarchyPanelVisible = false;
    editor.inspectorPanelVisible = false;
    editor.sceneSettingsPanelVisible = false;
    editor.consolePanelVisible = false;
    state.editorCamera.position = {0.f, 0.f, 10.f};
    state.editorCamera.pitchDeg = 0.f;
    const EntityID entity = CreateEmptyEntity(editor, "Box");
    state.selectedEntity = entity;
    world.Get<TransformComponent>(entity)->localPosition = {};
    OBBComponent box;
    box.showInEditor = true;
    box.halfExtents = {2.f, 2.f, 2.f};
    world.Add<OBBComponent>(entity, box);
    ClearEditorHistory(state);

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        editor.renderViewX = editor.sceneViewX;
        editor.renderViewY = editor.sceneViewY;
        editor.renderViewWidth = editor.sceneViewWidth;
        editor.renderViewHeight = editor.sceneViewHeight;
        ImGui::NewFrame();
        DrawEditorPanels(editor);
        ImGui::Render();
    };
    const auto startDrag = [&](float x, float y) {
        io.AddMousePosEvent(x, y);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
    };
    const auto moveDrag = [&](float x, float y) {
        for (float dx : {12.f, 24.f, 36.f})
        {
            io.AddMousePosEvent(x + dx, y);
            frame();
        }
        CHECK(ctx, !CanUndoEditorHistory(state));
    };

    frame();
    frame();
    CHECK(ctx, editor.sceneViewVisible);
    const float centerX = editor.sceneViewX + editor.sceneViewWidth * 0.5f;
    const float centerY = editor.sceneViewY + editor.sceneViewHeight * 0.5f;
    const float boxX = centerX + box.halfExtents.x * editor.sceneViewHeight /
        (20.f * std::tan(30.f * math::DEG_TO_RAD));

    startDrag(boxX, centerY);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    CHECK(ctx, !CanUndoEditorHistory(state));

    startDrag(boxX, centerY);
    moveDrag(boxX, centerY);
    const OBBComponent resized = *world.Get<OBBComponent>(state.selectedEntity);
    CHECK(ctx, resized.halfExtents.x > box.halfExtents.x && resized.centerOffset.x > 0.f);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, !CanUndoEditorHistory(state));
    const auto* restoredBox = world.Get<OBBComponent>(state.selectedEntity);
    CHECK(ctx, restoredBox && restoredBox->halfExtents == box.halfExtents && restoredBox->centerOffset == box.centerOffset);
    CHECK(ctx, RedoEditorHistory(editor));
    const auto* redoneBox = world.Get<OBBComponent>(state.selectedEntity);
    CHECK(ctx, redoneBox && (redoneBox->halfExtents - resized.halfExtents).Length() < 0.001f &&
               (redoneBox->centerOffset - resized.centerOffset).Length() < 0.001f);
    CHECK(ctx, UndoEditorHistory(editor));

    CHECK_EQ(ctx, state.selectedEntity, entity);
    CHECK(ctx, world.Has<WorldTransformComponent>(entity));
    startDrag(centerX, centerY);
    moveDrag(centerX, centerY);
    const auto* moved = world.Get<TransformComponent>(state.selectedEntity);
    CHECK(ctx, moved && moved->localPosition.x > 0.f);
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_Z, true);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    const auto* undone = world.Get<TransformComponent>(state.selectedEntity);
    CHECK(ctx, undone && undone->localPosition == math::Vec3{});
    CHECK(ctx, !CanUndoEditorHistory(state) && CanRedoEditorHistory(state));

    io.AddKeyEvent(ImGuiKey_Z, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    const EntityID other = CreateEmptyEntity(editor, "Second");
    world.Get<TransformComponent>(other)->localPosition = {};
    TransformSystem transforms;
    transforms.Update(world);
    state.selectedEntity = entity;
    state.multiSelection = {entity, other};
    state.multiSelectionPivot = {};
    ClearEditorHistory(state);
    frame();
    startDrag(centerX, centerY);
    moveDrag(centerX, centerY);
    CHECK(ctx, world.Get<TransformComponent>(entity)->localPosition.x > 0.f);
    CHECK(ctx, world.Get<TransformComponent>(other)->localPosition.x > 0.f);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<TransformComponent>(entity)->localPosition.x, 0.f);
    CHECK_EQ(ctx, world.Get<TransformComponent>(other)->localPosition.x, 0.f);
    CHECK_EQ(ctx, state.multiSelection.size(), 2u);
    CHECK(ctx, !CanUndoEditorHistory(state));

    ClearMultiSelection(editor);
    state.selectedEntity = entity;
    transforms.Update(world);
    world.Add<BoundsComponent>(entity).extentsWorld = {1.f, 1.f, 1.f};
    auto& surface = world.Add<BoundsComponent>(other);
    surface.centerWorld = {5.f, 0.f, 0.f};
    surface.extentsWorld = {1.f, 1.f, 1.f};
    ClearEditorHistory(state);
    io.AddKeyEvent(ImGuiKey_G, true);
    frame();
    io.AddKeyEvent(ImGuiKey_G, false);
    frame();
    CHECK_EQ(ctx, world.Get<TransformComponent>(entity)->localPosition.x, 3.f);
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<TransformComponent>(entity)->localPosition.x, 0.f);
    CHECK(ctx, !CanUndoEditorHistory(state));
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK_EQ(ctx, world.Get<TransformComponent>(entity)->localPosition.x, 3.f);

    ClearEditorHistory(state);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestDeleteSelectionShortcut(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const EntityID parent = CreateEmptyEntity(editor, "Parent");
    const EntityID child = CreateEmptyEntity(editor, "Child");
    const EntityID otherSelected = CreateEmptyEntity(editor, "Other Selected");
    const EntityID unselected = CreateEmptyEntity(editor, "Unselected");
    CHECK(ctx, ReparentEntity(editor, child, parent));
    state.selectedEntity = parent;
    AddToMultiSelection(editor, child);
    AddToMultiSelection(editor, otherSelected);
    ClearEditorHistory(state);

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    // Delete works on scene objects only while the hierarchy (or viewport) has the focus.
    const std::string hierarchyTitle = TranslateLabel("menu.hierarchy", "Hierarchie##editor");
    const char* focusWindow = hierarchyTitle.c_str();
    auto frame = [&]() {
        ImGui::NewFrame();
        ImGui::Begin(hierarchyTitle.c_str());
        ImGui::End();
        ImGui::Begin("Other##delete_test");
        ImGui::End();
        if (focusWindow)
        {
            ImGui::SetWindowFocus(focusWindow);
            focusWindow = nullptr;
        }
        engine::renderer::addons::editor::detail::DrawFileMenuBar(editor);
        engine::renderer::addons::editor::detail::DrawDeleteConfirmDialog(editor);
        ImGui::Render();
    };

    // Another window focused (graph, animation, inspector): nothing is deleted or asked.
    focusWindow = "Other##delete_test";
    frame();
    io.AddKeyEvent(ImGuiKey_Delete, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Delete, false);
    frame();
    CHECK(ctx, !state.deleteConfirmOpen);

    focusWindow = hierarchyTitle.c_str();
    frame();
    io.AddKeyEvent(ImGuiKey_Delete, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Delete, false);
    frame();
    auto* popup = ImGui::FindWindowByName("Objekt löschen?##editor");
    CHECK(ctx, popup && popup->Active);
    CHECK(ctx, world.IsAlive(parent) && world.IsAlive(child) && world.IsAlive(otherSelected));
    if (popup && popup->Active)
    {
        ImGui::ActivateItemByID(popup->GetID("Löschen"));
        frame();
        CHECK(ctx, !world.IsAlive(parent) && !world.IsAlive(child) && !world.IsAlive(otherSelected));
        CHECK(ctx, world.IsAlive(unselected));
        CHECK(ctx, !state.selectedEntity.IsValid() && state.multiSelection.empty());

        CHECK(ctx, UndoEditorHistory(editor));
        const EntityID restoredParent = FindByName(world, "Parent");
        const EntityID restoredChild = FindByName(world, "Child");
        CHECK(ctx, restoredParent.IsValid() && restoredChild.IsValid());
        CHECK_EQ(ctx, GetEntityParent(editor, restoredChild), restoredParent);
        CHECK(ctx, FindByName(world, "Other Selected").IsValid());
        CHECK(ctx, !CanUndoEditorHistory(state));
    }
    ClearEditorHistory(state);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestMoveEntityInHierarchy(test::TestContext& ctx)
{
    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();
    World world(componentRegistry);
    MaterialSystem materials;
    assets::AssetRegistry assetRegistry;
    EditorState state;
    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);

    auto make = [&](const char* name, uint32_t order) {
        const EntityID e = world.CreateEntity();
        world.Add<NameComponent>(e, NameComponent{name});
        world.Add<TransformComponent>(e);
        world.Add<WorldTransformComponent>(e);
        world.Add<ActiveComponent>(e, ActiveComponent{true});
        world.Add<EditorHierarchyComponent>(e, EditorHierarchyComponent{order});
        return e;
    };
    const EntityID a = make("A", 0u);
    const EntityID b = make("B", 1u);
    const EntityID c = make("C", 2u);
    const EntityID child = make("Child", 0u);
    world.Add<ParentComponent>(child, ParentComponent{a});
    world.Add<ChildrenComponent>(a).Add(child);

    auto order = [&](EntityID e) { return GetEntityHierarchyOrder(editor, e); };
    auto findByName = [&](const char* name) {
        EntityID found = NULL_ENTITY;
        world.ForEachAlive([&](EntityID id) {
            if (const auto* n = world.Get<NameComponent>(id); n && n->name == name)
                found = id;
        });
        return found;
    };

    // Reorder among root siblings: C before A.
    CHECK(ctx, MoveEntityInHierarchy(editor, c, NULL_ENTITY, a, false));
    CHECK(ctx, order(c) < order(a) && order(a) < order(b));

    // Dropping on the same spot again is a no-op without an undo entry.
    CHECK(ctx, !MoveEntityInHierarchy(editor, c, NULL_ENTITY, a, false));

    // Take the child out of A: place it after B on the root level.
    CHECK(ctx, MoveEntityInHierarchy(editor, child, NULL_ENTITY, b, true));
    CHECK(ctx, GetEntityParent(editor, child) == NULL_ENTITY);
    CHECK(ctx, order(b) < order(child));
    const auto* aChildren = world.Get<ChildrenComponent>(a);
    CHECK(ctx, !aChildren || std::find(aChildren->children.begin(), aChildren->children.end(), child) == aChildren->children.end());

    // Cycles are rejected: A cannot go under its own former child once child is under A.
    CHECK(ctx, MoveEntityInHierarchy(editor, child, a, NULL_ENTITY, true));
    CHECK(ctx, GetEntityParent(editor, child) == a);
    CHECK(ctx, !MoveEntityInHierarchy(editor, a, child, NULL_ENTITY, true));

    // Undo restores the root placement after B.
    CHECK(ctx, UndoEditorHistory(editor));
    const EntityID restored = findByName("Child");
    CHECK(ctx, restored.IsValid() && GetEntityParent(editor, restored) == NULL_ENTITY);
}

// A hierarchy folder has no transform: children dropped into it keep their
// placement, it cannot go under a normal object, undo removes it, and it
// survives a scene round trip with its marker.
static void TestCreateEntityUnderParent(test::TestContext& ctx)
{
    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();
    RegisterCameraComponents(componentRegistry);
    World world(componentRegistry);
    MaterialSystem materials;
    assets::AssetRegistry assetRegistry;
    EditorState state;
    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);

    const EntityID root = CreateEmptyEntity(editor, "Root");
    world.Get<TransformComponent>(root)->localPosition = {5.f, 0.f, 0.f};
    const EntityID first = CreateEmptyEntity(editor, "First", root);
    const EntityID light = CreateLightEntity(editor, LightType::Point, root);
    const EntityID camera = CreateCameraEntity(editor, first);
    CHECK(ctx, GetEntityParent(editor, first) == root);
    CHECK(ctx, GetEntityParent(editor, light) == root);
    CHECK(ctx, GetEntityParent(editor, camera) == first);
    CHECK(ctx, GetEntityHierarchyOrder(editor, light) > GetEntityHierarchyOrder(editor, first));
    const auto* childTransform = world.Get<TransformComponent>(first);
    CHECK(ctx, childTransform && childTransform->localPosition.x == 0.f && childTransform->localPosition.z == 0.f);
    const auto* children = world.Get<ChildrenComponent>(root);
    CHECK(ctx, children && children->children.size() == 2u);

    // Without a parent the entity goes to the end of the root level.
    const EntityID last = CreateEmptyEntity(editor, "Last");
    CHECK(ctx, !GetEntityParent(editor, last).IsValid());
    CHECK(ctx, GetEntityHierarchyOrder(editor, last) > GetEntityHierarchyOrder(editor, root));

    // A folder never nests under a non-folder.
    const EntityID folder = CreateFolderEntity(editor, "Props", root);
    CHECK(ctx, !GetEntityParent(editor, folder).IsValid());
    const EntityID inner = CreateFolderEntity(editor, "Inner", folder);
    CHECK(ctx, GetEntityParent(editor, inner) == folder);

    // Undo removes the child again and leaves the parent intact.
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, UndoEditorHistory(editor));
    uint32_t cameras = 0u;
    world.ForEachAlive([&](EntityID id) { if (world.Has<CameraComponent>(id)) ++cameras; });
    CHECK(ctx, cameras == 0u);
}


static void TestHierarchyStateAndFolderFocus(test::TestContext& ctx)
{
    ComponentMetaRegistry registry = CreateEditorCommandsRegistry();
    RegisterMeshRendererComponents(registry);
    World world(registry);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    EditorFrameContext editor = CreateEditorContext(world, materials, assets, state);
    const EntityID folder = CreateFolderEntity(editor, "Folder");
    const EntityID child = CreateEmptyEntity(editor, "Child", folder);
    const EntityID grandchild = CreateEmptyEntity(editor, "Grandchild", child);
    state.editorCamera.position = {7.f, 8.f, 9.f};
    state.editorCamera.yawDeg = 27.f;
    state.editorCamera.pitchDeg = -12.f;
    engine::renderer::addons::editor::detail::FrameHierarchyEntity(editor, folder);
    CHECK(ctx, state.editorCamera.position.x == 7.f && state.editorCamera.position.y == 8.f && state.editorCamera.position.z == 9.f);
    CHECK(ctx, state.editorCamera.yawDeg == 27.f && state.editorCamera.pitchDeg == -12.f);
    // Even with bounds on a descendant, a folder is only an organizational row.
    world.Add<MeshComponent>(child, MeshHandle::Make(1u, 1u));
    world.Add<BoundsComponent>(child);
    engine::renderer::addons::editor::detail::FrameHierarchyEntity(editor, folder);
    CHECK(ctx, state.editorCamera.position.x == 7.f && state.editorCamera.yawDeg == 27.f);
    engine::renderer::addons::editor::detail::FrameHierarchyEntity(editor, child);
    CHECK(ctx, state.editorCamera.position.x != 7.f);

    world.Get<ActiveComponent>(folder)->active = false;
    CHECK(ctx, !IsEntityActiveInHierarchy(world, grandchild));
    CHECK(ctx, world.Get<ActiveComponent>(child)->active);
    world.Get<ActiveComponent>(grandchild)->active = false;
    world.Get<ActiveComponent>(folder)->active = true;
    CHECK(ctx, IsEntityActiveInHierarchy(world, child));
    CHECK(ctx, !IsEntityActiveInHierarchy(world, grandchild));
    world.SetComponent(folder, VisibilityComponent{false});
    CHECK(ctx, !IsEntityVisibleInHierarchy(world, grandchild));
    world.SetComponent(grandchild, VisibilityComponent{false});
    world.Get<VisibilityComponent>(folder)->visible = true;
    CHECK(ctx, IsEntityVisibleInHierarchy(world, child));
    CHECK(ctx, !IsEntityVisibleInHierarchy(world, grandchild));

    BeginPendingComponentEdit<VisibilityComponent>(editor, "visibility-test", "history.visible", folder);
    world.Get<VisibilityComponent>(folder)->visible = false;
    CHECK(ctx, CommitPendingComponentEdit(editor, "visibility-test"));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, IsEntityVisibleInHierarchy(world, child));
    CHECK(ctx, RedoEditorHistory(editor));
    CHECK(ctx, !IsEntityVisibleInHierarchy(world, child));

    serialization::SceneSerializer serializer(world);
    serializer.RegisterDefaultHandlers();
    const std::string json = serializer.SerializeToJson("Visibility");
    World loaded(registry);
    serialization::SceneDeserializer deserializer(loaded);
    deserializer.RegisterDefaultHandlers();
    CHECK(ctx, deserializer.DeserializeFromJson(json).success);
    EntityID loadedChild{};
    loaded.ForEachAlive([&](EntityID id) {
        if (const auto* name = loaded.Get<NameComponent>(id); name && name->name == "Child") loadedChild = id;
    });
    CHECK(ctx, loadedChild.IsValid() && !IsEntityVisibleInHierarchy(loaded, loadedChild));
    CHECK(ctx, world.Get<ActiveComponent>(child)->active);
}

static void TestCreateFolderEntity(test::TestContext& ctx)
{
    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();
    World world(componentRegistry);
    MaterialSystem materials;
    assets::AssetRegistry assetRegistry;
    EditorState state;
    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);

    const EntityID item = CreateEmptyEntity(editor, "Item");
    world.Get<TransformComponent>(item)->localPosition = {3.f, 1.f, -2.f};
    // No transform system runs here; reparenting keeps the world matrix.
    auto& itemWorld = world.Get<WorldTransformComponent>(item)->matrix;
    itemWorld = math::Mat4::Identity();
    itemWorld.m[3][0] = 3.f;
    itemWorld.m[3][1] = 1.f;
    itemWorld.m[3][2] = -2.f;

    const EntityID folder = CreateFolderEntity(editor, "Props");
    CHECK(ctx, folder.IsValid() && state.selectedEntity == folder);
    CHECK(ctx, world.Has<FolderComponent>(folder));
    CHECK(ctx, !world.Has<TransformComponent>(folder) && !world.Has<WorldTransformComponent>(folder));

    CHECK(ctx, MoveEntityInHierarchy(editor, item, folder, NULL_ENTITY, true));
    CHECK(ctx, GetEntityParent(editor, item) == folder);
    const auto* itemTransform = world.Get<TransformComponent>(item);
    CHECK(ctx, itemTransform && itemTransform->localPosition.x == 3.f && itemTransform->localPosition.z == -2.f);
    // The transform system treats children of a folder as roots.
    world.Get<TransformComponent>(item)->dirty = true;
    TransformSystem transforms;
    transforms.Update(world);
    const auto* itemWorldAfter = world.Get<WorldTransformComponent>(item);
    CHECK(ctx, itemWorldAfter && itemWorldAfter->position.x == 3.f && itemWorldAfter->position.y == 1.f);

    // Folders stay at the root or inside folders.
    const EntityID other = CreateEmptyEntity(editor, "Other");
    CHECK(ctx, !MoveEntityInHierarchy(editor, folder, other, NULL_ENTITY, true));
    CHECK(ctx, !ReparentEntity(editor, folder, other));
    const EntityID inner = CreateFolderEntity(editor, "Inner");
    CHECK(ctx, MoveEntityInHierarchy(editor, inner, folder, NULL_ENTITY, true));

    serialization::SceneSerializer serializer(world);
    serializer.RegisterDefaultHandlers();
    const std::string json = serializer.SerializeToJson("FolderTest");

    // Undo the inner folder, "Other" and the move; the folder stays a folder.
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, UndoEditorHistory(editor));
    CHECK(ctx, UndoEditorHistory(editor));
    EntityID undoneFolder = NULL_ENTITY;
    world.ForEachAlive([&](EntityID id) {
        if (const auto* n = world.Get<NameComponent>(id); n && n->name == "Props") undoneFolder = id;
    });
    CHECK(ctx, undoneFolder.IsValid() && world.Has<FolderComponent>(undoneFolder) &&
               !world.Has<TransformComponent>(undoneFolder));
    CHECK(ctx, UndoEditorHistory(editor));
    uint32_t folders = 0u;
    world.ForEachAlive([&](EntityID id) {
        if (world.Has<FolderComponent>(id)) ++folders;
    });
    CHECK(ctx, folders == 0u);

    World loaded(componentRegistry);
    serialization::SceneDeserializer deserializer(loaded);
    deserializer.RegisterDefaultHandlers();
    CHECK(ctx, deserializer.DeserializeFromJson(json).success);
    EntityID loadedFolder = NULL_ENTITY, loadedItem = NULL_ENTITY, loadedInner = NULL_ENTITY;
    loaded.ForEachAlive([&](EntityID id) {
        if (const auto* n = loaded.Get<NameComponent>(id))
        {
            if (n->name == "Props") loadedFolder = id;
            if (n->name == "Item") loadedItem = id;
            if (n->name == "Inner") loadedInner = id;
        }
    });
    CHECK(ctx, loadedFolder.IsValid() && loadedItem.IsValid() && loadedInner.IsValid());
    CHECK(ctx, loaded.Has<FolderComponent>(loadedFolder) && !loaded.Has<TransformComponent>(loadedFolder));
    const auto* loadedParent = loaded.Get<ParentComponent>(loadedItem);
    CHECK(ctx, loadedParent && loadedParent->parent == loadedFolder);
    const auto* innerParent = loaded.Get<ParentComponent>(loadedInner);
    CHECK(ctx, innerParent && innerParent->parent == loadedFolder);
    const auto* loadedItemTransform = loaded.Get<TransformComponent>(loadedItem);
    CHECK(ctx, loadedItemTransform && loadedItemTransform->localPosition.x == 3.f &&
               loadedItemTransform->localPosition.z == -2.f);
}

// A duplicated reflection probe gets its own id, so it bakes to its own file.
static void TestDuplicateProbeGetsNewId(test::TestContext& ctx)
{
    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();
    RegisterProbeComponents(componentRegistry);
    World world(componentRegistry);
    MaterialSystem materials;
    assets::AssetRegistry assetRegistry;
    EditorState state;
    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);

    const EntityID source = CreateEmptyEntity(editor, "ProbeSource");
    ReflectionProbeComponent probe{};
    probe.probeId = 42u;
    probe.bakedDataPath = "Baked/Test/000000000000002a.kprobe";
    world.Add<ReflectionProbeComponent>(source, probe);

    const EntityID copy = DuplicateEntity(editor, source);
    const auto* copied = world.Get<ReflectionProbeComponent>(copy);
    CHECK(ctx, copied != nullptr);
    if (copied)
    {
        CHECK(ctx, copied->probeId != 0u && copied->probeId != 42u);
        CHECK(ctx, copied->bakedDataPath.empty());
    }
    CHECK(ctx, world.Get<ReflectionProbeComponent>(source)->probeId == 42u);
}

static void TestEditProbeBoxFaces(test::TestContext& ctx)
{
    namespace ui = engine::renderer::addons::editor::detail;
    auto meta = CreateEditorCommandsRegistry();
    RegisterProbeComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    const EntityID entity = CreateEmptyEntity(editor, "Probe");
    ReflectionProbeComponent original;
    original.boxOffset = { 1.f, -0.5f, 2.f };
    world.Add<ReflectionProbeComponent>(entity, original);
    state.selectedEntity = entity;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800.f, 900.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize(io.DisplaySize);
        ui::DrawInspector(editor);
        ImGui::Render();
    };

    frame();
    frame();
    auto* inspector = ImGui::FindWindowByName(TranslateLabel("panel.inspector", "Inspector##editor").c_str());
    CHECK(ctx, inspector != nullptr);
    if (inspector)
    {
        const auto setFace = [&](const char* row, int axis, const char* text) {
            const int stableId = static_cast<int>(GetStableEditorEntityId(editor, state.selectedEntity));
            const ImGuiID entityId = ImHashData(&stableId, sizeof(stableId), inspector->ID);
            // The corner rows live in the probe's "Advanced" node.
            const ImGuiID advancedId = ImHashStr(TranslateLabel("probe.advanced", "Advanced##probe_advanced").c_str(), 0, entityId);
            if (inspector->StateStorage.GetInt(advancedId, 0) == 0)
            {
                inspector->StateStorage.SetInt(advancedId, 1);
                frame();
            }
            const ImGuiID rowId = ImHashStr(row, 0, advancedId);
            const ImGuiID axisId = ImHashData(&axis, sizeof(axis), rowId);
            const ImGuiID inputId = ImHashStr("##axis", 0, axisId);
            ImGui::ActivateItemByID(inputId);
            gui->NavNextActivateFlags = ImGuiActivateFlags_PreferInput;
            frame();
            CHECK_EQ(ctx, gui->TempInputId, inputId);
            io.AddInputCharactersUTF8(text);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true);
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, false);
            frame();
        };

        const std::string minLabel = TranslateLabel("probe.box_min", "Lower Bounds");
        const std::string maxLabel = TranslateLabel("probe.box_max", "Upper Bounds");
        const auto rowId = [](const std::string& label) {
            const size_t hidden = label.find("##");
            return hidden == std::string::npos ? "##" + label : label.substr(hidden);
        };
        setFace(rowId(minLabel).c_str(), 0, "-2");
        const auto* edited = world.Get<ReflectionProbeComponent>(state.selectedEntity);
        CHECK(ctx, edited && edited->boxOffset == math::Vec3(2.f, -0.5f, 2.f));
        CHECK(ctx, edited && edited->extents == math::Vec3(4.f, 3.f, 5.f));

        setFace(rowId(maxLabel).c_str(), 2, "-5");
        edited = world.Get<ReflectionProbeComponent>(state.selectedEntity);
        CHECK(ctx, edited && edited->boxOffset.x == 2.f && edited->boxOffset.y == -0.5f);
        CHECK(ctx, edited && std::fabs(edited->boxOffset.z - edited->extents.z - (-3.f)) < 1e-5f);
        CHECK(ctx, edited && edited->extents.z == 0.05f);
        CHECK(ctx, UndoEditorHistory(editor));
        edited = world.Get<ReflectionProbeComponent>(state.selectedEntity);
        CHECK(ctx, edited && edited->extents == math::Vec3(4.f, 3.f, 5.f));
        CHECK(ctx, UndoEditorHistory(editor));
        edited = world.Get<ReflectionProbeComponent>(state.selectedEntity);
        CHECK(ctx, edited && *edited == original);
        CHECK(ctx, RedoEditorHistory(editor));
        edited = world.Get<ReflectionProbeComponent>(state.selectedEntity);
        CHECK(ctx, edited && edited->extents == math::Vec3(4.f, 3.f, 5.f));
    }
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

// Post-process volume: created from the hierarchy menu, overrides and undo,
// duplicate keeps the values, the inspector section draws.
static void TestPostProcessVolumeEditing(test::TestContext& ctx)
{
    namespace ui = engine::renderer::addons::editor::detail;
    auto meta = CreateEditorCommandsRegistry();
    RegisterPostProcessComponents(meta);
    RegisterMeshRendererComponents(meta);
    RegisterCameraComponents(meta);
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);

    // New root entities: unrotated and in front of the editor camera, whatever it looks at.
    state.editorCamera.position = {1.f, 2.f, 3.f};
    state.editorCamera.pitchDeg = -11.f;
    state.editorCamera.yawDeg = -135.f;
    const math::Vec3 forward = math::Quat::FromEulerDeg(-11.f, -135.f, 0.f).Rotate({0.f, 0.f, -1.f});
    const math::Vec3 inFront = state.editorCamera.position + forward * 5.f;
    const auto isPlaced = [&](EntityID id, const math::Vec3& position) {
        const auto* t = world.Get<TransformComponent>(id);
        if (!t)
            return false;
        const auto& q = t->localRotation;
        return q.x == 0.f && q.y == 0.f && q.z == 0.f && q.w == 1.f &&
               (t->localPosition - position).Length() < 0.001f;
    };
    const EntityID empty = CreateEmptyEntity(editor, "Entity", NULL_ENTITY);
    CHECK(ctx, isPlaced(empty, inFront));
    CHECK(ctx, isPlaced(CreateCameraEntity(editor, NULL_ENTITY), inFront));
    for (const LightType type : {LightType::Directional, LightType::Point, LightType::Spot, LightType::Area})
        CHECK(ctx, isPlaced(CreateLightEntity(editor, type, NULL_ENTITY), inFront));
    for (const assets::BuiltinMesh shape : assets::kBuiltinMeshes)
    {
        const EntityID object = CreateMeshEntity(editor, shape, NULL_ENTITY);
        const auto* mesh = world.Get<MeshComponent>(object);
        CHECK(ctx, isPlaced(object, inFront) && mesh && mesh->meshAssetPath == assets::BuiltinMeshPath(shape));
    }
    // Children start at the parent's origin with its orientation.
    CHECK(ctx, isPlaced(CreateLightEntity(editor, LightType::Spot, empty), {0.f, 0.f, 0.f}));

    const EntityID entity = CreatePostProcessVolumeEntity(editor);
    CHECK(ctx, isPlaced(entity, inFront));
    CHECK(ctx, world.IsAlive(entity) && world.Has<PostProcessVolumeComponent>(entity));
    CHECK(ctx, world.Has<WorldTransformComponent>(entity));
    CHECK_EQ(ctx, state.selectedEntity, entity);
    CHECK(ctx, world.Get<PostProcessVolumeComponent>(entity)->overrides == 0u);

    auto* volume = world.Get<PostProcessVolumeComponent>(entity);
    CHECK(ctx, EditComponents<PostProcessVolumeComponent>(editor, "history.ppv_override", entity, [&] {
        volume->SetOverride(PostProcessOverride::ExposureEv, true);
        volume->exposureEv = 2.f;
    }));
    CHECK(ctx, world.Get<PostProcessVolumeComponent>(entity)->Overrides(PostProcessOverride::ExposureEv));
    CHECK(ctx, UndoEditorHistory(editor));
    const EntityID afterUndo = state.selectedEntity.IsValid() ? state.selectedEntity : entity;
    const auto* undone = world.Get<PostProcessVolumeComponent>(afterUndo);
    CHECK(ctx, undone && undone->overrides == 0u && undone->exposureEv == 0.f);
    CHECK(ctx, RedoEditorHistory(editor));
    const auto* redone = world.Get<PostProcessVolumeComponent>(state.selectedEntity);
    CHECK(ctx, redone && redone->Overrides(PostProcessOverride::ExposureEv) && redone->exposureEv == 2.f);

    const EntityID copy = DuplicateEntity(editor, state.selectedEntity);
    const auto* copied = world.Get<PostProcessVolumeComponent>(copy);
    CHECK(ctx, copied && redone && *copied == *redone);

    // The inspector section draws with every override ticked and unticked.
    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800.f, 1400.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize(io.DisplaySize);
        ui::DrawInspector(editor);
        ImGui::Render();
    };
    state.selectedEntity = copy;
    frame();
    world.Get<PostProcessVolumeComponent>(copy)->overrides = (1u << kPostProcessOverrideCount) - 1u;
    frame();
    world.Get<PostProcessVolumeComponent>(copy)->global = true;
    frame();
    CHECK(ctx, ImGui::FindWindowByName(TranslateLabel("panel.inspector", "Inspector##editor").c_str()) != nullptr);
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestUnpackPrefabInstance(test::TestContext& ctx)
{
    ComponentMetaRegistry componentRegistry = CreateEditorCommandsRegistry();
    RegisterPrefabInstanceComponent(componentRegistry);
    World world(componentRegistry);
    MaterialSystem materials;
    assets::AssetRegistry assetRegistry;
    EditorState state;
    EditorFrameContext editor = CreateEditorContext(world, materials, assetRegistry, state);

    auto make = [&](const char* name, EntityID parent) {
        const EntityID e = world.CreateEntity();
        world.Add<NameComponent>(e, NameComponent{name});
        world.Add<TransformComponent>(e);
        world.Add<WorldTransformComponent>(e);
        world.Add<PrefabSourceComponent>(e, PrefabSourceComponent{name});
        if (parent.IsValid())
        {
            world.Add<ParentComponent>(e, ParentComponent{parent});
            if (auto* children = world.Get<ChildrenComponent>(parent)) children->Add(e);
            else world.Add<ChildrenComponent>(parent).Add(e);
        }
        return e;
    };
    const EntityID root = make("Root", NULL_ENTITY);
    world.Add<PrefabInstanceComponent>(root, PrefabInstanceComponent{"Prefabs/Outer.prefab"});
    const EntityID part = make("Part", root);
    const EntityID nested = make("Nested", root);
    world.Add<PrefabInstanceComponent>(nested, PrefabInstanceComponent{"Prefabs/Inner.prefab"});
    const EntityID nestedPart = make("NestedPart", nested);
    const EntityID plain = world.CreateEntity();

    // A child (even inside the nested instance) resolves to the outermost instance.
    CHECK_EQ(ctx, FindOutermostPrefabInstanceRoot(editor, nestedPart), root);
    CHECK(ctx, !FindOutermostPrefabInstanceRoot(editor, plain).IsValid());
    CHECK(ctx, !UnpackPrefabInstance(editor, plain));

    CHECK(ctx, UnpackPrefabInstance(editor, part));
    CHECK(ctx, !world.Has<PrefabInstanceComponent>(root));
    CHECK(ctx, !world.Has<PrefabSourceComponent>(root));
    CHECK(ctx, !world.Has<PrefabSourceComponent>(part));
    CHECK(ctx, world.IsAlive(part));
    // The nested instance keeps its own link.
    CHECK(ctx, world.Has<PrefabInstanceComponent>(nested));
    CHECK(ctx, world.Has<PrefabSourceComponent>(nestedPart));
    CHECK_EQ(ctx, FindOutermostPrefabInstanceRoot(editor, nestedPart), nested);

    CHECK(ctx, UndoEditorHistory(editor));
    bool relinked = false;
    world.ForEachAlive([&](EntityID id) {
        if (const auto* n = world.Get<NameComponent>(id); n && n->name == "Root")
            relinked = world.Has<PrefabInstanceComponent>(id);
    });
    CHECK(ctx, relinked);
}

static void TestLiveScriptInspectorValues(test::TestContext& ctx)
{
    struct Counter final : script::ComponentScript {
        int32_t spawnCount = 0;
        EntityID target{};
        void OnUpdate(script::IScriptContext&) override { ++spawnCount; }
    };
    auto meta = CreateEditorCommandsRegistry();
    RegisterComponent<script::ScriptList>(meta, "ScriptList");
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry assets;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, assets, state);
    script::ScriptRegistry registry;
    registry.Register<Counter>("Counter");
    registry.RegisterField<Counter>("Counter", "spawnCount", script::ScriptFieldType::Int, &Counter::spawnCount);
    registry.RegisterField<Counter>("Counter", "target", script::ScriptFieldType::Entity, &Counter::target);
    editor.scriptRegistry = &registry;
    const auto entity = world.CreateEntity();
    world.Add<GuidComponent>(entity, GuidComponent{"counter-guid"});
    auto& list = world.Add<script::ScriptList>(entity);
    CHECK(ctx, list.Add("Counter", entity, registry));
    auto& instance = list.Instances_Mutable()[0];
    auto& object = static_cast<Counter&>(*instance.script);
    object.target = entity;
    script::ScriptFieldValue stored;
    stored.type = script::ScriptFieldType::Int;
    instance.fieldValues["spawnCount"] = stored;
    const auto& fields = *registry.GetFields("Counter");
    script::ScriptFieldValue value = stored;
    list.Update(0.016f, entity);
    CHECK(ctx, !ReadLiveEditorScriptField(editor, instance, fields[0], value));
    editor.playActive = true;
    CHECK(ctx, ReadLiveEditorScriptField(editor, instance, fields[0], value));
    CHECK_EQ(ctx, value.intValue, 1);
    list.Update(0.016f, entity);
    CHECK(ctx, ReadLiveEditorScriptField(editor, instance, fields[0], value));
    CHECK_EQ(ctx, value.intValue, 2);
    editor.playPaused = true;
    CHECK(ctx, ReadLiveEditorScriptField(editor, instance, fields[0], value));
    CHECK_EQ(ctx, value.intValue, 2);
    CHECK_EQ(ctx, instance.fieldValues.at("spawnCount").intValue, 0);
    CHECK(ctx, ReadLiveEditorScriptField(editor, instance, fields[1], value));
    CHECK_EQ(ctx, value.stringValue, std::string("counter-guid"));
    editor.playActive = false;
    CHECK(ctx, !ReadLiveEditorScriptField(editor, instance, fields[0], value));
}

static void TestTooltipModes(test::TestContext& ctx)
{
    using engine::renderer::addons::editor::theme::TooltipsHidden;
    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800.f, 600.f};
    io.DeltaTime = 1.f / 60.f;
    io.Fonts->AddFontDefault();
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    // Draw lists of one frame that shows a tooltip, with tooltips hidden or not.
    const auto tooltipFrame = [&](bool hidden) {
        ImGui::NewFrame();
        const bool before = ImGui::SetKromTooltipsHidden(hidden);
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::Begin("tooltips");
        ImGui::SetTooltip("%s", "hint");
        ImGui::End();
        ImGui::SetKromTooltipsHidden(before);
        ImGui::Render();
        return ImGui::GetDrawData()->CmdListsCount;
    };

    ImGui::NewFrame(); ImGui::Render();
    CHECK(ctx, !TooltipsHidden(kTooltipsAlways));
    CHECK(ctx, TooltipsHidden(kTooltipsOff));
    CHECK(ctx, TooltipsHidden(kTooltipsWithKey));
    // Shift+A held: shown; A alone or Shift alone: hidden.
    io.AddKeyEvent(ImGuiKey_A, true);
    ImGui::NewFrame();
    CHECK(ctx, TooltipsHidden(kTooltipsWithKey));
    ImGui::Render();
    io.AddKeyEvent(ImGuiMod_Shift, true); io.AddKeyEvent(ImGuiKey_LeftShift, true);
    ImGui::NewFrame();
    CHECK(ctx, !TooltipsHidden(kTooltipsWithKey));
    CHECK(ctx, TooltipsHidden(kTooltipsOff));
    ImGui::Render();
    io.AddKeyEvent(ImGuiKey_A, false);
    ImGui::NewFrame();
    CHECK(ctx, TooltipsHidden(kTooltipsWithKey));
    ImGui::Render();
    io.AddKeyEvent(ImGuiMod_Shift, false); io.AddKeyEvent(ImGuiKey_LeftShift, false);

    // A hidden tooltip is not drawn, a shown one is (its own draw list).
    (void)tooltipFrame(false); (void)tooltipFrame(true);
    const int hidden = tooltipFrame(true);
    (void)tooltipFrame(false);
    const int shown = tooltipFrame(false);
    CHECK_EQ(ctx, shown, hidden + 1);

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestParticleCurveWidgets(test::TestContext& ctx)
{
    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800.f, 600.f};
    io.DeltaTime = 1.f / 60.f;
    io.Fonts->AddFontDefault();
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    std::vector<ParticleCurveKey> size{{0.f, 0.1f}, {1.f, 0.f}};
    std::vector<ParticleColorKey> color{{0.f, {1.f, 0.f, 0.f}}, {1.f, {0.f, 0.f, 1.f}}};
    std::vector<ParticleCurveKey> opacity{{0.f, 1.f}, {1.f, 0.f}};
    std::vector<ParticleCurveKey> constant{{0.f, 1.f}, {1.f, 1.f}};
    ImRect curveRect, endRect, gradientRect, constantRect;
    auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize({400.f, 500.f});
        ImGui::Begin("curves", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
        (void)DrawParticleCurve("Size", "size", size, 0.f, 0.1f, "%.3f");
        if (curveRect.GetWidth() <= 0.f)
        {
            // Nothing picked yet: the graph is the last item. Its bottom strip holds the
            // fields of the first and last value (2 px in), the plotted area is above it.
            const ImRect box{ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
            const float strip = ImGui::GetFrameHeight() + 4.f;
            curveRect = {box.Min, {box.Max.x, box.Max.y - strip}};
            endRect = {{box.Max.x - 2.f - std::round(box.GetWidth() * 0.32f), box.Max.y - strip + 2.f},
                       {box.Max.x - 2.f, box.Max.y - 2.f}};
        }
        ImGui::End();
        // Its own window: the picked point's row below the curve does not move it.
        ImGui::SetNextWindowPos({400.f, 0.f});
        ImGui::SetNextWindowSize({400.f, 300.f});
        ImGui::Begin("gradient", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
        (void)DrawParticleGradient("Color", "color", color, opacity);
        if (gradientRect.GetWidth() <= 0.f)
            gradientRect = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        ImGui::End();
        ImGui::SetNextWindowPos({400.f, 300.f});
        ImGui::SetNextWindowSize({400.f, 300.f});
        ImGui::Begin("constant", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
        (void)DrawParticleCurve("Speed", "speed", constant, 0.f, 2.f, "%.2f");
        if (constantRect.GetWidth() <= 0.f)
            constantRect = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        ImGui::End();
        ImGui::Render();
    };
    // Same mapping as the widget: 6 px inside the frame, scale 0..0.1 m.
    const auto curvePoint = [&](float t, float v) {
        return ImVec2{curveRect.Min.x + 6.f + t * (curveRect.GetWidth() - 12.f),
                      curveRect.Max.y - 6.f - v / 0.1f * (curveRect.GetHeight() - 12.f)};
    };
    const auto click = [&](ImVec2 at, ImGuiMouseButton button) {
        io.AddMousePosEvent(at.x, at.y); frame();
        io.AddMouseButtonEvent(button, true); frame();
    };
    frame(); frame();
    CHECK(ctx, curveRect.GetWidth() > 50.f && gradientRect.GetWidth() > 50.f);
    // The value at death belongs to the curve: inside its frame, under the last point.
    // A click there takes the field, not a new point.
    click(endRect.GetCenter(), ImGuiMouseButton_Left);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); frame();
    CHECK_EQ(ctx, size.size(), size_t(2));
    io.AddKeyEvent(ImGuiKey_Escape, true); frame();
    io.AddKeyEvent(ImGuiKey_Escape, false); frame();

    // A click on free space sets a point there and drags it while held.
    click(curvePoint(0.5f, 0.05f), ImGuiMouseButton_Left);
    CHECK_EQ(ctx, size.size(), size_t(3));
    const ImVec2 dragTo = curvePoint(0.25f, 0.08f);
    io.AddMousePosEvent(dragTo.x, dragTo.y); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); frame();
    CHECK_EQ(ctx, size.size(), size_t(3));
    if (size.size() == 3u)
        CHECK(ctx, std::fabs(size[1].time - 0.25f) < 0.01f && std::fabs(size[1].value - 0.08f) < 0.002f);

    // A click on a point picks it: no new point; it cannot pass its neighbour.
    click(curvePoint(1.f, 0.f), ImGuiMouseButton_Left);
    const ImVec2 left = curvePoint(0.f, 0.04f);
    io.AddMousePosEvent(left.x, left.y); frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); frame();
    CHECK_EQ(ctx, size.size(), size_t(3));
    if (size.size() == 3u)
        CHECK(ctx, std::fabs(size[2].time - size[1].time) < 1e-5f && std::fabs(size[2].value - 0.04f) < 0.002f);

    // A right click removes a point; the last one stays.
    click(curvePoint(size[1].time, size[1].value), ImGuiMouseButton_Right);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false); frame();
    CHECK_EQ(ctx, size.size(), size_t(2));

    // The last value is typed in without picking its point.
    const auto type = [&](const char* text) {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); frame();
        io.AddKeyEvent(ImGuiMod_Ctrl, true); io.AddKeyEvent(ImGuiKey_A, true); frame();
        io.AddKeyEvent(ImGuiKey_A, false); io.AddKeyEvent(ImGuiMod_Ctrl, false); frame();
        io.AddInputCharactersUTF8(text); frame();
        io.AddKeyEvent(ImGuiKey_Enter, true); frame();
        io.AddKeyEvent(ImGuiKey_Enter, false); frame();
    };
    click({endRect.Min.x + 10.f, (endRect.Min.y + endRect.Max.y) * 0.5f}, ImGuiMouseButton_Left);
    type("0.07");
    CHECK(ctx, size.size() == 2u && size.back().value == 0.07f && size.front().value == 0.1f);

    // Gradient: below the bar a click adds the color found there, above it the opacity.
    const float midX = gradientRect.Min.x + 6.f + 0.5f * (gradientRect.GetWidth() - 12.f);
    const float below = gradientRect.Max.y - 4.f, above = gradientRect.Min.y + 4.f;
    click({midX, below}, ImGuiMouseButton_Left);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); frame();
    CHECK_EQ(ctx, color.size(), size_t(3));
    CHECK_EQ(ctx, opacity.size(), size_t(2));
    if (color.size() == 3u)
        CHECK(ctx, std::fabs(color[1].color.x - 0.5f) < 0.02f && std::fabs(color[1].color.z - 0.5f) < 0.02f);
    click({midX, above}, ImGuiMouseButton_Left);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); frame();
    CHECK_EQ(ctx, opacity.size(), size_t(3));
    CHECK_EQ(ctx, color.size(), size_t(3));
    if (opacity.size() == 3u)
        CHECK(ctx, std::fabs(opacity[1].value - 0.5f) < 0.02f);
    click({midX, below}, ImGuiMouseButton_Right);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false); frame();
    CHECK_EQ(ctx, color.size(), size_t(2));
    CHECK_EQ(ctx, opacity.size(), size_t(3));
    click({midX, above}, ImGuiMouseButton_Right);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false); frame();
    CHECK_EQ(ctx, opacity.size(), size_t(2));

    // A flat curve shows as one typed value, as Unity's constant.
    CHECK(ctx, constantRect.GetWidth() > 50.f && constantRect.GetHeight() < 40.f);
    click({constantRect.Min.x + 10.f, (constantRect.Min.y + constantRect.Max.y) * 0.5f}, ImGuiMouseButton_Left);
    type("0.5");
    CHECK(ctx, (constant == std::vector<ParticleCurveKey>{{0.f, 0.5f}, {1.f, 0.5f}}));

    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

static void TestPbrSpecularMaterialInput(test::TestContext& ctx)
{
    using Node = assets::MaterialNodeType;
    assets::AssetRegistry registry;
    assets::AssetPipeline pipeline(registry);
    const auto old = pipeline.LoadMaterialSource("template pbr-lit\nmetallicFactor 0\nroughnessFactor 0.5\n");
    CHECK(ctx, old.IsValid());
    CHECK_EQ(ctx, registry.materials.Get(old)->PbrSpecular(), 0.5f);
    assets::MaterialAsset material;
    material.templateName = "pbr-lit";
    material.specularFactor = 0.25f;
    const auto loaded = pipeline.LoadMaterialSource(assets::SerializeMaterialProperties(material));
    CHECK_EQ(ctx, registry.materials.Get(loaded)->PbrSpecular(), 0.25f);
    material.specularFactor = -1.f;
    CHECK_EQ(ctx, material.PbrSpecular(), 0.f);
    material.specularFactor = 2.f;
    CHECK_EQ(ctx, material.PbrSpecular(), 1.f);
    material.specularFactor = std::numeric_limits<float>::quiet_NaN();
    CHECK_EQ(ctx, material.PbrSpecular(), 0.5f);
    material.specularFactor = 0.5f;
    material.graph.nodes = {{1, Node::Value, 0, 0, {0.75f, 0.f, 0.f}},
                            {2, Node::Value, 0, 0, {0.5f, 0.f, 0.f}},
                            {3, Node::Multiply, 1, 2}};
    material.graph.specular = 1;
    CHECK_EQ(ctx, material.PbrSpecular(), 0.75f);
    CHECK_EQ(ctx, assets::CompileMaterialGraph(material.graph).specularOutput, -1);
    CHECK_EQ(ctx, material.graph.CardValueMaximum(1), 1.f);
    material.graph.specular = 3;
    const auto graph = assets::CompileMaterialGraph(material.graph);
    CHECK(ctx, graph.Active() && graph.specularOutput >= 0);
    CHECK_EQ(ctx, graph.instructions[graph.specularOutput].w, 3.f);
    const auto linked = pipeline.LoadMaterialSource(assets::SerializeMaterialProperties(material));
    CHECK_EQ(ctx, registry.materials.Get(linked)->graph.specular, 3u);
    CHECK_EQ(ctx, assets::CompileMaterialGraph(registry.materials.Get(linked)->graph).specularOutput, graph.specularOutput);
    assets::MaterialGraph oldGraph;
    oldGraph.specular = 99;
    oldGraph.Read("graphOutputs 0 0 0 0 0 0 0 0 0 1 0 0");
    CHECK_EQ(ctx, oldGraph.specular, 0u);
    material.graph.specular = 99;
    CHECK(ctx, !assets::CompileMaterialGraph(material.graph).valid);
}

static void TestViewportPerformanceRows(test::TestContext& ctx)
{
    auto meta = CreateEditorCommandsRegistry();
    World world(meta);
    MaterialSystem materials;
    assets::AssetRegistry registry;
    EditorState state;
    auto editor = CreateEditorContext(world, materials, registry, state);
    engine::renderer::RenderStats stats{};
    stats.backendGpuFrameMs = 4.1f;
    editor.renderStats = &stats;
    editor.overlayCpuMs = 2.3;
    editor.occlusionStatsValid = editor.meshletStatsValid = true;
    editor.occlusionStats[0] = 531;
    editor.meshletStats[0] = 876;
    state.showPerfOverlay = true;

    auto* previous = ImGui::GetCurrentContext();
    auto* gui = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800.f, 700.f};
    io.DeltaTime = 1.f / 60.f;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    auto frame = [&] {
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        engine::renderer::addons::editor::detail::DrawViewportPerformance(editor);
        std::string text = gui->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        return text;
    };
    frame();
    const auto compact = frame();
    CHECK(ctx, compact.find("FPS\nGPU 4.1 ms\nCPU 2.3 ms") != std::string::npos);
    CHECK(ctx, compact.find("531") == std::string::npos && compact.find("876") == std::string::npos);
    state.showOcclusionStats = true;
    const auto candidates = frame();
    CHECK(ctx, candidates.find("531") != std::string::npos && candidates.find("876") == std::string::npos);
    state.showMeshletStats = true;
    const auto both = frame();
    CHECK(ctx, both.find("531") != std::string::npos && both.find("876") != std::string::npos);
    state.showOcclusionStats = false;
    const auto meshlets = frame();
    CHECK(ctx, meshlets.find("531") == std::string::npos && meshlets.find("876") != std::string::npos);
    state.showPerfOverlay = false;
    CHECK(ctx, frame().empty());
    ImGui::DestroyContext(gui);
    ImGui::SetCurrentContext(previous);
}

int RunEditorCommandTests()

{

    engine::Debug::MinLevel = engine::LogLevel::Fatal;



    test::TestSuite suite("EditorCommands");
    suite.Add("FPS overlay has separate GPU and CPU rows and independent counters", TestViewportPerformanceRows);
    suite.Add("FPS overlay stays within the viewport", [](test::TestContext& ctx) {
        CHECK(ctx, engine::renderer::addons::editor::detail::PerfOverlayOffset(516.f, 100.f, 0.f) == 0.f);
        CHECK(ctx, engine::renderer::addons::editor::detail::PerfOverlayOffset(516.f, 100.f, 0.5f) == 200.f);
        CHECK(ctx, engine::renderer::addons::editor::detail::PerfOverlayOffset(516.f, 100.f, 1.f) == 400.f);
        CHECK(ctx, engine::renderer::addons::editor::detail::PerfOverlayOffset(80.f, 100.f, 1.f) == 0.f);
    });
    suite.Add("PBR Specular input defaults, serialization and graph links", TestPbrSpecularMaterialInput);
    suite.Add("Hierarchy state and folder focus", TestHierarchyStateAndFolderFocus);
    suite.Add("Scripts are read from their declarations", TestScriptsAreReadFromDeclarations);
    suite.Add("Inspector reveals script asset in browser", TestInspectorRevealsScriptAsset);
    suite.Add("Inspector entity reference reveals target and preserves dropdown assignment", TestInspectorRevealsEntityReference);
    suite.Add("Inspector script text field takes a dropped scene as its name", TestInspectorScriptFieldAcceptsScene);
    suite.Add("Particle models are added once per file", TestAddParticleModelFiles);
    suite.Add("Camera deletion requires confirmation", TestInspectorCameraDeleteConfirmation);
    suite.Add("Delete shortcut removes the whole selection in one undo step", TestDeleteSelectionShortcut);
    suite.Add("Component fields are set in one undo step (MCP entity_set)", TestSetComponentFields);
    suite.Add("Components are added and removed like the inspector menu (MCP)", TestAddRemoveEditorComponents);
    suite.Add("A transaction collects every change as one undo step", TestTransactionCollectsAllChanges);
    suite.Add("Inspector multi-edit copies only changed fields in one undo step", TestInspectorMultiEditCopiesChangedFields);
    suite.Add("Material drop replaces slot materials on all targets", TestMaterialDropReplacesSlotMaterials);
    suite.Add("Viewport move, box drags and snap undo in one step", TestViewportDragUndo);
    suite.Add("Local position and scale edits restore their initial values", TestLocalTransformFieldUndo);
    suite.Add("Transform Inspector is consistent across selection sources", TestTransformInspectorSelectionSource);
    suite.Add("Particle atlas dragging converts grid and supports undo", TestParticleAtlasDragAndUndo);
    suite.Add("Hierarchy foldouts survive Play and Stop", TestHierarchyFoldoutsSurvivePlay);
    suite.Add("Hierarchy foldouts survive editor restart", TestHierarchyFoldoutsSurviveRestart);
    suite.Add("Hierarchy marks persistent objects from unloaded scenes", TestHierarchyMarksCarriedPersistentObjects);
    suite.Add("Inspector component foldout survives Play and reopening a prefab", TestInspectorComponentStaysOpenAcrossPlayAndPrefabEdit);
    suite.Add("Prefab mode blocked during Play", TestPrefabModeBlockedDuringPlay);
    suite.Add("Play snapshot keeps skin and animation", TestPlaySnapshotKeepsSkinAndAnimation);
    suite.Add("Inspector displays current Play and Pause script values", TestLiveScriptInspectorValues);

    suite.Add("DuplicateEntity copies hierarchy", TestDuplicateEntityCopiesHierarchy);
    suite.Add("Duplicate selection copies hierarchies once and restores selection in one undo step", TestDuplicateSelectionHierarchies);
    suite.Add("Hierarchy context menus duplicate the whole selection", TestDuplicateSelectionContextMenus);
    suite.Add("Hierarchy drop reorders and unparents", TestMoveEntityInHierarchy);
    suite.Add("Hierarchy folder without transform, undo and scene round trip", TestCreateFolderEntity);
    suite.Add("Hierarchy create under selected parent, else at root end", TestCreateEntityUnderParent);
    suite.Add("Duplicated reflection probe gets a new id", TestDuplicateProbeGetsNewId);
    suite.Add("Probe inspector edits one box face at a time", TestEditProbeBoxFaces);
    suite.Add("Post-process volume create, override undo, duplicate, inspector", TestPostProcessVolumeEditing);
    suite.Add("Unpack prefab instance keeps nested instances", TestUnpackPrefabInstance);

    suite.Add("Editor transaction groups operations and selection", TestEditorTransactionGroupsOperationsAndSelection);
    suite.Add("Editor transaction survives snapshot restore", TestEditorTransactionSurvivesSnapshotRestore);
    suite.Add("Editor stable identity survives runtime ID wraparound", TestEditorStableIdSurvivesRuntimeIdWraparound);
    suite.Add("Failed editor transaction can be retried and history retains 64 entries", TestEditorTransactionFailureAndHistoryLimit);
    suite.Add("Component add and field edit undoable", TestComponentAddAndFieldEditAreUndoable);
    suite.Add("Component undo keeps a large scene intact", TestComponentHistoryPreservesOtherEntities);
    suite.Add("Mixed structural history restores subtree IDs, hierarchy and references", TestStructureHistoryRestoresSubtreeAndReferences);
    suite.Add("Scene exchange merges independent fields and rejects stale previews", TestSceneExchange);
    suite.Add("Material and controller nodes fit around their common center", TestSharedNodeFraming);
    suite.Add("Main camera changes, alignment and view navigation share commands", TestCameraActions);
    suite.Add("Static viewport settles and invalidates on change", TestEditorRenderSchedule);
    suite.Add("Prefab spawn and reset replay without replacing surviving entities", TestPrefabStructureHistory);
    suite.Add("Component history groups selection edits and component add or remove", TestComponentHistoryGroupsAddRemoveAndSelection);

    suite.Add("Duplicate and component clipboard", TestDuplicateAndComponentClipboard);

    suite.Add("Transform clipboard respects Local and World", TestTransformClipboardCoordinateSpaces);

    suite.Add("Typed property clipboard and undo", TestTypedPropertyClipboardAndUndo);

    suite.Add("Property label context menu", TestPropertyLabelContextMenu);

    suite.Add("Material preview zoom takes precedence over window scroll", TestMaterialPreviewMouseWheel);
    suite.Add("Material property fields keep their width as the window grows", TestMaterialPropertyWidthStaysFixed);
    suite.Add("Material type switches in the graph and Custom connects shader files and text", TestCustomMaterialGraph);
    suite.Add("Material parameters apply per object", TestMaterialParameterPerObject);
    suite.Add("Material, animation and controller windows maximize and restore", TestEditorWindowMaximize);
    suite.Add("UI window: open, undo, save, rename", TestUiWindowDocuments);
    suite.Add("Particle window: copy, timeline, undo, save", TestParticleWindow);
    suite.Add("UI window: select, drag, snap, resize, keys", TestUiWindowCanvas);
    suite.Add("Material graph edits undo as one step", TestMaterialGraphUndo);
    suite.Add("Material graph compiles and round-trips", TestMaterialGraphRoundTrip);
    suite.Add("Material graph normal blending, color reuse and file compatibility", TestMaterialGraphNormalBlend);
    suite.Add("Material graph UV, Position and Vector2 nodes", TestMaterialGraphUVNodes);
    suite.Add("Material graph UV transform inputs and file compatibility", TestMaterialGraphUVTransforms);
    suite.Add("Material graph UV sockets accept pairs and display the source", TestMaterialGraphUVSockets);
    suite.Add("Material graph sockets connect and disconnect", TestMaterialGraphSockets);
    suite.Add("Material instances stay independent", TestIndependentMaterialInstances);

    suite.Add("Asset folder tile navigation",TestAssetFolderTileNavigation);
    suite.Add("Asset tiles share the selection frame", TestAssetTileSelectionFrame);
    suite.Add("Middle mouse pans the viewport", TestViewportMiddleMousePan);
    suite.Add("Controller clip labels use the first clip of a bare animation path", TestControllerClipLabel);
    suite.Add("Inspector treats an empty controller state as neutral", TestInspectorEmptyControllerStateIsNeutral);
    suite.Add("Animation gizmo zoom keeps the viewport scale", TestAnimationGizmoZoomKeepsViewportScale);
    suite.Add("Docked assets panel can undock",TestDockedAssetsPanelCanUndock);
    suite.Add("Scene settings close independently and reopen from View", TestSceneSettingsDockTab);
    suite.Add("Scene HDR preview loads an asset and the trash action clears its assignment", TestSceneHdrPreviewAndRemove);
    suite.Add("Thumbnail disk cache", TestThumbnailDiskCache);
    suite.Add("Asset references follow moves, fragments, folders and nested JSON", TestAssetReferenceRelocation);
    suite.Add("Asset move, rename and delete are undoable with UTF-8 names and conflicts", TestAssetFileHistory);
    suite.Add("Asset thumbnail render outcome", TestAssetThumbnailRenderOutcome);
    suite.Add("Asset thumbnail fits mesh geometry and hierarchy", TestAssetThumbnailMeshFraming);
    suite.Add("Asset thumbnail fits a skinned mesh where its bones draw it", TestAssetThumbnailSkinnedFraming);

    suite.Add("Particle prefab live link survives snapshots", TestParticlePrefabLiveLink);
    suite.Add("Particle curve and gradient widgets: set, drag, remove", TestParticleCurveWidgets);
    suite.Add("Tooltips: always, only with Shift+A, off", TestTooltipModes);
    suite.Add("Editor extensions: components take part in duplicate, play and undo", TestEditorExtensionComponents);
    suite.Add("Empty entity is placed upright in front of the camera", TestEmptyEntityPlacedUprightInFrontOfCamera);

    return suite.Run();

}

