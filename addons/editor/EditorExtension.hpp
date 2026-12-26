#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorExtension.hpp
// Lets an addon (2D, later others) bring its own editor parts without the
// editor knowing the addon: components and their scene handlers, inspector
// sections, "+ Add Component" entries, windows in the View menu and drawing in
// the scene viewport. Extensions are registered before the editor creates its
// world; without any the editor works exactly as before.
// =============================================================================
#include "core/Math.hpp"
#include "core/Types.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace engine::ecs { class ComponentMetaRegistry; }
namespace engine::serialization { class SceneSerializer; class SceneDeserializer; }
namespace engine::ecs { class World; }
namespace engine::renderer { struct RenderView; class IDevice; class FramePipelineCallbacks; }
namespace engine::script { class ISprite2DService; class IPhysicsService; }
namespace engine::physics { class IPhysicsShapeSource; }

namespace engine::renderer::addons::editor {

struct EditorFrameContext;

// One entry of the "+ Add Component" popup. The editor shows it greyed out when
// every selected entity already has the component and runs add on each one
// that lacks it; several targets form one undo step. add records its own edit
// (EditComponents), the same way the built-in entries do.
struct EditorAddComponentEntry
{
    std::string labelKey;        // localization key, e.g. "component.sprite"
    std::string fallbackLabel;   // shown when the key is missing
    std::string tooltipKey;      // optional
    std::function<bool(EditorFrameContext&, EntityID)> has;
    std::function<void(EditorFrameContext&, EntityID)> add;
    // Registered component name (e.g. "SpriteComponent"): MCP component_add and
    // component_remove reach the entry by it. Empty = only the menu.
    std::string typeName;
};

// A window the extension draws; listed in the View menu with a check mark.
struct EditorWindowEntry
{
    std::string labelKey;
    std::string fallbackLabel;
    const char* icon = nullptr;  // ICON_LC_* glyph, optional
    bool*       open = nullptr;  // owned by the extension
};

// One entry of the hierarchy's "Create" menu. create makes the entity as one
// undo step (CreateEditorEntity) and returns it; parent may be NULL_ENTITY.
struct EditorCreateEntry
{
    std::string labelKey;
    std::string fallbackLabel;
    // Where it goes: "camera" = submenu Camera (next to the 3D camera), "2d" =
    // submenu "2D Objects", empty = below the built-in entries.
    std::string group;
    std::function<EntityID(EditorFrameContext&, EntityID parent)> create;
};

// A file type the asset browser shows as its own tile (e.g. ".sprite").
struct EditorAssetType
{
    std::string extension;       // lower case with dot
    std::string payload;         // drag & drop type of the tile, e.g. "KROM_ASSET_SPRITE"
    std::string tooltipKey;      // optional
    const char* fallbackText = "FILE";
    // Double click / "Open". relativePath is relative to the asset root.
    std::function<void(EditorFrameContext&, const std::string& relativePath)> open;
    // Draws the thumbnail into the square at min with edge size; false = generic tile.
    std::function<bool(EditorFrameContext&, const std::string& relativePath, const math::Vec2& min, float size)> thumbnail;
};

// A clickable symbol in the scene view for an object without a picture of its
// own (like the built-in light and particle icons): fixed pixel size, drawn on
// top of the scene, also while playing. A click on it selects the entity.
struct EditorViewportIcon
{
    EntityID    id;
    const char* glyph = nullptr;   // ICON_LC_* glyph
    uint32_t    tint = 0xffffffffu; // ImGui colour (IM_COL32)
    bool        dim = false;        // e.g. switched off
};

// Which editor view a render submission is for.
enum class EditorViewKind : uint8_t
{
    Scene = 0,   // editor camera (viewport)
    Game,        // game camera (Game panel, Play)
};

struct EditorViewSubmit
{
    EditorFrameContext* ctx = nullptr;        // null when the editor runs without UI
    const ecs::World* world = nullptr;
    const renderer::RenderView* view = nullptr;
    renderer::IDevice* device = nullptr;
    renderer::FramePipelineCallbacks* callbacks = nullptr;
    EditorViewKind kind = EditorViewKind::Scene;
    uint32_t width = 0u;                       // pixels of the target
    uint32_t height = 0u;
};

class IEditorExtension
{
public:
    virtual ~IEditorExtension() = default;

    // Short id for logs, e.g. "2d".
    [[nodiscard]] virtual const char* Name() const = 0;

    // Components of the addon; called once before the editor world exists.
    virtual void RegisterComponents(ecs::ComponentMetaRegistry&) {}
    // Scene handlers; called wherever the editor saves, loads, exports or
    // records undo, so the addon's components take part in all of them.
    virtual void RegisterSerialization(serialization::SceneSerializer&) {}
    virtual void RegisterDeserialization(serialization::SceneDeserializer&) {}

    // Copies the addon's components when the editor duplicates an entity
    // (copy has the built-in components already; give it fresh ids where needed).
    virtual void DuplicateComponents(EditorFrameContext&, EntityID /*source*/, EntityID /*copy*/) {}

    virtual void AppendAddComponentEntries(std::vector<EditorAddComponentEntry>&) {}
    virtual void AppendWindowEntries(std::vector<EditorWindowEntry>&) {}

    // Inspector sections for one selected entity, below the built-in ones.
    // Use EditorComponentHeader so they look like every other section.
    virtual void DrawInspectorSections(EditorFrameContext&, EntityID) {}
    // Windows of the extension, once per frame.
    virtual void DrawWindows(EditorFrameContext&) {}
    // The built-in "Camera" section is left out for this entity (the extension's
    // own section shows the camera fields that still matter, e.g. Camera 2D).
    virtual bool HidesCameraSection(const EditorFrameContext&, EntityID) const { return false; }
    // A flat 2D object (sprite, 2D camera): it turns only around z and scales in
    // x and y; the Transform section and the gizmos offer nothing else.
    virtual bool IsPlanar2D(const EditorFrameContext&, EntityID) const { return false; }
    // Gizmos and helper lines in the scene viewport, before the transform gizmos.
    virtual void DrawViewport(EditorFrameContext&) {}
    // Symbols in the scene view (see EditorViewportIcon). Hidden objects are left
    // out and inactive ones dimmed by the editor.
    virtual void AppendViewportIcons(EditorFrameContext&, std::vector<EditorViewportIcon>&) {}
    // Mouse in the scene viewport for the extension's own handles (edit points of
    // a shape ...), each frame before the gizmos and the selection. True = the
    // mouse belongs to the extension this frame: no gizmo and no click selection.
    virtual bool UpdateViewportInput(EditorFrameContext&) { return false; }

    // Hierarchy "Create" menu (also the viewport's), below the built-in entries.
    virtual void AppendCreateEntries(std::vector<EditorCreateEntry>&) {}
    // File types of the asset browser.
    virtual void AppendAssetTypes(std::vector<EditorAssetType>&) {}
    // Items of the asset browser's "Create" menu for a folder (ImGui::MenuItem).
    virtual void DrawAssetCreateMenuItems(EditorFrameContext&, const std::filesystem::path& /*directory*/) {}
    // Items in the right-click menu of any asset file (textures, own types ...).
    virtual void DrawAssetContextMenuItems(EditorFrameContext&, const std::filesystem::path& /*file*/) {}
    // An asset dropped into the scene (PlaceAssetInScene) that the editor does not
    // place itself. NULL_ENTITY = not handled.
    virtual EntityID PlaceAsset(EditorFrameContext&, const std::filesystem::path& /*file*/,
                                const math::Vec3* /*worldPosition*/) { return NULL_ENTITY; }
    // Drag & drop types the scene viewport accepts for PlaceAsset (e.g. "KROM_ASSET_TEXTURE").
    virtual void AppendViewportDropPayloads(std::vector<std::string>&) {}

    // Click in the viewport: the nearest of the extension's objects on the ray,
    // closer than maxDistance. False when none.
    virtual bool PickRay(EditorFrameContext&, const math::Vec3& /*origin*/, const math::Vec3& /*direction*/,
                         float /*maxDistance*/, EntityID& /*outEntity*/, float& /*outDistance*/) { return false; }

    // Each Play frame before the scripts, with the game's delta time (scaled).
    virtual void UpdatePlay(ecs::World&, float /*deltaSeconds*/) {}
    // Before the game camera's view is built (window size of the Game panel).
    virtual void PrepareGameView(ecs::World&, uint32_t /*width*/, uint32_t /*height*/) {}
    // Adds the extension's drawing to one view of this frame.
    virtual void SubmitView(const EditorViewSubmit&) {}
    virtual void OnDeviceShutdown() noexcept {}
    // 2D for scripts during Play; null = none. Called each Play frame; physics is
    // the game's physics (null without), for velocities in pixels.
    virtual script::ISprite2DService* Sprites2DScriptService(ecs::World&, uint32_t /*width*/, uint32_t /*height*/,
                                                             script::IPhysicsService* /*physics*/)
    {
        return nullptr;
    }
    // Bodies and shapes of the extension's addon for the game's physics (2D); null = none.
    virtual const physics::IPhysicsShapeSource* PhysicsShapeSource() { return nullptr; }
};

// Scene viewport helpers for extensions (ImGui builds; false without a scene view).
// A world point to screen pixels (ImGui coordinates); false behind the camera.
bool EditorWorldToScreen(const EditorFrameContext& ctx, const math::Vec3& world, math::Vec2& screen);
// The ray through a screen pixel of the scene view.
bool EditorScreenRay(const EditorFrameContext& ctx, const math::Vec2& screen, math::Vec3& origin, math::Vec3& direction);
// The mouse is over the scene view and not over a window or popup in front of it.
[[nodiscard]] bool EditorMouseInSceneView(const EditorFrameContext& ctx);

// Takes ownership. Call before the editor starts (component registration).
void RegisterEditorExtension(std::unique_ptr<IEditorExtension> extension);
[[nodiscard]] std::span<const std::unique_ptr<IEditorExtension>> EditorExtensions();
// Tests only: removes all extensions.
void ClearEditorExtensions();

// True when an extension marks the entity as a flat 2D object (IsPlanar2D).
[[nodiscard]] bool IsPlanar2DEntity(const EditorFrameContext& ctx, EntityID entity);

// Calls the matching hook of every extension.
void RegisterEditorExtensionComponents(ecs::ComponentMetaRegistry& registry);
void RegisterEditorExtensionSerialization(serialization::SceneSerializer& serializer);
void RegisterEditorExtensionDeserialization(serialization::SceneDeserializer& deserializer);

// Inspector header bar exactly like the built-in sections (icon, "..." menu,
// drag to reorder is not offered). Returns whether the section is open. The
// header menu opens with BeginEditorComponentMenu right after it.
bool EditorComponentHeader(const char* label, const char* iconGlyph, uint32_t iconColor);
bool BeginEditorComponentMenu(const char* id);

// The asset reference field of the inspector (doc/EDITOR_UI_RULES.md 3): shows
// the file, a click reveals it, a drop of `payload` replaces it. At most one icon
// (actionIcon) on the right; menu adds right-click items.
struct EditorAssetFieldOptions
{
    const char* payload = nullptr;
    const char* hint = nullptr;
    const char* actionIcon = nullptr;
    const char* actionTip = nullptr;
    bool actionEnabled = true;
    std::function<void()> menu;
    std::function<void()> afterField;   // runs with the field as last item (more drop types)
};
struct EditorAssetFieldResult
{
    bool clicked = false;
    bool action = false;
    std::string dropped;
};
EditorAssetFieldResult EditorAssetField(EditorFrameContext& ctx, const char* label, const std::string& shown,
                                        const std::string& path, const EditorAssetFieldOptions& options = {});
// Shows a file of the asset root in the asset browser.
bool RevealEditorAsset(EditorFrameContext& ctx, const std::string& relativePath);

// A new entity with name, transform and active flag in front of the editor
// camera (in the 2D view: at the view centre on z = 0) as one undo step;
// addComponents adds the rest. The new entity becomes the selection.
EntityID CreateEditorEntity(EditorFrameContext& ctx, const char* historyLabel, const char* name, EntityID parent,
                            const std::function<void(EntityID)>& addComponents,
                            const math::Vec3* worldPosition = nullptr);

} // namespace engine::renderer::addons::editor
