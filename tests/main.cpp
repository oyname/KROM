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
    if (argc > 1 && std::strcmp(argv[1], "--probes") == 0)
        return RunProbeTests();
    if (argc > 1 && std::strcmp(argv[1], "--gi") == 0)
        return RunGiTests();
    if (argc > 1 && std::strcmp(argv[1], "--cutout") == 0)
        return RunAlphaCutoutTests();
    if (argc > 1 && std::strcmp(argv[1], "--hiz") == 0)
        return RunHiZTests();
    if (argc > 1 && std::strcmp(argv[1], "--gpudraw") == 0)
        return RunGpuDrawTests();

    std::fprintf(stdout, "TAP version 14\n");
    std::fprintf(stdout, "# KROM Engine Tests\n");

    int failures = 0;
    failures += RunECSTests();
    failures += RunJobsTests();
    failures += RunRendererTests();
    failures += RunRenderGraphTests();
    failures += RunPlatformTests();
    failures += RunSerializationTests();
    failures += RunAssetsCollisionTests();
    failures += RunEventTests();
    failures += RunModuleSystemTests();
    failures += RunAnimationTests();
    failures += RunPrefabTests();
    failures += RunGltfImporterTests();
    failures += RunScriptTests();
    failures += RunScriptModuleTests();
    failures += RunTextTests();
    failures += RunParticleTests();
    failures += RunProbeTests();
    failures += RunPostProcessTests();
    failures += RunUiTests();
    failures += RunEditorCommandTests();
    failures += RunEditorCloseTests();
    failures += RunGiTests();
    failures += RunHiZTests();
    failures += RunGpuDrawTests();
    failures += RunMeshletTests();
    failures += RunAlphaCutoutTests();
    failures += RunMcpTests();
    failures += RunEditorAssistantTests();
    failures += RunAiAgentTests();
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
