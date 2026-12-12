#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorParticleWindow.hpp
// Editor for particle effects: a dockable window with one tab per effect prefab,
// the list of its objects, a 3D preview and a timeline. The effect stays a
// .prefab; the window plays a hidden copy of it with a simulation of its own
// (fixed seed and fixed step, so any time on the timeline shows the same
// picture). The values of the selected emitter are the inspector's own emitter
// rows, shown as a card. Every finished edit is one step in the editor's undo
// history; saving refreshes the instances in the scene.
// =============================================================================
#include "addons/editor/EditorFeature.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace engine::particles { class ParticleSystem; }
namespace engine::addons::prefab { struct PrefabAsset; struct PrefabEntityRecord; }
namespace engine::addons::debug_draw { class DebugDrawRenderer; }

namespace engine::renderer::addons::editor {

struct AssetPathRelocation;

void DrawParticleWindow(EditorFrameContext& ctx);
// Opens the effect (prefab path relative to Assets) in a tab, or brings its tab to the front.
bool OpenParticleEffect(EditorFrameContext& ctx, const std::string& assetPath);
enum class ParticleTemplate : uint8_t;
// Writes an effect prefab into the folder: one emitter, or the emitters of a
// template below an empty root. Returns its path relative to Assets.
std::string CreateParticleEffectAsset(EditorFrameContext& ctx, const std::filesystem::path& directory);
// 'name': the file's name without extension (default: the template's name).
std::string CreateParticleEffectAsset(EditorFrameContext& ctx, const std::filesystem::path& directory, ParticleTemplate kind,
                                      const std::string& name = {});
// True when the prefab file is a particle effect (its root carries or groups emitters).
[[nodiscard]] bool IsParticleEffectFile(const std::filesystem::path& file);
// Inspector card with the emitter selected in the window; false when there is none.
bool DrawParticleEffectCard(EditorFrameContext& ctx);
bool SaveOpenParticleEffectsIfChanged(EditorFrameContext& ctx);
// Open effects follow files that were renamed or moved.
void RelocateOpenParticleEffects(const AssetPathRelocation& relocation);

// --- Preview (host) -------------------------------------------------------------
// Particles of the preview; nullptr while the window shows no effect.
[[nodiscard]] const engine::particles::ParticleSystem* ParticleWindowSystem();
// The editor's ground grid, as seen from the preview camera.
void DrawParticlePreviewGrid(EditorFrameContext& ctx, engine::addons::debug_draw::DebugDrawRenderer& debugDraw);
// True while the preview moves the selected object with the editor's gizmos.
[[nodiscard]] bool ParticlePreviewOwnsGizmos();
// Runs the editor's gizmo code against the preview: its camera, its rectangle and
// the selected object of the copy.
void RunInParticlePreview(EditorFrameContext& ctx, const std::function<void()>& gizmoWork);
void DrawParticlePreviewGizmos(EditorFrameContext& ctx, engine::addons::debug_draw::DebugDrawRenderer& debugDraw);

// --- Open effects (MCP, tests) --------------------------------------------------
[[nodiscard]] std::string ActiveParticleEffect();           // path relative to Assets, empty if none
[[nodiscard]] bool ParticleEffectDirty(const std::string& assetPath);
[[nodiscard]] float ParticleWindowTime();
[[nodiscard]] float ParticleWindowLength();
// Moves the playhead (pauses); the preview shows the effect at that time.
void SetParticleWindowTime(float seconds);
void SetParticleWindowPlaying(bool playing);
[[nodiscard]] bool ParticleWindowPlaying();
// Names of the objects in the list, in list order; the selected one by index.
[[nodiscard]] std::vector<std::string> ParticleWindowObjects();
void SelectParticleWindowObject(int index);
[[nodiscard]] int SelectedParticleWindowObject();
[[nodiscard]] uint32_t ParticleWindowParticleCount();
// Emitters the preview runs (objects hidden in the preview are left out).
[[nodiscard]] uint32_t ParticleWindowSimulatedEmitters();

// --- Building the open effect (MCP, tests): one undo step each -------------------
// Adds the emitters of a template below the root and selects the first.
bool AddParticleWindowTemplate(EditorFrameContext& ctx, ParticleTemplate kind);
// Copies or removes the selected object with everything below it (not the root).
bool DuplicateParticleWindowObject(EditorFrameContext& ctx);
bool DeleteParticleWindowObject(EditorFrameContext& ctx);
bool RenameParticleWindowObject(EditorFrameContext& ctx, const std::string& name);
// Moves the object at 'index' (list order) before the object at 'target'; onto the
// root it becomes its last child.
bool MoveParticleWindowObject(EditorFrameContext& ctx, int index, int target);
// Leaves an object out of the preview (not saved).
void SetParticleWindowObjectHidden(int index, bool hidden);

// --- Effects by path (MCP) ---------------------------------------------------------
// Opens the effect in a tab if needed and runs 'change' on a copy of its working
// copy; when it returns true the result becomes one undo step (unsaved until saved).
// 'selected' is the record id of the window's selection, in and out.
bool ChangeParticleEffect(EditorFrameContext& ctx, const std::string& assetPath,
    const std::function<bool(engine::addons::prefab::PrefabAsset&, std::string& selected)>& change);
// The working copy of an effect open in a tab (unsaved changes included), else nullptr.
[[nodiscard]] const engine::addons::prefab::PrefabAsset* ParticleEffectWorkingCopy(EditorFrameContext& ctx, const std::string& assetPath);
[[nodiscard]] std::string ParticleEffectSelected(const std::string& assetPath);
void SelectParticleEffectObject(const std::string& assetPath, const std::string& recordId);
[[nodiscard]] bool ParticleEffectObjectHidden(const std::string& assetPath, const std::string& recordId);
void SetParticleEffectObjectHidden(const std::string& assetPath, const std::string& recordId, bool hidden);
// Writes the effect if it has unsaved changes.
bool SaveParticleEffect(EditorFrameContext& ctx, const std::string& assetPath);

// The window's edits of an effect prefab, for edits from outside (records are kept
// in hierarchy order; records without a stored id keep their "legacy-<index>").
namespace particle_effect {
// Adds records below the root (new ids, names made unique); returns the first id.
std::string Add(engine::addons::prefab::PrefabAsset& asset, std::vector<engine::addons::prefab::PrefabEntityRecord> records);
// Copies the object with everything below it, right after it; returns the copy's id.
std::string Duplicate(engine::addons::prefab::PrefabAsset& asset, const std::string& id);
bool Delete(engine::addons::prefab::PrefabAsset& asset, const std::string& id);
// Before the target, as its sibling; an empty target or the root: last child of the root.
bool Move(engine::addons::prefab::PrefabAsset& asset, const std::string& id, const std::string& targetId);
[[nodiscard]] std::string RecordId(const engine::addons::prefab::PrefabAsset& asset, size_t index);
} // namespace particle_effect

} // namespace engine::renderer::addons::editor
