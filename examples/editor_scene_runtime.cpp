#include "platform/AssetMetrics.hpp"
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
#include <psapi.h>
#include <dxgi1_4.h>
#include <fstream>
#ifdef _MSC_VER
#pragma comment(lib,"dxgi.lib")
#pragma comment(lib,"psapi.lib")
#endif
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
    bool assetBenchmark = false;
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
        if (arg == "--asset-benchmark")
        {
            launch.assetBenchmark = true;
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
#ifdef _WIN32
    engine::platform::metrics::enabled = launch.assetBenchmark;
    const auto benchmarkStart = engine::platform::metrics::Clock::now();
#endif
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

    if (launch.assetBenchmark)
    {
        config.visible = false;
        config.audioDevice = false;
        config.windowMode = engine::platform::WindowMode::Windowed;
        config.presentMode = engine::platform::PresentMode::Unlimited;
        config.useSystemResolution = false;
        config.width = 960;
        config.height = 540;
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
        bool sceneError = false;
        const int result = Krom::Run([&sceneError, &frame, &quietFrames, &sceneIndex, sceneCount, smallShadows, ensureCamera](float)
        {
            ++frame;
            quietFrames = Krom::ShaderCompilesPending() ? 0 : quietFrames + 1;
            if (frame < kWarmupFramesPerScene || quietFrames < kWarmupQuietFrames)
                return;
            frame = 0;
            quietFrames = 0;
            if (++sceneIndex > sceneCount || !Krom::LoadScene(sceneIndex).IsValid())
            {
                sceneError = sceneIndex <= sceneCount;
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
        return sceneError ? 2 : result;
    }

#ifdef _WIN32
    if (launch.assetBenchmark)
    {
        namespace m = engine::platform::metrics;
        const int count = Krom::GetSceneCount();
        int index = firstScene;
        int settled = 0;
        bool failed = count < 2;
        uint64_t peakLocal = 0;
        bool haveLocal = false;
        IDXGIFactory1* factory = nullptr;
        std::vector<IDXGIAdapter3*> adapters;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        {
            IDXGIAdapter1* base = nullptr;
            for (UINT n = 0; SUCCEEDED(factory->EnumAdapters1(n,&base)); ++n)
            {
                IDXGIAdapter3* adapter = nullptr;
                if (SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&adapter)))) adapters.push_back(adapter);
                base->Release();
            }
            factory->Release();
        }
        std::vector<double> loads,ready,frames;
        auto previous = benchmarkStart, start = benchmarkStart;
        bool loading = true;
        int ticks = 0;
        const int result = Krom::Run([&](float) {
            if (failed || ++ticks > 36000) { failed = true; Krom::Quit(); return; }
            const auto now = m::Clock::now();
            auto elapsed = [now](auto from) { return std::chrono::duration<double,std::milli>(now-from).count(); };
            // The second tick observes the first frame submitted to the swapchain.
            if (ticks > 1 && loading)
            {
                loads.push_back(elapsed(start));
                loading = false;
                uint64_t local = 0;
                for (auto* adapter : adapters)
                {
                    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                    if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)))
                    {
                        local += info.CurrentUsage;
                        haveLocal = true;
                    }
                }
                peakLocal = std::max(peakLocal,local);
            }
            else if (!loading)
            {
                if (Krom::ShaderCompilesPending())
                {
                    // A late variant invalidates only this scene's samples.
                    frames.resize((loads.size()-1)*120);
                    ready.resize(loads.size()-1);
                    settled = 0;
                }
                else if (++settled == 5) ready.push_back(elapsed(start));
                else if (settled > 5) frames.push_back(elapsed(previous));
            }
            previous = now;
            if (settled < 125) return;
            if (loads.size() == 11) { Krom::Quit(); return; }
            index = index%count+1;
            start = m::Clock::now();
            loading = true;
            settled = 0;
            if (!Krom::LoadScene(index).IsValid()) failed = true;
        });
        Krom::Shutdown();
        for (auto* adapter : adapters) adapter->Release();
        if (failed || result || loads.size()!=11 || frames.size()!=1320) return 3;
        PROCESS_MEMORY_COUNTERS memory{};
        const bool ram = GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof memory) != 0;
        std::ofstream out("asset-measurements.json");
        auto array = [&](const char* name, const std::vector<double>& values) {
            out << '"' << name << "\":[";
            for (size_t i = 0; i < values.size(); ++i) out << (i ? "," : "") << values[i];
            out << "],";
        };
        out << "{\"width\":960,\"height\":540,\"windowed\":true,\"visible\":false,"
               "\"audioDevice\":false,\"presentMode\":\"Unlimited\",";
        array("loadMs",loads);
        array("shaderReadyMs",ready);
        array("frameMs",frames);
        array("readMs",m::reads);
        out << "\"decodeCpuMs\":" << double(m::decodeCpu100ns.load())/10000.0
            << ",\"textureUploadBytes\":" << m::textureUploads.load()
            << ",\"peakTexturePayloadBytes\":" << m::peakTextureBytes
            << ",\"peakWorkingSetBytes\":" << (ram ? std::to_string(memory.PeakWorkingSetSize) : "null")
            << ",\"sampledLocalVideoBytes\":" << (haveLocal ? std::to_string(peakLocal) : "null") << "}\n";
        out.close();
        return out ? 0 : 4;
    }
#endif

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
