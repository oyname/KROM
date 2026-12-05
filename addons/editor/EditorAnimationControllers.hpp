#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorAnimationControllers.hpp
// Animation controllers (*.animctrl) in the editor: creating the file, and a
// cached, compiled view for the inspector (states, parameters, problems).
// The graph editor (step 4) builds on the same functions.
// =============================================================================
#include "addons/animation/AnimationController.hpp"
#include "addons/animation/AnimationRetarget.hpp"
#include "assets/SkeletonAsset.hpp"
#include "addons/editor/EditorFeature.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace engine::renderer::addons::editor {

struct EditorAnimationController
{
    bool        fileFound = false;
    std::string error;        // file could not be read
    engine::addons::animation::AnimationControllerAsset    asset;
    engine::addons::animation::CompiledAnimationController compiled;   // problems, clip lookup
};

// Controller at a path relative to Assets; cached until the file changes.
[[nodiscard]] const EditorAnimationController& GetEditorAnimationController(EditorFrameContext& ctx,
                                                                            const std::string& assetPath);

// Clip lookup for compiling in the editor: registry first, else imports the model
// or .anim the path names.
[[nodiscard]] engine::addons::animation::AnimationClipResolver MakeEditorClipResolver(EditorFrameContext& ctx);

// Short label of a clip reference. A bare .anim path refers to its first clip.
[[nodiscard]] std::string EditorClipLabel(EditorFrameContext& ctx, const std::string& clipAssetPath);

// Writes an empty controller (unique name) into the directory; returns its path
// relative to Assets, empty on failure.
std::string CreateAnimationControllerAsset(EditorFrameContext& ctx, const std::filesystem::path& directory);

// --- Retarget maps (*.retarget) ------------------------------------------------

struct EditorRetargetMap
{
    bool        fileFound = false;
    std::string error;        // file could not be read
    engine::addons::animation::RetargetMapAsset asset;
};

// Map at a path relative to Assets; cached until the file changes.
[[nodiscard]] const EditorRetargetMap& GetEditorRetargetMap(EditorFrameContext& ctx, const std::string& assetPath);

// Writes the map to its file; figures that use it pick the change up on their own.
bool SaveEditorRetargetMap(EditorFrameContext& ctx, const std::string& assetPath,
                           const engine::addons::animation::RetargetMapAsset& asset);

// Writes an empty map (unique name from `baseName`) into the directory; returns
// its path relative to Assets, empty on failure.
std::string CreateRetargetMapAsset(EditorFrameContext& ctx, const std::filesystem::path& directory,
                                   const std::string& baseName = "NewRetargetMap");

// The skeleton of a map's source model, imported when needed; nullptr without one.
[[nodiscard]] const engine::assets::SkeletonAsset* EditorRetargetSourceSkeleton(
    EditorFrameContext& ctx, const engine::addons::animation::RetargetMapAsset& asset);

} // namespace engine::renderer::addons::editor
