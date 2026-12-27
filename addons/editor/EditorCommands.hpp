#pragma once

#include "addons/editor/EditorFeature.hpp"
#include "addons/editor/EditorComponents.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "assets/BuiltinMeshes.hpp"
#include "serialization/SceneSerializer.hpp"
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace engine::addons::prefab { struct PrefabAsset; }

namespace engine::renderer::addons::editor {

void ClearEditorHistory(EditorState& state);
bool UndoEditorHistory(EditorFrameContext& ctx);
bool RedoEditorHistory(EditorFrameContext& ctx);

[[nodiscard]] EditorEntityId GetStableEditorEntityId(EditorFrameContext& ctx, EntityID entity);
// Picks in the scene view at (u, v) in 0..1 of its image, as a left click there
// (additive = Ctrl held): selects the hit and reveals it in the hierarchy.
// Returns the picked entity, or NULL_ENTITY when nothing was hit.
EntityID PickViewportEntityAtUv(EditorFrameContext& ctx, float u, float v, bool additive = false);
[[nodiscard]] EntityID ResolveEditorEntity(const EditorFrameContext& ctx, EditorEntityId id);
// Gizmos, previews, thumbnails and other helper entities the hierarchy never shows.
[[nodiscard]] bool IsEditorRuntimeEntity(EditorFrameContext& ctx, EntityID id);
// Serializer with every component handler the editor writes into scenes.
[[nodiscard]] serialization::SceneSerializer MakeEditorSceneSerializer(EditorFrameContext& ctx);

struct EditorHistoryOperation
{
    // Capture stable editor IDs for scene targets and resolve them at replay time.
    // A callback returning false must leave its operation unapplied.
    std::function<bool(EditorFrameContext&)> undo;
    std::function<bool(EditorFrameContext&)> redo;
};

// Record operations after their forward changes. Add only operations that changed
// state. One transaction can span multiple frames, and undo/redo waits for commit.
bool BeginEditorTransaction(EditorFrameContext& ctx, const char* label);
bool AddEditorTransactionOperation(EditorFrameContext& ctx, EditorHistoryOperation operation);
bool CommitEditorTransaction(EditorFrameContext& ctx);

// For property edits in external assets, whose values are not part of a scene snapshot.
void RecordEditorValueChange(EditorFrameContext& ctx, const char* label,
                            std::function<void()> undo, std::function<void()> redo);
bool CanUndoEditorHistory(EditorState& state);
bool CanRedoEditorHistory(EditorState& state);
std::string GetUndoEditorHistoryLabel(EditorState& state);
std::string GetRedoEditorHistoryLabel(EditorState& state);
void AppendEditorHistoryProbeIds(EditorState& state, std::vector<uint64_t>& ids);

bool ExecuteSceneMutation(EditorFrameContext& ctx,
                          const char*         label,
                          const std::function<void()>& mutation);
bool AssignModelMesh(EditorFrameContext& ctx, EntityID entity, const std::filesystem::path& model);
// Gives all entities this material asset (slot materials included) in one undo
// step and opens it in the material editor.
bool AssignMaterialAssetToEntities(EditorFrameContext& ctx, std::span<const EntityID> entities,
                                   const std::filesystem::path& material,
                                   std::optional<uint32_t> slot = std::nullopt);
void BeginPendingSceneEdit(EditorFrameContext& ctx,
                           const std::string&  key,
                           const char*         label);
void CommitPendingSceneEdit(EditorFrameContext& ctx, const std::string& key);
std::string MakeEditHistoryKey(EntityID entity, std::string_view field);

struct EditorComponentTarget
{
    EntityID entity;
    uint32_t typeId;
};

bool EditComponents(EditorFrameContext& ctx, const char* label,
                    std::span<const EditorComponentTarget> targets,
                    const std::function<void()>& mutation);

// Passes each serialized scene component to rewrite. Components for which it returns
// new JSON are updated through their scene handlers and recorded like EditComponents;
// mesh, animation and material bindings of those entities are resolved again.
// Returns the number of changed components.
size_t RewriteEditorComponents(EditorFrameContext& ctx, const char* label,
                               const std::function<std::optional<std::string>(const std::string&)>& rewrite);

// Changes fields of one existing component as one undo step, the way the
// inspector does: the component's scene JSON is merged with `fields` (objects
// recursively, everything else replaced) and written back through its scene
// handler. "type" is ignored. Fields the component does not have, or that the
// handler did not take, are listed in outIgnored. false with outError when the
// entity lacks the component or nothing could be written.
bool SetEditorComponentFields(EditorFrameContext& ctx, EntityID entity, uint32_t typeId,
                              const serialization::JsonValue& fields, std::string& outError,
                              std::vector<std::string>& outIgnored);
// The GUID object fields refer to (script entity fields, an aim constraint's
// target); gives the entity a GuidComponent when it has none. Empty for a dead entity.
std::string EnsureEditorEntityGuid(EditorFrameContext& ctx, EntityID entity);
// Components that AddEditorComponent can add, by type name.
[[nodiscard]] std::vector<std::string> AddableEditorComponents();
// Adds a component the way the inspector's "Add component" menu does (defaults
// fitted to the mesh bounds; RigidBodyComponent also adds a box collider when
// there is none), one undo step. ColliderComponent adds one more shape
// (colliderShape box, sphere or capsule) and also works when colliders exist.
bool AddEditorComponent(EditorFrameContext& ctx, EntityID entity, std::string_view name,
                        std::string_view colliderShape, std::string& outError);
// Removes one of the addable components, a light, camera or the script list;
// one undo step. Core components (transform, name, hierarchy) stay.
bool RemoveEditorComponent(EditorFrameContext& ctx, EntityID entity, std::string_view name, std::string& outError);
// Component type id from its registered name ("LightComponent"); UINT32_MAX if unknown.
[[nodiscard]] uint32_t FindComponentTypeId(const ecs::World& world, std::string_view name);

// The callback completes placement, selection and asset binding before returning its new root.
EntityID CreateEntityTree(EditorFrameContext& ctx, const char* label,
                          const std::function<EntityID()>& create);
EntityID CreateEntityTree(EditorFrameContext& ctx, const char* label,
                          const std::function<EntityID(std::vector<EntityID>&)>& create);
// A prefab synchronization can change linked nodes outside the root's current hierarchy.
std::vector<EntityID> CollectPrefabInstanceEntities(EditorFrameContext& ctx, EntityID root);
bool EditPrefabInstanceTree(EditorFrameContext& ctx, const char* label, EntityID root,
                            const std::function<bool()>& mutation);
uint32_t GetNextSiblingOrder(EditorFrameContext& ctx, EntityID parent);
void BeginPendingComponentEdit(EditorFrameContext& ctx, const std::string& key, const char* label,
                               EntityID entity, uint32_t typeId, const void* before = nullptr);
void BeginPendingSelectionComponentEdit(EditorFrameContext& ctx, const std::string& key,
                                        const char* label, uint32_t typeId);
bool CommitPendingComponentEdit(EditorFrameContext& ctx, const std::string& key);
void CommitPendingComponentEdits(EditorFrameContext& ctx);

// Inspector multi-object editing. Between Begin and End the inspector draws the
// primary entity; component edits of the primary for these types also record the
// peers in the same undo step, and End copies the changed fields to every peer.
void BeginInspectorMultiEdit(EditorFrameContext& ctx, EntityID primary, std::span<const EntityID> peers,
                             std::span<const uint32_t> typeIds);
void EndInspectorMultiEdit(EditorFrameContext& ctx);

template<typename T>
void BeginPendingComponentEdit(EditorFrameContext& ctx, const std::string& key, const char* label,
                               EntityID entity, const T* before = nullptr)
{
    BeginPendingComponentEdit(ctx, key, label, entity, ComponentTypeID<T>::Get(), before);
}

template<typename T>
void BeginPendingSelectionComponentEdit(EditorFrameContext& ctx, const std::string& key,
                                        const char* label)
{
    BeginPendingSelectionComponentEdit(ctx, key, label, ComponentTypeID<T>::Get());
}

template<typename... T>
bool EditComponents(EditorFrameContext& ctx, const char* label, EntityID entity,
                    const std::function<void()>& mutation)
{
    const EditorComponentTarget targets[] = {{entity, ComponentTypeID<T>::Get()}...};
    return EditComponents(ctx, label, targets, mutation);
}

uint32_t GetEntityHierarchyOrder(EditorFrameContext& ctx, EntityID entity);
EntityID GetEntityParent(EditorFrameContext& ctx, EntityID entity);
bool MoveEntityInSiblingOrder(EditorFrameContext& ctx, EntityID entity, int direction);
void SetExclusiveMainCamera(EditorFrameContext& ctx, EntityID entity);

// parent: optional hierarchy parent; the new entity becomes its last child at
// the parent origin. NULL_ENTITY appends it at the end of the root level.
EntityID CreateEmptyEntity(EditorFrameContext& ctx, const char* name = "Entity", EntityID parent = NULL_ENTITY);
// Folder for organizing the hierarchy: FolderComponent, name and active flag,
// no transform (no position, no gizmo); children keep their world placement.
// Saved like any other entity (.json and .kscene). Folders only sit at the
// root or inside other folders.
// A folder only nests under a folder parent; any other parent is ignored.
EntityID CreateFolderEntity(EditorFrameContext& ctx, const char* name = "Folder", EntityID parent = NULL_ENTITY);
EntityID CreateCameraEntity(EditorFrameContext& ctx, EntityID parent = NULL_ENTITY);
EntityID CreateLightEntity(EditorFrameContext& ctx, LightType type, EntityID parent = NULL_ENTITY);
// Entity with a PostProcessVolumeComponent (default box, no overrides yet).
// One of the shapes every project has (cube, sphere, ...).
EntityID CreateMeshEntity(EditorFrameContext& ctx, assets::BuiltinMesh shape, EntityID parent = NULL_ENTITY);
EntityID CreatePostProcessVolumeEntity(EditorFrameContext& ctx, EntityID parent = NULL_ENTITY);
EntityID DuplicateEntity(EditorFrameContext& ctx, EntityID source);
// Copies selected hierarchies once, selects the corresponding copies and records one undo step.
bool DuplicateSelectedEntityHierarchies(EditorFrameContext& ctx);
bool ReparentEntity(EditorFrameContext& ctx, EntityID child, EntityID newParent);
// Moves entity under newParent (NULL_ENTITY = scene root) and places it directly
// before or after the sibling anchor. An invalid anchor appends at the end.
// Keeps the world pose. One undo step.
bool MoveEntityInHierarchy(EditorFrameContext& ctx, EntityID entity, EntityID newParent,
                           EntityID anchor, bool insertAfter);
// Outermost prefab instance that contains entity (entity itself or an ancestor),
// NULL_ENTITY if it is not part of a prefab instance.
EntityID FindOutermostPrefabInstanceRoot(EditorFrameContext& ctx, EntityID entity);
// Detaches that instance from its prefab asset: the objects stay in the scene as
// plain entities, nested prefab instances inside stay linked. One undo step.
bool UnpackPrefabInstance(EditorFrameContext& ctx, EntityID entity);

bool DestroySelectedEntityHierarchies(EditorFrameContext& ctx);

// Prefab-Modus wie in Unity: Enter legt Szene, Editor-Kamera und
// Rueckgaengig-Liste beiseite und zeigt nur das Prefab - bearbeitet wird mit
// Hierarchie, Inspector und Viewport. Save schreibt das (einzige) oberste
// Objekt in die .prefab-Datei. Exit speichert automatisch, stellt die Szene
// wieder her und aktualisiert alle Instanzen (false = Speichern fehlgeschlagen,
// der Modus bleibt aktiv).
[[nodiscard]] bool IsInPrefabMode(const EditorState& state);
bool EnterPrefabMode(EditorFrameContext& ctx, const std::filesystem::path& prefabPath);
// Modell-Ansicht (Doppelklick auf .glb/.gltf): wie der Prefab-Modus, aber nur
// zum Anschauen - Verlassen speichert nichts, Speichern ist gesperrt. Mit
// "Als Prefab speichern" entsteht daraus ein bearbeitbares Prefab.
bool EnterModelView(EditorFrameContext& ctx, const std::filesystem::path& modelPath,
                    const engine::addons::prefab::PrefabAsset& modelPrefab);
// Einziges oberstes Objekt im Prefab-Modus/der Modell-Ansicht, sonst NULL_ENTITY.
[[nodiscard]] EntityID PrefabModeRootEntity(EditorFrameContext& ctx);
// Prefab-Modus: ein Prefab hat genau eine Wurzel. Weitere oberste Objekte
// (hineingezogen, eingefuegt, neu angelegt, nach oben gezogen) haengt diese
// Funktion unter die Wurzel; ihre Weltpose bleibt. Wurzel ist das Objekt, mit
// dem der Modus geoeffnet wurde, sonst das oberste in der Hierarchie.
// Laeuft in jeder Szenen-Aenderung und als Absicherung jeden Frame.
// true = es wurde etwas umgehaengt. Modell-Ansicht: unveraendert.
bool EnforcePrefabModeSingleRoot(EditorFrameContext& ctx);
bool SavePrefabMode(EditorFrameContext& ctx);
bool ExitPrefabMode(EditorFrameContext& ctx);

// Runs an action that leaves the current scene (switch, new scene). With unsaved
// changes a dialog asks first: save, don't save (the action runs without saving)
// or cancel.
void RunAfterSceneSaveCheck(EditorFrameContext& ctx, const std::string& actionLabel, std::function<void()> action);
void DrawSceneSavePrompt(EditorFrameContext& ctx);

// Play im Editor: Szene und Rueckgaengig-Liste beiseitelegen und bei Stop
// unveraendert wiederherstellen. Was waehrend Play passiert (Spiel, Inspector),
// geht bei Stop verloren; die Rueckgaengig-Liste ist waehrend Play leer.
bool BeginPlaySession(EditorFrameContext& ctx);
bool EndPlaySession(EditorFrameContext& ctx);
[[nodiscard]] bool IsPlaySessionActive(const EditorState& state);

// Multi-Selektion
std::vector<EntityID> GetSelectedEntities(const EditorFrameContext& ctx);
bool IsEntityInMultiSelection(const EditorState& state, EntityID id);
void AddToMultiSelection(EditorFrameContext& ctx, EntityID id);
void ClearMultiSelection(EditorFrameContext& ctx);
// Selects exactly these entities; active becomes the inspector's primary entity.
void SetMultiSelection(EditorFrameContext& ctx, std::span<const EntityID> entities, EntityID active);

// Frame-scoped public command surface shared by panels, extensions and MCP.
// Entity handles must be resolved again after undo. Keep stable ids between frames.
class EditorActions
{
public:
    explicit EditorActions(EditorFrameContext& frame) : ctx(frame) {}
    EditorEntityId Id(EntityID e) const { return GetStableEditorEntityId(ctx, e); }
    EntityID Resolve(EditorEntityId id) const { return ResolveEditorEntity(ctx, id); }
    bool Material(std::span<const EntityID> targets, const std::filesystem::path& path,
                  std::optional<uint32_t> slot = {}) const
    {
        return AssignMaterialAssetToEntities(ctx, targets, path, slot);
    }
    bool Patch(EntityID entity, uint32_t type, const serialization::JsonValue& fields,
               std::string& error, std::vector<std::string>& ignored) const
    {
        return SetEditorComponentFields(ctx, entity, type, fields, error, ignored);
    }
    bool MainCamera(EntityID camera, bool active) const;
    bool AlignToView(EntityID entity) const;
    bool LookThrough(EntityID camera) const;
    bool Navigate(EditorCameraState view) const;
    bool Back() const;
    bool Undo() const { return UndoEditorHistory(ctx); }
    bool Redo() const { return RedoEditorHistory(ctx); }
private:
    EditorFrameContext& ctx;
};

} // namespace engine::renderer::addons::editor
