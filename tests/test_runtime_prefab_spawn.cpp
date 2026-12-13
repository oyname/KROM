// Opt-in integration test of the prefab spawn of the krom.h wrapper against the
// real runtime: the export warm-up SpawnShaderWarmupAssets (every prefab without
// scripts and one cube per .mat below the asset root, in front of the main
// camera; prefab cameras do not take over) and the script spawn it shares the
// code with (ctx.InstantiatePrefab, scripts attached). Uses its own asset root
// in out/krom-prefab-spawn-test. Start from the repository directory; the DX11
// window stays hidden. The checks document the current behaviour of the
// wrapper, oddities included (marked "current behaviour").
#include "krom.h"
#include "addons/camera/CameraComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/script/ComponentScript.hpp"
#include "addons/script/ScriptList.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace {

using engine::math::Vec3;

int g_counterUpdates = 0;          // OnUpdate calls of WarmupCounter scripts
LPENTITY g_scriptSpawnRoot = NULL_LPENTITY;
bool g_scriptSpawnDone = false;

// Script of the scripted prefab: counts its updates.
class WarmupCounter final : public engine::script::ComponentScript
{
public:
    void OnUpdate(engine::script::IScriptContext&) override { ++g_counterUpdates; }
};

// Spawns the scripted prefab once through the script context.
class Spawner final : public engine::script::ComponentScript
{
public:
    void OnUpdate(engine::script::IScriptContext& ctx) override
    {
        if (g_scriptSpawnDone)
            return;
        g_scriptSpawnDone = true;
        g_scriptSpawnRoot = ctx.InstantiatePrefab("Prefabs/b_scripted.prefab", Vec3{10.0f, 0.0f, 0.0f});
    }
};

bool Near(float a, float b, float tolerance = 1.0e-3f) { return std::fabs(a - b) <= tolerance; }
bool NearVec(const Vec3& a, const Vec3& b, float tolerance = 1.0e-3f)
{
    return Near(a.x, b.x, tolerance) && Near(a.y, b.y, tolerance) && Near(a.z, b.z, tolerance);
}

void WriteFile(const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

// Root record plus a mesh child; extra goes into the root record.
std::string PrefabJson(const char* rootName, const char* rootExtra)
{
    char buffer[2048];
    std::snprintf(buffer, sizeof(buffer), R"({
  "type": "KromPrefab", "version": 2, "name": "%s", "rootIndex": 0,
  "records": [
    {"id": "r0", "name": "%s", "parentIndex": -1,
     "localPosition": [0, 0, 0], "localRotation": [0, 0, 0, 1], "localScale": [1, 1, 1],
     "active": true, "addBounds": false, "addObb": false%s},
    {"id": "r1", "name": "%sMesh", "parentIndex": 0,
     "localPosition": [0, 0, 0], "localRotation": [0, 0, 0, 1], "localScale": [1, 1, 1],
     "meshVisible": true, "castShadows": true, "receiveShadows": true, "layerMask": 1,
     "meshAssetPath": "Models/cubue2.glb#mesh/0",
     "active": true, "addBounds": true, "boundsCenterLocal": [0, 0, 0], "boundsExtentsLocal": [1, 1, 1],
     "addObb": false}
  ]
})", rootName, rootName, rootExtra, rootName);
    return buffer;
}

std::string MaterialText(const char* color)
{
    return std::string("template pbr-lit\nbaseColorFactor ") + color +
           "\nmetallicFactor 0\nroughnessFactor 0.5\n";
}

std::vector<LPENTITY> EntitiesNamed(const char* name)
{
    std::vector<LPENTITY> result;
    Krom::GetWorld().ForEachAlive([&](LPENTITY entity) {
        const char* entityName = Krom::GetName(entity);
        if (entityName && std::string(entityName) == name)
            result.push_back(entity);
    });
    return result;
}

Vec3 WorldPosition(LPENTITY entity)
{
    const auto* world = Krom::GetComponent<engine::WorldTransformComponent>(entity);
    return world ? world->position : Vec3{-999.0f, -999.0f, -999.0f};
}

size_t ScriptCount(LPENTITY entity)
{
    const auto* list = Krom::GetComponent<engine::script::ScriptList>(entity);
    return list ? list->Count() : 0u;
}

// Entries of the script list with a script object (name-only entries have none).
size_t LiveScriptCount(LPENTITY entity)
{
    const auto* list = Krom::GetComponent<engine::script::ScriptList>(entity);
    size_t count = 0u;
    if (list)
        for (const auto& instance : list->Instances())
            count += instance.script ? 1u : 0u;
    return count;
}

} // namespace

int main()
{
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
        if (!ok) ++failures;
    };

    const auto sourceRoot = std::filesystem::path(__FILE__).parent_path().parent_path();
    const auto scratch = sourceRoot / "out/krom-prefab-spawn-test";
    const auto assetRoot = scratch / "Assets";
    const auto emptyRoot = scratch / "Empty";
    std::error_code ec;
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(assetRoot / "Models", ec);
    std::filesystem::create_directories(emptyRoot, ec);
    std::filesystem::copy_file(sourceRoot / "projects/DemoProject/Assets/Models/cubue2.glb",
                               assetRoot / "Models/cubue2.glb",
                               std::filesystem::copy_options::overwrite_existing, ec);
    WriteFile(assetRoot / "Prefabs/a_camera.prefab",
              PrefabJson("CamRoot", R"(, "camera": {"isMain": true})"));
    WriteFile(assetRoot / "Prefabs/b_scripted.prefab",
              PrefabJson("ScriptedRoot", R"(, "scripts": [{"class": "WarmupCounter"}])"));
    WriteFile(assetRoot / "Prefabs/sub/c_plain.prefab", PrefabJson("PlainRoot", ""));
    WriteFile(assetRoot / "Prefabs/z_broken.prefab", "this is not json");
    WriteFile(assetRoot / "Prefabs/readme.txt", "not an asset");
    WriteFile(assetRoot / "Materials/red.mat", MaterialText("1 0 0 1"));
    WriteFile(assetRoot / "Materials/sub/green.mat", MaterialText("0 1 0 1"));
    check(!ec && std::filesystem::exists(assetRoot / "Models/cubue2.glb"), "test setup: scratch asset root");

    // --- Before Graphics() --------------------------------------------------------
    Krom::SetAssetRoot(assetRoot);
    check(Krom::SpawnShaderWarmupAssets() == 0, "SpawnShaderWarmupAssets before Graphics returns 0");

    Krom::SetShaderCacheDir(scratch / "shader-bin");
    Krom::GraphicsConfig config{};
    config.backend = Krom::Renderer::DX11;
    config.visible = false;
    config.audioDevice = false;
    config.width = 64;
    config.height = 64;
    if (!Krom::Graphics(config))
        return 2;
    Krom::RegisterScriptClass<WarmupCounter>("WarmupCounter");
    Krom::RegisterScriptClass<Spawner>("Spawner");

    // --- Asset root without prefabs or materials ----------------------------------
    Krom::SetAssetRoot(emptyRoot);
    check(Krom::SpawnShaderWarmupAssets() == 0, "an asset root without .prefab / .mat spawns nothing");
    Krom::SetAssetRoot(assetRoot);

    // --- Without a main camera: everything at the origin ----------------------------
    const int spawnedNoCamera = Krom::SpawnShaderWarmupAssets();
    std::printf("INFO: spawned without camera: %d\n", spawnedNoCamera);
    check(spawnedNoCamera == 5, "3 prefabs + 2 materials spawned, the broken prefab and the .txt skipped");
    const std::vector<LPENTITY> camRoots = EntitiesNamed("CamRoot");
    const std::vector<LPENTITY> plainRoots = EntitiesNamed("PlainRoot");
    const std::vector<LPENTITY> scriptedRoots = EntitiesNamed("ScriptedRoot");
    const std::vector<LPENTITY> materialCubes = EntitiesNamed("__WarmupMaterial");
    check(camRoots.size() == 1u && plainRoots.size() == 1u && scriptedRoots.size() == 1u,
          "every prefab is instantiated once, also the one in a subfolder");
    check(materialCubes.size() == 2u, "one cube per .mat, also the one in a subfolder");
    bool allAtOrigin = true;
    for (const auto* list : {&camRoots, &plainRoots, &scriptedRoots, &materialCubes})
        for (const LPENTITY entity : *list)
            allAtOrigin = allAtOrigin && NearVec(WorldPosition(entity), Vec3{0.0f, 0.0f, 0.0f});
    check(allAtOrigin, "without a main camera everything is placed at the origin");
    check(!scriptedRoots.empty() && ScriptCount(scriptedRoots[0]) == 1u && LiveScriptCount(scriptedRoots[0]) == 0u,
          "the warm-up instantiates prefabs without script objects (a name-only entry stays, current behaviour)");
    const auto* prefabCamera = camRoots.empty() ? nullptr : Krom::GetComponent<engine::CameraComponent>(camRoots[0]);
    check(prefabCamera && !prefabCamera->isMainCamera, "a camera inside a prefab is not the main camera");
    check(!camRoots.empty() && Krom::GetMainCamera() == camRoots[0],
          "GetMainCamera then falls back to the prefab camera (no camera is main, current behaviour)");

    LPMESH cubeMesh = NULL_MESH;
    bool cubesShareMesh = materialCubes.size() == 2u;
    std::vector<LPMATERIAL> cubeMaterials;
    for (const LPENTITY cube : materialCubes)
    {
        const auto* mesh = Krom::GetComponent<engine::MeshComponent>(cube);
        const auto* material = Krom::GetComponent<engine::MaterialComponent>(cube);
        if (!mesh || !material || !material->material.IsValid())
        {
            cubesShareMesh = false;
            continue;
        }
        if (!cubeMesh.IsValid())
            cubeMesh = mesh->mesh;
        cubesShareMesh = cubesShareMesh && mesh->mesh == cubeMesh;
        cubeMaterials.push_back(material->material);
    }
    check(cubesShareMesh && cubeMesh.IsValid(), "the material cubes of one call share one cube mesh");
    check(cubeMaterials.size() == 2u && cubeMaterials[0] != cubeMaterials[1], "each cube has its own material");
    const LPMATERIAL redLoaded = Krom::LoadMaterial("Materials/red.mat");
    const LPMATERIAL greenLoaded = Krom::LoadMaterial("Materials/sub/green.mat");
    check(redLoaded.IsValid() && greenLoaded.IsValid() && cubeMaterials.size() == 2u &&
          cubeMaterials[0] != redLoaded && cubeMaterials[0] != greenLoaded &&
          cubeMaterials[1] != redLoaded && cubeMaterials[1] != greenLoaded,
          "the cube material components hold runtime handles, not the LoadMaterial handles (current behaviour)");

    for (const auto* list : {&camRoots, &plainRoots, &scriptedRoots, &materialCubes})
        for (const LPENTITY entity : *list)
            (void)Krom::DestroyEntity(entity);

    // --- With a main camera: in front of it, the camera stays main -------------------
    const LPENTITY camera = Krom::CreateCamera("Camera", {0.0f, 2.0f, 6.0f});
    Krom::LookAt(camera, Vec3{0.0f, 0.0f, 0.0f});
    Krom::CreateDirectionalLight("Sun", {0.0f, 5.0f, 5.0f}, {-45.0f, 30.0f, 0.0f});
    const int spawnedWithCamera = Krom::SpawnShaderWarmupAssets();
    check(spawnedWithCamera == 5, "second call spawns the same 5 objects again");
    check(Krom::GetMainCamera() == camera, "the main camera stays main after a prefab camera was spawned");
    const auto* mainCamera = Krom::GetComponent<engine::CameraComponent>(camera);
    check(mainCamera && mainCamera->isMainCamera, "isMainCamera of the main camera is still set");

    const Vec3 toTarget = Vec3{0.0f, -2.0f, -6.0f};
    const float length = std::sqrt(toTarget.x * toTarget.x + toTarget.y * toTarget.y + toTarget.z * toTarget.z);
    const Vec3 expected{0.0f, 2.0f + toTarget.y / length * 4.0f, 6.0f + toTarget.z / length * 4.0f};
    const std::vector<LPENTITY> camRoots2 = EntitiesNamed("CamRoot");
    const std::vector<LPENTITY> materialCubes2 = EntitiesNamed("__WarmupMaterial");
    const Vec3 prefabPos = camRoots2.empty() ? Vec3{} : WorldPosition(camRoots2[0]);
    const Vec3 cubePos = materialCubes2.empty() ? Vec3{} : WorldPosition(materialCubes2[0]);
    std::printf("INFO: expected (%.3f %.3f %.3f) prefab (%.3f %.3f %.3f) cube (%.3f %.3f %.3f)\n",
                expected.x, expected.y, expected.z, prefabPos.x, prefabPos.y, prefabPos.z,
                cubePos.x, cubePos.y, cubePos.z);
    check(camRoots2.size() == 1u && NearVec(prefabPos, expected, 1.0e-2f),
          "prefabs are placed 4 units in front of the main camera");
    check(materialCubes2.size() == 2u && NearVec(cubePos, expected, 1.0e-2f),
          "material cubes are placed 4 units in front of the main camera");
    const auto* bounds = materialCubes2.empty() ? nullptr : Krom::GetComponent<engine::BoundsComponent>(materialCubes2[0]);
    check(bounds != nullptr, "material cubes have bounds right after the call");

    // --- Frames: warm-up scripts stay off, a script spawn attaches scripts ------------
    const LPENTITY spawnerEntity = Krom::CreateEntity("SpawnerEntity");
    check(Krom::AddScript(spawnerEntity, "Spawner"), "test setup: spawner script");
    int frame = 0;
    int countAfterWarmupFrames = -1;
    const int runResult = Krom::Run([&](float) {
        ++frame;
        if (frame == 4)
            countAfterWarmupFrames = g_counterUpdates;
        if (frame == 8)
            Krom::Quit();
    });
    std::printf("INFO: counter updates %d (at frame 4: %d)\n", g_counterUpdates, countAfterWarmupFrames);
    check(runResult == 0 && frame == 8, "eight frames render with the warm-up objects");
    check(g_scriptSpawnDone && Krom::IsAlive(g_scriptSpawnRoot), "ctx.InstantiatePrefab spawns the scripted prefab");
    check(LiveScriptCount(g_scriptSpawnRoot) == 1u, "the script spawn attaches the prefab's script");
    check(g_counterUpdates <= frame - 1 && countAfterWarmupFrames <= 3,
          "only the script-spawned copy runs its script (at most one update per frame after the spawn)");
    check(g_counterUpdates > 0, "the script of the script-spawned prefab runs");
    check(NearVec(WorldPosition(g_scriptSpawnRoot), Vec3{10.0f, 0.0f, 0.0f}), "the script spawn is at its position");
    bool warmupScriptless = true;
    for (const LPENTITY entity : EntitiesNamed("ScriptedRoot"))
        if (entity != g_scriptSpawnRoot)
            warmupScriptless = warmupScriptless && LiveScriptCount(entity) == 0u;
    check(warmupScriptless && EntitiesNamed("ScriptedRoot").size() == 2u,
          "the warm-up copy of the scripted prefab still has no script");

    Krom::Shutdown();
    std::filesystem::remove_all(scratch, ec);
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
