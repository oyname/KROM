// =============================================================================
// KROM Engine - tests/main.cpp
// Test-Runner: ruft alle Test-Suiten auf, gibt Gesamt-Exit-Code zurück.
// =============================================================================
#include "TestFramework.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32)
#include <unistd.h>
#endif

// Forward-Deklarationen der Suite-Runner
int RunECSTests();
int RunJobsTests();
int RunEditorViewportTests();
int RunRendererTests();
int RunRenderGraphTests();
int RunPlatformTests();
int RunSerializationTests();
int RunAssetsCollisionTests();
int RunEventTests();
int RunModuleSystemTests();
int RunAnimationTests();
int RunPrefabTests();
int RunGltfImporterTests();
int RunScriptTests();
int RunMeshletTests();
int RunAlphaCutoutTests();
int RunScriptModuleTests();
int RunTextTests();
int RunParticleTests();
int RunSprite2DTests();
int RunCollision2DTests();
#if defined(KROM_TESTS_HAVE_PHYSICS2D)
int RunPhysics2DTests();
#endif
int RunEditor2DTests();
int RunProbeTests();
int RunPostProcessTests();
int RunUiTests();
int RunEditorCommandTests();
int RunEditorCloseTests();
int RunGiTests();
int RunHiZTests();
int RunGpuDrawTests();
int RunMcpTests();
int RunEditorAssistantTests();
int RunAiAgentTests();
#if defined(KROM_TESTS_HAVE_PHYSICS)
int RunPhysicsTests();
#endif
#if defined(KROM_TESTS_HAVE_AUDIO)
int RunAudioTests();
#endif
int RunECSReadPhaseDeathTest(const char* caseName);
#if defined(_WIN32)
int RunToolProcessChild(const char* mode);
#endif

int main(int argc, char** argv)
{
#if defined(_WIN32)
    if (argv != nullptr && argv[0] != nullptr && argv[0][0] != '\0')
        _putenv_s("KROM_TEST_BINARY", argv[0]);
#else
    if (argv != nullptr && argv[0] != nullptr && argv[0][0] != '\0')
        setenv("KROM_TEST_BINARY", argv[0], 1);
#endif

    const char* deathCase = std::getenv("KROM_ECS_DEATH_TEST");
    if (deathCase != nullptr && deathCase[0] != '\0')
        return RunECSReadPhaseDeathTest(deathCase);
#if defined(_WIN32)
    if (argc > 1 && std::strncmp(argv[1], "--tool-process-", 15) == 0)
        return RunToolProcessChild(argv[1]);
#endif
#if defined(KROM_TESTS_HAVE_EDITOR)
    if (argc > 1 && std::strcmp(argv[1], "--editor-workflows") == 0)
    {
        int failed = RunAssetsCollisionTests();
#if defined(KROM_TESTS_HAVE_RENDERER)
        failed += RunEditorViewportTests();
#endif
        failed += RunPrefabTests();
        failed += RunEditorCommandTests();
        return failed;
    }
#endif
#if defined(KROM_TESTS_HAVE_PROBES)
    if (argc > 1 && std::strcmp(argv[1], "--probes") == 0)
        return RunProbeTests();
#endif
#if defined(KROM_TESTS_HAVE_GI)
    if (argc > 1 && std::strcmp(argv[1], "--gi") == 0)
        return RunGiTests();
#endif
#if defined(KROM_TESTS_HAVE_PARTICLES)
    if (argc > 1 && std::strcmp(argv[1], "--particles") == 0)
        return RunParticleTests();
#endif
#if defined(KROM_TESTS_HAVE_SPRITE2D)
    if (argc > 1 && std::strcmp(argv[1], "--2d") == 0)
    {
        int failed = RunSprite2DTests();
        failed += RunCollision2DTests();
#if defined(KROM_TESTS_HAVE_PHYSICS2D)
        failed += RunPhysics2DTests();
#endif
#if defined(KROM_TESTS_HAVE_EDITOR2D)
        failed += RunEditor2DTests();
#endif
        return failed;
    }
#endif
#if defined(KROM_TESTS_HAVE_CUTOUT)
    if (argc > 1 && std::strcmp(argv[1], "--cutout") == 0)
        return RunAlphaCutoutTests();
#endif
#if defined(KROM_TESTS_HAVE_HIZ)
    if (argc > 1 && std::strcmp(argv[1], "--hiz") == 0)
        return RunHiZTests();
#endif
#if defined(KROM_TESTS_HAVE_GPU_DRAW)
    if (argc > 1 && std::strcmp(argv[1], "--gpudraw") == 0)
        return RunGpuDrawTests();
#endif

    std::fprintf(stdout, "TAP version 14\n");
    std::fprintf(stdout, "# KROM Engine Tests\n");

    int failures = 0;
    failures += RunECSTests();
    failures += RunJobsTests();
#if defined(KROM_TESTS_HAVE_RENDERER)
    failures += RunRendererTests();
#endif
    failures += RunRenderGraphTests();
    failures += RunPlatformTests();
    failures += RunSerializationTests();
    failures += RunAssetsCollisionTests();
    failures += RunEventTests();
    failures += RunModuleSystemTests();
    failures += RunAnimationTests();
#if defined(KROM_TESTS_HAVE_EDITOR)
    failures += RunPrefabTests();
#endif
    failures += RunGltfImporterTests();
    failures += RunScriptTests();
#if defined(KROM_TESTS_HAVE_EDITOR)
    failures += RunScriptModuleTests();
#endif
    failures += RunTextTests();
#if defined(KROM_TESTS_HAVE_PARTICLES)
    failures += RunParticleTests();
#endif
#if defined(KROM_TESTS_HAVE_SPRITE2D)
    failures += RunSprite2DTests();
    failures += RunCollision2DTests();
#endif
#if defined(KROM_TESTS_HAVE_PHYSICS2D)
    failures += RunPhysics2DTests();
#endif
#if defined(KROM_TESTS_HAVE_EDITOR2D)
    failures += RunEditor2DTests();
#endif
#if defined(KROM_TESTS_HAVE_PROBES)
    failures += RunProbeTests();
#endif
    failures += RunPostProcessTests();
    failures += RunUiTests();
#if defined(KROM_TESTS_HAVE_EDITOR)
    failures += RunEditorCommandTests();
#endif
#if defined(KROM_TESTS_HAVE_EDITOR)
    failures += RunEditorCloseTests();
#endif
#if defined(KROM_TESTS_HAVE_GI)
    failures += RunGiTests();
#endif
#if defined(KROM_TESTS_HAVE_HIZ)
    failures += RunHiZTests();
#endif
#if defined(KROM_TESTS_HAVE_GPU_DRAW)
    failures += RunGpuDrawTests();
#endif
    failures += RunMeshletTests();
#if defined(KROM_TESTS_HAVE_CUTOUT)
    failures += RunAlphaCutoutTests();
#endif
#if defined(KROM_TESTS_HAVE_EDITOR)
    failures += RunMcpTests();
#endif
#if defined(KROM_TESTS_HAVE_EDITOR)
    failures += RunEditorAssistantTests();
#endif
#if defined(KROM_TESTS_HAVE_EDITOR)
    failures += RunAiAgentTests();
#endif
#if defined(KROM_TESTS_HAVE_PHYSICS)
    failures += RunPhysicsTests();
#endif
#if defined(KROM_TESTS_HAVE_AUDIO)
    failures += RunAudioTests();
#endif

    if (failures == 0)
        std::fprintf(stdout, "\n# ALL TESTS PASSED\n");
    else
        std::fprintf(stdout, "\n# FAILURES: %d suite(s) had failures\n", failures);

    (void)argc;
    return failures == 0 ? 0 : 1;
}
