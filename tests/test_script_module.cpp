#include "TestFramework.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/script/ScriptModuleApi.hpp"
#include "addons/script/ScriptList.hpp"
#include "addons/script/ScriptSerialization.hpp"
#include "serialization/SceneSerializer.hpp"
#include "ecs/World.hpp"
#include "ecs/Components.hpp"
#include "app/editor/ScriptModuleHost.hpp"
#include "core/PathUtf8.hpp"
#include "platform/DynamicModule.hpp"
#include "BuildTargetNames.hpp"
#include <filesystem>
#include <fstream>
#include <cmath>
#include <chrono>
#include <cstdio>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#ifdef KROM_TESTS_HAVE_SCRIPT_MODULES
namespace {
using engine::renderer::addons::editor::Translate;
using engine::renderer::addons::editor::TranslateWithValue;

// Fixture modules are built next to krom_tests: bin/ with Ninja, bin/<config>/
// with Visual Studio. Locate them through the running executable.
std::filesystem::path TestBinDir()
{
#ifdef _WIN32
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return std::filesystem::path(path).parent_path();
#else
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#endif
}

// script_module_fixture.dll / script_module_fixture.so
std::filesystem::path Module(const std::filesystem::path& directory, const std::string& name)
{
    return directory / engine::PathFromUtf8(name + engine::app::build::ModuleSuffix);
}

std::string StaticLibrary(const std::string& name)
{
    return std::string(engine::app::build::StaticLibraryPrefix) + name + engine::app::build::StaticLibrarySuffix;
}

bool moduleLogged = false;
void CaptureModuleLog(engine::LogLevel, const char*) { moduleLogged = true; }

void TestDllComponentAccess(test::TestContext& ctx)
{
    using namespace engine;
    using namespace engine::script;
    ecs::ComponentMetaRegistry meta;
    RegisterCoreComponents(meta);
    ecs::RegisterComponent<ScriptList>(meta, "ScriptList");
    ecs::World world(meta);
    const auto entity = world.CreateEntity();
    world.Add<TransformComponent>(entity);
    auto& list = world.Add<ScriptList>(entity);
    list.AddNameOnly("ModuleFixture", "Custom instance");
    ScriptFieldValue speed;
    speed.type = ScriptFieldType::Float;
    speed.floatValue = 3.f;
    list.Instances_Mutable()[0].fieldValues["speed"] = speed;

    for (int iteration = 0; iteration < 2; ++iteration)
    {
        std::string loadError;
        void* dll = platform::LoadDynamicModule(Module(TestBinDir(), "script_module_fixture"), loadError);
        CHECK(ctx, dll != nullptr);
        if (!dll) { std::printf("  load error: %s\n", loadError.c_str()); return; }
        auto abi = reinterpret_cast<ScriptModuleAbiFn>(platform::FindDynamicSymbol(dll, "KromScriptModuleAbi"));
        auto init = reinterpret_cast<ScriptModuleInitFn>(platform::FindDynamicSymbol(dll, "KromScriptModuleInit"));
        auto registerScripts = reinterpret_cast<RegisterGameScriptsFn>(platform::FindDynamicSymbol(dll, "KromRegisterGameScripts"));
        auto version = reinterpret_cast<ScriptModuleVersionFn>(platform::FindDynamicSymbol(dll, "KromScriptModuleApiVersion"));
        CHECK(ctx, version && version() == ScriptModuleAbiVersion && abi && init && registerScripts);
        if (!version || version() != ScriptModuleAbiVersion || !abi || !init || !registerScripts) { platform::UnloadDynamicModule(dll); return; }
        CHECK(ctx, CompatibleScriptModuleAbi(abi()));
        auto wrongAbi = abi();
        ++wrongAbi.iteratorDebug;
        CHECK(ctx, !CompatibleScriptModuleAbi(wrongAbi));
        wrongAbi = abi();
        wrongAbi.runtime ^= 1u;
        CHECK(ctx, !CompatibleScriptModuleAbi(wrongAbi));
        CHECK(ctx, !init(nullptr));
        ScriptHostApi api;
        api.resolveComponent = &ResolveComponentTypeId;
        api.log = &CaptureModuleLog;
        CHECK(ctx, init(&api));
        {
            ScriptRegistry registry;
            registerScripts(registry);
            ReattachScriptObjects(world, registry);
            ScriptServices services;
            services.world = &world;
            moduleLogged = false;
            world.Get<ScriptList>(entity)->Update(0.016f, entity, services);
            CHECK(ctx, moduleLogged);
            const auto* transform = world.Get<TransformComponent>(entity);
            CHECK(ctx, transform && std::fabs(transform->localPosition.x - 21.f) < 0.001f);
            CHECK(ctx, transform && std::fabs(transform->localRotation.y) > 0.01f);
            CHECK(ctx, world.Has<NameComponent>(entity));
            CHECK_EQ(ctx, world.Get<NameComponent>(entity)->name, std::string("module updated"));
            CHECK_EQ(ctx, world.Get<ScriptList>(entity)->Instances()[0].instanceName, std::string("Custom instance"));
            DetachScriptObjects(world, registry);
            registry.Clear();
        }
        platform::UnloadDynamicModule(dll);
    }
}

void TestModuleHostSwap(test::TestContext& ctx)
{
    using namespace engine;
    using namespace engine::script;
    ecs::ComponentMetaRegistry meta;
    RegisterCoreComponents(meta);
    ecs::RegisterComponent<ScriptList>(meta, "ScriptList");
    ecs::World world(meta);
    ScriptRegistry registry;
    app::ScriptModuleHost host;
    const auto entity = world.CreateEntity();
    world.Add<TransformComponent>(entity);
    world.Add<NameComponent>(entity);
    world.Add<ScriptList>(entity).AddNameOnly("ModuleFixture");
    const auto library = Module(TestBinDir(), "script_module_fixture");
    std::string error;
    CHECK(ctx, host.Swap(library, world, registry, error));
    CHECK(ctx, host.IsLoaded());
    const auto fixtureProject = PathFromUtf8(__FILE__).parent_path() / "script_module_fixture";
    CHECK(ctx, host.Swap(library, world, registry, error, fixtureProject));
    CHECK(ctx, !host.Swap(library, world, registry, error, fixtureProject.parent_path()));
    CHECK_EQ(ctx, error, std::string(Translate("script.dll_wrong_project")));
    CHECK(ctx, host.IsLoaded() && registry.Has("ModuleFixture"));
    // Old modules with no ownership export are rejected when opening a project.
    CHECK(ctx, !host.Swap(Module(library.parent_path(), "script_module_bad_abi"), world, registry, error, fixtureProject));
    CHECK_EQ(ctx, error, std::string(Translate("script.dll_wrong_project")));
    CHECK(ctx, world.Get<ScriptList>(entity)->Instances()[0].script != nullptr);
    CHECK(ctx, !host.Swap(Module(library.parent_path(), "missing"), world, registry, error));
    CHECK(ctx, host.IsLoaded() && registry.Has("ModuleFixture"));
    CHECK(ctx, !host.Swap(Module(library.parent_path(), "script_module_bad_abi"), world, registry, error));
    CHECK_EQ(ctx, error, std::string(Translate("script.dll_incompatible")));
    CHECK(ctx, !host.Swap(Module(library.parent_path(), "script_module_preinit"), world, registry, error));
    CHECK_EQ(ctx, error, std::string(Translate("script.dll_init_failed")));
    CHECK(ctx, host.IsLoaded() && registry.Has("ModuleFixture"));
    ScriptServices services;
    services.world = &world;
    world.Get<ScriptList>(entity)->Update(0.016f, entity, services);
    CHECK_EQ(ctx, world.Get<TransformComponent>(entity)->localPosition.x, 14.f);
    ScriptFieldValue speed;
    speed.type = ScriptFieldType::Float;
    speed.floatValue = 5.f;
    CHECK(ctx, registry.WriteField(*world.Get<ScriptList>(entity)->Instances()[0].script, "ModuleFixture", "speed", speed));
    CHECK(ctx, host.Swap(library, world, registry, error));
    CHECK(ctx, world.IsAlive(entity));
    CHECK(ctx, !world.Get<ScriptList>(entity)->Instances()[0].started);
    world.Get<ScriptList>(entity)->Update(0.016f, entity, services);
    CHECK_EQ(ctx, world.Get<TransformComponent>(entity)->localPosition.x, 35.f);
    host.Unload(&world, registry);
    CHECK(ctx, !host.IsLoaded() && !registry.Has("ModuleFixture"));
    CHECK(ctx, !world.Get<ScriptList>(entity)->Instances()[0].script);
    CHECK_EQ(ctx, world.Get<ScriptList>(entity)->Instances()[0].fieldValues.at("speed").floatValue, 5.f);
}

void TestCameraTargetAcrossModuleSwaps(test::TestContext& ctx)
{
    using namespace engine;
    using namespace engine::script;
    ecs::ComponentMetaRegistry meta;
    RegisterCoreComponents(meta);
    ecs::RegisterComponent<ScriptList>(meta, "ScriptList");
    ecs::World world(meta);
    ScriptRegistry registry;
    app::ScriptModuleHost host;
    const auto target = world.CreateEntity();
    world.Add<TransformComponent>(target);
    world.Add<GuidComponent>(target, GuidComponent{"follow-target-guid"});
    const auto camera = world.CreateEntity();
    world.Add<TransformComponent>(camera);
    world.Add<GuidComponent>(camera, GuidComponent{"follow-camera-guid"});
    auto& list = world.Add<ScriptList>(camera);
    list.AddNameOnly("ModuleFollowCamera");
    ScriptFieldValue reference;
    reference.type = ScriptFieldType::Entity;
    reference.stringValue = "follow-target-guid";
    reference.entityValue = target;
    list.Instances_Mutable()[0].fieldValues["target"] = reference;
    const auto library = Module(TestBinDir(), "script_module_fixture");
    std::string error;
    ScriptServices services;
    services.world = &world;
    for (int iteration = 0; iteration < 3; ++iteration)
    {
        world.Get<TransformComponent>(target)->localPosition.x = 1.f + 10.f * iteration;
        const bool loaded = host.Swap(library, world, registry, error);
        CHECK(ctx, loaded);
        if (!loaded) { host.Unload(&world, registry); return; }
        ResolveScriptEntityReferences(world, registry); // gleicher Ablauf wie im Editor
        const auto& value = list.Instances()[0].fieldValues.at("target");
        CHECK_EQ(ctx, value.stringValue, std::string("follow-target-guid"));
        CHECK_EQ(ctx, value.entityValue.value, target.value);
        list.Update(0.016f, camera, services);
        CHECK_EQ(ctx, world.Get<TransformComponent>(camera)->localPosition.x, 1.f + 10.f * iteration);
    }
    serialization::SceneSerializer serializer(world);
    serializer.RegisterDefaultHandlers();
    RegisterScriptSerializationHandlers(serializer);
    const auto json = serializer.SerializeToJson("CameraReload");
    {
        ecs::World restored(meta);
        (void)restored.CreateEntity(); // andere EntityIDs als in der Ursprungswelt
        serialization::SceneDeserializer deserializer(restored);
        deserializer.RegisterDefaultHandlers();
        RegisterScriptDeserializationHandlers(deserializer, &registry);
        CHECK(ctx, deserializer.DeserializeFromJson(json).success);
        ResolveScriptEntityReferences(restored, registry);
        EntityID restoredCamera{}, restoredTarget{};
        restored.View<GuidComponent>([&](EntityID id, const GuidComponent& guid) {
            if (guid.guid == "follow-camera-guid") restoredCamera = id;
            if (guid.guid == "follow-target-guid") restoredTarget = id;
        });
        CHECK(ctx, restoredCamera.IsValid() && restoredTarget.IsValid());
        if (restoredCamera.IsValid() && restoredTarget.IsValid())
        {
            auto* restoredList = restored.Get<ScriptList>(restoredCamera);
            CHECK_EQ(ctx, restoredList->Instances()[0].fieldValues.at("target").entityValue.value, restoredTarget.value);
            restored.Get<TransformComponent>(restoredTarget)->localPosition.x = 42.f;
            services.world = &restored;
            restoredList->Update(0.016f, restoredCamera, services);
            CHECK_EQ(ctx, restored.Get<TransformComponent>(restoredCamera)->localPosition.x, 42.f);
        }
    }
    host.Unload(&world, registry);
}

void TestModuleFileTimestamps(test::TestContext& ctx)
{
    using namespace engine;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("krom-script-files-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "bin");
    fs::create_directories(root / "lib");
    fs::create_directories(root / "Assets/Scripts");
    const auto exe = root / "bin/editor.exe";
    const auto library = root / "bin/scripts.dll";
    const auto header = root / "Assets/Scripts/Probe.hpp";
    const auto core = root / "lib" / StaticLibrary("engine_core");
    const auto script = root / "lib" / StaticLibrary("engine_script");
    for (const auto& file : {exe, library, header, core, script}) std::ofstream(file) << "fixture";
    const auto now = fs::file_time_type::clock::now();
    for (const auto& file : {header, core, script}) fs::last_write_time(file, now - std::chrono::seconds(10));
    fs::last_write_time(root / "Assets/Scripts", now - std::chrono::seconds(10));
    fs::last_write_time(library, now - std::chrono::seconds(5));
    fs::last_write_time(exe, now);
    app::ScriptModuleHost host;
    std::string error;
    CHECK(ctx, app::ScriptModuleHost::CheckEngineLibraries(root, exe, error));
    CHECK(ctx, !host.NeedsBuild(root, library));
    fs::last_write_time(header, now);
    CHECK(ctx, host.NeedsBuild(root, library));
    fs::last_write_time(header, now - std::chrono::seconds(10));
    fs::last_write_time(core, now - std::chrono::seconds(2));
    CHECK(ctx, host.NeedsBuild(root, library));
    fs::last_write_time(core, now + std::chrono::seconds(2));
    CHECK(ctx, !app::ScriptModuleHost::CheckEngineLibraries(root, exe, error));
    CHECK_EQ(ctx, error, TranslateWithValue("script.engine_changed", PathToUtf8(core.filename())));
    fs::last_write_time(core, now - std::chrono::seconds(10));
    fs::remove(header);
    CHECK(ctx, host.NeedsBuild(root, library));
    // Build ohne Neu-Link: DLL-Zeit bleibt alt, darf aber keinen erneuten Build ausloesen.
    host.MarkBuilt(root, library, fs::file_time_type::clock::now() + std::chrono::seconds(1));
    CHECK(ctx, !host.NeedsBuild(root, library));
    fs::create_directories(root / "Assets/Scripts/Neu");
    fs::last_write_time(root / "Assets/Scripts/Neu", now + std::chrono::seconds(5));
    CHECK(ctx, host.NeedsBuild(root, library));
    fs::remove_all(root);
}

void TestNinjaQueryInputs(test::TestContext& ctx)
{
    using engine::app::ScriptModuleHost;
    const std::string lib = "lib/" + StaticLibrary("engine_core");
    const std::string exeQuery =
        "ninja: Entering directory `out'\n"
        "bin/editor:\n"
        "  input: CXX_EXECUTABLE_LINKER__editor_Release\n"
        "    CMakeFiles/editor.dir/app/Editor.cpp.o\n"
        "    | " + lib + "\n"
        "    || generated/stamp\n"
        "  outputs:\n"
        "    bin/other\n";
    const auto parsed = ScriptModuleHost::ParseNinjaQueryInputs(exeQuery);
    CHECK(ctx, parsed == std::vector<std::string>({"CMakeFiles/editor.dir/app/Editor.cpp.o", lib}));
    std::vector<std::vector<std::string>> asked;
    const auto inputs = ScriptModuleHost::CollectNinjaInputs("bin/editor",
        [&](const std::vector<std::string>& targets, std::string& output) {
            asked.push_back(targets);
            output = targets.front() == "bin/editor" ? exeQuery :
                lib + ":\n  input: CXX_STATIC_LIBRARY_LINKER__engine_core\n    CMakeFiles/engine_core.dir/src/World.cpp.o\n"
                      "    CMakeFiles/editor.dir/app/Editor.cpp.o\n  outputs:\n    bin/editor\n";
            return true;
        });
    CHECK_EQ(ctx, inputs, "CMakeFiles/editor.dir/app/Editor.cpp.o\n" + lib + "\nCMakeFiles/engine_core.dir/src/World.cpp.o\n");
    CHECK(ctx, asked.size() == 2u && asked[1] == std::vector<std::string>({lib}));
    CHECK(ctx, ScriptModuleHost::CollectNinjaInputs("bin/editor",
        [](const std::vector<std::string>&, std::string&) { return false; }).empty());
}

void TestSharedEngineHeaderCheck(test::TestContext& ctx)
{
    using namespace engine;
    namespace fs = std::filesystem;
    const auto source = fs::temp_directory_path() / ("krom-shared-headers-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto build = source / "out/build";
    for (const auto& dir : {source / "include/ecs", source / "include/app", source / "projects/P", build})
        fs::create_directories(dir);
    const auto shared = source / "include/ecs/Components.hpp";   // Editor + DLL
    const auto wrapperOnly = source / "include/app/krom.h";      // nur DLL
    const auto editorOnly = source / "include/app/Editor.hpp";   // nur Editor
    const auto project = source / "projects/P/Probe.hpp";        // Projektquelle
    for (const auto& file : {shared, wrapperOnly, editorOnly, project}) std::ofstream(file) << "x";
    const auto now = fs::file_time_type::clock::now();
    const auto exeTime = now - std::chrono::seconds(10);
    for (const auto& file : {shared, wrapperOnly, editorOnly, project}) fs::last_write_time(file, now);
    const std::string inputs =
        "CMakeFiles\\engine_core.dir\\src\\World.cpp.obj\r\n"
        "addons\\editor\\CMakeFiles\\engine_editor.dir\\EditorUI.cpp.obj\r\n"
        "lib\\engine_core.lib\r\n";
    const std::string deps =
        "CMakeFiles/engine_core.dir/src/World.cpp.obj: #deps 2, deps mtime 1 (VALID)\n"
        "    ../../include/ecs/Components.hpp\n"
        "    ../../projects/P/Probe.hpp\n"
        "\n"
        "addons/editor/CMakeFiles/engine_editor.dir/EditorUI.cpp.obj: #deps 1, deps mtime 1 (VALID)\n"
        "    ../../include/app/Editor.hpp\n"
        "\n"
        "CMakeFiles/engine_krom_wrapper.dir/src/KromWrapper.cpp.obj: #deps 1, deps mtime 1 (VALID)\n"
        "    ../../include/app/krom.h\n"
        "\n"
        "CMakeFiles/krom_scripts_P.dir/projects/P/Probe.cpp.obj: #deps 3, deps mtime 1 (VALID)\n"
        "    ../../include/ecs/Components.hpp\n"
        "    ../../include/app/krom.h\n"
        "    ../../projects/P/Probe.hpp\n";
    auto stale = app::ScriptModuleHost::FindStaleSharedHeaders(inputs, deps, "krom_scripts_P", build, source, exeTime);
    CHECK_EQ(ctx, stale.size(), size_t(1));
    if (!stale.empty()) CHECK(ctx, stale.front().filename() == "Components.hpp");
    {
        // GCC/Clang: the same graph with .o objects.
        auto toGcc = [](std::string text) {
            for (size_t pos = 0; (pos = text.find(".cpp.obj", pos)) != std::string::npos; pos += 6)
                text.replace(pos, 8, ".cpp.o");
            return text;
        };
        const auto gccStale = app::ScriptModuleHost::FindStaleSharedHeaders(toGcc(inputs), toGcc(deps),
            "krom_scripts_P", build, source, exeTime);
        CHECK_EQ(ctx, gccStale.size(), size_t(1));
        if (!gccStale.empty()) CHECK(ctx, gccStale.front().filename() == "Components.hpp");
    }
    // Editor neu gebaut: nichts mehr veraltet, auch nicht die nur von der DLL genutzte krom.h.
    stale = app::ScriptModuleHost::FindStaleSharedHeaders(inputs, deps, "krom_scripts_P", build, source,
        now + std::chrono::seconds(1));
    CHECK(ctx, stale.empty());
    // Projects elsewhere inside the engine tree are project code as well.
    const auto alternateRoot = source / "custom/P";
    fs::create_directories(alternateRoot);
    const auto alternateHeader = alternateRoot / "Probe.hpp";
    std::ofstream(alternateHeader) << "x";
    fs::last_write_time(alternateHeader, now);
    std::string alternateDeps = deps;
    const std::string original = "../../projects/P/Probe.hpp";
    for (size_t pos = 0; (pos = alternateDeps.find(original, pos)) != std::string::npos;)
    {
        alternateDeps.replace(pos, original.size(), "../../custom/P/Probe.hpp");
        pos += std::string_view("../../custom/P/Probe.hpp").size();
    }
    stale = app::ScriptModuleHost::FindStaleSharedHeaders(inputs, alternateDeps, "krom_scripts_P", build, source, exeTime, alternateRoot);
    CHECK_EQ(ctx, stale.size(), size_t(1));
    if (!stale.empty()) CHECK(ctx, stale.front().filename() == "Components.hpp");
    // Andere Script-Ziele zaehlen nicht als Editor-Objekte.
    stale = app::ScriptModuleHost::FindStaleSharedHeaders(inputs, deps, "krom_scripts_Q", build, source, exeTime);
    CHECK(ctx, stale.empty());
    std::error_code ignored;
    fs::remove_all(source, ignored);
}

void TestSharedEngineHeaderCache(test::TestContext& ctx)
{
    using namespace engine;
    namespace fs = std::filesystem;
    const auto source = fs::temp_directory_path() / ("krom-shared-header-cache-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto build = source / "out/build";
    const auto project = source / "projects/P";
    for (const auto& dir : {source / "include/ecs", project, build / "bin"}) fs::create_directories(dir);
    const auto shared = source / "include/ecs/Components.hpp";
    const auto projectHeader = project / "Probe.hpp";
    const auto exe = build / "bin/krom_editor.exe";
    for (const auto& file : {shared, projectHeader, exe, build / ".ninja_deps", build / "build.ninja"})
        std::ofstream(file) << "x";
    const auto exeTime = fs::file_time_type::clock::now() - std::chrono::seconds(60);
    fs::last_write_time(exe, exeTime);
    for (const auto& file : {shared, projectHeader}) fs::last_write_time(file, exeTime - std::chrono::seconds(10));

    int queries = 0;
    const app::ScriptModuleHost::NinjaDependencyQuery query =
        [&](const fs::path& relativeExe, std::string& inputs, std::string& deps) {
            ++queries;
            CHECK(ctx, relativeExe.generic_string() == "bin/krom_editor.exe");
            inputs = "CMakeFiles\\engine_core.dir\\src\\World.cpp.obj\r\n";
            deps =
                "CMakeFiles/engine_core.dir/src/World.cpp.obj: #deps 1, deps mtime 1 (VALID)\n"
                "    ../../include/ecs/Components.hpp\n"
                "\n"
                "CMakeFiles/krom_scripts_P.dir/projects/P/Probe.cpp.obj: #deps 2, deps mtime 1 (VALID)\n"
                "    ../../include/ecs/Components.hpp\n"
                "    ../../projects/P/Probe.hpp\n";
            return true;
        };
    auto check = [&](std::string& error) {
        error.clear();
        return app::ScriptModuleHost::CheckSharedEngineHeadersWith(query, build, source, exe, "krom_scripts_P",
                                                                    error, project);
    };
    const auto cacheFile = app::ScriptModuleHost::SharedHeaderCachePath(build, "krom_scripts_P");
    std::string error;

    // First check queries Ninja and writes the list.
    CHECK(ctx, check(error));
    CHECK_EQ(ctx, queries, 1);
    CHECK(ctx, fs::exists(cacheFile));
    // Unchanged build: cache hit, no Ninja query.
    CHECK(ctx, check(error));
    CHECK_EQ(ctx, queries, 1);

    // A listed header changed after the EXE is still reported on a cache hit.
    fs::last_write_time(shared, exeTime + std::chrono::seconds(5));
    CHECK(ctx, !check(error));
    CHECK_EQ(ctx, queries, 1);
    CHECK(ctx, error.find("Components.hpp") != std::string::npos);
    fs::last_write_time(shared, exeTime - std::chrono::seconds(10));
    CHECK(ctx, check(error));

    // A changed key (build graph, dependency log, EXE) queries Ninja again.
    fs::last_write_time(build / "build.ninja", exeTime + std::chrono::seconds(1));
    CHECK(ctx, check(error));
    CHECK_EQ(ctx, queries, 2);
    std::ofstream(build / ".ninja_deps", std::ios::app) << "more";
    CHECK(ctx, check(error));
    CHECK_EQ(ctx, queries, 3);
    fs::last_write_time(exe, exeTime + std::chrono::seconds(1));
    CHECK(ctx, check(error));
    CHECK_EQ(ctx, queries, 4);
    // Other script target or project: own key.
    CHECK(ctx, app::ScriptModuleHost::CheckSharedEngineHeadersWith(query, build, source, exe, "krom_scripts_P",
                                                                     error, source / "projects/Other"));
    CHECK_EQ(ctx, queries, 5);
    CHECK(ctx, check(error));
    CHECK_EQ(ctx, queries, 6);
    CHECK(ctx, check(error));
    CHECK_EQ(ctx, queries, 6);

    // Damaged cache files count as missing and are rewritten.
    std::string valid;
    {
        std::ifstream in(cacheFile, std::ios::binary);
        valid.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    for (const auto& damaged : {std::string("garbage"), valid.substr(0, valid.size() - 4),
                                valid.substr(0, valid.find("headers ")) + "headers 7\nend\n",
                                valid + "trailing\n"})
    {
        std::ofstream(cacheFile, std::ios::binary | std::ios::trunc) << damaged;
        const int before = queries;
        CHECK(ctx, check(error));
        CHECK_EQ(ctx, queries, before + 1);
        CHECK(ctx, check(error));
        CHECK_EQ(ctx, queries, before + 1);
    }

    // A failing query reports an error and writes no cache.
    fs::remove(cacheFile);
    const app::ScriptModuleHost::NinjaDependencyQuery failing = [](const fs::path&, std::string&, std::string&) {
        return false;
    };
    CHECK(ctx, !app::ScriptModuleHost::CheckSharedEngineHeadersWith(failing, build, source, exe, "krom_scripts_P",
                                                                      error, project));
    CHECK(ctx, !error.empty());
    CHECK(ctx, !fs::exists(cacheFile));
    std::error_code ignored;
    fs::remove_all(source, ignored);
}

#ifdef _WIN32
void TestModulePdbCopyAndCleanup(test::TestContext& ctx)
{
    using namespace engine;
    using namespace engine::script;
    namespace fs = std::filesystem;
    const auto fixture = TestBinDir() / "script_module_fixture.dll";
    const auto pdb = app::ScriptModuleHost::ReferencedPdb(fixture);
    CHECK_EQ(ctx, PathToUtf8(pdb), std::string("script_module_fixture.pdb"));
    const auto root = fs::temp_directory_path() / ("krom-script-pdb-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "bin");
    const auto library = root / "bin/krom_scripts_Probe.dll";
    fs::copy_file(fixture, library);
    if (fs::exists(fixture.parent_path() / pdb)) fs::copy_file(fixture.parent_path() / pdb, root / "bin" / pdb);
    const auto stale = root / "bin/krom_scripts_Probe_20261103_101010_0123456789abcdef.pdb";
    const auto otherProject = root / "bin/krom_scripts_Probe_x_20261103_101010_0123456789abcdef.pdb";
    const auto unrelated = root / "bin/krom_scripts_Probe_notes.pdb";
    for (const auto& file : {stale, otherProject, unrelated}) std::ofstream(file) << "pdb";
    ecs::ComponentMetaRegistry meta;
    RegisterCoreComponents(meta);
    ecs::RegisterComponent<ScriptList>(meta, "ScriptList");
    ecs::World world(meta);
    ScriptRegistry registry;
    app::ScriptModuleHost host;
    std::string error;
    CHECK(ctx, host.Swap(library, world, registry, error));
    CHECK(ctx, !fs::exists(stale));
    CHECK(ctx, fs::exists(otherProject) && fs::exists(unrelated));
    size_t copiedPdbs = 0;
    for (const auto& entry : fs::recursive_directory_iterator(root / "script_modules"))
        if (entry.path().extension() == ".pdb") ++copiedPdbs;
    CHECK_EQ(ctx, copiedPdbs, fs::exists(root / "bin" / pdb) ? size_t(1) : size_t(0));
    host.Unload(&world, registry);
    std::error_code ignored;
    fs::remove_all(root, ignored);
}
#endif
}
#endif

int RunScriptModuleTests()
{
    test::TestSuite suite("Script modules");
#ifdef KROM_TESTS_HAVE_SCRIPT_MODULES
    suite.Add("DLL ECS access, logging and unload/reload", TestDllComponentAccess);
    suite.Add("Host swap preserves state and survives a bad candidate", TestModuleHostSwap);
    suite.Add("Camera follows target after DLL swaps and scene roundtrip", TestCameraTargetAcrossModuleSwaps);
    suite.Add("Script and engine timestamps gate builds and loading", TestModuleFileTimestamps);
#ifdef _WIN32
    suite.Add("Swap copies only the DLL's PDB and removes stale link PDBs", TestModulePdbCopyAndCleanup);
#endif
    suite.Add("Shared engine header list is cached, timestamps are always checked", TestSharedEngineHeaderCache);
    suite.Add("Only headers shared by editor and DLL block loading", TestSharedEngineHeaderCheck);
    suite.Add("Ninja query output gives the editor's objects without the inputs tool", TestNinjaQueryInputs);
#endif
    return suite.Run();
}
