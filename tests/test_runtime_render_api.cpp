// Opt-in integration test of the krom.h render-environment functions against the
// real runtime: CreateEnvironmentFromHDR / SetActiveEnvironment, the weight of
// post-process volumes, BakeReflectionProbe and the shader preparation
// (WarmUpShaders, SetParallelShaderCompiles, ShaderCompilesPending). Start from
// the repository directory; the DX11 window stays hidden. Everything the test
// writes (shader cache, baked probes) goes to out/krom-render-api-test. The
// checks document the current behaviour of the wrapper, oddities included
// (marked "current behaviour").
#include "krom.h"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"
#include "addons/probes/ProbeComponents.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>

int main()
{
    using engine::math::Vec3;
    using engine::renderer::EnvironmentHandle;

    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
        if (!ok) ++failures;
    };

    const auto sourceRoot = std::filesystem::path(__FILE__).parent_path().parent_path();
    const auto demoAssets = sourceRoot / "projects/DemoProject/Assets";
    const auto scratch = sourceRoot / "out/krom-render-api-test";
    const auto assetRoot = scratch / "Assets";
    std::error_code ec;
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(assetRoot / "Textures", ec);
    std::filesystem::copy_file(demoAssets / "Textures/autumn_field_puresky_2k.hdr",
                               assetRoot / "Textures/sky.hdr",
                               std::filesystem::copy_options::overwrite_existing, ec);
    check(!ec && std::filesystem::exists(assetRoot / "Textures/sky.hdr"), "test setup: HDR copied to the scratch assets");

    // --- Before Graphics() --------------------------------------------------------
    check(!Krom::CreateEnvironmentFromHDR("Textures/sky.hdr").IsValid() &&
          !Krom::CreateEnvironmentFromHDR(nullptr).IsValid(),
          "CreateEnvironmentFromHDR before Graphics returns an invalid handle");
    Krom::SetActiveEnvironment(EnvironmentHandle::Invalid());
    check(true, "SetActiveEnvironment(invalid) before Graphics does nothing");
    check(!Krom::SetPostProcessWeight(NULL_LPENTITY, 0.5f) && Krom::GetPostProcessWeight(NULL_LPENTITY) == 0.0f,
          "SetPostProcessWeight before Graphics returns false, Get returns 0");
    check(!Krom::BakeReflectionProbe(NULL_LPENTITY, "RenderApiTest"),
          "BakeReflectionProbe before Graphics returns false (logs an error)");
    Krom::WarmUpShaders();
    Krom::SetParallelShaderCompiles(true);
    check(!Krom::ShaderCompilesPending(),
          "WarmUpShaders / SetParallelShaderCompiles before Graphics do nothing, nothing pending");

    Krom::SetShaderCacheDir(scratch / "shader-bin");
    Krom::SetAssetRoot(assetRoot);
    Krom::GraphicsConfig config{};
    config.backend = Krom::Renderer::DX11;
    config.visible = false;
    config.audioDevice = false;
    config.width = 64;
    config.height = 64;
    if (!Krom::Graphics(config))
        return 2;

    check(!Krom::ShaderCompilesPending(), "no shader compile pending after Graphics");

    // --- CreateEnvironmentFromHDR / SetActiveEnvironment ----------------------------
    check(!Krom::CreateEnvironmentFromHDR(nullptr).IsValid(), "CreateEnvironmentFromHDR(nullptr) is invalid");
    check(!Krom::CreateEnvironmentFromHDR("Textures/missing.hdr").IsValid(),
          "CreateEnvironmentFromHDR of a missing file is invalid");
    const EnvironmentHandle sky = Krom::CreateEnvironmentFromHDR("Textures/sky.hdr");
    check(sky.IsValid(), "CreateEnvironmentFromHDR of an HDR in the asset root is valid");
    const EnvironmentHandle skyNoIbl = Krom::CreateEnvironmentFromHDR("Textures/sky.hdr", 0.5f, false);
    check(skyNoIbl.IsValid() && skyNoIbl != sky,
          "a second CreateEnvironmentFromHDR of the same file makes a new environment (not cached)");
    Krom::SetActiveEnvironment(EnvironmentHandle::Invalid());
    Krom::SetActiveEnvironment(sky);
    check(true, "SetActiveEnvironment(valid) and (invalid) return");

    // --- Post-process volume weight ---------------------------------------------------
    const LPENTITY plain = Krom::CreateEntity("NoVolume");
    check(!Krom::SetPostProcessWeight(plain, 0.5f) && Krom::GetPostProcessWeight(plain) == 0.0f,
          "entity without a volume: Set returns false, Get returns 0");
    const LPENTITY volumeEntity = Krom::CreateEntity("Volume");
    Krom::AddComponent<engine::PostProcessVolumeComponent>(volumeEntity);
    check(Krom::GetPostProcessWeight(volumeEntity) == 1.0f, "a new volume has weight 1");
    check(Krom::SetPostProcessWeight(volumeEntity, 0.25f) && Krom::GetPostProcessWeight(volumeEntity) == 0.25f,
          "weight 0.25 round trip");
    check(Krom::SetPostProcessWeight(volumeEntity, 2.0f) && Krom::GetPostProcessWeight(volumeEntity) == 1.0f,
          "weight 2 is clamped to 1");
    check(Krom::SetPostProcessWeight(volumeEntity, -1.0f) && Krom::GetPostProcessWeight(volumeEntity) == 0.0f,
          "weight -1 is clamped to 0");
    (void)Krom::SetPostProcessWeight(volumeEntity, 0.5f);
    check(Krom::SetPostProcessWeight(volumeEntity, std::numeric_limits<float>::quiet_NaN()) &&
          Krom::GetPostProcessWeight(volumeEntity) == 0.0f, "weight NaN becomes 0");
    (void)Krom::SetPostProcessWeight(volumeEntity, 0.5f);
    check(Krom::SetPostProcessWeight(volumeEntity, std::numeric_limits<float>::infinity()) &&
          Krom::GetPostProcessWeight(volumeEntity) == 0.0f,
          "weight +infinity becomes 0, not 1 (current behaviour)");
    const LPENTITY doomedVolume = Krom::CreateEntity("DoomedVolume");
    Krom::AddComponent<engine::PostProcessVolumeComponent>(doomedVolume);
    (void)Krom::DestroyEntity(doomedVolume);
    check(!Krom::SetPostProcessWeight(doomedVolume, 0.5f) && Krom::GetPostProcessWeight(doomedVolume) == 0.0f,
          "destroyed entity: Set returns false, Get returns 0");

    // --- BakeReflectionProbe ------------------------------------------------------------
    check(!Krom::BakeReflectionProbe(NULL_LPENTITY, "RenderApiTest"), "BakeReflectionProbe(null) returns false");
    const LPENTITY probe = Krom::CreateEntity("Probe");
    Krom::SetPosition(probe, 0.0f, 1.0f, 0.0f);
    check(!Krom::BakeReflectionProbe(probe, "RenderApiTest"), "BakeReflectionProbe without a main camera returns false");
    const auto* probeComponent = Krom::GetComponent<engine::ReflectionProbeComponent>(probe);
    const uint64_t firstId = probeComponent ? probeComponent->probeId : 0u;
    check(probeComponent && firstId != 0u && !probeComponent->bakedDataPath.empty(),
          "a failed bake (no camera) still adds the probe component with id and data path (current behaviour)");
    const std::string failedPath = probeComponent ? probeComponent->bakedDataPath : std::string{};
    check(!failedPath.empty() && !std::filesystem::exists(assetRoot / failedPath),
          "a failed bake writes no file");

    // Scene to bake: floor, a cube, camera, sun.
    LPENTITY floor = Krom::CreateMesh("Floor");
    {
        LPSURFACE surface = Krom::CreateSurface(floor);
        const int a = Krom::AddVertex(surface, -5.0f, 0.0f, -5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
        const int b = Krom::AddVertex(surface,  5.0f, 0.0f, -5.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
        const int c = Krom::AddVertex(surface,  5.0f, 0.0f,  5.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f);
        const int d = Krom::AddVertex(surface, -5.0f, 0.0f,  5.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
        (void)Krom::AddTriangle(surface, a, c, b);
        (void)Krom::AddTriangle(surface, a, d, c);
    }
    const LPMATERIAL lit = Krom::CreateLitMaterial(nullptr, {0.8f, 0.8f, 0.8f, 1.0f}, 0.6f, 0.0f);
    check(Krom::SetMaterial(floor, lit), "test setup: lit floor");
    const LPENTITY camera = Krom::CreateCamera("Camera", {0.0f, 2.0f, 6.0f});
    Krom::LookAt(camera, Vec3{0.0f, 0.0f, 0.0f});
    Krom::CreateDirectionalLight("Sun", {0.0f, 5.0f, 5.0f}, {-45.0f, 30.0f, 0.0f});

    check(Krom::BakeReflectionProbe(probe, "RenderApiTest"), "BakeReflectionProbe with a main camera returns true");
    probeComponent = Krom::GetComponent<engine::ReflectionProbeComponent>(probe);
    check(probeComponent && probeComponent->probeId == firstId,
          "the probe id of the failed bake is kept");
    const std::string bakedPath = probeComponent ? probeComponent->bakedDataPath : std::string{};
    std::printf("INFO: baked data path '%s'\n", bakedPath.c_str());
    check(bakedPath == failedPath && bakedPath.rfind("Baked/RenderApiTest/", 0) == 0 &&
          bakedPath.size() > 7u && bakedPath.compare(bakedPath.size() - 7u, 7u, ".kprobe") == 0,
          "data path is Baked/<scene>/<id>.kprobe");
    check(std::filesystem::exists(assetRoot / bakedPath) && std::filesystem::file_size(assetRoot / bakedPath, ec) > 0u,
          "the baked probe file is written below the asset root");

    const LPENTITY probeWithComponent = Krom::CreateEntity("ProbeWithComponent");
    engine::ReflectionProbeComponent preset{};
    preset.probeId = 0x1234u;
    preset.resolution = 64u;
    Krom::AddComponent<engine::ReflectionProbeComponent>(probeWithComponent, preset);
    check(Krom::BakeReflectionProbe(probeWithComponent, nullptr),
          "BakeReflectionProbe of an entity with a probe component and a null scene name returns true");
    probeComponent = Krom::GetComponent<engine::ReflectionProbeComponent>(probeWithComponent);
    std::printf("INFO: null-scene data path '%s'\n", probeComponent ? probeComponent->bakedDataPath.c_str() : "");
    check(probeComponent && probeComponent->probeId == 0x1234u && probeComponent->resolution == 64u &&
          !probeComponent->bakedDataPath.empty() &&
          std::filesystem::exists(assetRoot / probeComponent->bakedDataPath),
          "an existing probe id and resolution are kept, the file is written");

    (void)Krom::DestroyEntity(probeWithComponent);
    check(!Krom::BakeReflectionProbe(probeWithComponent, "RenderApiTest"),
          "BakeReflectionProbe of a destroyed entity returns false");

    // --- Shader preparation -----------------------------------------------------------
    Krom::SetParallelShaderCompiles(false);
    Krom::WarmUpShaders();
    check(!Krom::ShaderCompilesPending(), "WarmUpShaders compiles on the calling thread, nothing pending");

    // With the parallel compiles on, shaders still missing from the (empty)
    // cache of the test compile on the pool while frames render.
    Krom::SetParallelShaderCompiles(true);
    const LPENTITY cube = Krom::CreateMesh("Cube");
    {
        LPSURFACE surface = Krom::CreateSurface(cube);
        const int a = Krom::AddVertex(surface, -0.5f, 0.5f, 0.0f);
        const int b = Krom::AddVertex(surface, 0.5f, 0.5f, 0.0f);
        const int c = Krom::AddVertex(surface, 0.0f, 1.5f, 0.0f);
        (void)Krom::AddTriangle(surface, a, b, c);
    }
    Krom::PBR pbr{};
    pbr.color = Krom::Color(0.2f, 0.4f, 0.9f, 1.0f);
    pbr.roughness = 0.3f;
    pbr.metallic = 1.0f;
    (void)Krom::SetPBR(cube, pbr);

    // The cache of the test starts empty, so a Debug build compiles every
    // variant of the scene here; that takes minutes, not frames.
    int frame = 0;
    int pendingFrames = 0;
    bool timedOut = false;
    const auto start = std::chrono::steady_clock::now();
    const int runResult = Krom::Run([&](float) {
        ++frame;
        if (Krom::ShaderCompilesPending())
            ++pendingFrames;
        if (frame >= 6 && !Krom::ShaderCompilesPending())
            Krom::Quit();
        if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5))
        {
            timedOut = true;
            Krom::Quit();
        }
    });
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("INFO: frames=%d, frames with pending compiles=%d, %.1f s\n", frame, pendingFrames, seconds);
    check(pendingFrames > 0, "the empty shader cache makes compiles run in the background");
    check(runResult == 0 && !timedOut, "frames render and the parallel compiles finish");
    check(!Krom::ShaderCompilesPending(), "nothing pending at the end");
    Krom::SetParallelShaderCompiles(false);

    Krom::Shutdown();
    check(!Krom::ShaderCompilesPending(), "nothing pending after Shutdown");
    std::filesystem::remove_all(scratch, ec);
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
