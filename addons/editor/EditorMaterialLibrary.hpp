#pragma once
#include "addons/editor/EditorFeature.hpp"
#include <filesystem>
#include "renderer/MaterialTypes.hpp"
#include <cstdint>
#include <string>
#include <span>
#include <set>

namespace engine::renderer::addons::editor {

bool SetEntityMaterialOverride(EditorFrameContext& ctx, EntityID entity, int slot, const assets::MaterialAsset& asset);

void DrawMaterialLibrary(EditorFrameContext& ctx);
// Drops local material values kept from older scenes (slot < 0: entity level)
// and binds the entity to the material asset again. One undo step.
bool ResetEntityMaterialOverride(EditorFrameContext& ctx, EntityID entity, int slot, const std::filesystem::path& materialPath);
// Writes the material the entity shows (including local values) to a new .mat,
// assigns it and opens it in the material editor.
bool CreateEntityMaterialCopy(EditorFrameContext& ctx, EntityID entity, int slot, const std::filesystem::path& materialPath);
void SelectMaterialAsset(EditorFrameContext& ctx, const std::filesystem::path& path);
void OpenMaterialAsset(EditorFrameContext& ctx, const std::filesystem::path& path);
void QueueOpenMaterialAsset(EditorFrameContext& ctx, const std::filesystem::path& path);
void FlushPendingMaterialOpen(EditorFrameContext& ctx);
// templateName empty: the template chosen in the asset browser. created: the new file.
bool CreateMaterialAsset(EditorFrameContext& ctx, const std::filesystem::path& directory,
                         const std::string& templateName = {}, std::filesystem::path* created = nullptr);
void ResolveMaterialAssetBindings(EditorFrameContext& ctx, std::span<const EntityID> entities = {});
// Prueft pro Frame ob nachlaufend geladene Texturen (Normal, ORM, …) jetzt
// verfuegbar sind und aktualisiert MaterialComponent.material-Handles.
// Muss jedes Frame aufgerufen werden.
void TickMaterialTextureSync(EditorFrameContext& ctx);
// Rebind only the materials affected by a reference edit.
void RefreshMaterialFiles(EditorFrameContext& ctx, const std::set<std::string>& paths);
// Leert den projektübergreifenden SharedMaterialBindings-Cache.
// Muss vor dem Laden eines neuen Projekts aufgerufen werden, damit
// veraltete (materialPath, meshHandle)-Einträge aus der alten Session
// nicht wieder verwendet werden.
void ClearSharedMaterialBindings();
bool ApplySelectedMaterialToEntity(EditorFrameContext& ctx, EntityID entity);
// updateSharedMesh: also writes the default into the shared MeshAsset's
// material handles (affects every entity using that mesh).
bool AssignDefaultMaterialToEntity(EditorFrameContext& ctx, EntityID entity, bool updateSharedMesh = true);
// Drops the entity's material overrides (main material, slots, local source)
// and gives it the default material, so the mesh never ends up invisible.
// The shared mesh asset is left untouched.
bool ResetEntityMaterialToDefault(EditorFrameContext& ctx, EntityID entity);
bool AssignThumbnailWhiteMaterialToEntity(EditorFrameContext& ctx, EntityID entity);

// Weist eine Textur dem selektierten Material zu.
// Fuer PBR-Materialien wird die Shader-Permutation automatisch gewechselt.
void AssignTextureToSelectedMaterial(EditorFrameContext& ctx,
                                      TextureHandle tex,
                                      const std::string& texParamName,
                                      const std::string& fileName);

// Speichert das aktuell im Editor geladene Material explizit (z.B. via Ctrl+S).
// Gibt false zurueck wenn kein Material geladen ist oder der Pfad leer ist.
bool SaveSelectedMaterialAsset(EditorFrameContext& ctx);
// Writes the open material only if it has unsaved changes (scene save, editor exit).
bool SaveSelectedMaterialAssetIfChanged(EditorFrameContext& ctx);
MaterialHandle PreviewMaterial(EditorFrameContext& ctx, EntityID entity, const std::filesystem::path& path);
bool ApplyMaterialAssetToEntity(EditorFrameContext& ctx,
                                EntityID entity,
                                const std::filesystem::path& materialPath);
bool ApplyMaterialAssetToEntitySlot(EditorFrameContext& ctx,
                                    EntityID entity,
                                    uint32_t submeshIndex,
                                    const std::filesystem::path& materialPath);

} // namespace engine::renderer::addons::editor
