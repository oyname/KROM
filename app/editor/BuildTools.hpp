#pragma once
#include "app/editor/BuildProcess.hpp"
#include <cstdint>
#include <string_view>

namespace engine::app::build {
struct BuildTools
{
    std::filesystem::path installation;
    std::string toolset; // MSVC toolset folder, e.g. "14.44.35207"; empty: installation default.
    std::filesystem::path cmake;
    std::filesystem::path ninja;
    std::filesystem::path compiler;
    uint32_t compilerVersion = 0; // MSVC: _MSC_FULL_VER; GCC/Clang: see HostCompilerVersion().
    std::vector<std::string> environment;
};

// User-chosen tools (editor settings); empty fields use automatic discovery.
struct BuildToolOverrides
{
    std::filesystem::path installation; // Visual Studio / Build Tools root (contains Common7); Windows only
    std::filesystem::path cmake;
    std::filesystem::path ninja;
    bool operator==(const BuildToolOverrides&) const = default;
};

struct ToolDiscovery
{
    BuildTools tools;
    std::string errorKey;
    std::string detail;
    bool installationOverridden = false; // false: found through vswhere
    bool Succeeded() const { return errorKey.empty(); }
};

// GCC and Clang versions as one number, family first so that a runtime check
// (same family, same or newer version) works like the one for _MSC_FULL_VER
// (19xxxxxxx): GCC 11.4.0 -> 20110400, Clang 15.0.7 -> 30150007.
inline constexpr uint32_t kGccCompilerFamily = 20000000;
inline constexpr uint32_t kClangCompilerFamily = 30000000;

// The compiler this binary was built with, in the encoding DiscoverBuildTools reports.
constexpr uint32_t HostCompilerVersion()
{
#if defined(_MSC_FULL_VER)
    return _MSC_FULL_VER;
#elif defined(__clang__)
    return kClangCompilerFamily + __clang_major__ * 10000 + __clang_minor__ * 100 + __clang_patchlevel__;
#elif defined(__GNUC__)
    return kGccCompilerFamily + __GNUC__ * 10000 + __GNUC_MINOR__ * 100 + __GNUC_PATCHLEVEL__;
#else
    return 0;
#endif
}
// Version from "#define __GNUC__ 11"-style lines (the output of "c++ -dM -E"); 0 if missing.
uint32_t CompilerVersionFromMacros(const std::string& macros);
// "GCC 11.4.0", "Clang 15.0.7" or "_MSC_FULL_VER 194435228".
std::string CompilerVersionText(uint32_t version);
// Linux C++ compiler for builds: CXX (a path or a program in PATH), else c++, g++, clang++.
std::filesystem::path FindCxxCompiler(const std::string& cxx, const std::string& searchPath);

// Windows: discovery runs vswhere, VsDevCmd and a compiler probe (seconds): call it from a
// worker thread, never from the editor's main loop.
// preferredCompiler (_MSC_FULL_VER, 0 = none) selects among all installations and
// toolsets the one whose compiler matches exactly; otherwise the newest usable one.
// An installation override replaces vswhere (only that installation's toolsets are
// tried); CMake/Ninja overrides replace the installation's copies and PATH. An
// override that does not exist is an error, never a silent fallback.
// Linux: CMake and Ninja from the overrides or PATH, the compiler from FindCxxCompiler,
// identified by its predefined macros; builds inherit the editor's environment.
ToolDiscovery DiscoverBuildTools(uint32_t preferredCompiler = 0, const BuildToolOverrides& overrides = {});
// Successful discovery is cached for this editor session and these overrides;
// failures can be retried.
ToolDiscovery GetBuildTools(uint32_t preferredCompiler = 0, const BuildToolOverrides& overrides = {});

// Toolset folder names ("14.44.35207") newest first; with preferredCompiler the
// toolsets of the same minor version (14.44 <-> _MSC_VER 1944) come first.
std::vector<std::string> OrderToolsets(std::vector<std::string> toolsets, uint32_t preferredCompiler);
bool ToolsetMatchesCompiler(const std::string& toolset, uint32_t compilerVersion);

std::filesystem::path FindBuildExecutable(const std::filesystem::path& preferred,
                                         const std::string& name, const std::string& searchPath);
std::string EnvironmentValue(const std::vector<std::string>& environment, const std::string& name);
bool CompilerCompatible(uint32_t editorVersion, uint32_t buildVersion, bool scriptBuild, bool sdkBuild = false);
std::filesystem::path TargetPath(const std::filesystem::path& buildDirectory, const std::string& target);
bool CheckBuildCache(const std::filesystem::path& buildDirectory, const BuildTools& tools,
                     std::string& errorKey, std::string& detail,
                     const std::filesystem::path& sourceDirectory = {});
// Both the cache and the last successful CMake generate must select this project.
// A failed configure may already have changed the cache while leaving old targets.
bool ProjectNeedsConfigure(const std::filesystem::path& buildDirectory,
                           const std::filesystem::path& projectRoot);
// Default for the editor's build job limit. Builds at full parallelism have crashed
// development machines, so the editor never lets Ninja pick its own job count.
inline constexpr int kDefaultBuildJobs = 2;
inline constexpr int kMaxBuildJobs = 64;
// Arguments for "ninja -C <buildDir> -j <jobs> <target>"; jobs is clamped to [1, kMaxBuildJobs].
std::vector<std::string> NinjaBuildArguments(const std::filesystem::path& buildDirectory,
                                             const std::string& target, int jobs);
// -D options for configuring a new runtime build folder like the editor's own build:
// its Vulkan headers/library and the FetchContent sources it already downloaded
// (FETCHCONTENT_SOURCE_DIR_<NAME>). Empty without a readable cache.
std::vector<std::string> InheritedCacheOptions(const std::filesystem::path& engineBuildDir);
// "[12/345] Building ..." (Ninja, or the warm-up's "[1/8] ...") - not "[ERR ] .../x".
bool IsBuildProgressLine(std::string_view line);
// Ninja recorded in an existing build folder's CMakeCache.txt (no discovery needed);
// empty if the cache or the executable is missing.
std::filesystem::path CachedMakeProgram(const std::filesystem::path& buildDirectory);
} // namespace engine::app::build
