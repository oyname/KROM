#include "krom.h"
#include "core/PathUtf8.hpp"
#include "core/Debug.hpp"
#include "core/LogFile.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

using engine::PathFromUtf8;
using engine::PathToUtf8;
using engine::PathToGenericUtf8;

#ifdef KROM_HAS_GAME_SCRIPTS
extern "C" void KromRegisterGameScripts(engine::script::ScriptRegistry& registry);
#endif

namespace {

// Frames per scene in the warm-up. Pipelines are created on first draw; a few
// more frames also catch passes that only start after the first frame.
constexpr int kWarmupFramesPerScene = 10;
// With parallel compiles a scene is done only after this many frames in a row
// without a pending compile: a finished variant is drawn the frame after, and
// that draw can request the next one (e.g. shadow pass after the opaque pass).
constexpr int kWarmupQuietFrames = 3;

// Progress for the editor, which reads the warm-up's stdout ("[n/m] ..." lines
// show up in its status bar). Release runtimes have no console; the line then
// only reaches the editor's pipe.
void ReportWarmupScene(int index, int count)
{
    std::printf("[%d/%d] Shader warm-up: scene %d of %d\n", index, count, index, count);
    std::fflush(stdout);
}

struct SceneLaunchConfig
{
    std::string projectFile;
    std::filesystem::path exeDir;
    int sceneIndex = 1;
    bool editorLiveState = false;
    bool warmupShaders = false;
};

int SelectBackend() noexcept
{
#if defined(KROM_APP_BACKEND_WEBGPU)
    return Krom::Renderer::WebGPU;
#elif defined(KROM_APP_BACKEND_DX11)
    return Krom::Renderer::DX11;
#elif defined(KROM_APP_BACKEND_VULKAN)
    return Krom::Renderer::Vulkan;
#else
    return Krom::DefaultRenderer();
#endif
}

// Kommandozeile als UTF-8. Unter Windows liefert argv die ANSI-Codepage,
// die Engine erwartet Pfade aber als UTF-8 (siehe core/PathUtf8.hpp).
std::vector<std::string> Utf8Arguments(int argc, char** argv)
{
    std::vector<std::string> args;
#if defined(_WIN32)
    int wideCount = 0;
    if (LPWSTR* wideArgs = ::CommandLineToArgvW(::GetCommandLineW(), &wideCount))
    {
        for (int i = 0; i < wideCount; ++i)
            args.push_back(PathToUtf8(std::filesystem::path(wideArgs[i])));
        ::LocalFree(wideArgs);
        return args;
    }
#endif
    for (int i = 0; i < argc; ++i)
        args.emplace_back(argv[i] ? argv[i] : "");
    return args;
}

SceneLaunchConfig ResolveSceneLaunchConfig(int argc, char** argv)
{
    SceneLaunchConfig launch{};
    const std::vector<std::string> args = Utf8Arguments(argc, argv);

    // Projektdatei: Argument → neben der EXE (exportiertes Spiel) → Entwicklungs-Default.
    std::error_code ec;
    launch.exeDir = !args.empty() && !args[0].empty()
        ? std::filesystem::absolute(PathFromUtf8(args[0]), ec).parent_path()
        : std::filesystem::current_path(ec);
    if (std::filesystem::exists(launch.exeDir / "krom-project.json", ec))
        launch.projectFile = PathToGenericUtf8(launch.exeDir / "krom-project.json");
#ifdef KROM_DEFAULT_PROJECT_FILE
    else if (std::filesystem::exists(PathFromUtf8(KROM_DEFAULT_PROJECT_FILE), ec))
        launch.projectFile = KROM_DEFAULT_PROJECT_FILE;
#endif

    if (args.size() >= 2 && !args[1].empty())
        launch.projectFile = args[1];

    for (size_t i = 2; i < args.size(); ++i)
    {
        const std::string& arg = args[i];
        if (arg == "--editor-live-state")
        {
            launch.editorLiveState = true;
            continue;
        }
        if (arg == "--warmup-shaders")
        {
            launch.warmupShaders = true;
            continue;
        }
        if (!arg.empty())
            launch.sceneIndex = std::max(1, std::atoi(arg.c_str()));
    }

    return launch;
}

} // namespace

int main(int argc, char** argv)
{
    engine::Debug::ResetMinLevelForBuild();

    const SceneLaunchConfig launch = ResolveSceneLaunchConfig(argc, argv);
    // No console window: the log goes to logs/<exe name>.log next to the EXE.
    engine::InstallLogFileNextToExecutable();
    if (launch.warmupShaders)
    {
        // Relative Caches (.krom/ibl) sollen im Spielordner landen, nicht im
        // Arbeitsverzeichnis des Editors, der den Warm-up startet.
        std::error_code ec;
        std::filesystem::current_path(launch.exeDir, ec);
    }
    if (!Krom::LoadProject(launch.projectFile.c_str()))
        return 1;
    Krom::SetEditorLiveStateEnabled(launch.editorLiveState);

#ifdef KROM_HAS_GAME_SCRIPTS
    KromRegisterGameScripts(Krom::GetScriptRegistry());
#endif

    Krom::GraphicsConfig config{};
    config.backend = SelectBackend();
    config.title = "KROM Editor Scene Runtime";
    config.clearColor = {0.04f, 0.05f, 0.06f, 1.0f};
    config.enableGtao = true;
    Krom::ApplyProjectGraphicsSettings(config);
    if (launch.warmupShaders)
    {
        // Export: unsichtbar und stumm jede Szene kurz rendern, damit der
        // Shader-Cache alles enthaelt, was das Spiel braucht.
        config.visible = false;
        config.audioDevice = false;
        config.windowMode = engine::platform::WindowMode::Windowed;
        config.presentMode = engine::platform::PresentMode::Unlimited;
        // Shader variants do not depend on the window size: small screen targets
        // leave GPU memory to the editor that runs the warm-up (Linux drivers do
        // not page video memory out; a full-size warm-up next to the editor fails).
        config.useSystemResolution = false;
        config.width = 640u;
        config.height = 360u;
    }

    if (!Krom::Graphics(config))
        return 1;

    const int firstScene = launch.warmupShaders ? 1 : launch.sceneIndex;
    const LPSCENE scene = Krom::LoadScene(firstScene);
    if (!scene.IsValid())
    {
        Krom::Shutdown();
        return 2;
    }

    if (launch.warmupShaders)
    {
        // Each scene also shows every prefab and material of the project: script
        // spawns and material swaps then find their variants in the cache, too,
        // under the lighting of every scene they can appear in.
        (void)Krom::SpawnShaderWarmupAssets();
        // The GI programs too, even if the project starts without GI: a player
        // can switch it on with the quality level High.
        Krom::SetGlobalIlluminationEnabled(true);
        // fxc needs seconds per PBR variant: compile on all cores instead of one
        // after another on the render thread.
        Krom::SetParallelShaderCompiles(true);
        // Small shadow maps, same filter (the filter selects shader variants, the
        // resolution does not): a 6144 atlas next to the editor exhausts the GPU.
        auto smallShadows = [] {
            uint32_t sun = 0, local = 0;
            uint8_t filter = 0;
            Krom::GetShadowQuality(sun, local, filter);
            Krom::SetShadowQuality(256u, 256u, filter);
        };
        smallShadows();
        const int sceneCount = Krom::GetSceneCount();
        ReportWarmupScene(firstScene, sceneCount);
        int frame = 0;
        int quietFrames = 0;
        int sceneIndex = firstScene;
        // Run creates a camera only for the first scene; the warm-up renders every
        // scene, and one without a camera would end it with an error.
        auto ensureCamera = [] {
            if (!Krom::GetMainCamera().IsValid())
                (void)Krom::CreateCamera("__WarmupCamera");
        };
        const int result = Krom::Run([&frame, &quietFrames, &sceneIndex, sceneCount, smallShadows, ensureCamera](float)
        {
            ++frame;
            quietFrames = Krom::ShaderCompilesPending() ? 0 : quietFrames + 1;
            if (frame < kWarmupFramesPerScene || quietFrames < kWarmupQuietFrames)
                return;
            frame = 0;
            quietFrames = 0;
            if (++sceneIndex > sceneCount || !Krom::LoadScene(sceneIndex).IsValid())
            {
                Krom::Quit();
                return;
            }
            ReportWarmupScene(sceneIndex, sceneCount);
            ensureCamera();
            smallShadows();
            (void)Krom::SpawnShaderWarmupAssets();
        });
        // Background shader compiles may still run when Run returns (Quit or an
        // error): Shutdown waits for them before the engine state goes away.
        // Leaving that to static destruction let a worker hang the process.
        Krom::Shutdown();
        return result;
    }

    const int result = Krom::Run([](float)
    {
        if (Krom::KeyHit(Krom::Key::Escape))
            Krom::Quit();
    });
#ifndef KROM_APP_USE_WEB_PLATFORM
    Krom::Shutdown();
#endif
    return result;
}
