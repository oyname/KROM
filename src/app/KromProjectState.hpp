#pragma once
#include "krom.h"
#include "KromRenderSettings.hpp"
#include "KromSceneManager.hpp"

#include "addons/gameplay/GameSimulation.hpp"
#include "addons/script/ScriptRegistry.hpp"
#include "core/ProjectSettings.hpp"
#include "ecs/World.hpp"

#include <filesystem>

// Project file and editor live state of the krom.h wrapper: LoadProject (project
// settings, asset root, shader cache, scene order), ApplyProjectGraphicsSettings,
// and the live state of runs started from the editor (SetEditorLiveStateEnabled,
// the editor/runtime-state.json snapshot of script fields). The module owns no
// state; the project fields stay in the wrapper State (Run() ticks the snapshot
// timer, Shutdown() clears the project root) and are passed in.
namespace Krom::internal {

// References into the wrapper State; built per call, never stored.
struct ProjectStateContext
{
    engine::ecs::World* world = nullptr;                    // null before Graphics()
    engine::ProjectSettings& projectSettings;
    RenderSettingsState& render;
    engine::gameplay::GameSimulation& game;
    SceneManagerState& sceneManager;                        // projectScenePaths
    engine::script::ScriptRegistry& scriptAddonRegistry;    // script fields of the snapshot
    const std::filesystem::path& assetRoot;                 // State::assetRoot, set through Krom::SetAssetRoot
    std::filesystem::path& projectRoot;
    std::filesystem::path& runtimeStatePath;
    float& runtimeStateWriteTimer;
    bool& editorLiveStateEnabled;
};

// Reads the project file (a folder means <folder>/krom-project.json); calls
// Krom::SetAssetRoot and Krom::SetShaderCacheDir. False (logged) when the file
// is missing or not a JSON object.
bool ReadProjectFile(const ProjectStateContext& ctx, const char* projectFilePath);

// Writes the script fields of all entities with a GUID to ctx.runtimeStatePath;
// does nothing unless the editor live state is on.
void WriteRuntimeStateSnapshot(const ProjectStateContext& ctx);

// --- krom.h functions --------------------------------------------------------
// Same behaviour as the krom.h functions of the same name.
void ApplyProjectGraphicsSettings(const engine::ProjectSettings& settings, GraphicsConfig& config);
void SetEditorLiveStateEnabled(const ProjectStateContext& ctx, bool enabled);

} // namespace Krom::internal
