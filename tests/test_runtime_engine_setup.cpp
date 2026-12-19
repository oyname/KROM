// Opt-in integration test of the engine setup inside Krom::Graphics(): the
// component registration, the render features chosen by GraphicsConfig
// (GTAO, contact shadows, GI, Forward+) and the tonemap material. Two modes:
//   krom_engine_setup_tests            features off; Graphics() again after Shutdown()
//   krom_engine_setup_tests on         features on (Forward+)
//   krom_engine_setup_tests noassets   Graphics() without an asset root
// Append vulkan after the mode to run with Vulkan instead of DX11. The checks
// document the current behaviour of the wrapper, oddities included (marked
// "current behaviour").
#include "krom.h"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/camera/CameraComponents.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"
#include "addons/probes/ProbeComponents.hpp"
#include "addons/script/ScriptList.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

int g_failures = 0;
int g_backend = Krom::Renderer::DX11;
void Check(bool ok, const char* message)
{
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
    if (!ok) ++g_failures;
}

Krom::GraphicsConfig HiddenConfig()
{
    Krom::GraphicsConfig config{};
    config.backend = g_backend;
    config.visible = false;
    config.audioDevice = false;
    config.width = 64;
    config.height = 64;
    return config;
}

// A lit triangle, a camera and a sun; renders the given number of frames.
bool RenderFrames(int frames)
{
    const LPENTITY mesh = Krom::CreateMesh("Triangle");
    LPSURFACE surface = Krom::CreateSurface(mesh);
    const int a = Krom::AddVertex(surface, -1.0f, 0.0f, 0.0f);
    const int b = Krom::AddVertex(surface, 1.0f, 0.0f, 0.0f);
    const int c = Krom::AddVertex(surface, 0.0f, 1.5f, 0.0f);
    (void)Krom::AddTriangle(surface, a, b, c);
    (void)Krom::SetMaterial(mesh, Krom::CreateLitMaterial(nullptr, {0.8f, 0.5f, 0.2f, 1.0f}, 0.5f, 0.0f));
    const LPENTITY camera = Krom::CreateCamera("Camera", {0.0f, 1.0f, 5.0f});
    Krom::LookAt(camera, engine::math::Vec3{0.0f, 0.5f, 0.0f});
    Krom::CreateDirectionalLight();
    int frame = 0;
    const int result = Krom::Run([&](float) {
        if (++frame >= frames)
            Krom::Quit();
    });
    return result == 0 && frame == frames;
}

void CheckComponents(const char* label)
{
    const auto& registry = Krom::GetComponentRegistry();
    std::printf("INFO: %s: %zu registered component types\n", label, registry.Count());
    Check(registry.Get<engine::NameComponent>() && registry.Get<engine::TransformComponent>() &&
          registry.Get<engine::MeshComponent>() && registry.Get<engine::CameraComponent>() &&
          registry.Get<engine::LightComponent>() && registry.Get<engine::AnimationPlayerComponent>() &&
          registry.Get<engine::script::ScriptList>() && registry.Get<engine::ReflectionProbeComponent>() &&
          registry.Get<engine::PostProcessVolumeComponent>(),
          "core, mesh, camera, light, animation, script, probe and post-process components are registered");
}

int RunFeatureMode(const std::filesystem::path& sourceRoot)
{
    Krom::SetAssetRoot(sourceRoot / "projects/DemoProject/Assets");
    Check(Krom::GetComponentRegistry().Count() == 0u, "no components registered before Graphics");

    // --- Features off ---------------------------------------------------------------
    Krom::GraphicsConfig off = HiddenConfig();
    off.enableGtao = false;
    off.enableContactShadows = false;
    off.enableGlobalIllumination = false;
    off.enableForwardPlus = false;
    Check(Krom::Graphics(off), "Graphics with GTAO, contact shadows, GI and Forward+ off");
    CheckComponents("off");
    const size_t componentCount = Krom::GetComponentRegistry().Count();
    Krom::SetGtaoEnabled(true);
    Krom::SetContactShadowsEnabled(true);
    Krom::SetGlobalIlluminationEnabled(true);
    Check(!Krom::GetGtaoEnabled() && !Krom::GetContactShadowsEnabled() && !Krom::GetGlobalIlluminationEnabled(),
          "without their features GTAO, contact shadows and GI cannot be switched on");
    Krom::SetSsrEnabled(false);
    const bool ssrOff = !Krom::GetSsrEnabled();
    Krom::SetSsrEnabled(true);
#ifdef KROM_NO_SSR
    Check(ssrOff && !Krom::GetSsrEnabled(), "SSR stays off when omitted from the build");
#else
    Check(ssrOff && Krom::GetSsrEnabled(), "SSR is registered and can be switched");
#endif
    Krom::SetReflectionProbesEnabled(true);
    Check(Krom::GetMsaa() >= 1u, "MSAA readable");
    Check(RenderFrames(4), "four frames render with the features off (tonemap material present)");
    Krom::Shutdown();

    // Graphics() after Shutdown(): the render system keeps its features, so the
    // second registration fails.
    Krom::GraphicsConfig again = HiddenConfig();
    Check(!Krom::Graphics(again),
          "Graphics again after Shutdown fails (features registered twice, current behaviour)");
    Check(Krom::GetComponentRegistry().Count() == componentCount,
          "components are not registered twice after Shutdown");
    Krom::Shutdown();
    return 0;
}

int RunFeaturesOnMode(const std::filesystem::path& sourceRoot)
{
    Krom::SetAssetRoot(sourceRoot / "projects/DemoProject/Assets");
    Krom::GraphicsConfig on = HiddenConfig();
    on.enableGtao = true;
    on.enableContactShadows = true;
    on.enableGlobalIllumination = true;
    on.enableForwardPlus = true;
    Check(Krom::Graphics(on), "Graphics with GTAO, contact shadows, GI and Forward+ on");
    CheckComponents("on");
    Krom::SetGtaoEnabled(true);
    Krom::SetContactShadowsEnabled(true);
    Krom::SetGlobalIlluminationEnabled(true);
#ifdef KROM_NO_GTAO
    Check(!Krom::GetGtaoEnabled(), "GTAO omitted");
#else
    Check(Krom::GetGtaoEnabled(), "GTAO on");
#endif
#ifdef KROM_NO_CONTACT_SHADOWS
    Check(!Krom::GetContactShadowsEnabled(), "contact shadows omitted");
#else
    Check(Krom::GetContactShadowsEnabled(), "contact shadows on");
#endif
#ifdef KROM_NO_SURFACE_CACHE
    Check(!Krom::GetGlobalIlluminationEnabled(), "GI omitted");
#else
    Check(Krom::GetGlobalIlluminationEnabled(), "GI on");
#endif
    Krom::SetGtaoEnabled(false);
    Krom::SetContactShadowsEnabled(false);
    Krom::SetGlobalIlluminationEnabled(false);
    Check(!Krom::GetGtaoEnabled() && !Krom::GetContactShadowsEnabled() && !Krom::GetGlobalIlluminationEnabled(),
          "and off again");
    Krom::SetGtaoEnabled(true);
    Krom::SetContactShadowsEnabled(true);
    Krom::SetGlobalIlluminationEnabled(true);
    Check(RenderFrames(4), "four frames render with all features on (Forward+)");
    Krom::Shutdown();
    return 0;
}

int RunNoAssetsMode()
{
    Krom::GraphicsConfig config = HiddenConfig();
    Check(Krom::GetAssetRoot().empty(), "no asset root set");
    Check(Krom::Graphics(config), "Graphics without an asset root succeeds (tonemap material skipped)");
    CheckComponents("noassets");
    Check(RenderFrames(3), "three frames render without an asset root");
    Krom::Shutdown();
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const auto sourceRoot = std::filesystem::path(__FILE__).parent_path().parent_path();
    if (argc > 2 && std::strcmp(argv[2], "vulkan") == 0)
        g_backend = Krom::Renderer::Vulkan;
    const char* mode = argc > 1 ? argv[1] : "";
    const int result = std::strcmp(mode, "noassets") == 0 ? RunNoAssetsMode()
                     : std::strcmp(mode, "on") == 0       ? RunFeaturesOnMode(sourceRoot)
                                                          : RunFeatureMode(sourceRoot);
    std::printf("%d failure(s)\n", g_failures);
    return result != 0 ? result : (g_failures == 0 ? 0 : 1);
}
