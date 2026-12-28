// =============================================================================
// KROM Engine - app/KromEditorAppMcp.cpp
//
// Editor MCP server (doc/MCP.md): phase 1 tools read the running editor, phase 2
// tools change only the view (camera, debug view, live render options) or open
// a project/scene without writing files; phase 3 tools change the scene with
// undo. Every tool runs on the main thread inside the editor loop via
// McpServer::Pump; none of them saves scenes or project files.
// =============================================================================
#include "app/KromEditorApp.hpp"
#include "addons/contact_shadow/ContactShadowPass.hpp"
#include <utility>
#include "addons/shadow/ShadowFeature.hpp"
#include "addons/surface_cache/SurfaceCacheFeature.hpp"
#include "addons/mesh_renderer/MeshSceneCache.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorAssetBrowser.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "app/editor/EnginePaths.hpp"
#include "addons/script/ScriptList.hpp"
#include "addons/editor/EditorScriptAssets.hpp"
#include "addons/editor/EditorComponents.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "imgui.h"
#include "addons/mcp/McpImage.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"
#include "renderer/RenderFrameConstants.hpp"

#include <algorithm>
#include <fstream>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <map>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef CreateWindow
#undef CreateWindow
#endif
#endif

namespace engine::app {

namespace {

using engine::mcp::JsonQuote;
using engine::mcp::McpCall;
using engine::mcp::McpTool;
using engine::mcp::McpToolResult;
using renderer::addons::editor::EditorEntityId;
using renderer::addons::editor::EditorFrameContext;

constexpr const char* kMcpVersion = "1";

std::string Num(double value)
{
    if (!std::isfinite(value)) return "null";
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.6g", value);
    return buf;
}

std::string Vec3Json(const math::Vec3& v)
{
    return "[" + Num(v.x) + "," + Num(v.y) + "," + Num(v.z) + "]";
}

std::string LowerAscii(std::string text)
{
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

std::string EntityName(const ecs::World& world, EntityID entity)
{
    const auto* name = std::as_const(world).Get<NameComponent>(entity);
    return name ? name->name : std::string{};
}

// Names of all components on an entity, from the component meta registry.
std::vector<std::pair<uint32_t, std::string>> EntityComponents(const ecs::World& world, EntityID entity)
{
    std::vector<std::pair<uint32_t, std::string>> result;
    const auto& registry = world.GetComponentMetaRegistry();
    for (uint32_t typeId = 0; typeId < registry.Count(); ++typeId)
    {
        const auto* meta = registry.Get(typeId);
        if (meta && world.Get(entity, typeId) != nullptr)
            result.emplace_back(typeId, meta->name ? meta->name : "");
    }
    return result;
}

const char* LevelName(LogLevel level)
{
    switch (level)
    {
        case LogLevel::Verbose: return "verbose";
        case LogLevel::Info:    return "info";
        case LogLevel::Warning: return "warning";
        case LogLevel::Error:   return "error";
        case LogLevel::Fatal:   return "fatal";
    }
    return "info";
}

McpToolResult JsonResult(std::string json)
{
    return {false, std::move(json), {}};
}

} // namespace

// The device timeline for all running gpu_timeline calls: on while at least one
// runs, off after the last. Finished frames are collected here once and every call
// reads the ones newer than what it has seen, so parallel calls neither take frames
// from each other nor switch the timeline off under each other.
struct McpTimelineHub
{
    static constexpr size_t kMaxFrames = 600u;
    engine::renderer::IDevice* device = nullptr;
    uint32_t users = 0u;                         // editor main thread only
    std::atomic<uint32_t> pendingReleases{0u};   // from calls ended on another thread
    std::deque<engine::renderer::GpuTimelineFrame> frames;

    // Main thread: applies releases of calls that ended elsewhere (an abandoned call's
    // state may be destroyed on the connection thread; switching the timeline off
    // waits for the GPU and must happen here).
    void ProcessPendingReleases()
    {
        for (uint32_t n = pendingReleases.exchange(0u); n > 0u; --n)
            ReleaseUser();
    }

    void Acquire(engine::renderer::IDevice* d)
    {
        if (users++ == 0u)
        {
            device = d;
            frames.clear();
            d->SetGpuTimelineEnabled(true);
        }
    }
    void ReleaseUser()
    {
        if (users == 0u || --users > 0u)
            return;
        if (device)
            device->SetGpuTimelineEnabled(false);
        device = nullptr;
        frames.clear();
    }
    void Pump()
    {
        if (!device)
            return;
        std::vector<engine::renderer::GpuTimelineFrame> fresh;
        device->TakeGpuTimeline(fresh);
        for (auto& f : fresh)
            frames.push_back(std::move(f));
        while (frames.size() > kMaxFrames)
            frames.pop_front();
    }
    // Only one device at a time: a call for another one (renderer recreated) fails.
    [[nodiscard]] bool Accepts(const engine::renderer::IDevice* d) const noexcept { return users == 0u || device == d; }
};

namespace {

struct GpuTimelineState
{
    // Holds one use of the shared timeline and of GPU pass timing while the call
    // runs; both are released when it ends, also when it was abandoned.
    std::shared_ptr<McpTimelineHub> hub;
    std::atomic<uint32_t>* gpuUsers = nullptr;
    // The destructor may run on the connection thread: it only marks the release.
    ~GpuTimelineState() { Release(false); }
    void Release(bool onMainThread)
    {
        if (hub)
        {
            if (onMainThread)
                hub->ReleaseUser();
            else
                hub->pendingReleases.fetch_add(1u);
        }
        hub.reset();
        if (gpuUsers) gpuUsers->fetch_sub(1u);
        gpuUsers = nullptr;
    }

    uint32_t frames = 6u;
    uint32_t warmup = 0u;
    uint64_t lastFrameIndex = 0u;   // newest timeline frame already copied
    bool haveFrame = false;
    std::vector<engine::renderer::GpuTimelineFrame> timeline;
    std::vector<engine::renderer::GpuPassFrameSample> passFrames;
    uint64_t lastPassFrameId = 0u;
};

struct FrameStatsState
{
    // Keeps GPU pass timing on while the measurement runs; released when the
    // call ends, also when it was abandoned (timeout) or the server stopped.
    std::atomic<uint32_t>*   gpuUsers = nullptr;
    ~FrameStatsState() { Release(); }
    void Release()
    {
        if (gpuUsers) gpuUsers->fetch_sub(1u);
        gpuUsers = nullptr;
    }

    uint32_t                 frames = 60u;
    uint32_t                 warmup = 0u;
    std::vector<double>      cpuMs;
    bool                     series = false;   // return the frames one by one
    std::vector<double>      acquireMs;        // per frame: backend acquire / wait for a backbuffer
    std::vector<double>      presentMs;        // per frame: backend present
    std::vector<double>      beginFrameMs;     // per frame: backend begin frame (frame-slot fence wait + acquire)
    std::vector<double>      editorUiMs;       // per frame: editor UI
    std::vector<double>      recordMs;         // per frame: render record
    std::vector<double>      notMeasuredMs;    // per frame: outside all stages (window messages, waiting)
    std::vector<double>      stallMs;          // per frame: CPU blocked on the GPU outside pacing (Vulkan)
    std::vector<double>      stalls;           // per frame: number of such stalls
    std::vector<double>      platformWindowsMs; // per frame: drawing detached editor windows (own swapchains)
    uint32_t                 platformWindows = 0u;
    std::vector<double>      gpuFrameMs;       // per frame: backend GPU frame time (the one frame pacing uses)
    std::vector<double>      gpuSpanMs;        // per frame: first pass begin to last pass end (profiler, unsmoothed)
    std::vector<double>      gpuPassSumMs;     // per frame: sum of the passes (unsmoothed)
    std::vector<double>      refreshes;        // per frame: refreshes the frame pacer chose
    bool                     gpuPasses = false; // also every pass per frame
    std::vector<std::string> gpuPassNames;
    std::map<std::string, std::vector<double>> gpuPassSeries;
    std::map<std::string, double> gpuSum;
    std::vector<std::string> gpuOrder;
    double                   gpuTotalSum = 0.0;
    uint32_t                 gpuSamples = 0u;
    bool                     gpuSupported = false;
    // CPU split and render counters, summed over the measured frames (same
    // order every frame, see CpuSample).
    std::vector<std::pair<const char*, double>> cpuSum;
    std::vector<std::pair<const char*, double>> countSum;
    std::map<std::string, std::pair<double, uint32_t>> slowPassSum; // name -> (ms sum, frames)
    std::map<std::string, double> extractStepSum; // extraction step -> ms sum (main view)
    std::array<uint64_t, 3> meshCachePrev{};      // MeshSceneCache totals at the previous frame
    bool meshCachePrevValid = false;
};

// Sums `sample` into `sum` (both in the same fixed order).
void AddSample(std::vector<std::pair<const char*, double>>& sum, const std::vector<std::pair<const char*, double>>& sample)
{
    if (sum.empty())
    {
        sum = sample;
        return;
    }
    for (size_t i = 0u; i < sum.size() && i < sample.size(); ++i)
        sum[i].second += sample[i].second;
}

std::string AveragesJson(const std::vector<std::pair<const char*, double>>& sum, size_t frames)
{
    std::string json;
    for (const auto& [name, value] : sum)
    {
        if (!json.empty()) json += ',';
        json += JsonQuote(name) + ":" + Num(frames ? value / static_cast<double>(frames) : 0.0);
    }
    return "{" + json + "}";
}

// Editor debug views (DebugFlags), the same as the F-keys in the scene view.
struct DebugViewName { const char* name; uint32_t flags; const char* key; };
constexpr DebugViewName kDebugViews[] = {
    {"none",                0u,                                    "F1"},
    {"depth",               renderer::DBG_VIEW_LINEAR_DEPTH,       "F2"},
    {"gtao",                renderer::DBG_VIEW_GTAO,               "F3"},
    {"contact_shadow",      renderer::DBG_VIEW_CONTACT_SHADOW,     "Shift+F3"},
    {"gtao_off",            renderer::DBG_DISABLE_GTAO,            "F4"},
    {"contact_shadow_off",  renderer::DBG_DISABLE_CONTACT_SHADOW,  "Shift+F4"},
    {"normals",             renderer::DBG_VIEW_NORMALS,            "F5"},
    {"ao",                  renderer::DBG_VIEW_AO,                 "F6"},
    {"roughness",           renderer::DBG_VIEW_ROUGHNESS,          "F7"},
    {"metallic",            renderer::DBG_VIEW_METALLIC,           "F8"},
    {"shadow",              renderer::DBG_VIEW_SHADOW,             "F9"},
    {"shadow_cascades",     renderer::DBG_VIEW_SHADOW_CASCADE,     "Shift+F9"},
    {"nol",                 renderer::DBG_VIEW_NOL,                "F10"},
    {"direct_diffuse",      renderer::DBG_VIEW_DIRECT_DIFF,        "F11"},
    {"direct_specular",     renderer::DBG_VIEW_DIRECT_SPEC,        "Shift+F11"},
    {"ibl_diffuse",         renderer::DBG_VIEW_IBL_DIFF,           ""},
    {"ibl_specular",        renderer::DBG_VIEW_IBL_SPEC,           ""},
    {"fresnel_f0",          renderer::DBG_VIEW_FRESNEL_F0,         ""},
    {"meshlets",            renderer::DBG_VIEW_MESHLETS,           ""},
    {"wireframe",           renderer::DBG_VIEW_WIREFRAME,          ""},
};

std::string DebugViewNameOf(uint32_t flags)
{
    for (const auto& view : kDebugViews)
        if (view.flags == flags) return view.name;
    return "custom";
}

const char* const kTonemapNames[] = {"reinhard", "aces", "agx", "pbrNeutral", "none"};
const char* const kPostAANames[]  = {"off", "fxaa", "smaa", "taa"};
const char* const kFilterNames[]  = {"none", "pcf3x3", "pcf5x5", "poisson", "pcss", "pcf7x7"};

template <size_t N>
int IndexOfName(const char* const (&names)[N], const std::string& value)
{
    for (size_t i = 0u; i < N; ++i)
        if (value == names[i]) return static_cast<int>(i);
    return -1;
}

// giEnabled: the script block has no GI field (script ABI), the caller adds it.
// The live contact shadow trace mode ("screen" without the add-on).
std::string ContactShadowModeJson(
    const std::shared_ptr<engine::renderer::addons::contact_shadow::ContactShadowGpuResources>& res)
{
    namespace cs = engine::renderer::addons::contact_shadow;
    const char* name = cs::ContactShadowModeName(res ? res->settings.mode : cs::ContactShadowMode::ScreenSpace);
    return JsonQuote(name ? name : "unknown");
}

std::string RenderSettingsJson(const engine::script::RenderSettings& r, bool giEnabled)
{
    const auto b = [](bool v) { return std::string(v ? "true" : "false"); };
    const auto pick = [](const char* const* names, size_t count, size_t index) {
        return JsonQuote(index < count ? names[index] : "unknown");
    };
    std::string json = "{";
    json += "\"tonemap\":" + pick(kTonemapNames, 5u, static_cast<size_t>(r.tonemap));
    json += ",\"msaaSamples\":" + std::to_string(r.msaaSamples);
    json += ",\"postAA\":" + pick(kPostAANames, 4u, static_cast<size_t>(r.postAA));
    json += ",\"gtao\":" + b(r.gtaoEnabled);
    json += ",\"ssr\":" + b(r.ssrEnabled);
    json += ",\"contactShadows\":" + b(r.contactShadowsEnabled);
    json += ",\"gi\":" + b(giEnabled);
    json += ",\"sunShadowResolution\":" + std::to_string(r.sunShadowResolution);
    json += ",\"localShadowResolution\":" + std::to_string(r.localShadowResolution);
    json += ",\"shadowFilter\":" + pick(kFilterNames, 6u, r.shadowFilter);
    json += ",\"specularOcclusion\":" + b(r.specularOcclusion);
    json += ",\"heightCorrelatedVisibility\":" + b(r.heightCorrelatedVisibility);
    json += ",\"perLightDiffuseFresnel\":" + b(r.perLightDiffuseFresnel);
    json += ",\"multiScatterCompensation\":" + b(r.multiScatterCompensation);
    json += ",\"specularAntiAliasing\":" + b(r.specularAntiAliasing);
    json += ",\"burleyDiffuse\":" + b(r.burleyDiffuse);
    json += ",\"exposureEv\":" + Num(r.exposureEv);
    json += ",\"autoExposure\":" + b(r.autoExposure);
    const char* const levels[] = {"low", "medium", "high", "custom"};
    engine::RenderQualityOptions options = engine::script::QualityOptionsOf(r);
    options.giEnabled = giEnabled;
    json += ",\"qualityLevel\":" + pick(levels, 4u, static_cast<size_t>(engine::DetectRenderQualityLevel(options)));
    return json + "}";
}

std::string CameraJson(const renderer::addons::editor::EditorCameraState& cam)
{
    return "{\"position\":" + Vec3Json(cam.position) + ",\"pitchDeg\":" + Num(cam.pitchDeg) +
           ",\"yawDeg\":" + Num(cam.yawDeg) + ",\"fovDeg\":" + Num(cam.fovDeg) +
           ",\"nearPlane\":" + Num(cam.nearPlane) + ",\"farPlane\":" + Num(cam.farPlane) +
           ",\"moveSpeed\":" + Num(cam.moveSpeed) + "}";
}

// Calls that change the view finish after this many frames, so a following
// screenshot or frame_stats already sees the change.
constexpr uint32_t kSettleFrames = 2u;

struct ScreenshotState
{
    struct Image
    {
        std::vector<uint8_t> rgba;
        uint32_t width = 0u, height = 0u;
        double ms = 0.0;
    };
    std::string view;
    uint32_t frames = 1u;
    uint32_t columns = 1u;
    double intervalMs = 100.0;
    uint32_t settleFrames = 0u;
    // Camera motion per image (scene view): applied after each image, so
    // consecutive frames see a camera moving at a constant rate.
    bool cameraMoves = false;
    engine::math::Vec3 cameraStep{};
    float yawStepDeg = 0.0f;
    float pitchStepDeg = 0.0f;
    engine::math::Vec3 cameraStartPosition{};
    float cameraStartYaw = 0.0f;
    float cameraStartPitch = 0.0f;
    // The same for an object, without an undo step.
    EntityID entity = NULL_ENTITY;
    engine::math::Vec3 entityStep{};
    engine::math::Vec3 entityStart{};
    std::chrono::steady_clock::time_point start;
    std::vector<Image> images;
    std::vector<std::pair<uint32_t, uint32_t>> tileSizes;
};

} // namespace

// The editor window's client area with all panels (ImGui included). Windows
// renders the window itself (PrintWindow), so other windows covering it do not
// show up.
bool KromEditorApp::CaptureEditorWindow(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height,
                                        std::string& error) const
{
#ifdef _WIN32
    auto* window = m_renderLoop.GetWindow();
    const platform::NativeWindowHandle handle = window ? window->GetNativeWindowHandle() : platform::NativeWindowHandle{};
    HWND hwnd = static_cast<HWND>(handle.native);
    if (!hwnd || !IsWindow(hwnd))
    {
        error = "the editor window has no native handle";
        return false;
    }
    if (IsIconic(hwnd))
    {
        error = "the editor window is minimized";
        return false;
    }
    RECT client{};
    GetClientRect(hwnd, &client);
    const int w = client.right - client.left;
    const int h = client.bottom - client.top;
    if (w <= 0 || h <= 0)
    {
        error = "the editor window has no visible area";
        return false;
    }
    HDC windowDc = GetDC(hwnd);
    HDC memory = CreateCompatibleDC(windowDc);
    HBITMAP bitmap = CreateCompatibleBitmap(windowDc, w, h);
    HGDIOBJ old = SelectObject(memory, bitmap);
    // PW_CLIENTONLY | PW_RENDERFULLCONTENT (also GPU-presented content).
    const BOOL copied = PrintWindow(hwnd, memory, 0x1u | 0x2u);
    SelectObject(memory, old);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;   // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    rgba.assign(size_t(w) * h * 4u, 0u);
    const int lines = copied ? GetDIBits(memory, bitmap, 0, static_cast<UINT>(h), rgba.data(), &info, DIB_RGB_COLORS) : 0;
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(hwnd, windowDc);
    if (lines != h)
    {
        error = "reading the editor window failed";
        return false;
    }
    for (size_t i = 0; i < rgba.size(); i += 4u)
    {
        std::swap(rgba[i], rgba[i + 2u]);   // BGRA -> RGBA
        rgba[i + 3u] = 255u;
    }
    width = static_cast<uint32_t>(w);
    height = static_cast<uint32_t>(h);
    return true;
#else
    (void)rgba; (void)width; (void)height;
    error = "the window view is only available on Windows";
    return false;
#endif
}

void KromEditorApp::UpdateMcpServer(bool sceneLoading)
{
    const auto& preferences = renderer::addons::editor::GetEditorPreferences();
    const bool wanted = preferences.mcpServer && m_editorFrameCtx != nullptr;
    const uint16_t port = static_cast<uint16_t>(preferences.mcpPort);

    if (m_mcpServer && (!wanted || port != m_mcpPort))
    {
        // The OpenAI backend calls the server in process; end it first.
        m_assistantProcess.reset();
        m_mcpServer->Stop();
        m_mcpServer.reset();
    }
    if (!wanted)
    {
        m_mcpStartFailed = false;
        return;
    }
    if (!m_mcpServer && !(m_mcpStartFailed && port == m_mcpPort))
    {
        auto server = std::make_unique<engine::mcp::McpServer>("krom-editor", kMcpVersion);
        RegisterMcpTools(*server);
        RegisterMcpAnimationTools(*server);
        RegisterMcpUiTools(*server);
        RegisterMcpParticleTools(*server);
        // frame_stats may need many frames in a slow Debug editor.
        server->SetCallTimeoutMs(180000u);
        std::string error;
        m_mcpPort = port;
        if (server->Start(port, error))
        {
            m_mcpServer = std::move(server);
            m_mcpStartFailed = false;
        }
        else
        {
            m_mcpStartFailed = true;
            Debug::LogWarning("KromEditorAppMcp.cpp: MCP server not started: %s", error.c_str());
        }
    }
    ++m_mcpFrameIndex;
    // Scene loads swap the world; calls wait (up to their timeout) until it is done.
    if (m_mcpServer && !sceneLoading)
        m_mcpServer->Pump();
}

void KromEditorApp::ProcessMcpTimelineReleases()
{
    if (m_mcpTimelineHub)
        m_mcpTimelineHub->ProcessPendingReleases();
}

void KromEditorApp::RegisterMcpTools(engine::mcp::McpServer& server)
{
    server.AddTool({"fps_overlay",
        "Read or change the FPS overlay and optional culling and meshlet counters. x and y range from 0 (left/top) to 1 (right/bottom).",
        R"j({"type":"object","properties":{"visible":{"type":"boolean"},"candidates":{"type":"boolean"},"meshlets":{"type":"boolean"},"x":{"type":"number","minimum":0,"maximum":1},"y":{"type":"number","minimum":0,"maximum":1}}})j",
        [this](McpCall& call) {
            auto& state = m_editorState;
            state.showOcclusionStats = call.ArgBool("candidates", state.showOcclusionStats);
            state.showMeshletStats = call.ArgBool("meshlets", state.showMeshletStats);
            state.showPerfOverlay = call.ArgBool("visible", state.showPerfOverlay ||
                call.ArgBool("candidates", false) || call.ArgBool("meshlets", false));
            state.perfOverlayX = static_cast<float>(std::clamp(call.ArgNumber("x", state.perfOverlayX), 0.0, 1.0));
            state.perfOverlayY = static_cast<float>(std::clamp(call.ArgNumber("y", state.perfOverlayY), 0.0, 1.0));
            call.Finish(JsonResult(std::string("{\"visible\":") + (state.showPerfOverlay ? "true" : "false") +
                ",\"candidates\":" + (state.showOcclusionStats ? "true" : "false") +
                ",\"meshlets\":" + (state.showMeshletStats ? "true" : "false") +
                ",\"x\":" + std::to_string(state.perfOverlayX) + ",\"y\":" + std::to_string(state.perfOverlayY) + "}"));
            return true;
        }});

    if (!m_config.visible)
        server.AddTool({"editor_close_hidden",
            "Close this hidden editor after stopping Play. Refuses unsaved scene changes or an active build.",
            R"j({"type":"object","properties":{}})j",
            [this](McpCall& call) {
                if (m_playActive || m_runtimeBuildJob || m_sceneLoadJob || IsEditorSceneModified() ||
                    !m_editorFrameCtx->requestClose)
                {
                    call.Fail("Editor is busy or has unsaved changes.");
                    return true;
                }
                call.Finish(JsonResult("{\"closing\":true}"));
                m_editorFrameCtx->requestClose();
                return true;
            }});

    // ------------------------------------------------------------------ status
    server.AddTool({"editor_status",
        "Project, open scene, render backend, play state, scene view size, debug view flags and "
        "the editor frame number, and the state of the last export started with project_export. "
        "Call this first to see whether a project is loaded.",
        R"j({"type":"object","properties":{}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            size_t entities = 0u;
            ctx.world.ForEachAlive([&](EntityID id) {
                if (!renderer::addons::editor::IsEditorRuntimeEntity(ctx, id)) ++entities;
            });
            // The editor picks the backend at runtime (project setting); ask the device.
            const auto* device = m_renderLoop.GetRenderSystem().GetDevice();
            const std::string backend = device ? LowerAscii(device->GetBackendName()) : std::string("none");
#ifdef NDEBUG
            const char* build = "release";
#else
            const char* build = "debug";
#endif
            std::string json = "{";
            json += "\"project\":" + JsonQuote(PathToUtf8(m_projectRoot));
            json += ",\"projectLoaded\":" + std::string(m_projectRoot.empty() ? "false" : "true");
            json += ",\"scene\":" + JsonQuote(m_currentSceneName);
            json += ",\"backend\":" + JsonQuote(backend);
            json += ",\"build\":" + JsonQuote(build);
            json += ",\"playing\":" + std::string(m_playActive ? "true" : "false");
            json += ",\"paused\":" + std::string(m_playPaused ? "true" : "false");
            const auto& schedule = m_editorState.viewSchedule;
            using renderer::addons::editor::ViewActivity;
            json += ",\"onDemand\":" + std::string(schedule.enabled ? "true" : "false");
            json += ",\"viewActivity\":" + JsonQuote(schedule.activity == ViewActivity::Idle ? "Idle" :
                schedule.activity == ViewActivity::Interactive ? "Interactive" : "Realtime");
            json += ",\"reuseSceneTarget\":" + std::string(schedule.reused ? "true" : "false");
            json += ",\"realtimeReason\":" + JsonQuote(schedule.reason);
            json += ",\"sceneEntities\":" + std::to_string(entities);
            json += ",\"sceneView\":{\"width\":" + std::to_string(m_sceneView.width) +
                    ",\"height\":" + std::to_string(m_sceneView.height) + "}";
            json += ",\"gameView\":{\"width\":" + std::to_string(m_gameView.width) +
                    ",\"height\":" + std::to_string(m_gameView.height) + "}";
            json += ",\"debugViewFlags\":" + std::to_string(m_editorState.editorDebugFlags);
            json += ",\"frame\":" + std::to_string(m_mcpFrameIndex);
            std::string scenes;
            if (!m_projectRoot.empty())
                for (const std::string& scene : ListEditorScenes())
                    scenes += (scenes.empty() ? "" : ",") + JsonQuote(scene);
            json += ",\"scenes\":[" + scenes + "]";
            json += ",\"sceneModified\":" + std::string(!m_projectRoot.empty() && IsEditorSceneModified() ? "true" : "false");
            if (m_mcpExport.running || m_mcpExport.finished)
                json += ",\"export\":{\"running\":" + std::string(m_mcpExport.running ? "true" : "false") +
                        ",\"ok\":" + (m_mcpExport.ok ? "true" : "false") +
                        ",\"folder\":" + JsonQuote(m_mcpExport.folder) + ",\"message\":" +
                        JsonQuote(m_editorFrameCtx ? m_editorFrameCtx->lastFileMessage : std::string{}) + "}";
            json += "}";
            call.Finish(JsonResult(std::move(json)));
            return true;
        }});

    // ------------------------------------------------------------ project_open
    // Opening only reads files. A project is only opened while none is open:
    // switching projects would save the open scene, and saving is the user's.
    server.AddTool({"project_open",
        "Opens a KROM project while the editor has none open (e.g. right after starting it). "
        "Without 'path' it opens the project the editor had open last. Finishes when the project "
        "and its start scene are loaded. Refused while another project is open: the user switches "
        "projects in the editor. Writes no project or scene file.",
        R"j({"type":"object","properties":{)j"
        R"j("path":{"type":"string","description":"Project folder or its krom-project.json; default the last project"}}})j",
        [this](McpCall& call) {
            if (!call.state)
            {
                if (m_playActive)
                {
                    call.Fail("Play is running; stop it first (play_stop)");
                    return true;
                }
                std::string path = call.ArgString("path", "");
                if (path.empty())
                    path = renderer::addons::editor::GetEditorPreferences().lastProject;
                if (path.empty())
                {
                    call.Fail("no path given and no last project known");
                    return true;
                }
                std::filesystem::path file = PathFromUtf8(path);
                std::error_code ec;
                if (std::filesystem::is_directory(file, ec))
                    file /= "krom-project.json";
                if (!std::filesystem::is_regular_file(file, ec))
                {
                    call.Fail("no krom-project.json at " + PathToUtf8(file));
                    return true;
                }
                if (!m_projectRoot.empty())
                {
                    if (std::filesystem::equivalent(file.parent_path(), m_projectRoot, ec))
                    {
                        call.Finish(JsonResult("{\"project\":" + JsonQuote(PathToUtf8(m_projectRoot)) +
                                               ",\"scene\":" + JsonQuote(m_currentSceneName) +
                                               ",\"alreadyOpen\":true}"));
                        return true;
                    }
                    call.Fail("another project is open (" + PathToUtf8(m_projectRoot) +
                              "); the user switches projects in the editor");
                    return true;
                }
                if (m_sceneLoadJob || !m_editorState.pendingStartProjectFile.empty())
                {
                    call.Fail("the editor is already loading a project");
                    return true;
                }
                // Same path as the launcher: the editor loop loads it.
                m_editorState.pendingStartProjectFile = PathToUtf8(file);
                call.state = std::make_shared<std::string>(PathToUtf8(file));
                return false;
            }
            if (m_sceneLoadJob || !m_editorState.pendingStartProjectFile.empty())
                return false;
            if (m_projectRoot.empty())
            {
                const std::string message = m_editorFrameCtx ? m_editorFrameCtx->lastFileMessage : std::string{};
                call.Fail("project not loaded" + (message.empty() ? std::string{} : ": " + message));
                return true;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult("{\"project\":" + JsonQuote(PathToUtf8(m_projectRoot)) +
                                   ",\"scene\":" + JsonQuote(m_currentSceneName) + "}"));
            return true;
        }});

    // -------------------------------------------------------------- scene_open
    // The editor saves the open scene when it switches; here it switches only
    // when there is nothing unsaved, and then without writing the file.
    server.AddTool({"scene_open",
        "Opens another scene of the project (names: editor_status 'scenes'). Only when the open "
        "scene has no unsaved changes; it is then left without saving (camera moves are not "
        "changes). With unsaved changes the call is refused: the user saves or discards them. "
        "Finishes when the scene is loaded.",
        R"j({"type":"object","properties":{)j"
        R"j("name":{"type":"string","description":"Scene name as in editor_status 'scenes'"}},"required":["name"]})j",
        [this](McpCall& call) {
            if (!call.state)
            {
                if (m_projectRoot.empty() || !m_editorFrameCtx)
                {
                    call.Fail("no project open (project_open)");
                    return true;
                }
                if (m_playActive)
                {
                    call.Fail("Play is running; stop it first (play_stop)");
                    return true;
                }
                std::string wanted = call.ArgString("name", "");
                for (const char* ext : {".json", ".kscene"})
                {
                    const std::string e = ext;
                    const std::string lower = LowerAscii(wanted);
                    if (lower.size() > e.size() && lower.compare(lower.size() - e.size(), e.size(), e) == 0)
                        wanted.resize(wanted.size() - e.size());
                }
                const std::vector<std::string> scenes = ListEditorScenes();
                std::string match;
                for (const std::string& scene : scenes)
                    if (scene == wanted) match = scene;
                if (match.empty())
                    for (const std::string& scene : scenes)
                        if (LowerAscii(scene) == LowerAscii(wanted)) match = scene;
                if (match.empty())
                {
                    std::string list;
                    for (const std::string& scene : scenes)
                        list += (list.empty() ? "" : ", ") + scene;
                    call.Fail("no scene '" + wanted + "'; scenes: " + list);
                    return true;
                }
                if (match == m_currentSceneName)
                {
                    call.Finish(JsonResult("{\"scene\":" + JsonQuote(match) + ",\"alreadyOpen\":true}"));
                    return true;
                }
                if (renderer::addons::editor::IsInPrefabMode(m_editorFrameCtx->state))
                {
                    call.Fail("a prefab is open; the user leaves the prefab mode first");
                    return true;
                }
                if (IsEditorSceneModified())
                {
                    call.Fail("scene '" + m_currentSceneName +
                              "' has unsaved changes; the user saves or discards them first");
                    return true;
                }
                // Nothing to save: leave the scene without writing it.
                m_editorFrameCtx->discardSceneChangesOnce = true;
                if (!m_editorFrameCtx->switchEditorScene || !m_editorFrameCtx->switchEditorScene(match, false))
                {
                    m_editorFrameCtx->discardSceneChangesOnce = false;
                    call.Fail("the editor is busy loading a scene");
                    return true;
                }
                call.state = std::make_shared<std::string>(match);
                return false;
            }
            const std::string& wantedScene = *static_cast<std::string*>(call.state.get());
            if (!m_pendingSceneSwitch.empty() || m_sceneLoadJob)
                return false;
            if (m_currentSceneName != wantedScene)
            {
                call.Fail("scene '" + wantedScene + "' was not loaded (see log_tail)");
                return true;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult("{\"scene\":" + JsonQuote(m_currentSceneName) + "}"));
            return true;
        }});

    // -------------------------------------------------------------- scene_tree
    server.AddTool({"scene_tree",
        "Entities of the open scene in hierarchy order (depth first), with stable editor id, "
        "name, parent id, depth and component type names. Editor helper entities (gizmos, "
        "previews) are left out. Optional case-insensitive name filter.",
        R"j({"type":"object","properties":{)j"
        R"j("filter":{"type":"string","description":"Only entities whose name contains this text"},)j"
        R"j("limit":{"type":"integer","description":"Maximum number of entities (default 300)"}}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            const std::string filter = LowerAscii(call.ArgString("filter"));
            const size_t limit = static_cast<size_t>(std::clamp(call.ArgNumber("limit", 300.0), 1.0, 5000.0));

            std::unordered_map<uint64_t, std::vector<EntityID>> children; // key: parent EntityID value
            std::vector<EntityID> roots;
            ctx.world.ForEachAlive([&](EntityID id) {
                if (renderer::addons::editor::IsEditorRuntimeEntity(ctx, id)) return;
                const EntityID parent = renderer::addons::editor::GetEntityParent(ctx, id);
                if (parent.IsValid() && ctx.world.IsAlive(parent))
                    children[parent.value].push_back(id);
                else
                    roots.push_back(id);
            });
            const auto order = [&](EntityID id) {
                const auto* h = std::as_const(ctx.world).Get<renderer::addons::editor::EditorHierarchyComponent>(id);
                return h ? h->order : UINT32_MAX;
            };
            const auto sortByOrder = [&](std::vector<EntityID>& list) {
                std::stable_sort(list.begin(), list.end(), [&](EntityID a, EntityID b) { return order(a) < order(b); });
            };
            sortByOrder(roots);
            for (auto& [parent, list] : children) sortByOrder(list);

            std::string items;
            size_t count = 0u, matched = 0u;
            std::vector<std::pair<EntityID, uint32_t>> stack;
            for (auto it = roots.rbegin(); it != roots.rend(); ++it) stack.emplace_back(*it, 0u);
            while (!stack.empty())
            {
                const auto [id, depth] = stack.back();
                stack.pop_back();
                if (const auto found = children.find(id.value); found != children.end())
                    for (auto it = found->second.rbegin(); it != found->second.rend(); ++it)
                        stack.emplace_back(*it, depth + 1u);
                const std::string name = EntityName(ctx.world, id);
                if (!filter.empty() && LowerAscii(name).find(filter) == std::string::npos)
                    continue;
                ++matched;
                if (count >= limit)
                    continue;
                ++count;
                const EntityID parent = renderer::addons::editor::GetEntityParent(ctx, id);
                std::string components;
                for (const auto& [typeId, typeName] : EntityComponents(ctx.world, id))
                {
                    if (typeName.rfind("Editor", 0) == 0) continue; // editor bookkeeping
                    if (!components.empty()) components += ',';
                    components += JsonQuote(typeName);
                }
                if (!items.empty()) items += ",\n";
                items += "{\"id\":" + std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, id)) +
                         ",\"name\":" + JsonQuote(name) +
                         ",\"parent\":" + (parent.IsValid() ? std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, parent)) : std::string("null")) +
                         ",\"depth\":" + std::to_string(depth) +
                         ",\"components\":[" + components + "]}";
            }
            call.Finish(JsonResult("{\"count\":" + std::to_string(count) + ",\"matched\":" + std::to_string(matched) +
                                   ",\"truncated\":" + (matched > count ? "true" : "false") +
                                   ",\"entities\":[\n" + items + "\n]}"));
            return true;
        }});

    // -------------------------------------------------------------- entity_get
    server.AddTool({"entity_get",
        "All components of one entity as JSON, in the same format the editor writes into scene "
        "files. Pass the id from scene_tree, or a name (first exact match, then case-insensitive).",
        R"j({"type":"object","properties":{)j"
        R"j("id":{"type":"integer","description":"Stable editor id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"}}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            EntityID entity = NULL_ENTITY;
            const double idArg = call.ArgNumber("id", -1.0);
            if (idArg >= 0.0)
                entity = renderer::addons::editor::ResolveEditorEntity(ctx, static_cast<EditorEntityId>(idArg));
            else if (const std::string name = call.ArgString("name"); !name.empty())
            {
                EntityID loose = NULL_ENTITY;
                const std::string lower = LowerAscii(name);
                ctx.world.ForEachAlive([&](EntityID id) {
                    if (entity.IsValid() || renderer::addons::editor::IsEditorRuntimeEntity(ctx, id)) return;
                    const std::string entityName = EntityName(ctx.world, id);
                    if (entityName == name) entity = id;
                    else if (!loose.IsValid() && LowerAscii(entityName) == lower) loose = id;
                });
                if (!entity.IsValid()) entity = loose;
            }
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const auto serializer = renderer::addons::editor::MakeEditorSceneSerializer(ctx);
            std::string components, unserialized, children;
            for (const auto& [typeId, typeName] : EntityComponents(ctx.world, entity))
            {
                const std::string data = serializer.SerializeComponent(entity, typeId);
                if (data.empty())
                {
                    if (!unserialized.empty()) unserialized += ',';
                    unserialized += JsonQuote(typeName);
                    continue;
                }
                std::string error;
                const auto parsed = serialization::JsonParser::Parse(data, error);
                if (!components.empty()) components += ",\n";
                components += JsonQuote(typeName) + ":" + (error.empty() ? engine::mcp::JsonDump(parsed) : JsonQuote(data));
            }
            ctx.world.ForEachAlive([&](EntityID id) {
                if (renderer::addons::editor::IsEditorRuntimeEntity(ctx, id)) return;
                if (renderer::addons::editor::GetEntityParent(ctx, id) != entity) return;
                if (!children.empty()) children += ',';
                children += std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, id));
            });
            const EntityID parent = renderer::addons::editor::GetEntityParent(ctx, entity);
            std::string json = "{\"id\":" + std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, entity));
            json += ",\"name\":" + JsonQuote(EntityName(ctx.world, entity));
            json += ",\"parent\":" + (parent.IsValid() ? std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, parent)) : std::string("null"));
            json += ",\"children\":[" + children + "]";
            if (const auto* world = std::as_const(ctx.world).Get<WorldTransformComponent>(entity))
                json += ",\"worldPosition\":" + Vec3Json(world->position);
            json += ",\"components\":{\n" + components + "\n}";
            json += ",\"componentsWithoutSerializer\":[" + unserialized + "]}";
            call.Finish(JsonResult(std::move(json)));
            return true;
        }});

    // ----------------------------------------------------------- selection_get
    server.AddTool({"selection_get",
        "The entities currently selected in the editor (primary first), with id and name.",
        R"j({"type":"object","properties":{}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            std::vector<EntityID> selection;
            if (ctx.state.selectedEntity.IsValid() && ctx.world.IsAlive(ctx.state.selectedEntity))
                selection.push_back(ctx.state.selectedEntity);
            for (const EntityID id : ctx.state.multiSelection)
                if (ctx.world.IsAlive(id) && std::find(selection.begin(), selection.end(), id) == selection.end())
                    selection.push_back(id);
            std::string items;
            for (const EntityID id : selection)
            {
                if (!items.empty()) items += ',';
                items += "{\"id\":" + std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, id)) +
                         ",\"name\":" + JsonQuote(EntityName(ctx.world, id)) + "}";
            }
            call.Finish(JsonResult("{\"selected\":[" + items + "]}"));
            return true;
        }});

    // -------------------------------------------------------------- camera_get
    server.AddTool({"camera_get",
        "The editor camera of the scene view: position, pitch/yaw in degrees, field of view, "
        "near/far planes and fly speed. Same values the scene file stores as editorCamera.",
        R"j({"type":"object","properties":{}})j",
        [this](McpCall& call) {
            call.Finish(JsonResult(CameraJson(m_editorState.editorCamera)));
            return true;
        }});

    // -------------------------------------------------------------- screenshot
    server.AddTool({"screenshot",
        "PNG of an editor view: the scene view (editor camera, as last rendered), the game view, the "
        "animation window's preview (clip or controller preview) or the whole editor window with all "
        "panels (inspector cards, graphs, timeline). With frames > 1 the view is taken that many times, intervalMs "
        "apart, and the images come as one grid (row by row, oldest first) to see motion; the "
        "result lists the time of each image. maxWidth is the width of the whole image.",
        R"j({"type":"object","properties":{)j"
        R"j("view":{"type":"string","enum":["scene","game","animation","window"],"description":"Default scene"},)j"
        R"j("maxWidth":{"type":"integer","description":"Default 1280, 64 to 4096"},)j"
        R"j("frames":{"type":"integer","description":"Images to take, default 1, 1 to 32"},)j"
        R"j("intervalMs":{"type":"integer","description":"Time between images, default 100, 16 to 2000"},)j"
        R"j("columns":{"type":"integer","description":"Images per row of the grid, default up to 8"},)j"
        R"j("cameraStep":{"type":"object","description":"Scene view with frames > 1: moves the editor camera after each image by position [dx,dy,dz], yawDeg and pitchDeg (constant motion between consecutive frames; use intervalMs 16 so every rendered frame is an image). The camera returns to its start afterwards",)j"
        R"j("properties":{"position":{"type":"array","items":{"type":"number"}},"yawDeg":{"type":"number"},"pitchDeg":{"type":"number"}}},)j"
        R"j("entityStep":{"type":"object","description":"With frames > 1: moves the object id after each image by position [dx,dy,dz] in its parent's space. It returns to its start afterwards. Needs 'Allow Scene Changes', not in play mode",)j"
        R"j("properties":{"id":{"type":"integer"},"position":{"type":"array","items":{"type":"number"}}}}}})j",
        [this](McpCall& call) {
            const auto placeEntity = [this](const ScreenshotState& s, float steps) {
                auto* transform = s.entity.IsValid() && m_editorFrameCtx && m_editorFrameCtx->world.IsAlive(s.entity)
                                ? m_editorFrameCtx->world.Get<TransformComponent>(s.entity) : nullptr;
                if (!transform)
                    return;
                transform->localPosition = s.entityStart + s.entityStep * steps;
                transform->dirty = true;
            };
            if (!call.state)
            {
                auto state = std::make_shared<ScreenshotState>();
                state->view = call.ArgString("view", "scene");
                if (state->view != "scene" && state->view != "game" && state->view != "animation" && state->view != "window")
                {
                    call.Fail("unknown view '" + state->view + "' (scene, game, animation, window)");
                    return true;
                }
                state->frames = static_cast<uint32_t>(std::clamp(call.ArgNumber("frames", 1.0), 1.0, 32.0));
                state->intervalMs = std::clamp(call.ArgNumber("intervalMs", 100.0), 16.0, 2000.0);
                state->columns = static_cast<uint32_t>(std::clamp(call.ArgNumber("columns", std::min(8.0, double(state->frames))),
                                                                  1.0, double(state->frames)));
                state->start = std::chrono::steady_clock::now();
                if (const auto* move = call.Args().Get("cameraStep"); move && move->IsObject())
                {
                    const auto number = [&](const char* key) {
                        const auto* value = move->Get(key);
                        const double v = value && value->IsNumber() ? value->numVal : 0.0;
                        return std::isfinite(v) ? static_cast<float>(v) : 0.0f;
                    };
                    if (const auto* position = move->Get("position"); position && position->IsArray() &&
                        position->arrayVal.size() == 3u)
                        state->cameraStep = position->AsVec3();
                    state->yawStepDeg = number("yawDeg");
                    state->pitchStepDeg = number("pitchDeg");
                    const auto& cam = m_editorState.editorCamera;
                    state->cameraMoves = state->view == "scene" && state->frames > 1u;
                    state->cameraStartPosition = cam.position;
                    state->cameraStartYaw = cam.yawDeg;
                    state->cameraStartPitch = cam.pitchDeg;
                }
                if (const auto* move = call.Args().Get("entityStep"); move && move->IsObject() && state->frames > 1u)
                {
                    const auto* id = move->Get("id");
                    const auto* position = move->Get("position");
                    if (!renderer::addons::editor::GetEditorPreferences().mcpAllowSceneEdits || m_playActive)
                    {
                        call.Fail("entityStep needs 'Allow Scene Changes' and does not work in play mode");
                        return true;
                    }
                    if (id && id->IsNumber() && m_editorFrameCtx)
                        state->entity = renderer::addons::editor::ResolveEditorEntity(*m_editorFrameCtx,
                                                                                      static_cast<EditorEntityId>(id->numVal));
                    const auto* transform = state->entity.IsValid()
                                          ? m_editorFrameCtx->world.Get<TransformComponent>(state->entity) : nullptr;
                    if (!transform || !position || !position->IsArray() || position->arrayVal.size() != 3u)
                    {
                        call.Fail("entityStep needs the id of an object and position [dx,dy,dz]");
                        return true;
                    }
                    state->entityStep = position->AsVec3();
                    state->entityStart = transform->localPosition;
                }
                call.state = state;
                // A docked animation window behind another tab draws no preview:
                // bring it to the front and give it a few frames.
                if (state->view == "animation" && m_editorState.animationWindowOpen && !m_editorState.animationPreviewActive)
                {
                    ImGui::SetWindowFocus(renderer::addons::editor::TranslateLabel("animation.title", "Animation##editor").c_str());
                    state->settleFrames = 4u;
                }
            }
            auto& state = *static_cast<ScreenshotState*>(call.state.get());
            if (state.settleFrames > 0u)
            {
                --state.settleFrames;
                state.start = std::chrono::steady_clock::now();
                return false;
            }
            const double elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - state.start).count();
            if (elapsedMs + 1.0 < state.intervalMs * static_cast<double>(state.images.size()))
                return false;   // wait for the next image

            ScreenshotState::Image image;
            image.ms = elapsedMs;
            std::string error;
            if (state.view == "window")
            {
                if (!CaptureEditorWindow(image.rgba, image.width, image.height, error))
                {
                    call.Fail(error);
                    return true;
                }
            }
            else
            {
                RenderTargetHandle rt;
                if (state.view == "game")
                    rt = m_gameView.width && m_gameView.height ? m_gameView.rt : RenderTargetHandle::Invalid();
                else if (state.view == "scene")
                    rt = m_sceneView.width && m_sceneView.height ? m_sceneView.rt : RenderTargetHandle::Invalid();
                else
                    rt = m_editorState.animationWindowOpen && m_editorState.animationPreviewActive
                       ? m_animationPreviewRT : RenderTargetHandle::Invalid();
                auto* device = m_renderLoop.GetRenderSystem().GetDevice();
                if (!device || !rt.IsValid())
                {
                    call.Fail(state.view == "animation" ? std::string("the animation window shows no preview (open it with an animated object, "
                                                                        "or start one with controller_preview)")
                                                        : "the " + state.view + " view is not visible in the editor");
                    return true;
                }
                if (!device->ReadTexturePixels(device->GetRenderTargetColorTexture(rt), image.rgba, image.width, image.height) ||
                    image.rgba.size() != size_t(image.width) * image.height * 4u)
                {
                    placeEntity(state, 0.0f);
                    call.Fail("reading the view back from the GPU failed");
                    return true;
                }
            }
            state.images.push_back(std::move(image));
            auto& cam = m_editorState.editorCamera;
            if (state.images.size() < state.frames)
            {
                placeEntity(state, static_cast<float>(state.images.size()));
                if (state.cameraMoves)
                {
                    const float n = static_cast<float>(state.images.size());
                    cam.position = state.cameraStartPosition + state.cameraStep * n;
                    cam.yawDeg = state.cameraStartYaw + state.yawStepDeg * n;
                    cam.pitchDeg = std::clamp(state.cameraStartPitch + state.pitchStepDeg * n, -89.9f, 89.9f);
                }
                return false;
            }
            placeEntity(state, 0.0f);
            if (state.cameraMoves)
            {
                cam.position = state.cameraStartPosition;
                cam.yawDeg = state.cameraStartYaw;
                cam.pitchDeg = state.cameraStartPitch;
            }

            // One image or a grid of all of them, scaled to maxWidth in total.
            const uint32_t maxWidth = static_cast<uint32_t>(std::clamp(call.ArgNumber("maxWidth", 1280.0), 64.0, 4096.0));
            const uint32_t columns = state.columns;
            const uint32_t rows = (static_cast<uint32_t>(state.images.size()) + columns - 1u) / columns;
            const uint32_t tileMax = std::max(16u, maxWidth / columns);
            std::vector<std::vector<uint8_t>> tiles;
            uint32_t tileW = 0u, tileH = 0u;
            for (const auto& img : state.images)
            {
                std::vector<uint8_t> scaled;
                uint32_t w = 0u, h = 0u;
                engine::mcp::DownscaleRgba(img.rgba, img.width, img.height, tileMax, scaled, w, h);
                tileW = std::max(tileW, w);
                tileH = std::max(tileH, h);
                tiles.push_back(std::move(scaled));
                state.tileSizes.emplace_back(w, h);
            }
            const uint32_t gap = columns > 1u || rows > 1u ? 2u : 0u;
            const uint32_t outWidth = columns * tileW + (columns - 1u) * gap;
            const uint32_t outHeight = rows * tileH + (rows - 1u) * gap;
            std::vector<uint8_t> sheet(size_t(outWidth) * outHeight * 4u, 0u);
            for (size_t i = 0; i < tiles.size(); ++i)
            {
                const uint32_t ox = static_cast<uint32_t>(i % columns) * (tileW + gap);
                const uint32_t oy = static_cast<uint32_t>(i / columns) * (tileH + gap);
                const auto [w, h] = state.tileSizes[i];
                for (uint32_t y = 0; y < h; ++y)
                    std::copy_n(&tiles[i][size_t(y) * w * 4u], size_t(w) * 4u, &sheet[(size_t(oy + y) * outWidth + ox) * 4u]);
            }
            std::string times;
            for (const auto& img : state.images)
            {
                if (!times.empty()) times += ',';
                times += Num(std::round(img.ms));
            }
            const auto png = engine::mcp::EncodePngRgb(sheet, outWidth, outHeight);
            McpToolResult result;
            result.text = "{\"view\":" + JsonQuote(state.view) + ",\"width\":" + std::to_string(outWidth) +
                          ",\"height\":" + std::to_string(outHeight) + ",\"sourceWidth\":" + std::to_string(state.images.front().width) +
                          ",\"sourceHeight\":" + std::to_string(state.images.front().height) +
                          ",\"frames\":" + std::to_string(state.images.size()) + ",\"columns\":" + std::to_string(columns) +
                          ",\"timesMs\":[" + times + "],\"frame\":" + std::to_string(m_mcpFrameIndex) + "}";
            result.imagePngBase64 = engine::mcp::Base64Encode(png);
            call.Finish(std::move(result));
            return true;
        }});

    // ---------------------------------------------------------------- log_tail
    server.AddTool({"log_tail",
        "The latest lines of the editor console (up to 512 are kept), oldest first.",
        R"j({"type":"object","properties":{)j"
        R"j("lines":{"type":"integer","description":"Default 50"},)j"
        R"j("level":{"type":"string","enum":["info","warning","error"],"description":"Minimum level, default info"},)j"
        R"j("contains":{"type":"string","description":"Case-insensitive text filter"}}})j",
        [this](McpCall& call) {
            const size_t lines = static_cast<size_t>(std::clamp(call.ArgNumber("lines", 50.0), 1.0, 512.0));
            const std::string levelArg = call.ArgString("level", "info");
            const LogLevel minLevel = levelArg == "error" ? LogLevel::Error
                                    : levelArg == "warning" ? LogLevel::Warning : LogLevel::Info;
            const std::string contains = LowerAscii(call.ArgString("contains"));
            std::vector<const renderer::addons::editor::EditorState::LogEntry*> picked;
            const auto& logs = m_editorState.consoleLogs;
            for (auto it = logs.rbegin(); it != logs.rend() && picked.size() < lines; ++it)
            {
                if (it->level < minLevel) continue;
                if (!contains.empty() && LowerAscii(it->message).find(contains) == std::string::npos) continue;
                picked.push_back(&*it);
            }
            std::string items;
            for (auto it = picked.rbegin(); it != picked.rend(); ++it)
            {
                if (!items.empty()) items += ",\n";
                items += "{\"level\":" + JsonQuote(LevelName((*it)->level)) + ",\"message\":" + JsonQuote((*it)->message) + "}";
            }
            call.Finish(JsonResult("{\"lines\":[\n" + items + "\n]}"));
            return true;
        }});

    // ------------------------------------------------------------ gpu_timeline
    server.AddTool({"gpu_timeline",
        "Frame timeline for frame pacing (Vulkan, needs VK_EXT_calibrated_timestamps): for the given "
        "number of consecutive frames the CPU marks (beginFrame, slotWaited, presentWaitBegin/End, "
        "pacingSleepEnd, acquired, imageFenceWaited, recordWaitBegin/End, uploadSlotSubmit, immediateSubmit, "
        "presentCall/Return), every command buffer (queue, recorded, submitted, GPU begin/end) and every "
        "render-graph pass on the GPU, all in ms on one clock (0 = first frame's beginFrame). 'gaps' lists "
        "where no command buffer ran on the GPU for longer than 0.5 ms, with the CPU marks inside the gap. "
        "Turning it on waits for the GPU once.",
        R"j({"type":"object","properties":{"frames":{"type":"integer","description":"Consecutive frames (2..30, default 6)"}}})j",
        [this](McpCall& call) {
            namespace R = engine::renderer;
            if (!call.state)
            {
                R::IDevice* device = m_renderLoop.GetRenderSystem().GetDevice();
                if (!device || !device->SupportsGpuTimeline())
                {
                    call.Fail("no frame timeline on this backend/driver (Vulkan with VK_EXT_calibrated_timestamps)");
                    return true;
                }
                if (!m_mcpTimelineHub)
                    m_mcpTimelineHub = std::make_shared<McpTimelineHub>();
                m_mcpTimelineHub->ProcessPendingReleases();
                if (!m_mcpTimelineHub->Accepts(device))
                {
                    call.Fail("another gpu_timeline call still runs on a previous device");
                    return true;
                }
                auto state = std::make_shared<GpuTimelineState>();
                state->frames = static_cast<uint32_t>(std::clamp(call.ArgNumber("frames", 6.0), 2.0, 30.0));
                const bool alreadyOn = m_renderLoop.GetRenderSystem().GetGpuPassTimings().enabled;
                state->warmup = alreadyOn ? 4u : 40u;
                m_mcpTimelineHub->Acquire(device);
                state->hub = m_mcpTimelineHub;
                // Frames already collected for another call are older than this one.
                if (!m_mcpTimelineHub->frames.empty())
                {
                    state->lastFrameIndex = m_mcpTimelineHub->frames.back().frameIndex;
                    state->haveFrame = true;
                }
                m_mcpGpuTimingUsers.fetch_add(1u);
                state->gpuUsers = &m_mcpGpuTimingUsers;
                call.state = state;
                return false;
            }
            auto& state = *static_cast<GpuTimelineState*>(call.state.get());
            if (!state.hub)
                return true;
            state.hub->ProcessPendingReleases();
            state.hub->Pump();
            std::vector<R::GpuTimelineFrame> fresh;
            for (const R::GpuTimelineFrame& f : state.hub->frames)
            {
                if (state.haveFrame && f.frameIndex <= state.lastFrameIndex)
                    continue;
                fresh.push_back(f);
                state.lastFrameIndex = f.frameIndex;
                state.haveFrame = true;
            }
            const R::GpuPassTimingReport report = m_renderLoop.GetRenderSystem().GetGpuPassTimings();
            if (state.warmup > 0u)
            {
                --state.warmup;
                return false;
            }
            for (auto& f : fresh)
                state.timeline.push_back(std::move(f));
            if (report.lastFrame.frameId != state.lastPassFrameId && report.lastFrame.originCpuMs >= 0.0)
            {
                state.lastPassFrameId = report.lastFrame.frameId;
                state.passFrames.push_back(report.lastFrame);
            }
            // Pass results come a frame or two after the timeline: collect a few more.
            if (state.timeline.size() < state.frames + 3u)
                return false;
            state.Release(true);

            // The newest complete run of 'frames' frames, leaving the last ones for the passes.
            const size_t first = state.timeline.size() - state.frames - 3u;
            const std::vector<R::GpuTimelineFrame> frames(state.timeline.begin() + static_cast<std::ptrdiff_t>(first),
                                                          state.timeline.begin() + static_cast<std::ptrdiff_t>(first + state.frames));
            double t0 = -1.0;
            for (const auto& e : frames.front().events)
                if (std::string_view(e.name) == "beginFrame") { t0 = e.cpuMs; break; }
            if (t0 < 0.0 && !frames.front().events.empty())
                t0 = frames.front().events.front().cpuMs;
            double tEnd = t0;
            for (const auto& f : frames)
            {
                for (const auto& e : f.events) tEnd = std::max(tEnd, e.cpuMs);
                for (const auto& sp : f.spans) if (sp.gpuValid) tEnd = std::max(tEnd, sp.gpuEndMs);
            }
            char buf[256];
            const auto num = [&](double v) {
                std::snprintf(buf, sizeof(buf), "%.3f", v - t0);
                return std::string(buf);
            };
            static const char* kQueues[] = { "graphics", "compute", "transfer" };
            std::string json = "{\"frames\":[";
            struct Busy { double b, e; };
            std::vector<Busy> busy;
            std::vector<R::GpuTimelineEvent> allEvents;
            for (size_t fi = 0u; fi < frames.size(); ++fi)
            {
                const auto& f = frames[fi];
                if (fi) json += ",";
                json += "{\"frame\":" + std::to_string(f.frameIndex) + ",\"events\":[";
                for (size_t i = 0u; i < f.events.size(); ++i)
                {
                    if (i) json += ",";
                    json += "[" + JsonQuote(f.events[i].name) + "," + num(f.events[i].cpuMs) + "]";
                    allEvents.push_back(f.events[i]);
                }
                json += "],\"commandBuffers\":[";
                for (size_t i = 0u; i < f.spans.size(); ++i)
                {
                    const auto& sp = f.spans[i];
                    if (i) json += ",";
                    json += std::string("{\"queue\":\"") + kQueues[sp.queue < 3u ? sp.queue : 0u] + "\",\"recorded\":" + num(sp.cpuRecordMs) +
                            ",\"submitted\":" + (sp.cpuSubmitMs >= 0.0 ? num(sp.cpuSubmitMs) : std::string("null"));
                    if (sp.gpuValid)
                    {
                        json += ",\"gpuBegin\":" + num(sp.gpuBeginMs) + ",\"gpuEnd\":" + num(sp.gpuEndMs);
                        busy.push_back({ sp.gpuBeginMs, sp.gpuEndMs });
                    }
                    json += "}";
                }
                json += "]}";
            }
            // Passes of exactly these frames, matched by frame id (not by time: a time
            // window also catches the end of the frame before). [name, begin, end, frame]
            json += "],\"passes\":[";
            bool firstPass = true;
            double deviationMs = 0.0;
            for (const auto& f : frames)
                deviationMs = std::max(deviationMs, f.calibrationDeviationMs);
            for (const auto& pf : state.passFrames)
            {
                const bool inRun = std::any_of(frames.begin(), frames.end(),
                                               [&](const R::GpuTimelineFrame& f) { return f.frameIndex == pf.frameId; });
                if (!inRun)
                    continue;
                for (const auto& iv : pf.intervals)
                {
                    if (iv.name.find('.') != std::string::npos)
                        continue;
                    if (!firstPass) json += ",";
                    firstPass = false;
                    json += "[" + JsonQuote(iv.name) + "," + num(pf.originCpuMs + iv.beginMs) + "," +
                            num(pf.originCpuMs + iv.endMs) + "," + std::to_string(pf.frameId) + "]";
                }
            }
            // Gaps: no command buffer on any queue between them (begin TOP_OF_PIPE can sit
            // before a semaphore wait, so a long first pass inside a span can hide one too).
            std::sort(busy.begin(), busy.end(), [](const Busy& x, const Busy& y) { return x.b < y.b; });
            json += "],\"gaps\":[";
            bool firstGap = true;
            double busyMs = 0.0, cursor = -1.0, covered = 0.0;
            for (const Busy& bz : busy)
            {
                if (cursor >= 0.0 && bz.b > cursor + 0.5)
                {
                    if (!firstGap) json += ",";
                    firstGap = false;
                    json += "{\"from\":" + num(cursor) + ",\"to\":" + num(bz.b) + ",\"marks\":[";
                    bool firstMark = true;
                    for (const auto& e : allEvents)
                        if (e.cpuMs >= cursor - 1.0 && e.cpuMs <= bz.b + 1.0)
                        {
                            if (!firstMark) json += ",";
                            firstMark = false;
                            json += "[" + JsonQuote(e.name) + "," + num(e.cpuMs) + "]";
                        }
                    json += "]}";
                }
                if (bz.e > cursor)
                {
                    covered += bz.e - std::max(bz.b, cursor < 0.0 ? bz.b : cursor);
                    cursor = bz.e;
                }
            }
            busyMs = covered;
            const double rangeMs = busy.empty() ? 0.0 : cursor - busy.front().b;
            json += "],\"gpuBusyMs\":" + std::to_string(busyMs) + ",\"gpuRangeMs\":" + std::to_string(rangeMs) +
                    ",\"calibrationDeviationMs\":" + std::to_string(deviationMs) + "}";
            call.Finish(JsonResult(std::move(json)));
            return true;
        }});

    // ------------------------------------------------------------- frame_stats
    server.AddTool({"frame_stats",
        "Measures the next N editor frames: CPU frame time (avg/min/max/p95), the CPU split into "
        "stages (scene update, assets, views, gizmos, particles, editor UI, render prepare/record/"
        "submit/present, notMeasured = waiting, e.g. VSync or GPU; entries with a dot are parts of "
        "a stage), the passes that took longest to record, average render counters (proxies, "
        "draws, shadow views and casters, material binds) and GPU time per render pass. GPU pass "
        "timing is switched on for the measurement if needed; the first frames after that are "
        "skipped. GPU values are the profiler's smoothed values (0.5 s). Entries with partOf are "
        "steps inside that pass (e.g. SurfaceCacheApply.Trace), already contained in its time and "
        "not in totalMs.",
        R"j({"type":"object","properties":{)j"
        R"j("frames":{"type":"integer","description":"Frames to measure, default 60, 5 to 1200"},)j"
        R"j("series":{"type":"boolean","description":"Also return every measured frame (ms): frame time, acquire (waiting for a backbuffer), present, beginFrame (frame-slot fence wait + acquire), editor UI, render record, notMeasured, the GPU frame time frame pacing uses (gpuFrameMs), the unsmoothed GPU span and pass sum of the newest finished frame (gpuSpanMs, gpuPassSumMs) and the refreshes the frame pacer chose, to see the frame pacing"},)j"
        R"j("gpuPasses":{"type":"boolean","description":"With series: also every pass per frame, unsmoothed (gpuPassMs: name -> ms per frame)"}}})j",
        [this](McpCall& call) {
            if (!call.state)
            {
                auto state = std::make_shared<FrameStatsState>();
                state->frames = static_cast<uint32_t>(std::clamp(call.ArgNumber("frames", 60.0), 5.0, 1200.0));
                state->series = call.ArgBool("series", false);
                state->gpuPasses = state->series && call.ArgBool("gpuPasses", false);
                const bool alreadyOn = m_renderLoop.GetRenderSystem().GetGpuPassTimings().enabled;
                state->warmup = alreadyOn ? 1u : 40u;
                m_mcpGpuTimingUsers.fetch_add(1u);
                state->gpuUsers = &m_mcpGpuTimingUsers;
                call.state = state;
                return false;
            }
            auto& state = *static_cast<FrameStatsState*>(call.state.get());
            if (state.warmup > 0u)
            {
                --state.warmup;
                return false;
            }
            const double frameMs = m_editorFrameCtx->deltaSeconds * 1000.0;
            state.cpuMs.push_back(frameMs);
            {
                // The previous frame, split like the editor profiler: app stages,
                // then the render tick (editor UI, prepare, record, submit, present).
                const auto& app = m_editorFrameCtx->appCpuTimings;
                const renderer::RenderStats& rs = m_renderLoop.GetRenderSystem().GetStats();
                const double ui = m_editorFrameCtx->editorUiMs;
                const double renderOther = std::max(0.0, app[5] - ui - rs.prepareFrameMs - rs.executeRecordMs -
                                                         rs.executeSubmitMs - rs.executePresentMs);
                const double measured = app[0] + app[1] + app[2] + app[3] + app[4] + app[5];
                state.acquireMs.push_back(rs.backendAcquireMs);
                state.presentMs.push_back(rs.executePresentMs);
                state.beginFrameMs.push_back(rs.backendBeginFrameMs);
                state.editorUiMs.push_back(ui);
                state.recordMs.push_back(rs.executeRecordMs);
                state.notMeasuredMs.push_back(std::max(0.0, frameMs - measured));
                state.stallMs.push_back(rs.backendCpuStallMs);
                state.stalls.push_back(rs.backendCpuStalls);
                state.platformWindowsMs.push_back(m_platformWindowsMs);
                state.platformWindows = std::max(state.platformWindows, m_platformWindowCount);
                AddSample(state.cpuSum, {
                    {"sceneUpdate", app[0]}, {"assets", app[1]}, {"views", app[2]}, {"gizmos", app[3]},
                    {"particles", app[4]}, {"editorUi", ui}, {"renderPrepare", rs.prepareFrameMs},
                    {"renderRecord", rs.executeRecordMs}, {"renderSubmit", rs.executeSubmitMs},
                    {"renderPresent", rs.executePresentMs}, {"renderOther", renderOther},
                    {"notMeasured", std::max(0.0, frameMs - measured)},
                    // Parts of the stages above (not added to the sum).
                    {"prepare.collectShaders", rs.collectShadersMs}, {"prepare.collectMaterials", rs.collectMaterialsMs},
                    {"buildGraph", rs.buildGraphMs}, {"uploads", rs.collectUploadsMs + rs.commitUploadsMs},
                    {"parallelSection", rs.parallelSectionMs},
                    {"opaque.setup", rs.opaqueCpu.setupMs}, {"opaque.materials", rs.opaqueCpu.materialMs},
                    {"opaque.draws", rs.opaqueCpu.drawMs},
                    {"extract", rs.extractMs}, {"buildQueues", rs.buildQueuesMs}, {"extract.allViews", rs.extractAllViewsMs},
                    {"backend.beginFrame", rs.backendBeginFrameMs}, {"backend.acquire", rs.backendAcquireMs},
                });
                // Static mesh cache of the edited world: chunks built again or
                // with transforms copied in the last update.
                const engine::mesh_renderer::MeshSceneCache* meshCache =
                    m_world ? engine::mesh_renderer::MeshSceneCache::Find(*m_world) : nullptr;
                uint64_t rebuiltChunks = 0u, refreshedChunks = 0u, fullRebuilds = 0u;
                if (meshCache)
                {
                    const auto& cs = meshCache->Stats();
                    if (state.meshCachePrevValid)
                    {
                        rebuiltChunks = cs.chunksRebuilt - state.meshCachePrev[0];
                        refreshedChunks = cs.chunksRefreshed - state.meshCachePrev[1];
                        fullRebuilds = cs.fullRebuilds - state.meshCachePrev[2];
                    }
                    state.meshCachePrev = {cs.chunksRebuilt, cs.chunksRefreshed, cs.fullRebuilds};
                    state.meshCachePrevValid = true;
                }
                AddSample(state.countSum, {
                    {"proxies", rs.totalProxyCount}, {"visibleProxies", rs.visibleProxyCount}, {"extractViews", rs.extractViews},
                    {"lodFullTriangles", static_cast<double>(rs.lodFullTriangles)},
                    {"lodTriangles", static_cast<double>(rs.lodTriangles)},
                    {"lodReduced", rs.lodReduced}, {"lodInstanced", rs.lodInstanced},
                    {"opaqueDraws", rs.opaqueDraws}, {"transparentDraws", rs.transparentDraws},
                    {"shadowDraws", rs.shadowDraws}, {"shadowViews", rs.shadowPass.views},
                    {"shadowCasterDrawn", rs.shadowPass.drawn}, {"shadowCasterCulled", rs.shadowPass.culled},
                    {"shadowViewsCached", rs.shadowPass.cachedViews},
                    {"shadowStaticRebuilds", rs.shadowPass.staticRebuilds},
                    {"shadowStaticScrolls", rs.shadowPass.staticScrolls},
                    {"shadowStaticDrawn", rs.shadowPass.staticDrawn},
                    {"instancedDraws", rs.instancedDraws}, {"instancedObjects", rs.instancedObjects},
                    {"materialBinds", rs.opaqueCpu.materialBinds}, {"graphPasses", rs.graphPassCount},
                    {"uploadedKB", static_cast<double>(rs.uploadedBytes) / 1024.0},
                    {"meshCacheChunks", meshCache ? meshCache->Stats().chunks : 0.0},
                    {"meshCacheRebuiltChunks", static_cast<double>(rebuiltChunks)},
                    {"meshCacheRefreshedChunks", static_cast<double>(refreshedChunks)},
                    {"meshCacheFullRebuilds", static_cast<double>(fullRebuilds)},
                });
                for (const auto& step : rs.extractSteps)
                {
                    if (step.name.front() == 0) continue;
                    state.extractStepSum[step.name.data()] += step.cpuMs;
                }
                for (const auto& pass : rs.slowestPasses)
                {
                    if (pass.name.front() == 0) continue;
                    auto& entry = state.slowPassSum[pass.name.data()];
                    entry.first += pass.cpuMs;
                    ++entry.second;
                }
            }
            const auto report = m_renderLoop.GetRenderSystem().GetGpuPassTimings();
            state.gpuSupported = report.supported;
            {
                double passSum = 0.0;
                for (const auto& [name, ms] : report.lastFrame.passes)
                {
                    if (name.find('.') == std::string::npos)
                        passSum += ms;
                    if (!state.gpuPasses)
                        continue;
                    auto& values = state.gpuPassSeries[name];
                    if (values.empty())
                        state.gpuPassNames.push_back(name);
                    values.resize(state.cpuMs.size() - 1u, 0.0);
                    values.push_back(ms);
                }
                state.gpuSpanMs.push_back(report.lastFrame.spanMs);
                state.gpuPassSumMs.push_back(passSum);
                state.gpuFrameMs.push_back(m_renderLoop.GetRenderSystem().GetStats().backendGpuFrameMs);
                const auto* swapchain = m_renderLoop.GetRenderSystem().GetSwapchain();
                state.refreshes.push_back(swapchain ? static_cast<double>(swapchain->GetRuntimeDesc().refreshesPerFrame) : 0.0);
            }
            if (report.enabled && !report.passes.empty())
            {
                ++state.gpuSamples;
                state.gpuTotalSum += report.totalMs;
                for (const auto& pass : report.passes)
                {
                    if (!state.gpuSum.contains(pass.name)) state.gpuOrder.push_back(pass.name);
                    state.gpuSum[pass.name] += pass.ms;
                }
            }
            if (state.cpuMs.size() < state.frames)
                return false;

            state.Release();
            std::vector<double> sorted = state.cpuMs;
            std::sort(sorted.begin(), sorted.end());
            double sum = 0.0;
            for (const double ms : sorted) sum += ms;
            const double p95 = sorted[std::min(sorted.size() - 1u, static_cast<size_t>(std::ceil(sorted.size() * 0.95)) - 1u)];
            std::vector<std::pair<std::string, double>> passes;
            for (const auto& name : state.gpuOrder)
                passes.emplace_back(name, state.gpuSamples ? state.gpuSum[name] / state.gpuSamples : 0.0);
            std::string passJson;
            for (const auto& [name, ms] : passes)
            {
                if (!passJson.empty()) passJson += ",\n";
                // "<pass>.<part>": a step inside the pass above it, already in its time.
                const size_t dot = name.find('.');
                passJson += "{\"name\":" + JsonQuote(name) + ",\"ms\":" + Num(ms) +
                            (dot == std::string::npos ? std::string() : ",\"partOf\":" + JsonQuote(name.substr(0, dot))) + "}";
            }
            std::string json = "{\"frames\":" + std::to_string(sorted.size());
            std::string extractJson = "{";
            for (const auto& [stepName, stepSum] : state.extractStepSum)
            {
                if (extractJson.size() > 1u) extractJson += ",";
                extractJson += JsonQuote(stepName) + ":" + Num(stepSum / sorted.size());
            }
            extractJson += "}";
            std::vector<std::pair<std::string, std::pair<double, uint32_t>>> slow(state.slowPassSum.begin(), state.slowPassSum.end());
            std::sort(slow.begin(), slow.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
            std::string slowJson;
            for (const auto& [name, entry] : slow)
            {
                if (!slowJson.empty()) slowJson += ',';
                slowJson += "{\"name\":" + JsonQuote(name) + ",\"ms\":" + Num(entry.first / entry.second) +
                            ",\"framesInTop3\":" + std::to_string(entry.second) + "}";
            }
            json += ",\"cpu\":{\"avgMs\":" + Num(sum / sorted.size()) + ",\"minMs\":" + Num(sorted.front()) +
                    ",\"maxMs\":" + Num(sorted.back()) + ",\"p95Ms\":" + Num(p95) +
                    ",\"stagesMs\":" + AveragesJson(state.cpuSum, sorted.size()) +
                    ",\"extractStepsMs\":" + extractJson +
                    ",\"slowestRecordPasses\":[" + slowJson + "]}";
            json += ",\"counts\":" + AveragesJson(state.countSum, sorted.size());
            json += ",\"gpu\":{\"supported\":" + std::string(state.gpuSupported ? "true" : "false") +
                    ",\"samples\":" + std::to_string(state.gpuSamples) +
                    ",\"totalMs\":" + Num(state.gpuSamples ? state.gpuTotalSum / state.gpuSamples : 0.0) +
                    ",\"passes\":[\n" + passJson + "\n]}";
            if (auto* swapchain = m_renderLoop.GetRenderSystem().GetSwapchain())
            {
                const auto runtime = swapchain->GetRuntimeDesc();
                const auto status = swapchain->QueryFrameStatus();
                static constexpr const char* kModeNames[] = {"vsync", "smooth_vsync", "unlimited"};
                const int mode = static_cast<int>(m_renderLoop.GetRenderSystem().GetPresentMode());
                json += ",\"swapchain\":{\"mode\":" +
                        JsonQuote(mode >= 0 && mode < engine::platform::kPresentModeCount ? kModeNames[mode] : "") +
                        ",\"presentMode\":" + JsonQuote(runtime.presentMode ? runtime.presentMode : "") +
                        ",\"images\":" + std::to_string(status.bufferCount) +
                        ",\"refreshesPerFrame\":" + std::to_string(runtime.refreshesPerFrame) + "}";
            }
            {
                // The transient render targets the pool holds (one per frame in flight
                // at most): per size and format their count and memory.
                const auto groups = m_renderLoop.GetRenderSystem().GetGpuRuntime().DescribeTransientPool();
                uint64_t total = 0u;
                uint32_t count = 0u;
                std::string list;
                for (const auto& g : groups)
                {
                    total += g.bytes;
                    count += g.count;
                    if (!list.empty()) list += ',';
                    list += "{\"name\":" + JsonQuote(g.name) + ",\"size\":[" + std::to_string(g.width) + "," +
                            std::to_string(g.height) + "],\"colorFormat\":" + std::to_string(static_cast<uint32_t>(g.colorFormat)) +
                            ",\"depthFormat\":" + std::to_string(static_cast<uint32_t>(g.depthFormat)) +
                            ",\"samples\":" + std::to_string(g.samples) + ",\"count\":" + std::to_string(g.count) +
                            ",\"mb\":" + Num(static_cast<double>(g.bytes) / 1048576.0) + "}";
                }
                json += ",\"transientTargets\":{\"count\":" + std::to_string(count) +
                        ",\"mb\":" + Num(static_cast<double>(total) / 1048576.0) + ",\"groups\":[" + list + "]}";
            }
            // Until then materials draw with fallback variants: do not measure yet.
            json += ",\"shadersCompiling\":" +
                    std::string(m_renderLoop.GetRenderSystem().GetShaderRuntime().HasPendingShaderCompiles() ||
                                engine::addons::shadow::GetShadowMaskStats().compiling ? "true" : "false");
            {
                // What the shadow mask did in the last scene view.
                const auto mask = engine::addons::shadow::GetShadowMaskStats();
                json += ",\"shadowMask\":{\"active\":" + std::string(mask.active ? "true" : "false") +
                        ",\"partial\":" + (mask.partial ? "true" : "false") +
                        ",\"rayOnly\":" + (mask.rayOnly ? "true" : "false") +
                        ",\"denoised\":" + (mask.denoised ? "true" : "false") +
                        ",\"lights\":" + std::to_string(mask.lights) +
                        ",\"rayLights\":" + std::to_string(mask.rayLights) +
                        ",\"unmasked\":" + std::to_string(mask.unmasked) + "}";
            }
            if (m_sceneBvhResources)
            {
                // Alpha-tested materials in the scene BVH (rays see their holes).
                const auto alpha = m_sceneBvhResources->AlphaStats();
                json += ",\"rayAlpha\":{\"materials\":" + std::to_string(alpha.materials) +
                        ",\"layers\":" + std::to_string(alpha.layers) +
                        ",\"capacity\":" + std::to_string(alpha.capacity) +
                        ",\"unsupported\":" + std::to_string(alpha.unsupported) +
                        ",\"animated\":" + std::to_string(alpha.animated) +
                        ",\"baked\":" + std::to_string(alpha.baked) +
                        ",\"baking\":" + std::to_string(alpha.baking) + "}";
                // Skinned meshes in the scene BVH (pass SceneBvhSkin).
                const auto skinned = m_sceneBvhResources->GetSkinnedStats();
                json += ",\"raySkinned\":{\"instances\":" + std::to_string(skinned.instances) +
                        ",\"triangles\":" + std::to_string(skinned.triangles) +
                        ",\"bones\":" + std::to_string(skinned.bones) +
                        ",\"runs\":" + std::to_string(skinned.runs) + "}";
            }
            if (state.series)
            {
                // Measured order (not sorted), rounded to 0.01 ms.
                const auto list = [](const std::vector<double>& values) {
                    std::string out;
                    for (const double v : values)
                    {
                        if (!out.empty()) out += ',';
                        char buffer[32];
                        std::snprintf(buffer, sizeof(buffer), "%.2f", v);
                        out += buffer;
                    }
                    return "[" + out + "]";
                };
                json += ",\"series\":{\"frameMs\":" + list(state.cpuMs) + ",\"acquireMs\":" + list(state.acquireMs) +
                        ",\"presentMs\":" + list(state.presentMs) + ",\"beginFrameMs\":" + list(state.beginFrameMs) +
                        ",\"editorUiMs\":" + list(state.editorUiMs) + ",\"recordMs\":" + list(state.recordMs) +
                        ",\"notMeasuredMs\":" + list(state.notMeasuredMs) + ",\"stallMs\":" + list(state.stallMs) +
                        ",\"stalls\":" + list(state.stalls) + ",\"platformWindowsMs\":" + list(state.platformWindowsMs) +
                        ",\"platformWindows\":" + std::to_string(state.platformWindows) +
                        ",\"gpuFrameMs\":" + list(state.gpuFrameMs) + ",\"gpuSpanMs\":" + list(state.gpuSpanMs) +
                        ",\"gpuPassSumMs\":" + list(state.gpuPassSumMs) + ",\"refreshes\":" + list(state.refreshes);
                if (state.gpuPasses)
                {
                    std::string passes;
                    for (const std::string& name : state.gpuPassNames)
                    {
                        auto values = state.gpuPassSeries[name];
                        values.resize(state.cpuMs.size(), 0.0);
                        if (!passes.empty()) passes += ',';
                        passes += JsonQuote(name) + ":" + list(values);
                    }
                    json += ",\"gpuPassMs\":{" + passes + "}";
                }
                json += "}";
            }
            json += ",\"playing\":" + std::string(m_playActive ? "true" : "false") + "}";
            call.Finish(JsonResult(std::move(json)));
            return true;
        }});

    // ===================================================================
    // Phase 2: change only what the editor shows. Nothing is saved, nothing
    // goes into the undo history.
    // ===================================================================

    // -------------------------------------------------------------- camera_set
    server.AddTool({"camera_set",
        "Moves the editor camera of the scene view. Every argument is optional; missing values "
        "stay. lookAt turns the camera towards a world point (overrides pitchDeg/yawDeg). Returns "
        "the camera before and after, so it can be put back. Finishes after the view was rendered "
        "with the new camera, so a following screenshot shows it. Not saved by itself, but the "
        "scene file stores the editor camera when the scene is saved.",
        R"j({"type":"object","properties":{)j"
        R"j("position":{"type":"array","items":{"type":"number"},"description":"[x,y,z] world position"},)j"
        R"j("lookAt":{"type":"array","items":{"type":"number"},"description":"[x,y,z] world point to look at"},)j"
        R"j("pitchDeg":{"type":"number"},"yawDeg":{"type":"number"},"fovDeg":{"type":"number"},)j"
        R"j("nearPlane":{"type":"number"},"farPlane":{"type":"number"},"moveSpeed":{"type":"number"}}})j",
        [this](McpCall& call) {
            if (!call.state)
            {
                const auto vec3Arg = [&](const char* key, math::Vec3& out) {
                    const auto* value = call.Args().Get(key);
                    if (!value || !value->IsArray() || value->arrayVal.size() != 3u) return false;
                    out = value->AsVec3();
                    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
                };
                auto cam = m_editorState.editorCamera;
                auto previous = std::make_shared<std::string>(CameraJson(cam));
                math::Vec3 position{};
                if (vec3Arg("position", position)) cam.position = position;
                const auto setFloat = [&](const char* key, float& out, float lo, float hi) {
                    const double value = call.ArgNumber(key, std::nan(""));
                    if (std::isfinite(value)) out = std::clamp(static_cast<float>(value), lo, hi);
                };
                setFloat("pitchDeg", cam.pitchDeg, -89.9f, 89.9f);
                setFloat("yawDeg", cam.yawDeg, -100000.f, 100000.f);
                setFloat("fovDeg", cam.fovDeg, 1.f, 170.f);
                setFloat("nearPlane", cam.nearPlane, 0.001f, 100.f);
                setFloat("farPlane", cam.farPlane, cam.nearPlane + 0.1f, 1000000.f);
                setFloat("moveSpeed", cam.moveSpeed, 0.01f, 10000.f);
                math::Vec3 target{};
                if (vec3Arg("lookAt", target))
                {
                    const math::Vec3 d = target - cam.position;
                    const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
                    if (len < 1e-4f)
                    {
                        call.Fail("lookAt is the camera position");
                        return true;
                    }
                    const math::Vec3 dir = d * (1.f / len);
                    // The editor's forward is FromEulerDeg(pitch, yaw, 0) * (0,0,-1). Pick
                    // the sign convention that reproduces dir instead of assuming one.
                    const float pitch = std::asin(std::clamp(dir.y, -1.f, 1.f)) * 57.2957795f;
                    const float yaw = std::atan2(dir.x, dir.z) * 57.2957795f;
                    float bestDot = -2.f;
                    for (const float p : {pitch, -pitch})
                        for (const float y : {yaw, -yaw, yaw + 180.f, 180.f - yaw})
                        {
                            const math::Vec3 f = math::Quat::FromEulerDeg(p, y, 0.f).Rotate({0.f, 0.f, -1.f});
                            const float dot = f.x * dir.x + f.y * dir.y + f.z * dir.z;
                            if (dot > bestDot)
                            {
                                bestDot = dot;
                                cam.pitchDeg = std::clamp(p, -89.9f, 89.9f);
                                cam.yawDeg = y;
                            }
                        }
                }
                if (!renderer::addons::editor::EditorActions(*m_editorFrameCtx).Navigate(cam))
                {
                    call.Fail("camera_set needs a perspective view and valid clipping planes");
                    return true;
                }
                call.state = previous;
                return false;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult("{\"before\":" + *static_cast<std::string*>(call.state.get()) +
                                   ",\"after\":" + CameraJson(m_editorState.editorCamera) + "}"));
            return true;
        }});

    // -------------------------------------------------------------- debug_view
    server.AddTool({"debug_view",
        "Shows or sets the debug view of the editor views (the same views as the F-keys in the "
        "scene view; e.g. shadow_cascades colours the sun cascades and shows the shadow-map "
        "texels). Without 'view' it only reports the current one and the list. Not saved.",
        R"j({"type":"object","properties":{)j"
        R"j("view":{"type":"string","enum":["none","depth","gtao","contact_shadow","gtao_off","contact_shadow_off",)j"
        R"j("normals","ao","roughness","metallic","shadow","shadow_cascades","nol","direct_diffuse",)j"
        R"j("direct_specular","ibl_diffuse","ibl_specular","fresnel_f0","meshlets","wireframe"]}}})j",
        [this](McpCall& call) {
            const auto result = [this]() {
                std::string list;
                for (const auto& view : kDebugViews)
                {
                    if (!list.empty()) list += ',';
                    list += "{\"name\":" + JsonQuote(view.name) + ",\"key\":" + JsonQuote(view.key) + "}";
                }
                return "{\"view\":" + JsonQuote(DebugViewNameOf(m_editorState.editorDebugFlags)) +
                       ",\"flags\":" + std::to_string(m_editorState.editorDebugFlags) + ",\"views\":[" + list + "]}";
            };
            if (!call.state)
            {
                const std::string name = call.ArgString("view");
                if (name.empty())
                {
                    call.Finish(JsonResult(result()));
                    return true;
                }
                const auto found = std::find_if(std::begin(kDebugViews), std::end(kDebugViews),
                                                [&](const DebugViewName& v) { return name == v.name; });
                if (found == std::end(kDebugViews))
                {
                    call.Fail("unknown view '" + name + "'");
                    return true;
                }
                if (found->flags == renderer::DBG_VIEW_WIREFRAME && !m_editorFrameCtx->wireframeAvailable)
                {
                    call.Fail("wireframe is not supported on this device");
                    return true;
                }
                m_editorState.hizDebugView = false;
                m_editorState.probeDebugView = 0u;
                m_editorState.surfaceCacheDebugView = 0u;
                m_editorState.editorDebugFlags = found->flags;
                if (m_editorFrameCtx->setEditorDebugFlags)
                    m_editorFrameCtx->setEditorDebugFlags(found->flags);
                call.state = std::make_shared<int>(0);
                return false;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult(result()));
            return true;
        }});

    // ------------------------------------------------------------- gi_settings
    server.AddTool({"gi_settings",
        "Shows or sets the live surface cache GI options of the editor: on/off, "
        "applied to the scene, strength, the frames a pixel of the final gather averages over "
        "('gatherHistory', 4..63), the quality ('quality': high = a screen probe per 16 pixels, "
        "very_high = per 8 pixels, calmer at 2.5 times the cost), split radiance cascades "
        "instead of the final gather ('radianceCascades', 'cascadeSpacing' = metres between its finest probes, 'adaptiveHemisphere' = half of their rays go where the light comes from, 'rayDivisor' = with it all rays (1), half (2) or a quarter (4)), the fast mode ('fast': fewer rays, spread over two frames) and the GI debug view ('view': none, cells, irradiance, samples, "
        "shaded_irradiance, shaded_indirect, shaded_coverage, shaded_specular). 'reset': true "
        "clears the radiance cache. Without arguments it only reports. The answer also has the "
        "cache's latest counts (active, from hits, resolved, refused and occupied), capacity and cell rays "
        "(excluding look-around). Nothing is "
        "written to the project (its GI values: Project settings > Rendering, krom-project.json 'gi*'): loading the "
        "project, saving the project settings and stopping play bring them back. 'apply' is kept in editor.settings.",
        R"j({"type":"object","properties":{)j"
        R"j("enabled":{"type":"boolean"},"apply":{"type":"boolean"},)j"
        R"j("strength":{"type":"number","minimum":0,"maximum":2},)j"
        R"j("gatherHistory":{"type":"integer","minimum":4,"maximum":63},)j"
        R"j("quality":{"type":"string","enum":["high","very_high"]},)j"
        R"j("fast":{"type":"boolean"},"radianceCascades":{"type":"boolean"},"cascadeSpacing":{"type":"number","minimum":0.25,"maximum":1},"adaptiveHemisphere":{"type":"boolean"},"rayDivisor":{"type":"integer","enum":[1,2,4]},)j"
        R"j("view":{"type":"string","enum":["none","normal","distance","instance","nodes","cells","irradiance",)j"
        R"j("samples","shaded_irradiance","shaded_indirect","shaded_coverage","shaded_specular"]},)j"
        R"j("reset":{"type":"boolean","description":"Clear the radiance cache (every cell starts again)"}}})j",
        [this](McpCall& call) {
            static const char* const kGiViews[] = { "none", "normal", "distance", "instance", "nodes", "cells",
                                                    "irradiance", "samples", "shaded_irradiance", "shaded_indirect",
                                                    "shaded_coverage", "shaded_specular" };
            if (!m_surfaceCacheResources)
            {
                call.Fail("surface cache GI is not available on this backend");
                return true;
            }
            if (!call.state)
            {
                const std::string view = call.ArgString("view");
                if (!view.empty())
                {
                    const auto found = std::find_if(std::begin(kGiViews), std::end(kGiViews),
                                                    [&](const char* v) { return view == v; });
                    if (found == std::end(kGiViews))
                    {
                        call.Fail("unknown view '" + view + "'");
                        return true;
                    }
                    m_editorState.surfaceCacheDebugView = static_cast<uint32_t>(found - std::begin(kGiViews));
                    // The cache views are an overlay; show them fully.
                    if (m_editorState.surfaceCacheDebugView != 0u && m_editorState.surfaceCacheDebugView < 8u)
                        m_editorState.surfaceCacheOverlay = 1.0f;
                }
                m_editorState.surfaceCacheEnabled = call.ArgBool("enabled", m_editorState.surfaceCacheEnabled);
                m_editorState.surfaceCacheApply = call.ArgBool("apply", m_editorState.surfaceCacheApply);
                if (const double v = call.ArgNumber("strength", -1.0); v >= 0.0)
                    m_editorState.surfaceCacheStrength = std::clamp(static_cast<float>(v), 0.0f, 2.0f);
                if (const double v = call.ArgNumber("gatherHistory", -1.0); v >= 0.0)
                    m_editorState.surfaceCacheGatherHistory = std::clamp(static_cast<int>(v), 4, 63);
                m_editorState.radianceCascades = call.ArgBool("radianceCascades", m_editorState.radianceCascades);
                m_editorState.surfaceCacheFast = call.ArgBool("fast", m_editorState.surfaceCacheFast);
                m_editorState.radianceCascadesAdaptive = call.ArgBool("adaptiveHemisphere", m_editorState.radianceCascadesAdaptive);
                if (const double v = call.ArgNumber("rayDivisor", -1.0); v >= 1.0)
                    m_editorState.radianceCascadesRayDivisor = v >= 4.0 ? 4 : v >= 2.0 ? 2 : 1;
                if (const double v = call.ArgNumber("cascadeSpacing", -1.0); v >= 0.0)
                    m_editorState.radianceCascadesSpacing = std::clamp(static_cast<float>(v), 0.25f, 1.0f);
                if (const std::string quality = call.ArgString("quality"); !quality.empty())
                {
                    if (quality != "high" && quality != "very_high")
                    {
                        call.Fail("unknown quality '" + quality + "'");
                        return true;
                    }
                    m_editorState.surfaceCacheQuality = quality == "very_high" ? 1 : 0;
                }
                if (call.ArgBool("reset", false))
                    renderer::addons::surface_cache::RequestSurfaceCacheReset(*m_surfaceCacheResources);
                call.state = std::make_shared<int>(0);
                return false;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            const uint32_t view = std::min(m_editorState.surfaceCacheDebugView,
                                           static_cast<uint32_t>(std::size(kGiViews)) - 1u);
            const renderer::addons::surface_cache::SurfaceCacheCounters counters =
                renderer::addons::surface_cache::SurfaceCacheLastCounters(*m_surfaceCacheResources);
            call.Finish(JsonResult(
                std::string("{\"enabled\":") + (m_editorState.surfaceCacheEnabled ? "true" : "false") +
                ",\"apply\":" + (m_editorState.surfaceCacheApply ? "true" : "false") +
                ",\"strength\":" + std::to_string(m_editorState.surfaceCacheStrength) +
                ",\"gatherHistory\":" + std::to_string(m_editorState.surfaceCacheGatherHistory) +
                ",\"quality\":\"" + (m_editorState.surfaceCacheQuality >= 1 ? "very_high" : "high") + "\"" +
                ",\"radianceCascades\":" + (m_editorState.radianceCascades ? "true" : "false") +
                ",\"fast\":" + (m_editorState.surfaceCacheFast ? "true" : "false") +
                ",\"adaptiveHemisphere\":" + (m_editorState.radianceCascadesAdaptive ? "true" : "false") +
                ",\"rayDivisor\":" + std::to_string(m_editorState.radianceCascadesRayDivisor) +
                ",\"cascadeSpacing\":" + std::to_string(m_editorState.radianceCascadesSpacing) +
                ",\"view\":" + JsonQuote(kGiViews[view]) +
                ",\"cells\":" + std::to_string(counters.occupied) +
                ",\"cellsActive\":" + std::to_string(counters.active) +
                ",\"cellsFromHits\":" + std::to_string(counters.fromHits) +
                ",\"cellsResolved\":" + std::to_string(counters.resolved) +
                ",\"cellRays\":" + std::to_string(counters.rays) +
                ",\"cellsRefused\":" + std::to_string(counters.full) +
                ",\"cellsCreated\":" + std::to_string(counters.created) +
                ",\"cellsEvicted\":" + std::to_string(counters.evicted) +
                ",\"chainBreaks\":" + std::to_string(counters.chainBreaks) +
                ",\"cellCapacity\":" + std::to_string(renderer::addons::surface_cache::SurfaceCacheGrid::kCapacity) + "}"));
            return true;
        }});

    // --------------------------------------------------------- gpu_draw_settings
    server.AddTool({"gpu_draw_settings",
        "Shows or sets the GPU-driven drawing switches of the editor: 'indirect' draws the opaque "
        "objects with DrawIndexedIndirect from CPU-written arguments (test: the image must not change); "
        "'occlusion' culls hidden opaque objects of the main view on the GPU (two phases with the Hi-Z "
        "pyramid), 'freeze' keeps the visible set of the moment. The answer gives the culling counters "
        "of a few frames ago (candidates, phase1, phase2, occluded) once they exist. 'meshlets' adds the "
        "second stage (needs 'occlusion'): opaque objects with one instance and meshlets are culled per "
        "meshlet (frustum, back-facing cone, Hi-Z). 'path' selects auto, mesh, compute or direct. "
        "'lod' enables automatic static geometry LOD, 'lodPixels' sets the projected error budget (0 disables it). "
        "'lodMemory' adds CPU storage and the payload of all generated levels across loaded mesh assets. "
        "Unsupported draws fall back. Mesh shader draws and pipeline fallbacks are cumulative. The answer "
        "then gives meshletItems, meshletOverBudget and, a few frames old, meshletsTested, meshletsCulled, meshletsDrawn, "
        "trianglesTested, trianglesDrawn. 'reset' drops the culling history. Viewport settings, not saved.",
        R"j({"type":"object","properties":{"indirect":{"type":"boolean"},"occlusion":{"type":"boolean"},)j"
        R"j("path":{"type":"string","enum":["auto","mesh","compute","direct"]},)j"
        R"j("lodMemory":{"type":"boolean"},"lod":{"type":"boolean"},"lodPixels":{"type":"number","minimum":0,"maximum":4},)j"
        R"j("freeze":{"type":"boolean"},"meshlets":{"type":"boolean"},"reset":{"type":"boolean"}}})j",
        [this](McpCall& call) {
            renderer::IDevice* device = m_renderLoop.GetRenderSystem().GetDevice();
            if (!device || !device->SupportsDrawIndirect())
            {
                call.Fail("indirect draws are not available on this backend");
                return true;
            }
            if (!call.state)
            {
                using Path = renderer::addons::forward::MeshletPath;
                const auto path = call.ArgString("path", "");
                if (!path.empty())
                {
                    if (path != "auto" && path != "mesh" && path != "compute" && path != "direct")
                    {
                        call.Fail("path must be auto, mesh, compute or direct");
                        return true;
                    }
                    const auto mode = path == "mesh" ? Path::Mesh : path == "compute" ? Path::Compute :
                                      path == "direct" ? Path::Direct : Path::Auto;
                    if (m_gpuDrawSettings->meshletPath.exchange(mode) != mode)
                        m_gpuDrawSettings->occlusionResetGeneration.fetch_add(1u);
                }
                const float current = m_meshLodErrorPixels > 0.f ? m_meshLodErrorPixels : kDefaultMeshLodPixels;
                const bool enabled = call.ArgBool("lod", m_meshLodErrorPixels > 0.f);
                const float pixels = static_cast<float>(
                    std::clamp(call.ArgNumber("lodPixels", enabled ? current : 0.f), 0.0, 4.0));
                m_meshLodErrorPixels = pixels;
                m_editorState.gpuIndirectOpaque = call.ArgBool("indirect", m_editorState.gpuIndirectOpaque);
                m_gpuDrawSettings->indirectOpaque.store(m_editorState.gpuIndirectOpaque, std::memory_order_relaxed);
                m_editorState.gpuOcclusion = call.ArgBool("occlusion", m_editorState.gpuOcclusion);
                m_editorState.gpuOcclusionFreeze = call.ArgBool("freeze", m_editorState.gpuOcclusionFreeze);
                m_editorState.gpuMeshletCulling = call.ArgBool("meshlets", m_editorState.gpuMeshletCulling);
                m_gpuDrawSettings->occlusionCulling.store(m_editorState.gpuOcclusion, std::memory_order_relaxed);
                m_gpuDrawSettings->occlusionFreeze.store(m_editorState.gpuOcclusion && m_editorState.gpuOcclusionFreeze,
                                                         std::memory_order_relaxed);
                m_gpuDrawSettings->meshletCulling.store(m_editorState.gpuOcclusion && m_editorState.gpuMeshletCulling,
                                                        std::memory_order_relaxed);
                if (call.ArgBool("reset", false))
                    m_gpuDrawSettings->occlusionResetGeneration.fetch_add(1u, std::memory_order_relaxed);
                // The meshlet counters exist only while someone reads them.
                m_mcpMeshletStatsUsers.fetch_add(1u);
                m_gpuDrawSettings->meshletStatsWanted.store(true, std::memory_order_relaxed);
                call.state = std::make_shared<uint64_t>(m_gpuDrawSettings->indirectDraws.load());
                return false;
            }
            // Counters are read back a few frames late.
            if (call.FramesWaited() < (m_editorState.gpuOcclusion ? 8u : 3u))
                return false;
            const uint64_t drawsBefore = *std::static_pointer_cast<uint64_t>(call.state);
            const renderer::addons::forward::GpuDrawSettings& g = *m_gpuDrawSettings;
            std::string result = std::string("{\"indirect\":") +
                                 (m_editorState.gpuIndirectOpaque ? "true" : "false") +
                                 ",\"indirectDrawsPerFrame\":" +
                                 std::to_string((g.indirectDraws.load() - drawsBefore) /
                                                std::max<uint64_t>(call.FramesWaited(), 1u)) +
                                 ",\"occlusion\":" + (m_editorState.gpuOcclusion ? "true" : "false") +
                                 ",\"freeze\":" + (m_editorState.gpuOcclusionFreeze ? "true" : "false");
            if (m_editorState.gpuOcclusion && g.occlusionStatsValid.load())
                result += ",\"candidates\":" + std::to_string(g.occlusionCandidates.load()) +
                          ",\"phase1\":" + std::to_string(g.occlusionPhase1.load()) +
                          ",\"phase2\":" + std::to_string(g.occlusionPhase2.load()) +
                          ",\"occluded\":" + std::to_string(g.occlusionOccluded.load());
            result += std::string(",\"meshlets\":") + (m_editorState.gpuMeshletCulling ? "true" : "false");
            using Path = renderer::addons::forward::MeshletPath;
            const float lodPixels = EffectiveMeshLodPixels();
            result += std::string(",\"lod\":") + (lodPixels > 0.f ? "true" : "false") +
                      ",\"lodPixels\":" + std::to_string(lodPixels) +
                      ",\"projectAutomaticMeshLod\":" + (m_projectSettings.rendering.automaticMeshLod ? "true" : "false");
            if (call.ArgBool("lodMemory", false))
            {
                // Capacity includes unused vector space. Payload is the data if
                // all levels were uploaded, not the device allocator's VRAM use.
                uint64_t levels = 0, cpuBytes = 0, indices = 0, meshlets = 0;
                m_assetRegistry.meshes.ForEach([&](auto, const auto& asset) {
                    for (const auto& sub : asset.submeshes)
                    {
                        levels += sub.lods.size();
                        cpuBytes += sub.lods.capacity() * sizeof(assets::MeshLod);
                        const auto add = [&](const auto& buffer, uint64_t& payload) {
                            cpuBytes += buffer.capacity() * sizeof(buffer[0]);
                            payload += buffer.size() * sizeof(buffer[0]);
                        };
                        for (const auto& level : sub.lods)
                        {
                            add(level.indices, indices);
                            add(level.meshlets.meshlets, meshlets);
                            add(level.meshlets.bounds, meshlets);
                            add(level.meshlets.meshletVertices, meshlets);
                            add(level.meshlets.meshletTriangles, meshlets);
                        }
                    }
                });
                result += ",\"lodLevels\":" + std::to_string(levels) +
                          ",\"lodCpuCapacityBytes\":" + std::to_string(cpuBytes) +
                          ",\"lodIndexPayloadBytes\":" + std::to_string(indices) +
                          ",\"lodMeshletPayloadBytes\":" + std::to_string(meshlets);
            }
            const auto mode = g.meshletPath.load();
            const bool direct = mode == Path::Direct || !g.occlusionCulling.load();
            const auto mesh = direct || !g.meshletCulling.load() ? 0u : g.meshShaderItems.load();
            const auto indexed = direct || !g.meshletCulling.load() ? 0u : g.meshletItems.load() - mesh;
            result += ",\"path\":" + JsonQuote(mode == Path::Mesh ? "mesh" : mode == Path::Compute ? "compute" :
                                              mode == Path::Direct ? "direct" : "auto") +
                      ",\"meshSupported\":" + (device->MaxMeshTaskGroups() ? "true" : "false") +
                      ",\"meshShaderItems\":" + std::to_string(mesh) +
                      ",\"computeItems\":" + std::to_string(indexed) +
                      ",\"meshShaderDraws\":" + std::to_string(g.meshShaderDraws.load()) +
                      ",\"meshPipelineFallbacks\":" + std::to_string(g.meshShaderFallbacks.load()) +
                      ",\"meshletIndexBytes\":" + std::to_string(g.meshletIndexBytes.load());
            if (!direct && g.meshletCulling.load())
            {
                result += ",\"meshletItems\":" + std::to_string(g.meshletItems.load()) +
                          ",\"meshletOverBudget\":" + std::to_string(g.meshletOverBudget.load());
                if (g.meshletItems.load() > 0u && g.meshletStatsValid.load())
                {
                    const uint32_t tested = g.meshletTested.load();
                    const uint32_t culled = g.meshletCulled.load();
                    result += ",\"meshletsTested\":" + std::to_string(tested) +
                              ",\"meshletsCulled\":" + std::to_string(culled) +
                              ",\"meshletsDrawn\":" + std::to_string(tested - std::min(tested, culled)) +
                              ",\"trianglesTested\":" + std::to_string(g.meshletTrianglesTested.load()) +
                              ",\"trianglesDrawn\":" + std::to_string(g.meshletTrianglesDrawn.load());
                }
            }
            if (mesh == 0u && indexed == 0u)
                result += ",\"meshletsDrawn\":0";
            m_mcpMeshletStatsUsers.fetch_sub(1u);
            call.Finish(JsonResult(result + "}"));
            return true;
        }});

    // -------------------------------------------------------------- hiz_settings
    server.AddTool({"hiz_settings",
        "Shows or sets the Hi-Z depth pyramid debug view of the editor ('view': on/off, 'mip': level "
        "0..15, 'channel': nearest or farthest depth). The answer lists the pyramids built (one per view: "
        "depth size, levels, builds) and who requests them ('requests': bit 1 SSR, 2 culling). Viewport "
        "setting, not saved.",
        R"j({"type":"object","properties":{"view":{"type":"boolean"},)j"
        R"j("mip":{"type":"integer","minimum":0,"maximum":15},)j"
        R"j("channel":{"type":"string","enum":["nearest","farthest"]}}})j",
        [this](McpCall& call) {
            if (!m_hizResources || !m_hizResources->gpu.ready)
            {
                call.Fail("the Hi-Z pyramid is not available on this backend");
                return true;
            }
            if (!call.state)
            {
                const bool view = call.ArgBool("view", m_editorState.hizDebugView);
                if (view && !m_editorState.hizDebugView)
                {
                    m_editorState.editorDebugFlags = 0u;
                    m_editorState.probeDebugView = 0u;
                    m_editorState.surfaceCacheDebugView = 0u;
                }
                m_editorState.hizDebugView = view;
                if (const double v = call.ArgNumber("mip", -1.0); v >= 0.0)
                    m_editorState.hizDebugMip = std::clamp(static_cast<int>(v), 0, 15);
                const std::string channel = call.ArgString("channel");
                if (channel == "nearest") m_editorState.hizDebugChannel = 0;
                else if (channel == "farthest") m_editorState.hizDebugChannel = 1;
                else if (!channel.empty())
                {
                    call.Fail("unknown channel '" + channel + "'");
                    return true;
                }
                UpdateHiZ();
                call.state = std::make_shared<int>(0);
                return false;   // report after a frame was drawn
            }
            if (call.FramesWaited() < 3u)
                return false;
            std::string pyramids = "[";
            {
                std::lock_guard<std::mutex> lock(m_hizResources->pyramidsMutex);
                for (const auto& [key, p] : m_hizResources->pyramids)
                {
                    if (!p)
                        continue;
                    if (pyramids.size() > 1u)
                        pyramids += ",";
                    pyramids += "{\"width\":" + std::to_string(p->layout.depthWidth) +
                                ",\"height\":" + std::to_string(p->layout.depthHeight) +
                                ",\"levels\":" + std::to_string(p->layout.mipCount) +
                                ",\"builds\":" + std::to_string(p->builds) + "}";
                }
            }
            pyramids += "]";
            call.Finish(JsonResult(std::string("{\"view\":") + (m_editorState.hizDebugView ? "true" : "false") +
                ",\"mip\":" + std::to_string(m_editorState.hizDebugMip) +
                ",\"channel\":\"" + (m_editorState.hizDebugChannel == 1 ? "farthest" : "nearest") + "\"" +
                ",\"requests\":" + std::to_string(m_hizResources->requests.load()) +
                ",\"pyramids\":" + pyramids + "}"));
            return true;
        }});

    // ----------------------------------------------------------- rc_probe_debug
    // Diagnosis of the radiance cascades: copies the probes of one traced frame and
    // recomputes on the CPU the light the output pass gives a pixel at a world point.
    server.AddTool({"rc_probe_debug",
        "Diagnosis of the split radiance cascades: copies the probe buffers of the next traced "
        "frame of the scene view to the CPU and recomputes for a world point 'point' with "
        "surface normal 'normal' the light the output pass gives it: level of detail, the 8 "
        "probes around it (rays this frame, known share of the hemisphere, irradiance, weight, "
        "light of their own rays against that merged from coarser cascades, where their rays "
        "start) and the probes of cascade 1 the merge reads. Changes nothing.",
        R"j({"type":"object","properties":{)j"
        R"j("point":{"type":"array","items":{"type":"number"},"description":"[x,y,z] world point on a visible surface"},)j"
        R"j("normal":{"type":"array","items":{"type":"number"},"description":"[x,y,z] its surface normal"},)j"
        R"j("dumpDir":{"type":"string","description":"Existing folder: also write the raw copy there (state.bin, work.bin, merged.bin, irradiance.bin, meta.json)"}},)j"
        R"j("required":["point","normal"]})j",
        [this](McpCall& call) {
            namespace rc = renderer::addons::radiance_cascades;
            struct State { float p[3]; float n[3]; std::string dump; };
            if (!call.state)
            {
                const auto vec3Arg = [&](const char* key, float out[3]) {
                    const auto* value = call.Args().Get(key);
                    if (!value || !value->IsArray() || value->arrayVal.size() != 3u) return false;
                    const math::Vec3 v = value->AsVec3();
                    out[0] = v.x; out[1] = v.y; out[2] = v.z;
                    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
                };
                auto s = std::make_shared<State>();
                if (!vec3Arg("point", s->p) || !vec3Arg("normal", s->n))
                {
                    call.Fail("point and normal must be [x,y,z]");
                    return true;
                }
                s->dump = call.ArgString("dumpDir");
                if (!m_radianceCascades || !rc::RequestRadianceCascadesDebugCopy(*m_radianceCascades))
                {
                    call.Fail("radiance cascades are not running");
                    return true;
                }
                call.state = s;
                return false;
            }
            if (!rc::RadianceCascadesDebugCopyReady(*m_radianceCascades))
            {
                if (call.FramesWaited() > 120u)
                {
                    call.Fail("no copy after 120 frames (is the scene view rendering with radiance cascades?)");
                    return true;
                }
                return false;
            }
            const auto s = std::static_pointer_cast<State>(call.state);
            if (!s->dump.empty() && !rc::RadianceCascadesDumpDebugCopy(*m_radianceCascades, s->dump))
            {
                call.Fail("could not write the copy to '" + s->dump + "'");
                return true;
            }
            call.Finish(JsonResult(rc::RadianceCascadesProbeReport(*m_radianceCascades, s->p, s->n)));
            return true;
        }});

    // ----------------------------------------------------- render_settings_get
    server.AddTool({"render_settings_get",
        "The live render options (what the editor renders with right now) and the project's "
        "values from krom-project.json. They differ after render_settings_set, or while a "
        "script changed them during play.",
        R"j({"type":"object","properties":{}})j",
        [this](McpCall& call) {
            const auto& project = m_projectSettings.rendering;
            engine::script::RenderSettings stored = LiveRenderSettings().Get();
            stored.msaaSamples = project.msaaSamples;
            const int postAA = IndexOfName(kPostAANames, project.postAA);
            stored.postAA = static_cast<engine::script::PostAAMode>(postAA < 0 ? 0 : postAA);
            const int tonemap = IndexOfName(kTonemapNames, project.tonemapOperator);
            stored.tonemap = static_cast<engine::script::TonemapMode>(tonemap < 0 ? 2 : tonemap);
            stored.gtaoEnabled = project.gtaoEnabled;
            stored.ssrEnabled = project.ssrEnabled;
            stored.contactShadowsEnabled = project.contactShadowsEnabled;
            stored.sunShadowResolution = project.shadowSunResolution;
            stored.localShadowResolution = project.shadowLocalResolution;
            stored.shadowFilter = project.shadowFilter;
            stored.specularOcclusion = project.specularOcclusion;
            stored.heightCorrelatedVisibility = project.brdfHeightCorrelated;
            stored.perLightDiffuseFresnel = project.brdfPerLightFresnel;
            stored.multiScatterCompensation = project.brdfMultiScatter;
            stored.specularAntiAliasing = project.specularAntiAliasing;
            stored.burleyDiffuse = project.brdfBurleyDiffuse;
            call.Finish(JsonResult("{\"live\":" + RenderSettingsJson(LiveRenderSettings().Get(), m_editorState.surfaceCacheEnabled) +
                                   ",\"project\":" + RenderSettingsJson(stored, project.giEnabled) +
                                   ",\"contactShadowMode\":" + ContactShadowModeJson(m_contactShadowResources) +
                                   ",\"contactShadowBvhAvailable\":" +
                                   (m_contactShadowResources && m_contactShadowResources->bvhReady ? "true" : "false") +
                                   ",\"onDemand\":" + (m_editorState.viewSchedule.enabled ? "true" : "false") +
                                   ",\"occlusionCulling\":" + (m_editorState.gpuOcclusion ? "true" : "false") +
                                   ",\"meshletCulling\":" + (m_editorState.gpuMeshletCulling ? "true" : "false") +
                                   ",\"automaticMeshLod\":" + (EffectiveMeshLodPixels() > 0.f ? "true" : "false") +
                                   ",\"projectAutomaticMeshLod\":" + (project.automaticMeshLod ? "true" : "false") +
                                   ",\"projectOcclusionCulling\":" + (project.occlusionCulling ? "true" : "false") +
                                   ",\"projectMeshletCulling\":" + (project.meshletCulling ? "true" : "false") +
                                   ",\"note\":\"exposure and auto exposure come from the scene; occlusionCulling and "
                                   "meshletCulling are the live values, project* the project settings\"}"));
            return true;
        }});

    // ----------------------------------------------------- render_settings_set
    server.AddTool({"render_settings_set",
        "Changes live render options for A/B tests (shadow resolution and filter, GTAO, SSR, "
        "contact shadows, MSAA, post AA, tonemapper, BRDF options, the shadow mask). Only "
        "the given values change. "
        "Nothing is written to the project: 'reset': true brings back the project's values, and "
        "so do loading a project, saving the project settings and stopping play. Finishes after "
        "two rendered frames.",
        R"j({"type":"object","properties":{)j"
        R"j("reset":{"type":"boolean","description":"Back to the project's values (other arguments are ignored)"},)j"
        R"j("onDemand":{"type":"boolean","description":"Experimental static viewport reuse, session only, default false"},)j"
        R"j("sunShadowResolution":{"type":"integer","enum":[256,512,1024,2048,4096]},)j"
        R"j("localShadowResolution":{"type":"integer","enum":[256,512,1024,2048,4096]},)j"
        R"j("shadowFilter":{"type":"string","enum":["none","pcf3x3","pcf5x5","poisson","pcss","pcf7x7"]},)j"
        R"j("msaaSamples":{"type":"integer","enum":[1,2,4]},)j"
        R"j("postAA":{"type":"string","enum":["off","fxaa","smaa","taa"]},)j"
        R"j("tonemap":{"type":"string","enum":["reinhard","aces","agx","pbrNeutral","none"]},)j"
        R"j("gtao":{"type":"boolean"},"ssr":{"type":"boolean"},"contactShadows":{"type":"boolean"},)j"
        R"j("specularOcclusion":{"type":"boolean"},"heightCorrelatedVisibility":{"type":"boolean"},)j"
        R"j("perLightDiffuseFresnel":{"type":"boolean"},"multiScatterCompensation":{"type":"boolean"},)j"
        R"j("specularAntiAliasing":{"type":"boolean"},"burleyDiffuse":{"type":"boolean"},)j"
        R"j("ssrTrace":{"type":"string","enum":["linear","hiz","raytraced"],"description":"SSR trace mode for this session; reset brings back the project value"},)j"
        R"j("contactShadowMode":{"type":"string","enum":["screen","hybrid","ray"],"description":"Contact shadow trace for this session (hybrid and ray use the scene BVH); reset brings back the project value"},)j"
        R"j("shadowMask":{"type":"boolean","description":"Shadow mask pass before the opaque pass; reset brings back the start value"},)j"
        R"j("occlusionCulling":{"type":"boolean","description":"GPU occlusion culling of the opaque objects (live value; reset brings back the project value)"},)j"
        R"j("meshletCulling":{"type":"boolean","description":"Per-meshlet culling as second stage of the occlusion culling; true also turns occlusionCulling on (live value; reset brings back the project value)"}}})j",
        [this](McpCall& call) {
            if (!call.state)
            {
                auto& live = LiveRenderSettings();
                if (call.ArgBool("reset", false))
                {
                    m_editorState.viewSchedule = {};
                    ApplyProjectRenderSettings();
                    engine::addons::shadow::SetShadowMaskEnabled(engine::addons::shadow::ShadowMaskEnabledByDefault());
                }
                else
                {
                    engine::script::RenderSettings r = live.Get();
                    std::string error;
                    const auto addError = [&](const std::string& text) {
                        if (!error.empty()) error += "; ";
                        error += text;
                    };
                    const auto setResolution = [&](const char* key, uint32_t& out) {
                        const double value = call.ArgNumber(key, -1.0);
                        if (value < 0.0) return;
                        const uint32_t v = static_cast<uint32_t>(value);
                        if (v < 256u || v > 4096u || (v & (v - 1u)) != 0u)
                            addError(std::string(key) + " must be 256..4096 and a power of two");
                        else
                            out = v;
                    };
                    const auto enumArg = [&](const char* key, int& out, int index) {
                        const std::string value = call.ArgString(key);
                        if (value.empty()) return false;
                        if (index < 0)
                        {
                            addError(std::string("unknown ") + key + " '" + value + "'");
                            return false;
                        }
                        out = index;
                        return true;
                    };
                    setResolution("sunShadowResolution", r.sunShadowResolution);
                    setResolution("localShadowResolution", r.localShadowResolution);
                    int index = 0;
                    if (enumArg("shadowFilter", index, IndexOfName(kFilterNames, call.ArgString("shadowFilter"))))
                        r.shadowFilter = static_cast<uint8_t>(index);
                    if (enumArg("postAA", index, IndexOfName(kPostAANames, call.ArgString("postAA"))))
                        r.postAA = static_cast<engine::script::PostAAMode>(index);
                    if (enumArg("tonemap", index, IndexOfName(kTonemapNames, call.ArgString("tonemap"))))
                        r.tonemap = static_cast<engine::script::TonemapMode>(index);
                    if (const double msaa = call.ArgNumber("msaaSamples", -1.0); msaa >= 0.0)
                        r.msaaSamples = static_cast<uint32_t>(msaa);
                    r.gtaoEnabled = call.ArgBool("gtao", r.gtaoEnabled);
                    r.ssrEnabled = call.ArgBool("ssr", r.ssrEnabled);
                    r.contactShadowsEnabled = call.ArgBool("contactShadows", r.contactShadowsEnabled);
                    r.specularOcclusion = call.ArgBool("specularOcclusion", r.specularOcclusion);
                    r.heightCorrelatedVisibility = call.ArgBool("heightCorrelatedVisibility", r.heightCorrelatedVisibility);
                    r.perLightDiffuseFresnel = call.ArgBool("perLightDiffuseFresnel", r.perLightDiffuseFresnel);
                    r.multiScatterCompensation = call.ArgBool("multiScatterCompensation", r.multiScatterCompensation);
                    r.specularAntiAliasing = call.ArgBool("specularAntiAliasing", r.specularAntiAliasing);
                    r.burleyDiffuse = call.ArgBool("burleyDiffuse", r.burleyDiffuse);
                    if (!error.empty())
                    {
                        call.Fail(error);
                        return true;
                    }
                    live.Set(r);
                    if (const std::string mode = call.ArgString("contactShadowMode"); !mode.empty())
                    {
                        renderer::addons::contact_shadow::ContactShadowMode parsed{};
                        if (!renderer::addons::contact_shadow::ParseContactShadowMode(mode, parsed))
                        {
                            call.Fail("unknown contactShadowMode '" + mode + "'");
                            return true;
                        }
                        if (m_contactShadowResources)
                            m_contactShadowResources->settings.mode = parsed;
                    }
                    if (const std::string trace = call.ArgString("ssrTrace"); trace == "linear" || trace == "hiz" || trace == "raytraced")
                    {
                        // The live value only; reset (ApplyProjectRenderSettings) brings back the project one.
                        m_editorState.ssrHiZTrace = trace == "hiz";
                        m_editorState.ssrRayTraced = trace == "raytraced";
                    }
                    engine::addons::shadow::SetShadowMaskEnabled(
                        call.ArgBool("shadowMask", engine::addons::shadow::IsShadowMaskEnabled()));
                    m_editorState.viewSchedule.enabled = call.ArgBool("onDemand", m_editorState.viewSchedule.enabled);
                    m_editorState.viewSchedule.activity = renderer::addons::editor::ViewActivity::Realtime;
                    m_editorState.gpuOcclusion = call.ArgBool("occlusionCulling", m_editorState.gpuOcclusion);
                    m_editorState.gpuMeshletCulling = call.ArgBool("meshletCulling", m_editorState.gpuMeshletCulling);
                    if (m_editorState.gpuMeshletCulling && call.ArgBool("meshletCulling", false))
                        m_editorState.gpuOcclusion = true;
                }
                call.state = std::make_shared<int>(0);
                return false;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult("{\"live\":" + RenderSettingsJson(LiveRenderSettings().Get(), m_editorState.surfaceCacheEnabled) +
                                   ",\"shadowMask\":" + (engine::addons::shadow::IsShadowMaskEnabled() ? "true" : "false") +
                                   ",\"ssrTrace\":" + (m_editorState.ssrRayTraced ? "\"raytraced\"" : m_editorState.ssrHiZTrace ? "\"hiz\"" : "\"linear\"") +
                                   ",\"contactShadowMode\":" + ContactShadowModeJson(m_contactShadowResources) +
                                   ",\"onDemand\":" + (m_editorState.viewSchedule.enabled ? "true" : "false") +
                                   ",\"occlusionCulling\":" + (m_editorState.gpuOcclusion ? "true" : "false") +
                                   ",\"meshletCulling\":" + (m_editorState.gpuMeshletCulling ? "true" : "false") + "}"));
            return true;
        }});

    // ===================================================================
    // Phase 3: scene changes. Only with "Allow Scene Changes" in the editor
    // settings, never during play. Every change is one undo step and goes
    // through the same editor commands as the UI; nothing is saved.
    // ===================================================================

    // Resolves {"id":..} or {"name":..} (exact, then case-insensitive).
    const auto resolveEntity = [this](const McpCall& call, const char* idKey, const char* nameKey) -> EntityID {
        auto& ctx = *m_editorFrameCtx;
        const double idArg = call.ArgNumber(idKey, -1.0);
        if (idArg >= 0.0)
            return renderer::addons::editor::ResolveEditorEntity(ctx, static_cast<EditorEntityId>(idArg));
        const std::string name = call.ArgString(nameKey);
        if (name.empty())
            return NULL_ENTITY;
        EntityID exact = NULL_ENTITY, loose = NULL_ENTITY;
        const std::string lower = LowerAscii(name);
        ctx.world.ForEachAlive([&](EntityID id) {
            if (exact.IsValid() || renderer::addons::editor::IsEditorRuntimeEntity(ctx, id)) return;
            const std::string entityName = EntityName(ctx.world, id);
            if (entityName == name) exact = id;
            else if (!loose.IsValid() && LowerAscii(entityName) == lower) loose = id;
        });
        return exact.IsValid() ? exact : loose;
    };
    // Why a scene change is not possible now; empty = allowed.
    const auto sceneEditBlocked = [this]() -> std::string {
        if (!renderer::addons::editor::GetEditorPreferences().mcpAllowSceneEdits)
            return "Scene changes are switched off. The user can allow them in Editor Settings > External Tools > "
                   "MCP Server > Allow Scene Changes.";
        if (m_playActive)
            return "The editor is in play mode; changes would be lost when play stops. Stop it first (play_stop).";
        if (m_projectRoot.empty())
            return "No project is open.";
        return {};
    };
    const auto entitySummary = [this](EntityID entity) {
        auto& ctx = *m_editorFrameCtx;
        std::string json = "{\"id\":" + std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, entity)) +
                           ",\"name\":" + JsonQuote(EntityName(ctx.world, entity));
        if (const auto* world = std::as_const(ctx.world).Get<WorldTransformComponent>(entity))
            json += ",\"worldPosition\":" + Vec3Json(world->position);
        return json + "}";
    };

    // -------------------------------------------------------------- asset_list
    server.AddTool({"asset_list",
        "Files in the project's Assets folder that can be used in the scene, with their path relative to "
        "Assets (use it for entity_create). Read only.",
        R"j({"type":"object","properties":{)j"
        R"j("type":{"type":"string","enum":["all","model","prefab","material","script","scene","texture","audio","ui","font"],"description":"Default all"},)j"
        R"j("filter":{"type":"string","description":"Case-insensitive part of the path"},)j"
        R"j("limit":{"type":"integer","description":"Default 200"}}})j",
        [this](McpCall& call) {
            const std::filesystem::path root = GetCurrentAssetRoot();
            std::error_code error;
            if (root.empty() || !std::filesystem::is_directory(root, error))
            {
                call.Fail("no project asset folder");
                return true;
            }
            const std::string wanted = call.ArgString("type", "all");
            const std::string filter = LowerAscii(call.ArgString("filter"));
            const size_t limit = static_cast<size_t>(std::clamp(call.ArgNumber("limit", 200.0), 1.0, 5000.0));
            const auto kindOf = [](const std::string& ext, const std::string& relLower) -> const char* {
                if (ext == ".glb" || ext == ".gltf") return "model";
                if (ext == ".prefab") return "prefab";
                if (ext == ".mat") return "material";
                if (ext == ".cpp" || ext == ".hpp" || ext == ".h") return "script";
                if (ext == ".kscene" || (ext == ".json" && relLower.rfind("scenes/", 0) == 0)) return "scene";
                if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".hdr" || ext == ".dds" || ext == ".ktx2") return "texture";
                if (ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac") return "audio";
                if (ext == ".kui") return "ui";
                if (ext == ".ttf" || ext == ".otf") return "font";
                return nullptr;
            };
            std::string items;
            size_t count = 0u, matched = 0u;
            for (auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, error);
                 !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error))
            {
                if (!it->is_regular_file(error)) continue;
                const std::string rel = PathToGenericUtf8(std::filesystem::relative(it->path(), root, error));
                if (error || rel.empty() || rel.find(".bak") != std::string::npos) continue;
                const std::string relLower = LowerAscii(rel);
                const char* kind = kindOf(LowerAscii(PathToUtf8(it->path().extension())), relLower);
                if (!kind || (wanted != "all" && wanted != kind)) continue;
                if (!filter.empty() && relLower.find(filter) == std::string::npos) continue;
                ++matched;
                if (count >= limit) continue;
                ++count;
                if (!items.empty()) items += ",\n";
                items += "{\"path\":" + JsonQuote(rel) + ",\"type\":" + JsonQuote(kind) + "}";
            }
            call.Finish(JsonResult("{\"count\":" + std::to_string(count) + ",\"matched\":" + std::to_string(matched) +
                                   ",\"truncated\":" + (matched > count ? "true" : "false") + ",\"assets\":[\n" + items + "\n]}"));
            return true;
        }});

    // ----------------------------------------------------------- entity_create
    server.AddTool({"entity_create",
        "Creates an object in the open scene (one undo step; name and position may add one more). "
        "kind 'asset' places a model (.glb/.gltf) or prefab from asset_list like a drop from the asset "
        "browser; without position it appears in front of the editor camera. kind 'empty', 'light' "
        "(lightType directional/point/spot/area) or 'camera' creates that object, optionally under a parent. "
        "The new object becomes the selection. Needs 'Allow Scene Changes'.",
        R"j({"type":"object","required":["kind"],"properties":{)j"
        R"j("kind":{"type":"string","enum":["asset","empty","light","camera"]},)j"
        R"j("path":{"type":"string","description":"kind asset: path relative to Assets (from asset_list)"},)j"
        R"j("lightType":{"type":"string","enum":["directional","point","spot","area"],"description":"kind light, default point"},)j"
        R"j("name":{"type":"string"},)j"
        R"j("position":{"type":"array","items":{"type":"number"},"description":"[x,y,z]; local position when a parent is given"},)j"
        R"j("parent":{"type":"integer","description":"Stable id of the parent (not for kind asset)"}}})j",
        [this, sceneEditBlocked, entitySummary](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const std::string kind = call.ArgString("kind");
            math::Vec3 position{};
            const auto* positionArg = call.Args().Get("position");
            const bool hasPosition = positionArg && positionArg->IsArray() && positionArg->arrayVal.size() == 3u;
            if (hasPosition) position = positionArg->AsVec3();
            EntityID parent = NULL_ENTITY;
            if (const double parentId = call.ArgNumber("parent", -1.0); parentId >= 0.0)
            {
                parent = renderer::addons::editor::ResolveEditorEntity(ctx, static_cast<EditorEntityId>(parentId));
                if (!parent.IsValid())
                {
                    call.Fail("parent not found");
                    return true;
                }
            }

            EntityID created = NULL_ENTITY;
            if (kind == "asset")
            {
                const std::string relative = call.ArgString("path");
                const std::filesystem::path root = GetCurrentAssetRoot();
                std::filesystem::path path = PathFromUtf8(relative);
                if (path.is_relative()) path = root / path;
                std::error_code error;
                const auto canonical = std::filesystem::weakly_canonical(path, error);
                const auto canonicalRoot = std::filesystem::weakly_canonical(root, error);
                const auto inside = std::filesystem::relative(canonical, canonicalRoot, error);
                if (relative.empty() || error || inside.empty() || *inside.begin() == ".." ||
                    !std::filesystem::is_regular_file(canonical, error))
                {
                    call.Fail("asset not found in the project's Assets folder: " + relative);
                    return true;
                }
                created = renderer::addons::editor::PlaceAssetInScene(ctx, canonical, hasPosition ? &position : nullptr);
                if (!created.IsValid())
                {
                    call.Fail("could not place the asset (only .glb, .gltf and .prefab; see log_tail)");
                    return true;
                }
            }
            else if (kind == "empty")
                created = renderer::addons::editor::CreateEmptyEntity(ctx, "Entity", parent);
            else if (kind == "light")
            {
                const std::string type = call.ArgString("lightType", "point");
                const LightType lightType = type == "directional" ? LightType::Directional
                                          : type == "area" ? LightType::Area
                                          : type == "spot" ? LightType::Spot : LightType::Point;
                created = renderer::addons::editor::CreateLightEntity(ctx, lightType, parent);
            }
            else if (kind == "camera")
                created = renderer::addons::editor::CreateCameraEntity(ctx, parent);
            else
            {
                call.Fail("unknown kind: " + kind);
                return true;
            }
            if (!created.IsValid())
            {
                call.Fail("the editor could not create the object");
                return true;
            }

            std::string notes;
            const auto setFields = [&](const char* component, const std::string& json) {
                std::string parseError, error;
                std::vector<std::string> ignored;
                const auto fields = serialization::JsonParser::Parse(json, parseError);
                const uint32_t typeId = renderer::addons::editor::FindComponentTypeId(ctx.world, component);
                if (typeId == UINT32_MAX ||
                    !renderer::addons::editor::EditorActions(ctx).Patch(created, typeId, fields, error, ignored))
                    notes += std::string(component) + ": " + error + "; ";
            };
            if (const std::string name = call.ArgString("name"); !name.empty())
                setFields("NameComponent", "{\"name\":" + JsonQuote(name) + "}");
            if (hasPosition && kind != "asset")
                setFields("TransformComponent", "{\"localPosition\":" + Vec3Json(position) + "}");

            std::string json = "{\"created\":" + entitySummary(created);
            if (!notes.empty()) json += ",\"notes\":" + JsonQuote(notes);
            json += "}";
            call.state = std::make_shared<std::string>(std::move(json));
            return false;
        }});

    // -------------------------------------------------------------- entity_set
    server.AddTool({"entity_set",
        "Changes fields of one component of an entity, one undo step, like editing in the inspector. "
        "Use the field names and formats that entity_get shows (vectors are arrays, e.g. "
        "\"localPosition\":[0,1,0]). Only the given fields change; nested objects are merged. Returns "
        "the component afterwards and the fields that were unknown or not taken. Needs 'Allow Scene "
        "Changes'.",
        R"j({"type":"object","required":["component","fields"],"properties":{)j"
        R"j("id":{"type":"integer","description":"Stable id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"},)j"
        R"j("component":{"type":"string","description":"Component type, e.g. LightComponent, TransformComponent"},)j"
        R"j("fields":{"type":"object","description":"Fields to change, e.g. {\"intensity\":80}"}}})j",
        [this, sceneEditBlocked, resolveEntity](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const EntityID entity = resolveEntity(call, "id", "name");
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const std::string component = call.ArgString("component");
            const uint32_t typeId = renderer::addons::editor::FindComponentTypeId(ctx.world, component);
            if (typeId == UINT32_MAX)
            {
                call.Fail("unknown component type: " + component);
                return true;
            }
            const auto* fields = call.Args().Get("fields");
            std::string error;
            std::vector<std::string> ignored;
            if (!fields || !renderer::addons::editor::EditorActions(ctx).Patch(entity, typeId, *fields, error, ignored))
            {
                call.Fail(error.empty() ? std::string("fields must be an object") : error);
                return true;
            }
            const auto serializer = renderer::addons::editor::MakeEditorSceneSerializer(ctx);
            std::string parseError;
            const auto after = serialization::JsonParser::Parse(serializer.SerializeComponent(entity, typeId), parseError);
            std::string ignoredJson;
            for (const auto& key : ignored)
                ignoredJson += (ignoredJson.empty() ? "" : ",") + JsonQuote(key);
            call.state = std::make_shared<std::string>(
                "{\"id\":" + std::to_string(renderer::addons::editor::GetStableEditorEntityId(ctx, entity)) +
                ",\"component\":" + (parseError.empty() ? engine::mcp::JsonDump(after) : std::string("null")) +
                ",\"notTaken\":[" + ignoredJson + "]}");
            return false;
        }});

    // ----------------------------------------------------------- entity_delete
    server.AddTool({"entity_delete",
        "Deletes an entity with its children, one undo step (the user can restore it with Ctrl+Z). "
        "Needs 'Allow Scene Changes'.",
        R"j({"type":"object","properties":{)j"
        R"j("id":{"type":"integer","description":"Stable id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"}}})j",
        [this, sceneEditBlocked, resolveEntity](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const EntityID entity = resolveEntity(call, "id", "name");
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const std::string name = EntityName(ctx.world, entity);
            const EntityID targets[] = {entity};
            renderer::addons::editor::SetMultiSelection(ctx, targets, entity);
            if (!renderer::addons::editor::DestroySelectedEntityHierarchies(ctx))
            {
                call.Fail("the editor could not delete the entity");
                return true;
            }
            call.state = std::make_shared<std::string>("{\"deleted\":" + JsonQuote(name) + "}");
            return false;
        }});

    // -------------------------------------------------------------- entity_guid
    server.AddTool({"entity_guid",
        "The GUID of an entity, for fields that refer to an object: script fields of type Entity and "
        "the target of an AimConstraintComponent, target and pole of a TwoBoneIkComponent (set them with entity_set). An entity without a GUID "
        "gets one, as when the user drags it into such a field. Needs 'Allow Scene Changes'.",
        R"j({"type":"object","properties":{)j"
        R"j("id":{"type":"integer","description":"Stable id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"}}})j",
        [this, sceneEditBlocked, resolveEntity, entitySummary](McpCall& call) {
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const EntityID entity = resolveEntity(call, "id", "name");
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const std::string guid = renderer::addons::editor::EnsureEditorEntityGuid(ctx, entity);
            call.Finish(JsonResult("{\"entity\":" + entitySummary(entity) + ",\"guid\":" + JsonQuote(guid) + "}"));
            return true;
        }});

    // ------------------------------------------------------- entity_set_parent
    server.AddTool({"entity_set_parent",
        "Moves an entity below another one in the hierarchy, like a drag in the hierarchy panel (one "
        "undo step); it keeps its place in the world. Without parent and parentName it becomes a root. "
        "To attach something to an animated figure, use the object of the bone as parent (e.g. the hand "
        "bone from scene_tree): bone objects follow the animation in play and in the animation preview. "
        "Needs 'Allow Scene Changes'.",
        R"j({"type":"object","properties":{)j"
        R"j("id":{"type":"integer","description":"Stable id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"},)j"
        R"j("parent":{"type":"integer","description":"Stable id of the new parent"},)j"
        R"j("parentName":{"type":"string","description":"Name of the new parent, used when parent is missing"}}})j",
        [this, sceneEditBlocked, resolveEntity, entitySummary](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const EntityID entity = resolveEntity(call, "id", "name");
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const bool toRoot = call.ArgNumber("parent", -1.0) < 0.0 && call.ArgString("parentName").empty();
            const EntityID parent = toRoot ? NULL_ENTITY : resolveEntity(call, "parent", "parentName");
            if (!toRoot && !parent.IsValid())
            {
                call.Fail("parent not found (use scene_tree for ids)");
                return true;
            }
            const auto* current = std::as_const(ctx.world).Get<ParentComponent>(entity);
            const EntityID before = current && ctx.world.IsAlive(current->parent) ? current->parent : NULL_ENTITY;
            if (before != parent && !renderer::addons::editor::ReparentEntity(ctx, entity, parent))
            {
                call.Fail("the editor could not move the entity there (an entity cannot go below itself or its "
                          "own children, a folder only below a folder)");
                return true;
            }
            call.state = std::make_shared<std::string>(
                "{\"entity\":" + entitySummary(entity) +
                ",\"parent\":" + (parent.IsValid() ? entitySummary(parent) : std::string("null")) + "}");
            return false;
        }});

    // ------------------------------------------------------------------ select
    server.AddTool({"select",
        "Selects entities in the editor (hierarchy and inspector show them); an empty list clears the "
        "selection. Does not change the scene, so it works without 'Allow Scene Changes'.",
        R"j({"type":"object","required":["ids"],"properties":{)j"
        R"j("ids":{"type":"array","items":{"type":"integer"},"description":"Stable ids; the first becomes the inspector's entity"}}})j",
        [this, entitySummary](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            std::vector<EntityID> entities;
            if (const auto* ids = call.Args().Get("ids"); ids && ids->IsArray())
                for (const auto& id : ids->arrayVal)
                    if (id.IsNumber())
                        if (const EntityID e = renderer::addons::editor::ResolveEditorEntity(ctx, static_cast<EditorEntityId>(id.numVal)); e.IsValid())
                            entities.push_back(e);
            if (entities.empty())
            {
                renderer::addons::editor::ClearMultiSelection(ctx);
                ctx.state.selectedEntity = NULL_ENTITY;
            }
            else
                renderer::addons::editor::SetMultiSelection(ctx, entities, entities.front());
            std::string items;
            for (const EntityID e : entities)
                items += (items.empty() ? "" : ",") + entitySummary(e);
            call.Finish(JsonResult("{\"selected\":[" + items + "]}"));
            return true;
        }});

    // ----------------------------------------------------------- viewport_pick
    server.AddTool({"viewport_pick",
        "Clicks into the scene view as the left mouse button does: picks the object under the point "
        "(u, v in 0..1 of the scene image, 0,0 = top left), selects it and reveals it in the hierarchy. "
        "Returns the picked entity and how long the pick took. Does not change the scene.",
        R"j({"type":"object","required":["u","v"],"properties":{)j"
        R"j("u":{"type":"number","description":"0..1 from the left edge of the scene image"},)j"
        R"j("v":{"type":"number","description":"0..1 from the top edge of the scene image"},)j"
        R"j("additive":{"type":"boolean","description":"As with Ctrl held: add to the selection"}}})j",
        [this, entitySummary](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            const auto* u = call.Args().Get("u");
            const auto* v = call.Args().Get("v");
            if (!u || !v || !u->IsNumber() || !v->IsNumber())
            {
                call.Fail("u and v are required numbers");
                return true;
            }
            const auto* additive = call.Args().Get("additive");
            const auto start = std::chrono::steady_clock::now();
            const EntityID picked = renderer::addons::editor::PickViewportEntityAtUv(
                ctx, static_cast<float>(std::clamp(u->numVal, 0.0, 1.0)), static_cast<float>(std::clamp(v->numVal, 0.0, 1.0)),
                additive && additive->IsBool() && additive->boolVal);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            char timing[64];
            std::snprintf(timing, sizeof(timing), "%.3f", ms);
            call.Finish(JsonResult("{\"picked\":" + (picked.IsValid() ? entitySummary(picked) : std::string("null")) +
                                   ",\"pickMs\":" + timing + "}"));
            return true;
        }});

    // ---------------------------------------------------------- viewport_mouse
    server.AddTool({"viewport_mouse",
        "Moves the mouse in the scene view and presses buttons as a user does, one step after another "
        "(u, v in 0..1 of the scene image, 0,0 = top left): for tools that need a real mouse, e.g. painting "
        "tiles, dragging a rectangle, editing collider points or the gizmos. Each step holds its position "
        "and buttons for 'frames' frames (default 2); after the last step every button is let go. "
        "Instead of u, v a step may give x, y in pixels of the editor's main window (inspector, palette ...). "
        "A step that presses a button somewhere new first hovers there for one frame, so widgets see the "
        "mouse arrive before the click. 'wheel' scrolls once at the start of the step (+ up, - down). "
        "While it runs the real mouse is ignored. Returns the selection afterwards. May change the scene "
        "like the mouse would: needs 'Allow Scene Changes'.",
        R"j({"type":"object","required":["steps"],"properties":{)j"
        R"j("steps":{"type":"array","items":{"type":"object","properties":{)j"
        R"j("u":{"type":"number"},"v":{"type":"number"},)j"
        R"j("x":{"type":"number","description":"Pixels from the left of the editor window (instead of u)"},)j"
        R"j("y":{"type":"number","description":"Pixels from the top of the editor window (instead of v)"},)j"
        R"j("left":{"type":"boolean","description":"Left button held in this step"},)j"
        R"j("right":{"type":"boolean","description":"Right button held in this step"},)j"
        R"j("middle":{"type":"boolean"},)j"
        R"j("wheel":{"type":"number","description":"Mouse wheel notches at the start of the step, + up, - down"},)j"
        R"j("frames":{"type":"integer","description":"Frames to hold this step, 1..120, default 2"}}}}}})j",
        [this, sceneEditBlocked, entitySummary](McpCall& call) {
            struct Step { float u = 0.f, v = 0.f, wheel = 0.f; bool window = false; bool buttons[3] = {false, false, false}; uint32_t frames = 2u; };
            struct Run { std::vector<Step> steps; size_t index = 0u; uint32_t held = 0u; uint32_t settle = 0u; };
            auto& ctx = *m_editorFrameCtx;
            if (!call.state)
            {
                if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
                {
                    call.Fail(blocked);
                    return true;
                }
                const auto* steps = call.Args().Get("steps");
                if (!steps || !steps->IsArray() || steps->arrayVal.empty() || steps->arrayVal.size() > 512u)
                {
                    call.Fail("steps: 1 to 512 steps with u and v");
                    return true;
                }
                if (ctx.renderViewWidth <= 1.f || ctx.renderViewHeight <= 1.f)
                {
                    call.Fail("the scene view is not shown");
                    return true;
                }
                auto run = std::make_shared<Run>();
                for (const auto& item : steps->arrayVal)
                {
                    const auto* u = item.IsObject() ? item.Get("u") : nullptr;
                    const auto* v = item.IsObject() ? item.Get("v") : nullptr;
                    const auto* x = item.IsObject() ? item.Get("x") : nullptr;
                    const auto* y = item.IsObject() ? item.Get("y") : nullptr;
                    Step step;
                    if (x && y && x->IsNumber() && y->IsNumber())
                    {
                        step.window = true;
                        step.u = static_cast<float>(x->numVal);
                        step.v = static_cast<float>(y->numVal);
                    }
                    else if (u && v && u->IsNumber() && v->IsNumber())
                    {
                        step.u = static_cast<float>(std::clamp(u->numVal, 0.0, 1.0));
                        step.v = static_cast<float>(std::clamp(v->numVal, 0.0, 1.0));
                    }
                    else
                    {
                        call.Fail("every step needs numbers u and v (scene view) or x and y (window pixels)");
                        return true;
                    }
                    const char* names[3] = {"left", "right", "middle"};
                    for (int b = 0; b < 3; ++b)
                        if (const auto* x = item.Get(names[b]); x && x->IsBool())
                            step.buttons[b] = x->boolVal;
                    if (const auto* f = item.Get("frames"); f && f->IsNumber())
                        step.frames = static_cast<uint32_t>(std::clamp(f->numVal, 1.0, 120.0));
                    if (const auto* w = item.Get("wheel"); w && w->IsNumber())
                        step.wheel = static_cast<float>(std::clamp(w->numVal, -50.0, 50.0));
                    // A press somewhere new: hover there first, as a real mouse arrives before it clicks.
                    const Step* prev = run->steps.empty() ? nullptr : &run->steps.back();
                    bool newPress = false;
                    for (int b = 0; b < 3; ++b)
                        newPress |= step.buttons[b] && !(prev && prev->buttons[b]);
                    const bool moved = !prev || prev->window != step.window || prev->u != step.u || prev->v != step.v;
                    if (newPress && moved)
                    {
                        Step hover = step;
                        hover.buttons[0] = hover.buttons[1] = hover.buttons[2] = false;
                        hover.frames = 1u;
                        step.wheel = 0.f;
                        run->steps.push_back(hover);
                    }
                    run->steps.push_back(step);
                }
                call.state = run;
            }
            auto& run = *static_cast<Run*>(call.state.get());
            if (run.index < run.steps.size())
            {
                const Step& step = run.steps[run.index];
                m_mcpMouse.active = true;
                if (step.window)
                {
                    const ImGuiViewport* main = ImGui::GetMainViewport();
                    m_mcpMouse.x = main->Pos.x + step.u;
                    m_mcpMouse.y = main->Pos.y + step.v;
                }
                else
                {
                    m_mcpMouse.x = ctx.renderViewX + step.u * ctx.renderViewWidth;
                    m_mcpMouse.y = ctx.renderViewY + step.v * ctx.renderViewHeight;
                }
                for (int b = 0; b < 3; ++b)
                    m_mcpMouse.buttons[b] = step.buttons[b];
                if (run.held == 0u)
                    m_mcpMouse.wheel = step.wheel;
                if (++run.held >= step.frames)
                {
                    run.held = 0u;
                    ++run.index;
                }
                return false;
            }
            // Let go, give the editor a few frames to finish the stroke, then hand the mouse back.
            for (bool& b : m_mcpMouse.buttons)
                b = false;
            if (++run.settle < 4u)
                return false;
            m_mcpMouse.active = false;
            const EntityID selected = ctx.state.selectedEntity;
            call.Finish(JsonResult("{\"steps\":" + std::to_string(run.steps.size()) + ",\"selected\":" +
                                   (selected.IsValid() ? entitySummary(selected) : std::string("null")) + "}"));
            return true;
        }});

    // ===================================================================
    // Scripts: read the script API, create a script from the editor's
    // template, attach it (undo step) and build the project's script module.
    // Play itself is started, paused and stopped by play_start / play_pause /
    // play_stop below.
    // ===================================================================

    // ------------------------------------------------------------- script_api
    server.AddTool({"script_api",
        "The C++ script API of KROM: the ComponentScript base class (OnStart, OnUpdate, ...) and "
        "IScriptContext (transform, input, physics, spawning, ...). Public member variables of a script "
        "class become inspector fields. Read this before writing a script; the project's Assets/Scripts "
        "folder has working examples. Read only.",
        R"j({"type":"object","properties":{}})j",
        [](McpCall& call) {
            const auto& paths = GetEnginePaths();
            std::vector<std::filesystem::path> roots;
            if (!paths.engineSourceDir.empty()) roots.push_back(paths.engineSourceDir / "addons" / "script");
            if (!paths.sdkRoot.empty()) roots.push_back(paths.sdkRoot / "include" / "addons" / "script");
            std::string text;
            for (const char* file : {"ComponentScript.hpp", "IScriptContext.hpp"})
                for (const auto& root : roots)
                {
                    std::ifstream in(root / file, std::ios::binary);
                    if (!in) continue;
                    text += "// ===== " + std::string(file) + " =====\n";
                    text.append(std::istreambuf_iterator<char>(in), {});
                    text += "\n";
                    break;
                }
            if (text.empty())
            {
                call.Fail("the script API headers were not found next to the editor");
                return true;
            }
            call.Finish({false, std::move(text), {}});
            return true;
        }});

    // ---------------------------------------------------------- script_create
    server.AddTool({"script_create",
        "Creates a new C++ script (Name.hpp and Name.cpp) from the editor's template in Assets/Scripts "
        "or a subfolder, exactly like Create > Script in the asset browser. Then edit the two files with "
        "your file tools. Fails when the class or files already exist. Needs 'Allow Scene Changes'.",
        R"j({"type":"object","required":["className"],"properties":{)j"
        R"j("className":{"type":"string","description":"C++ class name, e.g. TankController"},)j"
        R"j("folder":{"type":"string","description":"Subfolder of Assets/Scripts, optional"}}})j",
        [this, sceneEditBlocked](McpCall& call) {
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const std::string className = call.ArgString("className");
            if (!renderer::addons::editor::IsValidCppScriptClassName(className))
            {
                call.Fail("not a valid C++ class name: " + className);
                return true;
            }
            const auto existing = renderer::addons::editor::FindCppScriptClassNames(ctx);
            if (std::find(existing.begin(), existing.end(), className) != existing.end())
            {
                call.Fail("a script class with this name already exists: " +
                          PathToGenericUtf8(renderer::addons::editor::FindCppScriptAssetPath(ctx, className)));
                return true;
            }
            const std::filesystem::path scripts = GetCurrentAssetRoot() / "Scripts";
            std::filesystem::path directory = scripts;
            if (const std::string folder = call.ArgString("folder"); !folder.empty())
            {
                directory = scripts / PathFromUtf8(folder);
                std::error_code error;
                const auto inside = std::filesystem::relative(std::filesystem::weakly_canonical(directory, error),
                                                              std::filesystem::weakly_canonical(scripts, error), error);
                if (error || inside.empty() || *inside.begin() == "..")
                {
                    call.Fail("folder must be inside Assets/Scripts");
                    return true;
                }
            }
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            const auto result = renderer::addons::editor::CreateCppScriptAsset(ctx, directory, className);
            if (!result.ok)
            {
                call.Fail(result.message.empty() ? std::string("the script could not be created") : result.message);
                return true;
            }
            // scriptClassNames lists the classes of the folder after the scan; the new one is className.
            const bool listed = std::find(result.scriptClassNames.begin(), result.scriptClassNames.end(), className) !=
                                result.scriptClassNames.end();
            const std::string created = listed || result.scriptClassNames.empty() ? className : result.scriptClassNames.front();
            const auto rel = [&](const char* extension) {
                return JsonQuote(PathToGenericUtf8(std::filesystem::relative(directory / PathFromUtf8(created + extension),
                                                                            m_projectRoot, error)));
            };
            call.Finish(JsonResult("{\"className\":" + JsonQuote(created) + ",\"header\":" + rel(".hpp") +
                                   ",\"source\":" + rel(".cpp") + "}"));
            return true;
        }});

    // ---------------------------------------------------------- script_attach
    server.AddTool({"script_attach",
        "Attaches a script class to an entity, one undo step, like dropping the script on it. Works "
        "before the script is built (the inspector then shows its fields from the header). Set field "
        "values afterwards with entity_set on the ScriptList component (see entity_get). Needs 'Allow "
        "Scene Changes'.",
        R"j({"type":"object","required":["className"],"properties":{)j"
        R"j("id":{"type":"integer","description":"Stable id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"},)j"
        R"j("className":{"type":"string","description":"Script class, e.g. TankController"}}})j",
        [this, sceneEditBlocked, resolveEntity, entitySummary](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const EntityID entity = resolveEntity(call, "id", "name");
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const std::string className = call.ArgString("className");
            const auto classes = renderer::addons::editor::FindCppScriptClassNames(ctx);
            if (std::find(classes.begin(), classes.end(), className) == classes.end())
            {
                call.Fail("unknown script class '" + className + "'. Create it with script_create (or write "
                          "the .hpp/.cpp under Assets/Scripts) first.");
                return true;
            }
            if (const auto* list = std::as_const(ctx.world).Get<engine::script::ScriptList>(entity))
                for (const auto& instance : list->Instances())
                    if (instance.className == className)
                    {
                        call.Fail("the entity already has this script");
                        return true;
                    }
            renderer::addons::editor::AddScriptClassToEntity(ctx, entity, className);
            const bool built = ctx.scriptRegistry && ctx.scriptRegistry->Has(className);
            call.state = std::make_shared<std::string>(
                "{\"entity\":" + entitySummary(entity) + ",\"className\":" + JsonQuote(className) +
                ",\"built\":" + (built ? "true" : "false") + "}");
            return false;
        }});

    // ----------------------------------------------------------- script_build
    server.AddTool({"script_build",
        "Builds the project's script module (the same build Play runs first) and loads it, so compile "
        "errors show up before the user presses Play. Takes up to a few minutes on the first build. "
        "Returns ok and, on failure, the error lines of the build log. Does not start Play. Needs "
        "'Allow Scene Changes'.",
        R"j({"type":"object","properties":{}})j",
        [this, sceneEditBlocked](McpCall& call) {
            struct BuildState { bool done = false; bool ok = false; };
            const auto errorLines = [this]() {
                std::string lines;
                size_t count = 0u;
                const auto& logs = m_editorState.consoleLogs;
                for (auto it = logs.rbegin(); it != logs.rend() && count < 40u; ++it)
                    if (it->level >= LogLevel::Warning)
                    {
                        lines = JsonQuote(it->message) + (lines.empty() ? "" : ",\n") + lines;
                        ++count;
                    }
                return "[" + lines + "]";
            };
            if (!call.state)
            {
                if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
                {
                    call.Fail(blocked);
                    return true;
                }
                if (m_runtimeBuildJob)
                {
                    call.Fail("a build is already running; try again when it has finished");
                    return true;
                }
                auto state = std::make_shared<BuildState>();
                switch (StartProjectScriptBuild([state](bool ok) { state->done = true; state->ok = ok; }))
                {
                    case ScriptBuildStart::Failed:
                        call.Finish({true, "{\"ok\":false,\"messages\":" + errorLines() + "}", {}});
                        return true;
                    case ScriptBuildStart::UpToDate:
                        call.Finish(JsonResult("{\"ok\":true,\"upToDate\":true}"));
                        return true;
                    case ScriptBuildStart::Building:
                        break;
                }
                call.state = state;
                return false;
            }
            const auto& state = *static_cast<BuildState*>(call.state.get());
            if (!state.done)
                return false;
            if (state.ok)
                call.Finish(JsonResult("{\"ok\":true,\"upToDate\":false}"));
            else
                call.Finish({true, "{\"ok\":false,\"messages\":" + errorLines() + "}", {}});
            return true;
        }});

    // ===================================================================
    // Play: start, pause/resume and stop, the same as the toolbar buttons.
    // ===================================================================
    const auto playStateJson = [this]() {
        return std::string("{\"playing\":") + (m_playActive ? "true" : "false") +
               ",\"paused\":" + (m_playPaused ? "true" : "false") +
               ",\"scene\":" + JsonQuote(m_currentSceneName) + "}";
    };

    // ------------------------------------------------------------- play_start
    server.AddTool({"play_start",
        "Starts Play like the Play button: saves the open scene (Play reads the scene file again), "
        "builds the project's script module if it changed (the first build takes minutes), then runs "
        "the game in the game view. Finishes when Play runs or the start failed (with the error lines "
        "of the log). Does nothing when Play already runs. Needs 'Allow Scene Changes'.",
        R"j({"type":"object","properties":{}})j",
        [this, playStateJson](McpCall& call) {
            const auto errorLines = [this]() {
                std::string lines;
                size_t count = 0u;
                const auto& logs = m_editorState.consoleLogs;
                for (auto it = logs.rbegin(); it != logs.rend() && count < 40u; ++it)
                    if (it->level >= LogLevel::Warning)
                    {
                        lines = JsonQuote(it->message) + (lines.empty() ? "" : ",\n") + lines;
                        ++count;
                    }
                return "[" + lines + "]";
            };
            if (!call.state)
            {
                if (m_projectRoot.empty() || !m_editorFrameCtx || !m_editorFrameCtx->startPlay)
                {
                    call.Fail("no project open (project_open)");
                    return true;
                }
                if (!renderer::addons::editor::GetEditorPreferences().mcpAllowSceneEdits)
                {
                    call.Fail("Scene changes are switched off (Play saves the scene). The user can allow them in "
                              "Editor Settings > External Tools > MCP Server > Allow Scene Changes.");
                    return true;
                }
                if (m_playActive)
                {
                    call.Finish(JsonResult(playStateJson()));
                    return true;
                }
                if (m_runtimeBuildJob)
                {
                    call.Fail("a build is already running; try again when it has finished");
                    return true;
                }
                if (m_sceneLoadJob || m_editorFrameCtx->sceneLoadActive)
                {
                    call.Fail("the editor is loading a scene; try again when it has finished");
                    return true;
                }
                // Same path as the toolbar button (clears the console first).
                if (!m_editorFrameCtx->startPlay())
                {
                    call.Fail("Play did not start: " + errorLines());
                    return true;
                }
                call.state = std::make_shared<int>(0);
                return false;
            }
            // Waits for the script build, which then starts Play from its callback.
            if (!m_playActive)
            {
                if (m_runtimeBuildJob)
                    return false;
                call.Fail("Play did not start: " + errorLines());
                return true;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult(playStateJson()));
            return true;
        }});

    // ------------------------------------------------------------- play_pause
    server.AddTool({"play_pause",
        "Pauses or resumes the running Play like the Pause button. Without 'paused' it toggles. "
        "Fails when Play does not run.",
        R"j({"type":"object","properties":{)j"
        R"j("paused":{"type":"boolean","description":"true pauses, false resumes; missing toggles"}}})j",
        [this, playStateJson](McpCall& call) {
            if (!call.state)
            {
                if (!m_playActive)
                {
                    call.Fail("Play does not run (play_start)");
                    return true;
                }
                const bool paused = call.ArgBool("paused", !m_playPaused);
                SetEditorPlayPaused(paused);
                call.state = std::make_shared<int>(0);
                return false;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult(playStateJson()));
            return true;
        }});

    // -------------------------------------------------------------- play_stop
    server.AddTool({"play_stop",
        "Stops Play like the Stop button: the scene comes back as it was before Play. Does nothing "
        "when Play does not run. Fails when Play stopped but the scene could not be restored.",
        R"j({"type":"object","properties":{}})j",
        [this, playStateJson](McpCall& call) {
            if (!call.state)
            {
                if (m_playActive && !StopEditorPlay())
                {
                    call.Fail("Play stopped, but the scene could not be restored as it was before Play "
                              "(see the editor log)");
                    return true;
                }
                call.state = std::make_shared<int>(0);
                return false;
            }
            if (call.FramesWaited() < kSettleFrames)
                return false;
            call.Finish(JsonResult(playStateJson()));
            return true;
        }});

    // --------------------------------------------------------- project_export
    server.AddTool({"project_export",
        "Starts an export of the open project as a game, like File > Export: saves the scenes, builds "
        "the Release runtime for the project's backend (or 'backend', which is then stored as the "
        "project's backend), copies Content/, shaders/ and the DLLs to <project>/Build/runtime-Release-<backend>/ "
        "and runs the shader warm-up. Returns once started (the first Release build takes long); "
        "editor_status reports 'export' (running, ok, folder, message) until the next export. "
        "Needs 'Allow Scene Changes'.",
        R"j({"type":"object","properties":{)j"
        R"j("backend":{"type":"string","enum":["dx11","vulkan"]}}})j",
        [this, sceneEditBlocked](McpCall& call) {
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            if (m_runtimeBuildJob || m_mcpExport.running)
            {
                call.Fail("a build or export is already running; see editor_status 'export'");
                return true;
            }
            if (const std::string backend = call.ArgString("backend"); !backend.empty())
            {
                const auto type = backend == "vulkan" ? renderer::DeviceFactory::BackendType::Vulkan
                                                      : renderer::DeviceFactory::BackendType::DirectX11;
                if (type != m_projectBackend && m_editorFrameCtx && m_editorFrameCtx->setProjectBackend)
                    m_editorFrameCtx->setProjectBackend(type);
            }
            m_mcpExport = {};
            m_mcpExport.folder = PathToUtf8(m_projectRoot / "Build" /
                (std::string("runtime-") + (m_projectSettings.exportBuild == 1 ? "RelWithDebInfo" : "Release") +
                 (m_projectBackend == renderer::DeviceFactory::BackendType::Vulkan ? "-vulkan" : "-dx11")));
            if (!ExportProjectBuild([this](bool ok) {
                    m_mcpExport.running = false;
                    m_mcpExport.ok = ok;
                    m_mcpExport.finished = true;
                }))
            {
                call.Fail("export did not start: " +
                          (m_editorFrameCtx ? m_editorFrameCtx->lastFileMessage : std::string{}));
                return true;
            }
            m_mcpExport.running = true;
            call.Finish(JsonResult("{\"started\":true,\"folder\":" + JsonQuote(m_mcpExport.folder) + "}"));
            return true;
        }});

    // ===================================================================
    // Components and materials, like the inspector's "Add component" menu and
    // a material drop. Need "Allow Scene Changes"; one undo step each.
    // ===================================================================

    // ----------------------------------------------------------- component_add
    server.AddTool({"component_add",
        "Adds a component to an entity the way the inspector's Add Component menu does, one undo step. "
        "Defaults are fitted to the object (collider and character capsule from the mesh bounds; "
        "RigidBodyComponent also adds a box collider when there is none). ColliderComponent adds one "
        "more shape (colliderShape box/sphere/capsule). Editor extensions add their own components "
        "(2D: SpriteComponent, SpriteAnimatorComponent, Camera2DComponent, Collider2DComponent, "
        "Rigidbody2DComponent, TilemapComponent, Light2DComponent, ShadowCaster2DComponent). Change values "
        "afterwards with entity_set. Needs 'Allow Scene Changes'.",
        R"j({"type":"object","required":["component"],"properties":{)j"
        R"j("id":{"type":"integer","description":"Stable id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"},)j"
        R"j("component":{"type":"string","description":"Component type: ColliderComponent, MeshComponent, AnimationPlayerComponent, AimConstraintComponent, TwoBoneIkComponent, FootPlacementComponent, RigidBodyComponent, OBBComponent, CharacterControllerComponent, AudioSourceComponent, AudioListenerComponent, ParticleEmitterComponent, ReflectionProbeComponent, PostProcessVolumeComponent, UiLayoutComponent, MaterialComponent or one of an editor extension"},)j"
        R"j("colliderShape":{"type":"string","enum":["box","sphere","capsule"],"description":"For ColliderComponent, default box"}}})j",
        [this, sceneEditBlocked, resolveEntity, entitySummary](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const EntityID entity = resolveEntity(call, "id", "name");
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const std::string component = call.ArgString("component");
            std::string error;
            if (!renderer::addons::editor::AddEditorComponent(ctx, entity, component, call.ArgString("colliderShape"), error))
            {
                call.Fail(error);
                return true;
            }
            const auto serializer = renderer::addons::editor::MakeEditorSceneSerializer(ctx);
            const uint32_t typeId = renderer::addons::editor::FindComponentTypeId(ctx.world, component);
            std::string parseError;
            const auto value = serialization::JsonParser::Parse(serializer.SerializeComponent(entity, typeId), parseError);
            call.state = std::make_shared<std::string>(
                "{\"entity\":" + entitySummary(entity) + ",\"component\":" +
                (parseError.empty() ? engine::mcp::JsonDump(value) : std::string("null")) + "}");
            return false;
        }});

    // -------------------------------------------------------- component_remove
    server.AddTool({"component_remove",
        "Removes a component from an entity, one undo step: the addable components, LightComponent, "
        "CameraComponent or ScriptList (all scripts). Transform, name and hierarchy stay. Needs 'Allow "
        "Scene Changes'.",
        R"j({"type":"object","required":["component"],"properties":{)j"
        R"j("id":{"type":"integer","description":"Stable id from scene_tree"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when id is missing"},)j"
        R"j("component":{"type":"string","description":"Component type, e.g. RigidBodyComponent"}}})j",
        [this, sceneEditBlocked, resolveEntity, entitySummary](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const EntityID entity = resolveEntity(call, "id", "name");
            if (!entity.IsValid())
            {
                call.Fail("entity not found (use scene_tree for ids)");
                return true;
            }
            const std::string component = call.ArgString("component");
            std::string error;
            if (!renderer::addons::editor::RemoveEditorComponent(ctx, entity, component, error))
            {
                call.Fail(error);
                return true;
            }
            call.state = std::make_shared<std::string>("{\"entity\":" + entitySummary(entity) +
                                                       ",\"removed\":" + JsonQuote(component) + "}");
            return false;
        }});

    // ---------------------------------------------------------- material_assign
    server.AddTool({"material_assign",
        "Gives entities a material asset (.mat from asset_list), like dropping the material on them in "
        "the editor: replaces all materials unless a zero-based submesh slot is specified, one undo step. Materials themselves are edited only "
        "in the material editor; to get a variant, the user copies the material there. Needs 'Allow "
        "Scene Changes'.",
        R"j({"type":"object","required":["path"],"properties":{)j"
        R"j("ids":{"type":"array","items":{"type":"integer"},"description":"Stable ids of the entities"},)j"
        R"j("name":{"type":"string","description":"One entity by name, used when ids is missing"},)j"
        R"j("slot":{"type":"integer","minimum":0,"description":"Zero-based submesh index"},)j"
        R"j("path":{"type":"string","description":"Material path relative to Assets, e.g. Materials/Rot.mat"}}})j",
        [this, sceneEditBlocked, resolveEntity, entitySummary](McpCall& call) {
            if (call.state)
            {
                if (call.FramesWaited() < kSettleFrames) return false;
                call.Finish(JsonResult(*static_cast<std::string*>(call.state.get())));
                return true;
            }
            if (const std::string blocked = sceneEditBlocked(); !blocked.empty())
            {
                call.Fail(blocked);
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            std::vector<EntityID> entities;
            if (const auto* ids = call.Args().Get("ids"); ids && ids->IsArray())
                for (const auto& id : ids->arrayVal)
                    if (id.IsNumber())
                        if (const EntityID e = renderer::addons::editor::ResolveEditorEntity(ctx, static_cast<EditorEntityId>(id.numVal)); e.IsValid())
                            entities.push_back(e);
            if (entities.empty())
                if (const EntityID e = resolveEntity(call, "id", "name"); e.IsValid())
                    entities.push_back(e);
            if (entities.empty())
            {
                call.Fail("no entity found (use scene_tree for ids)");
                return true;
            }
            const std::string relative = call.ArgString("path");
            const std::filesystem::path root = GetCurrentAssetRoot();
            std::error_code error;
            std::filesystem::path path = PathFromUtf8(relative);
            if (path.is_relative()) path = root / path;
            const auto canonical = std::filesystem::weakly_canonical(path, error);
            const auto inside = std::filesystem::relative(canonical, std::filesystem::weakly_canonical(root, error), error);
            if (relative.empty() || error || inside.empty() || *inside.begin() == ".." ||
                LowerAscii(PathToUtf8(canonical.extension())) != ".mat" || !std::filesystem::is_regular_file(canonical, error))
            {
                call.Fail("material not found in the project's Assets folder (a .mat file): " + relative);
                return true;
            }
            std::optional<uint32_t> slot;
            if (const auto* arg = call.Args().Get("slot"))
            {
                if (!arg->IsNumber() || !(arg->numVal >= 0 && arg->numVal < UINT32_MAX) ||
                    static_cast<uint32_t>(arg->numVal) != arg->numVal)
                {
                    call.Fail("slot must be a non-negative integer");
                    return true;
                }
                slot = static_cast<uint32_t>(arg->numVal);
            }
            if (!renderer::addons::editor::EditorActions(ctx).Material(entities, canonical, slot))
            {
                call.Fail("the material could not be assigned (see log_tail)");
                return true;
            }
            std::string items;
            for (const EntityID e : entities)
                items += (items.empty() ? "" : ",") + entitySummary(e);
            call.state = std::make_shared<std::string>("{\"material\":" + JsonQuote(relative) +
                                                       ",\"entities\":[" + items + "]}");
            return false;
        }});
}

} // namespace engine::app

#endif // KROM_EDITOR_HAS_IMGUI
