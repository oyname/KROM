#include "app/editor/BuildTools.hpp"
#include "core/PathUtf8.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cstdlib>
#include <unistd.h>
#endif

using namespace engine;
using namespace engine::app::build;

namespace {
int failures = 0;
void Check(bool ok, const char* description)
{
    std::cout << (ok ? "PASS: " : "FAIL: ") << description << '\n';
    if (!ok) ++failures;
}

struct ScratchDirectory
{
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        PathFromUtf8("krom-build-tools-Größe " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ScratchDirectory()
    {
        if (!std::filesystem::create_directory(path)) throw std::runtime_error("Cannot create test directory");
    }
    ~ScratchDirectory()
    {
        std::error_code ec;
        if (path.parent_path() == std::filesystem::temp_directory_path()) std::filesystem::remove_all(path, ec);
    }
};
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    if (argc > 1 && std::wstring(argv[1]) == L"--echo")
    {
        for (int i = 2; i < argc; ++i) std::cout << PathToUtf8(std::filesystem::path(argv[i])) << '\n';
        return 0;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--environment")
    {
        const auto* value = _wgetenv(L"KROM_BUILD_PROCESS_TEST");
        if (value) std::cout << PathToUtf8(std::filesystem::path(value));
        std::cout << '\n' << PathToUtf8(std::filesystem::current_path());
        return value ? 0 : 5;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--exit") return 17;
    if (argc > 2 && std::wstring(argv[1]) == L"--launched")
    {
        std::ofstream(std::filesystem::path(argv[2])) << "launched";
        return 0;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--sleep")
    {
        std::this_thread::sleep_for(std::chrono::seconds(20));
        return 0;
    }
    ScratchDirectory scratch;
    const auto executable = std::filesystem::absolute(argv[0]);
    const auto copy = scratch.path / "test tool.exe";
    std::filesystem::copy_file(executable, copy);
    const auto launchedFile = scratch.path / PathFromUtf8("launched Größe.txt");
    Check(LaunchProcess({copy, {"--launched", PathToUtf8(launchedFile)}, scratch.path}).Succeeded(),
          "runtime process launches directly with Unicode arguments");
    for (int i = 0; i < 100 && !std::filesystem::exists(launchedFile); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Check(std::filesystem::exists(launchedFile), "launched process survives the launcher handle closing");
    const std::vector<std::string> arguments = {"", "hello world", "Größe", "trailing\\", "two\\\\\"quotes", "& % ! ^ ( )"};
    ProcessCommand echo{copy, {"--echo"}, scratch.path};
    echo.arguments.insert(echo.arguments.end(), arguments.begin(), arguments.end());
    std::string output, expected;
    for (const auto& argument : arguments) expected += argument + "\r\n";
    const auto echoed = CaptureProcessOutput(echo, output);
    Check(echoed.Succeeded() && output == expected, "native argument quoting: Unicode, empty arguments, quotes, backslashes, shell characters");

    ProcessCommand environment{copy, {"--environment"}, scratch.path,
        {"KROM_BUILD_PROCESS_TEST=Größe & ! % value", "SystemRoot=" + PathToUtf8(std::filesystem::path(_wgetenv(L"SystemRoot")))}};
    const auto envResult = CaptureProcessOutput(environment, output);
    Check(envResult.Succeeded() && output == "Größe & ! % value\r\n" + PathToUtf8(scratch.path),
        "explicit Unicode environment and working directory");
    Check(CaptureProcessOutput({copy, {"--exit"}}, output).exitCode == 17, "nonzero exit code preserved");
    Check(!CaptureProcessOutput({scratch.path / "missing.exe"}, output).Succeeded(), "missing executable reported");
    std::atomic<bool> cancel{true};
    Check(RunProcess({copy, {"--sleep"}}, {}, &cancel).cancelled, "cancel before launch");
    cancel.store(false);
    const auto started = std::chrono::steady_clock::now();
    std::thread canceller([&] { std::this_thread::sleep_for(std::chrono::milliseconds(150)); cancel.store(true); });
    const auto cancelled = RunProcess({copy, {"--sleep"}}, {}, &cancel);
    canceller.join();
    Check(cancelled.cancelled && std::chrono::steady_clock::now() - started < std::chrono::seconds(5), "running process cancelled promptly");
    Check(RunProcess({copy, {"--sleep"}}, {}, nullptr, std::chrono::milliseconds(100)).cancelled, "discovery timeout stops process");

    const auto preferred = scratch.path / "preferred.exe";
    const auto fallback = scratch.path / "fallback.exe";
    std::ofstream(preferred).put('x');
    std::ofstream(fallback).put('x');
    const auto search = "\"" + PathToUtf8(scratch.path) + "\"";
    Check(FindBuildExecutable(preferred, "fallback.exe", search) == preferred, "installation tools preferred over PATH");
    Check(FindBuildExecutable({}, "fallback.exe", search) == fallback, "quoted Unicode PATH fallback");
    Check(FindBuildExecutable({}, "missing.exe", search).empty(), "missing PATH tool reported");
    Check(EnvironmentValue({"Path=one", "OTHER=two"}, "PATH") == "one", "Windows environment names ignore case");

    Check(CompilerCompatible(194435219, 194435219, true), "matching compiler accepted for scripts");
    Check(!CompilerCompatible(194435219, 194435220, true), "newer script compiler rejected until ABI policy changes");
    Check(!CompilerCompatible(194435219, 194435218, false), "older runtime compiler rejected");
    Check(CompilerCompatible(194435219, 194435220, false), "newer runtime compiler accepted");
    Check(!CompilerCompatible(194435219, 204435219, false), "unknown compiler family rejected");

    BuildTools fakeTools;
    fakeTools.compiler = preferred;
    fakeTools.ninja = fallback;
    auto writeCache = [&](const std::filesystem::path& compiler) {
        std::ofstream cache(scratch.path / "CMakeCache.txt");
        cache << "CMAKE_CXX_COMPILER:FILEPATH=" << PathToGenericUtf8(compiler) << '\n'
              << "CMAKE_MAKE_PROGRAM:FILEPATH=" << PathToGenericUtf8(fallback) << '\n'
              << "CMAKE_GENERATOR:INTERNAL=Ninja\n";
    };
    std::string key, detail;
    writeCache(preferred);
    Check(CheckBuildCache(scratch.path, fakeTools, key, detail), "matching cached toolchain accepted");
    writeCache(copy);
    Check(!CheckBuildCache(scratch.path, fakeTools, key, detail) && key == "build.cache_toolchain_mismatch",
        "different cached compiler rejected before build");

    Check(CachedMakeProgram(scratch.path) == fallback, "Ninja read from an existing CMake cache without discovery");
    Check(CachedMakeProgram(scratch.path / "missing").empty(), "missing CMake cache yields no Ninja");

    {
        const auto args = NinjaBuildArguments(scratch.path, "krom_runtime", kDefaultBuildJobs);
        const std::vector<std::string> expectedArgs{"-C", PathToUtf8(scratch.path), "-j", "2", "krom_runtime"};
        Check(args == expectedArgs, "Ninja build command carries the job limit (-j 2 by default)");
        Check(NinjaBuildArguments(scratch.path, "t", 0)[3] == "1", "job limit below 1 is clamped to 1");
        Check(NinjaBuildArguments(scratch.path, "t", 1000)[3] == std::to_string(kMaxBuildJobs),
              "job limit above the maximum is clamped");
    }

    const auto projectA = scratch.path / "Projekt Größe A";
    const auto projectB = scratch.path / "Projekt B";
    std::filesystem::create_directory(projectA);
    std::filesystem::create_directory(projectB);
    writeCache(preferred);
    std::ofstream(scratch.path / "CMakeCache.txt", std::ios::app) << "CMAKE_HOME_DIRECTORY:INTERNAL=" << PathToGenericUtf8(projectA) << '\n';
    Check(CheckBuildCache(scratch.path, fakeTools, key, detail, projectA), "unchanged template source retains cache");
    Check(!CheckBuildCache(scratch.path, fakeTools, key, detail, projectB), "moved SDK template invalidates old CMake home directory");
    const auto projectCache = scratch.path / "project-cache";
    std::filesystem::create_directory(projectCache);
    auto selectProject = [&](const std::filesystem::path& cached, const std::filesystem::path& generated) {
        std::ofstream(projectCache / "CMakeCache.txt") << "KROM_PROJECT_ROOT:PATH=" << PathToGenericUtf8(cached) << '\n';
        std::ofstream(projectCache / "krom-project-root.txt", std::ios::binary) << PathToGenericUtf8(generated);
    };
    Check(ProjectNeedsConfigure(projectCache, projectA), "new build folder requires project configure");
    selectProject(projectA, projectA);
    Check(!ProjectNeedsConfigure(projectCache, projectA / "."), "unchanged project identity does not reconfigure");
    Check(ProjectNeedsConfigure(projectCache, projectB), "project switch reconfigures shared build folder");
    selectProject(projectB, projectA);
    Check(ProjectNeedsConfigure(projectCache, projectB), "failed configure cannot validate stale generated targets");
    Check(ProjectNeedsConfigure(projectCache, projectA), "return after failed selection reconfigures despite old success marker");
    selectProject(projectB, projectB);
    Check(!ProjectNeedsConfigure(projectCache, projectB), "successful project switch does not configure twice");
    std::ofstream(projectCache / "CMakeCache.txt") << "KROM_PROJECT_SCRIPT_ROOT:PATH=" << PathToGenericUtf8(projectB) << '\n';
    Check(ProjectNeedsConfigure(projectCache, projectB), "legacy-only cache is migrated through configure");

    Check(ToolsetMatchesCompiler("14.44.35207", 194435228), "toolset 14.44 matches _MSC_VER 1944");
    Check(!ToolsetMatchesCompiler("14.38.33130", 194435228), "toolset 14.38 does not match _MSC_VER 1944");
    Check(!ToolsetMatchesCompiler("", 194435228) && !ToolsetMatchesCompiler("14.44.35207", 0),
        "empty toolset or unknown compiler never matches");
    Check(OrderToolsets({"14.38.33130", "14.44.35207", "readme", "14.29.30133"}, 0) ==
        std::vector<std::string>{"14.44.35207", "14.38.33130", "14.29.30133"}, "toolsets ordered newest first, non-versions dropped");
    Check(OrderToolsets({"14.44.35207", "14.38.33130", "14.29.30133"}, 193833135) ==
        std::vector<std::string>{"14.38.33130", "14.44.35207", "14.29.30133"}, "toolset matching the editor compiler comes first");

    // Test bootstrap quoting independently of any particular VS installation.
    const auto batch = scratch.path / "setup %PATH% ! &.bat";
    {
        std::ofstream script(batch, std::ios::binary);
        script << "@echo off\r\nset KROM_ENV_BOOTSTRAP=ok\r\nset \"KROM_ENV_ARGS=%*\"\r\n";
    }
    std::vector<std::string> bootstrapped;
    std::string bootstrapError;
    Check(ReadMsvcEnvironment(batch, {}, bootstrapped, bootstrapError) && EnvironmentValue(bootstrapped, "KROM_ENV_BOOTSTRAP") == "ok",
        "batch environment bootstrap supports Unicode and shell characters in installation path");
    Check(ReadMsvcEnvironment(batch, "14.44.35207", bootstrapped, bootstrapError) &&
        EnvironmentValue(bootstrapped, "KROM_ENV_ARGS").find("-vcvars_ver=14.44.35207") != std::string::npos,
        "toolset passed to the setup script as -vcvars_ver");
    Check(!ReadMsvcEnvironment(batch, "14.44 & calc", bootstrapped, bootstrapError), "toolset with shell characters rejected");

#ifdef _MSC_FULL_VER
    constexpr uint32_t testCompiler = _MSC_FULL_VER;
#else
    constexpr uint32_t testCompiler = 0;
#endif
    const auto discovery = DiscoverBuildTools(testCompiler);
    if (!discovery.Succeeded()) std::cout << discovery.errorKey << ": " << discovery.detail << '\n';
    Check(discovery.Succeeded(), "installed Visual Studio discovered through vswhere");
    if (discovery.Succeeded())
    {
        const auto& tools = discovery.tools;
        std::cout << "VS: " << PathToUtf8(tools.installation) << "\nToolset: " << tools.toolset
                  << "\nMSVC: " << tools.compilerVersion << '\n';
        Check(CompilerCompatible(_MSC_FULL_VER, tools.compilerVersion, true), "compiler probe matches compiler used for tests");
        Check(ToolsetMatchesCompiler(tools.toolset, _MSC_FULL_VER), "toolset of the matching compiler selected explicitly");
        Check(CaptureProcessOutput({tools.cmake, {"--version"}, {}, tools.environment}, output).Succeeded(), "discovered CMake starts directly");
        Check(CaptureProcessOutput({tools.ninja, {"--version"}, {}, tools.environment}, output).Succeeded(), "discovered Ninja starts directly");
        Check(GetBuildTools(testCompiler).Succeeded() && GetBuildTools(testCompiler).tools.compilerVersion == tools.compilerVersion,
            "session tool discovery cached");
        Check(!discovery.installationOverridden, "automatic discovery not reported as override");

        // Editor settings overrides: an installation replaces vswhere, missing paths fail.
        BuildToolOverrides chosen;
        chosen.installation = tools.installation;
        const auto overridden = DiscoverBuildTools(testCompiler, chosen);
        Check(overridden.Succeeded() && overridden.installationOverridden &&
              overridden.tools.compilerVersion == tools.compilerVersion,
            "installation override discovers the same compiler without vswhere");
        BuildToolOverrides badInstallation;
        badInstallation.installation = scratch.path / "kein VS";
        Check(DiscoverBuildTools(testCompiler, badInstallation).errorKey == "build.vs_override_invalid",
            "installation override without VsDevCmd rejected");
        BuildToolOverrides badCMake;
        badCMake.cmake = scratch.path / "fehlt" / "cmake.exe";
        Check(DiscoverBuildTools(testCompiler, badCMake).errorKey == "build.tool_override_missing",
            "missing CMake override rejected instead of falling back");
        BuildToolOverrides explicitTools;
        explicitTools.cmake = tools.cmake;
        explicitTools.ninja = tools.ninja;
        const auto withTools = GetBuildTools(testCompiler, explicitTools);
        Check(withTools.Succeeded() && withTools.tools.cmake == tools.cmake &&
              withTools.tools.ninja == tools.ninja,
            "CMake/Ninja overrides used and cached per override set");

        const auto source = scratch.path / "source";
        const auto build = scratch.path / "build";
        std::filesystem::create_directory(source);
        std::ofstream(source / "CMakeLists.txt") <<
            "cmake_minimum_required(VERSION 3.22)\nproject(BuildProbe LANGUAGES CXX)\nadd_executable(probe main.cpp)\n";
        std::ofstream(source / "main.cpp") << "int main() { return 17; }\n";
        const auto configured = CaptureProcessOutput({tools.cmake,
            {"-S", PathToUtf8(source), "-B", PathToUtf8(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
             "-DCMAKE_CXX_COMPILER=" + PathToGenericUtf8(tools.compiler),
             "-DCMAKE_MAKE_PROGRAM=" + PathToGenericUtf8(tools.ninja)}, source, tools.environment}, output);
        if (!configured.Succeeded()) std::cout << output << '\n';
        Check(configured.Succeeded(), "CMake configures a real C++ project in a Unicode path with the captured developer environment");
        if (configured.Succeeded())
        {
            const auto built = CaptureProcessOutput(
                {tools.ninja, NinjaBuildArguments(build, "probe", kDefaultBuildJobs), source, tools.environment}, output);
            if (!built.Succeeded()) std::cout << output << '\n';
            Check(built.Succeeded(), "Ninja compiles and links directly without a batch build script");
            if (built.Succeeded())
                Check(CaptureProcessOutput({build / "probe.exe"}, output).exitCode == 17, "compiled probe executes correctly");
        }
    }
    std::cout << "Failures: " << failures << '\n';
    return failures ? 1 : 0;
}
#else
int main(int argc, char** argv)
{
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "--echo")
    {
        for (int i = 2; i < argc; ++i) std::cout << argv[i] << '\n';
        std::cerr << "stderr line\n";
        return 0;
    }
    if (mode == "--environment")
    {
        const char* value = std::getenv("KROM_BUILD_PROCESS_TEST");
        if (value) std::cout << value;
        std::cout << '\n' << PathToUtf8(std::filesystem::current_path());
        return value ? 0 : 5;
    }
    if (mode == "--exit") return 17;
    if (mode == "--launched" && argc > 2)
    {
        // Proves the game is detached: its parent is no longer the launcher.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::ofstream(PathFromUtf8(argv[2])) << "launched " << (getppid() != std::stoi(argv[3]) ? "detached" : "attached");
        return 0;
    }
    if (mode == "--sleep")
    {
        std::this_thread::sleep_for(std::chrono::seconds(20));
        return 0;
    }
    if (mode == "--spawn-sleeper")
    {
        // Leaves a grandchild holding the output pipe, like a daemon started by a build step.
        if (fork() == 0) { std::this_thread::sleep_for(std::chrono::seconds(20)); _exit(0); }
        std::cout << "parent done\n";
        return 0;
    }

    ScratchDirectory scratch;
    const auto executable = std::filesystem::read_symlink("/proc/self/exe");
    const auto copy = scratch.path / "test tool";
    std::filesystem::copy_file(executable, copy);
    std::string output;

    // --- Processes ---
    const std::vector<std::string> arguments = {"", "hello world", "Größe", "trailing\\", "two\\\\\"quotes", "& % ! ^ ( ) $HOME `id`"};
    ProcessCommand echo{copy, {"--echo"}, scratch.path};
    echo.arguments.insert(echo.arguments.end(), arguments.begin(), arguments.end());
    std::string expected;
    for (const auto& argument : arguments) expected += argument + "\n";
    const auto echoed = CaptureProcessOutput(echo, output);
    Check(echoed.Succeeded() && output.starts_with(expected) && output.find("stderr line") != std::string::npos,
        "arguments passed verbatim (no shell), stdout and stderr captured");
    ProcessCommand environment{copy, {"--environment"}, scratch.path, {"KROM_BUILD_PROCESS_TEST=Größe & $X value"}};
    const auto envResult = CaptureProcessOutput(environment, output);
    Check(envResult.Succeeded() && output == "Größe & $X value\n" + PathToUtf8(scratch.path),
        "explicit environment and Unicode working directory");
    Check(CaptureProcessOutput({copy, {"--environment"}, scratch.path}, output).exitCode == 5,
        "empty environment inherits the parent's (variable not set here)");
    Check(CaptureProcessOutput({copy, {"--exit"}}, output).exitCode == 17, "nonzero exit code preserved");
    const auto missing = CaptureProcessOutput({scratch.path / "missing"}, output);
    Check(!missing.Succeeded() && !missing.error.empty(), "missing executable reported with an error");
    Check(!CaptureProcessOutput({copy, {"--exit"}, scratch.path / "kein Ordner"}, output).Succeeded(),
        "missing working directory reported");
    std::atomic<bool> cancel{true};
    Check(RunProcess({copy, {"--sleep"}}, {}, &cancel).cancelled, "cancel before launch");
    cancel.store(false);
    auto started = std::chrono::steady_clock::now();
    std::thread canceller([&] { std::this_thread::sleep_for(std::chrono::milliseconds(150)); cancel.store(true); });
    const auto cancelled = RunProcess({copy, {"--sleep"}}, {}, &cancel);
    canceller.join();
    Check(cancelled.cancelled && std::chrono::steady_clock::now() - started < std::chrono::seconds(5), "running process cancelled promptly");
    Check(RunProcess({copy, {"--sleep"}}, {}, nullptr, std::chrono::milliseconds(100)).cancelled, "timeout stops process");
    started = std::chrono::steady_clock::now();
    const auto spawned = CaptureProcessOutput({copy, {"--spawn-sleeper"}}, output);
    Check(spawned.Succeeded() && output == "parent done\n" && std::chrono::steady_clock::now() - started < std::chrono::seconds(5),
        "a grandchild holding the pipe does not keep the build waiting");
    const auto launchedFile = scratch.path / PathFromUtf8("launched Größe.txt");
    Check(LaunchProcess({copy, {"--launched", PathToUtf8(launchedFile), std::to_string(getpid())}, scratch.path}).Succeeded(),
        "runtime process launches with Unicode arguments");
    std::string launched;
    for (int i = 0; i < 200 && launched.empty(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::ifstream in(launchedFile);
        std::getline(in, launched);
    }
    Check(launched == "launched detached", "launched process runs detached from the editor");
    Check(!LaunchProcess({scratch.path / "missing"}).Succeeded(), "launch of a missing executable reported");

    // --- Tool lookup ---
    const auto fallback = scratch.path / "fallback";
    std::ofstream(fallback).put('x');
    Check(FindBuildExecutable({}, "fallback", "relative:" + PathToUtf8(scratch.path)) == fallback,
        "PATH search skips relative entries and finds Unicode directories");
    Check(FindBuildExecutable({}, "missing", PathToUtf8(scratch.path)).empty(), "missing PATH tool reported");
    const auto bin = scratch.path / "bin";
    std::filesystem::create_directory(bin);
    std::ofstream(bin / "g++").put('x');
    std::ofstream(bin / "clang++").put('x');
    Check(FindCxxCompiler({}, PathToUtf8(bin)) == bin / "g++", "c++ missing: g++ before clang++");
    std::ofstream(bin / "c++").put('x');
    Check(FindCxxCompiler({}, PathToUtf8(bin)) == bin / "c++", "c++ preferred (the system default compiler)");
    Check(FindCxxCompiler("clang++", PathToUtf8(bin)) == bin / "clang++", "CXX names a program in PATH");
    Check(FindCxxCompiler(PathToUtf8(bin / "g++"), {}) == bin / "g++", "CXX names an absolute path");
    Check(FindCxxCompiler(PathToUtf8(bin / "fehlt"), PathToUtf8(bin)).empty(), "CXX that does not exist finds nothing");

    // --- Compiler identity ---
    Check(CompilerVersionFromMacros("#define __GNUC__ 11\n#define __GNUC_MINOR__ 4\n#define __GNUC_PATCHLEVEL__ 0\n") == 20110400,
        "GCC 11.4.0 encoded as 20110400");
    Check(CompilerVersionFromMacros("#define __clang__ 1\n#define __GNUC__ 4\n#define __GNUC_MINOR__ 2\n#define __GNUC_PATCHLEVEL__ 1\n"
        "#define __clang_major__ 15\n#define __clang_minor__ 0\n#define __clang_patchlevel__ 7\n") == 30150007,
        "Clang identified by __clang__, not its GCC compatibility macros");
    Check(CompilerVersionFromMacros("#define __GNUC_MINOR__ 4\n#define X__GNUC__ 11\n") == 0, "incomplete macros rejected");
    Check(CompilerVersionText(20110400) == "GCC 11.4.0" && CompilerVersionText(30150007) == "Clang 15.0.7" &&
        CompilerVersionText(194435219) == "_MSC_FULL_VER 194435219", "compiler versions as text");
    Check(CompilerCompatible(20110400, 20110400, true), "same GCC accepted for script modules");
    Check(!CompilerCompatible(20110400, 20110401, true), "other GCC rejected for script modules");
    Check(CompilerCompatible(20110400, 20120100, false) && !CompilerCompatible(20110400, 20100500, false),
        "runtime builds accept the same or a newer GCC");
    Check(!CompilerCompatible(20110400, 30150007, false), "Clang is a different family than GCC");

    // --- Progress lines ---
    Check(IsBuildProgressLine("[12/345] Building CXX object a.o") && IsBuildProgressLine("[1/8] Shader warm-up: scene 1 of 8"),
        "Ninja and warm-up lines are progress");
    Check(!IsBuildProgressLine("[ERR ] krom.h: model file not found: '/home/x/Content/a.glb'") &&
          !IsBuildProgressLine("[Build] a/b") && !IsBuildProgressLine("[1/] x") && !IsBuildProgressLine("[/2] x") &&
          !IsBuildProgressLine(""), "error lines with paths are not progress");

    // --- Build folders ---
    {
        const auto engine = scratch.path / "engine";
        std::filesystem::create_directories(engine / "_deps/joltphysics-src");
        std::filesystem::create_directories(engine / "_deps/joltphysics-build");
        std::filesystem::create_directories(engine / "_deps/miniaudio-src");
        std::ofstream(engine / "CMakeCache.txt") <<
            "// comment\n"
            "Vulkan_INCLUDE_DIR:PATH=/opt/vulkan headers/include\n"
            "Vulkan_LIBRARY:FILEPATH=Vulkan_LIBRARY-NOTFOUND\n"
            "FETCHCONTENT_BASE_DIR:PATH=" << PathToGenericUtf8(engine / "_deps") << "\n"
            "FETCHCONTENT_SOURCE_DIR_MINIAUDIO:PATH=/src/miniaudio\n"
            "FETCHCONTENT_SOURCE_DIR_JOLTPHYSICS:PATH=\n"
            "CMAKE_BUILD_TYPE:STRING=Release\n";
        const std::vector<std::string> inherited{
            "-DFETCHCONTENT_SOURCE_DIR_JOLTPHYSICS=" + PathToGenericUtf8(engine / "_deps/joltphysics-src"),
            "-DFETCHCONTENT_SOURCE_DIR_MINIAUDIO=/src/miniaudio",
            "-DVulkan_INCLUDE_DIR=/opt/vulkan headers/include"};
        Check(InheritedCacheOptions(engine) == inherited,
            "new runtime folders take Vulkan headers and downloaded sources from the editor build");
        Check(InheritedCacheOptions(scratch.path / "missing").empty(), "no cache, no inherited options");
    }

    // --- Real tools from PATH ---
    BuildToolOverrides badCMake;
    badCMake.cmake = scratch.path / "fehlt" / "cmake";
    Check(DiscoverBuildTools(HostCompilerVersion(), badCMake).errorKey == "build.tool_override_missing",
        "missing CMake override rejected instead of falling back to PATH");
    const auto discovery = DiscoverBuildTools(HostCompilerVersion());
    if (!discovery.Succeeded()) std::cout << discovery.errorKey << ": " << discovery.detail << '\n';
    Check(discovery.Succeeded(), "CMake, Ninja and the C++ compiler discovered from PATH");
    if (discovery.Succeeded())
    {
        const auto& tools = discovery.tools;
        std::cout << "CMake: " << PathToUtf8(tools.cmake) << "\nNinja: " << PathToUtf8(tools.ninja)
                  << "\nC++: " << PathToUtf8(tools.compiler) << " (" << CompilerVersionText(tools.compilerVersion) << ")\n";
        Check(tools.compilerVersion / 10000000 == HostCompilerVersion() / 10000000,
            "probed compiler family matches the one that built the tests");
        BuildToolOverrides explicitTools;
        explicitTools.cmake = tools.cmake;
        explicitTools.ninja = tools.ninja;
        const auto withTools = GetBuildTools(HostCompilerVersion(), explicitTools);
        Check(withTools.Succeeded() && withTools.tools.cmake == tools.cmake && withTools.tools.ninja == tools.ninja,
            "CMake/Ninja overrides used");

        const auto source = scratch.path / "source";
        const auto build = scratch.path / "build";
        std::filesystem::create_directory(source);
        std::ofstream(source / "CMakeLists.txt") <<
            "cmake_minimum_required(VERSION 3.22)\nproject(BuildProbe LANGUAGES CXX)\nadd_executable(probe main.cpp)\n";
        std::ofstream(source / "main.cpp") << "int main() { return 17; }\n";
        const auto configured = CaptureProcessOutput({tools.cmake,
            {"-S", PathToUtf8(source), "-B", PathToUtf8(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_CXX_COMPILER=" + PathToGenericUtf8(tools.compiler),
             "-DCMAKE_MAKE_PROGRAM=" + PathToGenericUtf8(tools.ninja)}, source, tools.environment}, output);
        if (!configured.Succeeded()) std::cout << output << '\n';
        Check(configured.Succeeded(), "CMake configures a real C++ project in a Unicode path");
        if (configured.Succeeded())
        {
            std::string key, detail;
            Check(CheckBuildCache(build, tools, key, detail, source), "the configured cache matches the discovered tools");
            const auto built = CaptureProcessOutput(
                {tools.ninja, NinjaBuildArguments(build, "probe", kDefaultBuildJobs), source, tools.environment}, output);
            if (!built.Succeeded()) std::cout << output << '\n';
            Check(built.Succeeded(), "Ninja compiles and links directly");
            if (built.Succeeded())
                Check(CaptureProcessOutput({build / "probe"}, output).exitCode == 17, "compiled probe executes correctly");
        }
    }
    std::cout << "Failures: " << failures << '\n';
    return failures ? 1 : 0;
}
#endif
