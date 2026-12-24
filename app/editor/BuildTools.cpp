#include "app/editor/BuildTools.hpp"
#include "core/PathUtf8.hpp"
#include "addons/script/ScriptModuleAbiPolicy.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cstdlib>
#endif

namespace engine::app::build {
namespace {
bool SameName(const std::string& a, const std::string& b)
{
#ifdef _WIN32
    return _stricmp(a.c_str(), b.c_str()) == 0;
#else
    return a == b;
#endif
}

bool IsFile(const std::filesystem::path& path)
{
    std::error_code ec;
    return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

bool SameFile(const std::filesystem::path& a, const std::filesystem::path& b)
{
    std::error_code ec;
    return std::filesystem::equivalent(a, b, ec) && !ec;
}

#ifdef _WIN32
std::string SystemEnvironment(const wchar_t* name)
{
    const auto* value = _wgetenv(name);
    return value ? PathToUtf8(std::filesystem::path(value)) : std::string{};
}

bool ProbeCompiler(BuildTools& tools, std::string& error)
{
    wchar_t tempDirectory[MAX_PATH]{};
    wchar_t tempFile[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, tempDirectory) || !GetTempFileNameW(tempDirectory, L"krm", 0, tempFile))
    {
        error = "Cannot create compiler probe";
        return false;
    }
    struct TemporaryFile
    {
        std::filesystem::path path;
        ~TemporaryFile() { std::error_code ec; std::filesystem::remove(path, ec); }
    } source{tempFile};
    {
        std::ofstream file(source.path, std::ios::binary);
        file << "#ifdef _MSC_FULL_VER\nKROM_MSVC_VERSION _MSC_FULL_VER\n#endif\n";
        if (!file) { error = "Cannot write compiler probe"; return false; }
    }
    ProcessCommand probe{tools.compiler, {"/nologo", "/EP", "/TC", PathToUtf8(source.path)}, {}, tools.environment};
    std::string output;
    const auto result = CaptureProcessOutput(probe, output);
    const std::string marker = "KROM_MSVC_VERSION ";
    const auto position = output.find(marker);
    if (!result.Succeeded() || position == std::string::npos)
    {
        error = result.error.empty() ? output : result.error;
        return false;
    }
    const char* begin = output.data() + position + marker.size();
    while (begin < output.data() + output.size() && (*begin == ' ' || *begin == '\t')) ++begin;
    return std::from_chars(begin, output.data() + output.size(), tools.compilerVersion).ec == std::errc{} &&
        tools.compilerVersion != 0;
}
#endif

#ifndef _WIN32
std::string SystemEnvironment(const char* name)
{
    const char* value = std::getenv(name);
    return value ? value : "";
}

// Compiler identity in the encoding of HostCompilerVersion(): the compiler's
// predefined macros, read from its preprocessor output.
bool ProbeCompiler(BuildTools& tools, std::string& error)
{
    ProcessCommand probe{tools.compiler, {"-dM", "-E", "-x", "c++", "/dev/null"}, {}, tools.environment};
    std::string output;
    const auto result = CaptureProcessOutput(probe, output);
    if (!result.Succeeded())
    {
        error = result.error.empty() ? output : result.error;
        return false;
    }
    tools.compilerVersion = CompilerVersionFromMacros(output);
    if (!tools.compilerVersion) error = "No GCC or Clang version macros: " + PathToUtf8(tools.compiler);
    return tools.compilerVersion != 0;
}
#endif

// "14.44.35207" -> {14, 44, 35207}; empty if the name is not a version.
std::vector<uint32_t> VersionParts(const std::string& name)
{
    std::vector<uint32_t> parts;
    const char* begin = name.data();
    const char* end = name.data() + name.size();
    while (begin < end)
    {
        uint32_t value = 0;
        const auto parsed = std::from_chars(begin, end, value);
        if (parsed.ec != std::errc{} || (parsed.ptr != end && *parsed.ptr != '.')) return {};
        parts.push_back(value);
        begin = parsed.ptr == end ? end : parsed.ptr + 1;
    }
    return parts;
}

#ifdef _WIN32
ToolDiscovery ProbeInstallation(const std::filesystem::path& installation, const std::string& toolset,
                                const BuildToolOverrides& overrides)
{
    ToolDiscovery discovery;
    auto fail = [&](const char* key, std::string detail) {
        discovery.errorKey = key;
        discovery.detail = std::move(detail);
        return discovery;
    };
    auto& tools = discovery.tools;
    tools.installation = installation;
    tools.toolset = toolset;
    const auto setup = installation / "Common7/Tools/VsDevCmd.bat";
    if (!IsFile(setup)) return fail("build.vs_environment_failed", PathToUtf8(setup));
    std::string error;
    if (!ReadMsvcEnvironment(setup, toolset, tools.environment, error))
        return fail("build.vs_environment_failed", error);
    const auto cmakeRoot = installation / "Common7/IDE/CommonExtensions/Microsoft/CMake";
    // Use the editor's original PATH as well as the developer environment's PATH.
    const auto path = EnvironmentValue(tools.environment, "PATH") + ";" + SystemEnvironment(L"PATH");
    tools.cmake = overrides.cmake.empty()
        ? FindBuildExecutable(cmakeRoot / "CMake/bin/cmake.exe", "cmake.exe", path) : overrides.cmake;
    tools.ninja = overrides.ninja.empty()
        ? FindBuildExecutable(cmakeRoot / "Ninja/ninja.exe", "ninja.exe", path) : overrides.ninja;
    tools.compiler = FindBuildExecutable({}, "cl.exe", EnvironmentValue(tools.environment, "PATH"));
    if (tools.cmake.empty()) return fail("build.cmake_missing", {});
    if (tools.ninja.empty()) return fail("build.ninja_missing", {});
    if (tools.compiler.empty()) return fail("build.compiler_missing", {});
    // Do not inherit custom compiler flags from a developer's shell. ABI-affecting
    // choices must come from the project's CMake configuration.
    std::erase_if(tools.environment, [](const std::string& entry) {
        const auto name = entry.substr(0, entry.find('='));
        return SameName(name, "CL") || SameName(name, "_CL_") || SameName(name, "LINK") ||
            SameName(name, "_LINK_") || SameName(name, "VSLANG");
    });
    tools.environment.push_back("VSLANG=1033");
    if (!ProbeCompiler(tools, error)) return fail("build.compiler_probe_failed", error);
    return discovery;
}
#endif
} // namespace

bool ToolsetMatchesCompiler(const std::string& toolset, uint32_t compilerVersion)
{
    const auto parts = VersionParts(toolset);
    // _MSC_FULL_VER 194435228 -> _MSC_VER 1944 -> toolset 14.44.
    return compilerVersion && parts.size() >= 2 && parts[0] == 14 &&
        parts[1] == (compilerVersion / 100000) % 100;
}

std::vector<std::string> OrderToolsets(std::vector<std::string> toolsets, uint32_t preferredCompiler)
{
    std::erase_if(toolsets, [](const std::string& name) {
        const auto parts = VersionParts(name);
        return parts.size() < 2 || parts[0] != 14;
    });
    std::sort(toolsets.begin(), toolsets.end(), [](const std::string& a, const std::string& b) {
        return VersionParts(a) > VersionParts(b);
    });
    if (preferredCompiler)
        std::stable_partition(toolsets.begin(), toolsets.end(), [&](const std::string& name) {
            return ToolsetMatchesCompiler(name, preferredCompiler);
        });
    return toolsets;
}

std::string EnvironmentValue(const std::vector<std::string>& environment, const std::string& name)
{
    for (const auto& entry : environment)
    {
        const auto separator = entry.find('=');
        if (separator != std::string::npos && SameName(entry.substr(0, separator), name))
            return entry.substr(separator + 1);
    }
    return {};
}

std::filesystem::path FindBuildExecutable(const std::filesystem::path& preferred,
                                         const std::string& name, const std::string& searchPath)
{
    if (IsFile(preferred)) return preferred;
#ifdef _WIN32
    constexpr char separator = ';';
#else
    constexpr char separator = ':';
#endif
    std::istringstream paths(searchPath);
    std::string directory;
    while (std::getline(paths, directory, separator))
    {
        if (directory.size() >= 2 && directory.front() == '"' && directory.back() == '"')
            directory = directory.substr(1, directory.size() - 2);
        // Do not implicitly search the current directory for build tools.
        const auto path = PathFromUtf8(directory);
        if (path.empty() || !path.is_absolute()) continue;
        const auto candidate = path / PathFromUtf8(name);
        if (IsFile(candidate)) return candidate;
    }
    return {};
}

ToolDiscovery DiscoverBuildTools(uint32_t preferredCompiler, const BuildToolOverrides& overrides)
{
    ToolDiscovery discovery;
    auto fail = [&](const char* key, std::string detail) {
        discovery.errorKey = key;
        discovery.detail = std::move(detail);
        return discovery;
    };
#ifdef _WIN32
    if (!overrides.cmake.empty() && !IsFile(overrides.cmake))
        return fail("build.tool_override_missing", "CMake: " + PathToUtf8(overrides.cmake));
    if (!overrides.ninja.empty() && !IsFile(overrides.ninja))
        return fail("build.tool_override_missing", "Ninja: " + PathToUtf8(overrides.ninja));

    std::vector<std::filesystem::path> installations;
    if (!overrides.installation.empty())
    {
        if (!IsFile(overrides.installation / "Common7/Tools/VsDevCmd.bat"))
            return fail("build.vs_override_invalid", PathToUtf8(overrides.installation));
        installations.push_back(overrides.installation);
    }
    else
    {
        const auto vswhere = PathFromUtf8(SystemEnvironment(L"ProgramFiles(x86)")) /
            "Microsoft Visual Studio/Installer/vswhere.exe";
        if (!IsFile(vswhere)) return fail("build.vswhere_missing", PathToUtf8(vswhere));
        // All installations with x64 C++ tools, newest first: the newest one is not
        // necessarily the one whose toolset matches the editor.
        ProcessCommand query{vswhere, {"-all", "-sort", "-products", "*", "-requires",
            "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath", "-utf8"}};
        std::string output;
        const auto found = CaptureProcessOutput(query, output);
        if (!found.Succeeded()) return fail("build.vs_search_failed", found.error);
        std::istringstream lines(output);
        std::string line;
        while (std::getline(lines, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) installations.push_back(PathFromUtf8(line));
        }
    }

    struct Candidate { std::filesystem::path installation; std::string toolset; };
    std::vector<Candidate> candidates;
    for (const auto& installation : installations)
    {
        std::vector<std::string> toolsets;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(installation / "VC/Tools/MSVC", ec))
            if (entry.is_directory(ec)) toolsets.push_back(PathToUtf8(entry.path().filename()));
        toolsets = OrderToolsets(std::move(toolsets), preferredCompiler);
        if (toolsets.empty()) candidates.push_back({installation, {}});
        for (auto& toolset : toolsets) candidates.push_back({installation, std::move(toolset)});
    }
    if (candidates.empty()) return fail("build.vs_cpp_missing", {});
    if (preferredCompiler)
        std::stable_partition(candidates.begin(), candidates.end(), [&](const Candidate& candidate) {
            return ToolsetMatchesCompiler(candidate.toolset, preferredCompiler);
        });

    // Every probe loads VsDevCmd (~2 s): try the matching toolsets, then at most one
    // fallback (the newest usable toolset) for builds that accept a newer compiler.
    constexpr int kMaxProbes = 4;
    std::optional<ToolDiscovery> fallback;
    std::optional<ToolDiscovery> firstFailure;
    int probes = 0;
    for (const auto& candidate : candidates)
    {
        const bool matching = ToolsetMatchesCompiler(candidate.toolset, preferredCompiler);
        if (probes == kMaxProbes || (preferredCompiler && !matching && fallback)) break;
        ++probes;
        auto result = ProbeInstallation(candidate.installation, candidate.toolset, overrides);
        result.installationOverridden = !overrides.installation.empty();
        if (!result.Succeeded())
        {
            if (!firstFailure) firstFailure = std::move(result);
            continue;
        }
        if (!preferredCompiler || result.tools.compilerVersion == preferredCompiler) return result;
        if (!fallback) fallback = std::move(result);
    }
    if (fallback) return *fallback;
    return firstFailure ? *firstFailure : fail("build.vs_cpp_missing", {});
#else
    (void)preferredCompiler; // GCC/Clang: one compiler from PATH, checked by the caller.
    if (!overrides.cmake.empty() && !IsFile(overrides.cmake))
        return fail("build.tool_override_missing", "CMake: " + PathToUtf8(overrides.cmake));
    if (!overrides.ninja.empty() && !IsFile(overrides.ninja))
        return fail("build.tool_override_missing", "Ninja: " + PathToUtf8(overrides.ninja));
    auto& tools = discovery.tools;
    const auto path = SystemEnvironment("PATH");
    tools.cmake = overrides.cmake.empty() ? FindBuildExecutable({}, "cmake", path) : overrides.cmake;
    tools.ninja = overrides.ninja.empty() ? FindBuildExecutable({}, "ninja", path) : overrides.ninja;
    tools.compiler = FindCxxCompiler(SystemEnvironment("CXX"), path);
    if (tools.cmake.empty()) return fail("build.cmake_missing", {});
    if (tools.ninja.empty()) return fail("build.ninja_missing", {});
    if (tools.compiler.empty()) return fail("build.compiler_missing", {});
    // Empty: builds inherit the editor's environment (CC/CXX flags included, as in a shell build).
    std::string error;
    if (!ProbeCompiler(tools, error)) return fail("build.compiler_probe_failed", error);
    return discovery;
#endif
}

uint32_t CompilerVersionFromMacros(const std::string& macros)
{
    auto macro = [&](const char* name) -> std::optional<uint32_t> {
        const std::string key = std::string("#define ") + name + " ";
        size_t position = 0;
        while ((position = macros.find(key, position)) != std::string::npos)
        {
            if (position == 0 || macros[position - 1] == '\n')
            {
                const char* begin = macros.data() + position + key.size();
                const char* end = macros.data() + macros.size();
                uint32_t value = 0;
                if (std::from_chars(begin, end, value).ec == std::errc{}) return value;
                return std::nullopt;
            }
            position += key.size();
        }
        return std::nullopt;
    };
    const bool clang = macro("__clang__").has_value();
    const auto major = macro(clang ? "__clang_major__" : "__GNUC__");
    const auto minor = macro(clang ? "__clang_minor__" : "__GNUC_MINOR__");
    const auto patch = macro(clang ? "__clang_patchlevel__" : "__GNUC_PATCHLEVEL__");
    if (!major || !minor || !patch || *major == 0 || *major > 99 || *minor > 99 || *patch > 99) return 0;
    return (clang ? kClangCompilerFamily : kGccCompilerFamily) + *major * 10000 + *minor * 100 + *patch;
}

std::string CompilerVersionText(uint32_t version)
{
    if (!version) return "?";
    const uint32_t family = version / 10000000;
    if (family != kGccCompilerFamily / 10000000 && family != kClangCompilerFamily / 10000000)
        return "_MSC_FULL_VER " + std::to_string(version);
    const uint32_t number = version % 10000000;
    return std::string(family == kGccCompilerFamily / 10000000 ? "GCC " : "Clang ") +
        std::to_string(number / 10000) + "." + std::to_string(number / 100 % 100) + "." + std::to_string(number % 100);
}

std::filesystem::path FindCxxCompiler(const std::string& cxx, const std::string& searchPath)
{
    // CXX may name a path or a program in PATH, like CMake's own lookup. Flags in
    // CXX ("g++ -m32") are not supported; such a value finds nothing.
    if (!cxx.empty())
    {
        const auto named = PathFromUtf8(cxx);
        if (named.is_absolute()) return IsFile(named) ? named : std::filesystem::path{};
        return FindBuildExecutable({}, cxx, searchPath);
    }
    for (const char* name : {"c++", "g++", "clang++"})
        if (auto found = FindBuildExecutable({}, name, searchPath); !found.empty()) return found;
    return {};
}

ToolDiscovery GetBuildTools(uint32_t preferredCompiler, const BuildToolOverrides& overrides)
{
    static ToolDiscovery discovery;
    static uint32_t cachedFor = 0;
    static BuildToolOverrides cachedOverrides;
    static bool ready = false;
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    if (!ready || cachedFor != preferredCompiler || cachedOverrides != overrides)
    {
        discovery = DiscoverBuildTools(preferredCompiler, overrides);
        cachedFor = preferredCompiler;
        cachedOverrides = overrides;
        ready = discovery.Succeeded();
    }
    return discovery;
}

bool CompilerCompatible(uint32_t editorVersion, uint32_t buildVersion, bool scriptBuild, bool sdkBuild)
{
    if (!editorVersion || !buildVersion) return false;
    if (sdkBuild) return script::CompatibleMsvcSdkCompiler(editorVersion, buildVersion);
    // ScriptModuleApi currently compares _MSC_FULL_VER exactly. Do not relax
    // that contract until the SDK defines and validates its ABI policy.
    if (scriptBuild) return buildVersion == editorVersion;
    return buildVersion / 10000000 == editorVersion / 10000000 && buildVersion >= editorVersion;
}

bool CheckBuildCache(const std::filesystem::path& buildDirectory, const BuildTools& tools,
                     std::string& errorKey, std::string& detail, const std::filesystem::path& sourceDirectory)
{
    errorKey.clear();
    detail.clear();
    std::ifstream cache(buildDirectory / "CMakeCache.txt");
    std::string line;
    while (std::getline(cache, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto colon = line.find(':');
        const auto equals = line.find('=', colon);
        if (colon == std::string::npos || equals == std::string::npos) continue;
        const auto key = line.substr(0, colon);
        const auto value = line.substr(equals + 1);
        if ((key == "CMAKE_CXX_COMPILER" && !SameFile(PathFromUtf8(value), tools.compiler)) ||
            (key == "CMAKE_HOME_DIRECTORY" && !sourceDirectory.empty() && !SameFile(PathFromUtf8(value), sourceDirectory)) ||
            (key == "CMAKE_MAKE_PROGRAM" && !SameFile(PathFromUtf8(value), tools.ninja)) ||
            (key == "CMAKE_GENERATOR" && value != "Ninja"))
        {
            errorKey = "build.cache_toolchain_mismatch";
            detail = key + "=" + value + " (" + PathToUtf8(buildDirectory) + ")";
            return false;
        }
    }
    return true;
}

bool ProjectNeedsConfigure(const std::filesystem::path& buildDirectory,
                           const std::filesystem::path& projectRoot)
{
    std::ifstream cache(buildDirectory / "CMakeCache.txt");
    std::string line, selected;
    bool found = false;
    while (std::getline(cache, line))
    {
        if (!line.starts_with("KROM_PROJECT_ROOT:")) continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto equals = line.find('=');
        if (equals == std::string::npos) continue;
        selected = line.substr(equals + 1);
        found = true;
        break;
    }
    if (!found || selected.empty() || projectRoot.empty() ||
        !SameFile(PathFromUtf8(selected), projectRoot)) return true;
    std::ifstream generated(buildDirectory / "krom-project-root.txt", std::ios::binary);
    const std::string root((std::istreambuf_iterator<char>(generated)), std::istreambuf_iterator<char>());
    return root.empty() || !SameFile(PathFromUtf8(root), projectRoot);
}

std::vector<std::string> NinjaBuildArguments(const std::filesystem::path& buildDirectory,
                                             const std::string& target, int jobs)
{
    return {"-C", PathToUtf8(buildDirectory), "-j", std::to_string(std::clamp(jobs, 1, kMaxBuildJobs)), target};
}

bool IsBuildProgressLine(std::string_view line)
{
    auto digits = [&](size_t& position) {
        const size_t start = position;
        while (position < line.size() && line[position] >= '0' && line[position] <= '9') ++position;
        return position > start;
    };
    size_t position = 1;
    if (line.empty() || line[0] != '[' || !digits(position) || position >= line.size() || line[position] != '/') return false;
    ++position;
    return digits(position) && position < line.size() && line[position] == ']';
}

std::filesystem::path CachedMakeProgram(const std::filesystem::path& buildDirectory)
{
    std::ifstream cache(buildDirectory / "CMakeCache.txt");
    std::string line;
    constexpr std::string_view key = "CMAKE_MAKE_PROGRAM:";
    while (std::getline(cache, line))
    {
        if (!line.starts_with(key)) continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto equals = line.find('=');
        if (equals == std::string::npos) return {};
        const auto program = PathFromUtf8(line.substr(equals + 1));
        return IsFile(program) ? program : std::filesystem::path{};
    }
    return {};
}

std::vector<std::string> InheritedCacheOptions(const std::filesystem::path& engineBuildDir)
{
    std::ifstream cache(engineBuildDir / "CMakeCache.txt");
    std::vector<std::pair<std::string, std::string>> values;
    std::string line, fetchBase;
    while (std::getline(cache, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == '/') continue;
        const auto colon = line.find(':');
        const auto equals = line.find('=', colon);
        if (colon == std::string::npos || equals == std::string::npos) continue;
        auto key = line.substr(0, colon);
        auto value = line.substr(equals + 1);
        if (value.empty() || value.ends_with("-NOTFOUND")) continue;
        if (key == "FETCHCONTENT_BASE_DIR") fetchBase = value;
        else if (key == "Vulkan_INCLUDE_DIR" || key == "Vulkan_LIBRARY" || key.starts_with("FETCHCONTENT_SOURCE_DIR_"))
            values.emplace_back(std::move(key), std::move(value));
    }
    // Sources the engine build already downloaded: no second download per runtime folder.
    std::error_code ec;
    if (!fetchBase.empty())
        for (const auto& entry : std::filesystem::directory_iterator(PathFromUtf8(fetchBase), ec))
        {
            const auto name = PathToUtf8(entry.path().filename());
            if (!entry.is_directory(ec) || !name.ends_with("-src") || name.size() == 4) continue;
            std::string key = "FETCHCONTENT_SOURCE_DIR_" + name.substr(0, name.size() - 4);
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::toupper(c)); });
            if (std::none_of(values.begin(), values.end(), [&](const auto& value) { return value.first == key; }))
                values.emplace_back(std::move(key), PathToGenericUtf8(entry.path()));
        }
    std::sort(values.begin(), values.end());
    std::vector<std::string> options;
    for (const auto& [key, value] : values) options.push_back("-D" + key + "=" + value);
    return options;
}

std::filesystem::path TargetPath(const std::filesystem::path& buildDirectory, const std::string& target)
{
    for (const auto* configuration : {"Release", "Debug", "RelWithDebInfo"})
    {
        std::ifstream in(buildDirectory / "target-paths" / configuration / (target + ".txt"), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        if (!text.empty()) return PathFromUtf8(text);
    }
    return {};
}
} // namespace engine::app::build
