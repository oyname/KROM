// =============================================================================
// KROM Engine - src/renderer/ShaderCompilerShared.cpp
//
// Shared infrastructure for all shader compiler backends.
// Contains: hashing, source bundling, include expansion, artifact cache
// (load/save), and the top-level CacheFirstCompile dispatcher.
//
// This file provides the implementations declared in ShaderCompilerInternal.hpp
// that are consumed by ShaderCompilerD3D, ShaderCompilerDXC,
// ShaderCompilerGLSL, and ShaderCompilerSPIRV.
// =============================================================================
#include "platform/AssetFile.hpp"
#include "ShaderCompilerInternal.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <vector>
#if KROM_HAS_SHADERC
#   include <shaderc/shaderc.hpp>
#endif
#if defined(_WIN32)
#   include <windows.h>
#elif defined(__linux__)
#   include <unistd.h>
#elif defined(__APPLE__)
#   include <mach-o/dyld.h>
#endif

namespace engine::renderer::internal {

// -----------------------------------------------------------------------------
// Constants
// -----------------------------------------------------------------------------
// 2: Pfade im Cache-Schluessel relativ (PortableCachePath).
// 3: the key holds the optimization level (Debug builds wrote unoptimized
//    SPIR-V that Release builds then loaded from the shared project cache).
constexpr uint32_t      kShaderArtifactCacheSchemaVersion = 3u;
constexpr std::string_view kCacheMagic                    = "KROM_SHADER_CACHE_V1";

// -----------------------------------------------------------------------------
// String / hash utilities
// -----------------------------------------------------------------------------
std::string ToLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

uint64_t HashBytes(const void* data, size_t size) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < size; ++i)
    {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ull;
    }
    return h;
}

uint64_t HashString(std::string_view value) noexcept
{
    return HashBytes(value.data(), value.size());
}

uint64_t HashCombine(uint64_t seed, uint64_t value) noexcept
{
    seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6u) + (seed >> 2u);
    return seed;
}

std::string Hex64(uint64_t value)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16u, '0');
    for (int i = 15; i >= 0; --i)
    {
        out[static_cast<size_t>(i)] = kHex[value & 0xFu];
        value >>= 4u;
    }
    return out;
}

std::string MakeUniqueTempStem(const std::string& contentKey)
{
    static std::atomic<uint64_t> s_counter{0u};
#if defined(_WIN32)
    const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    return contentKey + "_" + std::to_string(pid) + "_" + std::to_string(s_counter.fetch_add(1u));
}

bool WriteFileNoInherit(const std::filesystem::path& path, const std::string& content)
{
#if defined(_WIN32)
    FILE* file = _wfopen(path.c_str(), L"wbN");   // N = nicht vererbbar
#else
    FILE* file = std::fopen(path.c_str(), "wbe"); // e = O_CLOEXEC
#endif
    if (!file)
        return false;
    const bool ok = std::fwrite(content.data(), 1u, content.size(), file) == content.size();
    return (std::fclose(file) == 0) && ok;
}

#if defined(_WIN32)
// Quotes one argument the way the C runtime of the child splits the command line.
static void AppendQuotedArgument(std::wstring& commandLine, std::wstring_view argument)
{
    if (!commandLine.empty())
        commandLine += L' ';
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
    {
        commandLine += argument;
        return;
    }
    commandLine += L'"';
    size_t backslashes = 0u;
    for (const wchar_t ch : argument)
    {
        if (ch == L'\\')
        {
            ++backslashes;
            continue;
        }
        commandLine.append(ch == L'"' ? backslashes * 2u + 1u : backslashes, L'\\');
        commandLine += ch;
        backslashes = 0u;
    }
    commandLine.append(backslashes * 2u, L'\\');
    commandLine += L'"';
}

int RunShaderToolProcess(const std::vector<const wchar_t*>& arguments)
{
    if (arguments.empty())
        return -1;

    std::wstring commandLine;
    for (const wchar_t* argument : arguments)
        AppendQuotedArgument(commandLine, argument);

    // The tool prints its diagnostics to our standard streams. Only those handles are
    // inherited: many threads compile at once, and any other inheritable handle would
    // stay open in the tools they start.
    std::array<HANDLE, 3> streams = {
        ::GetStdHandle(STD_INPUT_HANDLE), ::GetStdHandle(STD_OUTPUT_HANDLE), ::GetStdHandle(STD_ERROR_HANDLE)};
    std::vector<HANDLE> inherited; // the list must not contain duplicates
    for (HANDLE& stream : streams)
    {
        DWORD flags = 0u;
        if (!stream || stream == INVALID_HANDLE_VALUE ||
            !::GetHandleInformation(stream, &flags) || !(flags & HANDLE_FLAG_INHERIT))
            stream = nullptr;
        else if (std::find(inherited.begin(), inherited.end(), stream) == inherited.end())
            inherited.push_back(stream);
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    std::vector<std::byte> attributeStorage;
    if (!inherited.empty())
    {
        SIZE_T size = 0u;
        ::InitializeProcThreadAttributeList(nullptr, 1u, 0u, &size);
        attributeStorage.resize(size);
        const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
        if (!::InitializeProcThreadAttributeList(attributes, 1u, 0u, &size))
            return -1;
        startup.lpAttributeList = attributes;
        if (!::UpdateProcThreadAttribute(attributes, 0u, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                         inherited.size() * sizeof(HANDLE), nullptr, nullptr))
        {
            ::DeleteProcThreadAttributeList(attributes);
            return -1;
        }
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = streams[0];
        startup.StartupInfo.hStdOutput = streams[1];
        startup.StartupInfo.hStdError = streams[2];
    }

    // A console program shares its console with the tool, so diagnostics stay visible there.
    // Without a console Windows would open a new window for every tool.
    const DWORD windowFlag = ::GetConsoleCP() == 0u ? CREATE_NO_WINDOW : 0u;
    PROCESS_INFORMATION process{};
    const BOOL started = ::CreateProcessW(arguments[0], commandLine.data(), nullptr, nullptr,
                                          inherited.empty() ? FALSE : TRUE,
                                          EXTENDED_STARTUPINFO_PRESENT | windowFlag,
                                          nullptr, nullptr, &startup.StartupInfo, &process);
    if (startup.lpAttributeList)
        ::DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!started)
        return -1;

    ::CloseHandle(process.hThread);
    DWORD exitCode = 0u;
    const bool finished = ::WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                          ::GetExitCodeProcess(process.hProcess, &exitCode);
    ::CloseHandle(process.hProcess);
    return finished ? static_cast<int>(exitCode) : -1;
}
#endif

void SetError(std::string* outError, const std::string& msg)
{
    if (outError)
        *outError = msg;
}

// -----------------------------------------------------------------------------
// Stage utilities
// -----------------------------------------------------------------------------
static uint32_t StageMaskBits(assets::ShaderStage stage) noexcept
{
    return 1u << static_cast<uint32_t>(stage);
}

std::string StageToGlslangSuffix(assets::ShaderStage stage)
{
    switch (stage)
    {
    case assets::ShaderStage::Vertex:   return ".vert.glsl";
    case assets::ShaderStage::Fragment: return ".frag.glsl";
    case assets::ShaderStage::Compute:  return ".comp.glsl";
    case assets::ShaderStage::Geometry: return ".geom.glsl";
    case assets::ShaderStage::Hull:     return ".tesc.glsl";
    case assets::ShaderStage::Domain:   return ".tese.glsl";
    case assets::ShaderStage::Task:   return ".task.glsl";
    case assets::ShaderStage::Mesh:   return ".mesh.glsl";
    default:                            return ".glsl";
    }
}

std::string StageToToolExtension(assets::ShaderStage stage, assets::ShaderSourceLanguage language)
{
    if (language == assets::ShaderSourceLanguage::HLSL)
    {
        switch (stage)
        {
        case assets::ShaderStage::Vertex:   return ".vert.hlsl";
        case assets::ShaderStage::Fragment: return ".frag.hlsl";
        case assets::ShaderStage::Compute:  return ".comp.hlsl";
        case assets::ShaderStage::Geometry: return ".geom.hlsl";
        case assets::ShaderStage::Hull:     return ".tesc.hlsl";
        case assets::ShaderStage::Domain:   return ".tese.hlsl";
        case assets::ShaderStage::Task:   return ".task.hlsl";
        case assets::ShaderStage::Mesh:   return ".mesh.hlsl";
        default:                            return ".shader.hlsl";
        }
    }
    return StageToGlslangSuffix(stage);
}

// -----------------------------------------------------------------------------
// Engine interface / binding layout builders
// -----------------------------------------------------------------------------
static void AppendEngineBinding(std::vector<ShaderBindingDeclaration>& bindings,
                                const char* name,
                                uint32_t logicalSlot,
                                uint32_t apiBinding,
                                uint32_t space,
                                ShaderBindingClass bindingClass,
                                uint32_t stageMask)
{
    ShaderBindingDeclaration decl{};
    decl.name         = name;
    decl.logicalSlot  = logicalSlot;
    decl.apiBinding   = apiBinding;
    decl.space        = space;
    decl.bindingClass = bindingClass;
    decl.stageMask    = stageMask;
    bindings.push_back(std::move(decl));
}

static ShaderInterfaceLayout BuildEngineInterfaceLayout(assets::ShaderStage stage)
{
    ShaderInterfaceLayout layout{};
    layout.usesEngineBindingModel = true;
    const uint32_t stageMask = StageMaskBits(stage);

    AppendEngineBinding(layout.bindings, "PerFrame",    CBSlots::PerFrame,
        BindingRegisterRanges::CB(CBSlots::PerFrame),   BindingRegisterRanges::RegisterSpace, ShaderBindingClass::ConstantBuffer, stageMask);
    AppendEngineBinding(layout.bindings, "PerObject",   CBSlots::PerObject,
        BindingRegisterRanges::CB(CBSlots::PerObject),  BindingRegisterRanges::RegisterSpace, ShaderBindingClass::ConstantBuffer, stageMask);
    AppendEngineBinding(layout.bindings, "PerMaterial", CBSlots::PerMaterial,
        BindingRegisterRanges::CB(CBSlots::PerMaterial),BindingRegisterRanges::RegisterSpace, ShaderBindingClass::ConstantBuffer, stageMask);
    AppendEngineBinding(layout.bindings, "PerPass",     CBSlots::PerPass,
        BindingRegisterRanges::CB(CBSlots::PerPass),    BindingRegisterRanges::RegisterSpace, ShaderBindingClass::ConstantBuffer, stageMask);

    if (stage == assets::ShaderStage::Fragment || stage == assets::ShaderStage::Compute)
    {
        for (uint32_t i = 0u; i < TexSlots::COUNT; ++i)
            if (TexSlots::IsDeclared(i))
            AppendEngineBinding(layout.bindings, "Texture", i,
                BindingRegisterRanges::SRV(i), BindingRegisterRanges::RegisterSpace,
                ShaderBindingClass::ShaderResource, stageMask);
        for (uint32_t i = 0u; i < SamplerSlots::COUNT; ++i)
            AppendEngineBinding(layout.bindings, "Sampler", i,
                BindingRegisterRanges::SMP(i), BindingRegisterRanges::RegisterSpace,
                ShaderBindingClass::Sampler, stageMask);
    }

    if (stage == assets::ShaderStage::Compute)
    {
        for (uint32_t i = 0u; i < UAVSlots::COUNT; ++i)
            AppendEngineBinding(layout.bindings, "UAV", i,
                BindingRegisterRanges::UAV(i), BindingRegisterRanges::RegisterSpace,
                ShaderBindingClass::UnorderedAccess, stageMask);
    }

    uint64_t hash = 1469598103934665603ull;
    for (const auto& binding : layout.bindings)
    {
        hash = HashCombine(hash, HashString(binding.name));
        hash = HashCombine(hash, binding.logicalSlot);
        hash = HashCombine(hash, binding.apiBinding);
        hash = HashCombine(hash, binding.space);
        hash = HashCombine(hash, static_cast<uint64_t>(binding.bindingClass));
        hash = HashCombine(hash, binding.stageMask);
    }
    layout.layoutHash = hash;
    return layout;
}

static uint64_t HashBindingLayoutDescLocal(const PipelineBindingLayoutDesc& desc)
{
    return HashPipelineBindingLayoutDesc(desc);
}

static uint64_t HashDescriptorRuntimeLayoutDescLocal(const DescriptorRuntimeLayoutDesc& desc)
{
    return engine::renderer::HashDescriptorRuntimeLayoutDesc(desc);
}

// -----------------------------------------------------------------------------
// File I/O helpers
// -----------------------------------------------------------------------------
static std::string Trim(std::string_view value)
{
    size_t begin = 0u;
    size_t end   = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1u])))
        --end;
    return std::string(value.substr(begin, end - begin));
}

static std::filesystem::path GetExecutableDir()
{
#if defined(_WIN32)
    wchar_t buf[MAX_PATH];
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len > 0u && len < MAX_PATH)
        return std::filesystem::path(buf).parent_path();
#elif defined(__linux__)
    char buf[4096];
    const ssize_t len = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1u);
    if (len > 0)
    {
        buf[len] = '\0';
        return std::filesystem::path(buf).parent_path();
    }
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t size = static_cast<uint32_t>(sizeof(buf));
    if (_NSGetExecutablePath(buf, &size) == 0)
        return std::filesystem::path(buf).parent_path();
#endif
    return std::filesystem::current_path();
}

// Background jobs compile while the editor opens another project and sets new
// folders: the set is replaced as a whole, and a compile keeps the one it
// started with for all its includes, names and files.
struct CompilerPaths
{
    std::filesystem::path shaderCacheDir;
    std::filesystem::path engineAssetDir;
};

static std::mutex g_compilerPathsMutex;
static std::shared_ptr<const CompilerPaths> g_compilerPaths = std::make_shared<CompilerPaths>();
static thread_local std::shared_ptr<const CompilerPaths> t_compilePaths;   // of the compile running on this thread

static std::shared_ptr<const CompilerPaths> CurrentCompilerPaths()
{
    if (t_compilePaths)
        return t_compilePaths;
    const std::lock_guard lock(g_compilerPathsMutex);
    return g_compilerPaths;
}

template <class Change>
static void ChangeCompilerPaths(Change&& change)
{
    const std::lock_guard lock(g_compilerPathsMutex);
    auto next = std::make_shared<CompilerPaths>(*g_compilerPaths);
    change(*next);
    g_compilerPaths = std::move(next);
}

struct CompilePathsScope
{
    std::shared_ptr<const CompilerPaths> outer = t_compilePaths;
    CompilePathsScope() { t_compilePaths = CurrentCompilerPaths(); }
    ~CompilePathsScope() { t_compilePaths = std::move(outer); }
    CompilePathsScope(const CompilePathsScope&) = delete;
    CompilePathsScope& operator=(const CompilePathsScope&) = delete;
};

static std::filesystem::path GetEngineAssetDirectory()
{
    if (const auto paths = CurrentCompilerPaths(); !paths->engineAssetDir.empty())
        return paths->engineAssetDir;

    const auto packagedShaders = GetExecutableDir() / "shaders";
    if (std::filesystem::is_directory(packagedShaders))
        return packagedShaders;
    return std::filesystem::current_path() / "shaders";
}

static std::filesystem::path GetShaderCacheRoot()
{
    if (const auto paths = CurrentCompilerPaths(); !paths->shaderCacheDir.empty())
        return paths->shaderCacheDir;
    if (const char* explicitDir = std::getenv("KROM_SHADER_CACHE_DIR"))
        return std::filesystem::path(explicitDir) / "shader_artifacts";
    return GetExecutableDir() / "shader_artifacts";
}


// Deletes every .bin file in the cache folder whose name lacks
// "_v{currentSchema}_", i.e. all artifacts of older schema versions.
// Once per cache folder and process: the folder can change after the first
// shader (a project sets its own shader-bin), and a once-per-process clean only
// reached the first one, leaving old schemas in the project caches for good.
static void CleanStaleSchemaArtifacts(const std::filesystem::path& cacheRoot)
{
    static std::mutex mutex;
    static std::set<std::string> cleanedRoots;
    {
        std::error_code ec;
        const std::filesystem::path canonical = std::filesystem::weakly_canonical(cacheRoot, ec);
        const std::string key = PathToUtf8(ec ? cacheRoot : canonical);
        std::lock_guard<std::mutex> lock(mutex);
        if (!cleanedRoots.insert(key).second)
            return;
    }
    const std::string schemaMarker = "_v" + std::to_string(kShaderArtifactCacheSchemaVersion) + "_";
    std::error_code ec;
    if (!std::filesystem::exists(cacheRoot, ec))
        return;
    for (const auto& entry : std::filesystem::directory_iterator(cacheRoot, ec))
    {
        if (!entry.is_regular_file(ec) || entry.path().extension() != ".bin")
            continue;
        const std::string name = PathToUtf8(entry.path().filename());
        if (name.find(schemaMarker) == std::string::npos)
            std::filesystem::remove(entry.path(), ec);
    }
}

bool ReadBinaryFile(const std::filesystem::path& path, std::vector<uint8_t>& outBytes)
{
    // Nicht vererbbar lesen (siehe WriteFileNoInherit) — sonst haelt ein parallel
    // gestarteter Compiler-Prozess die Ausgabedatei offen und das Aufraeumen scheitert.
#if defined(_WIN32)
    FILE* file = _wfopen(path.c_str(), L"rbN");
#else
    FILE* file = std::fopen(path.c_str(), "rbe");
#endif
    if (!file)
        return false;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    bool ok = !ec;
    if (ok)
    {
        outBytes.resize(static_cast<size_t>(size));
        ok = size == 0 || std::fread(outBytes.data(), 1u, outBytes.size(), file) == outBytes.size();
    }
    std::fclose(file);
    return ok;
}

static bool ReadTextFile(const std::filesystem::path& path, std::string& outText)
{
    platform::AssetInput in(path, std::ios::binary);
    if (!in)
        return false;
    outText.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

static std::filesystem::path NormalizePath(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto weak = std::filesystem::weakly_canonical(path, ec);
    return ec ? path.lexically_normal() : weak;
}

// Pfad fuer Cache-Schluessel: relativ zum Engine-Asset-Ordner bzw. zum Ordner,
// der den Shader-Cache enthaelt (Projekt- bzw. Spielordner). So bleibt ein
// mitgelieferter Cache gueltig, wenn das Spiel in einem anderen Ordner liegt.
static std::string PortableCachePath(const std::filesystem::path& path)
{
    // Relative Asset-Pfade sind bereits ortsunabhaengig — nicht ueber das
    // Arbeitsverzeichnis absolut machen.
    if (path.is_relative())
        return PathToGenericUtf8(path.lexically_normal());
    const std::filesystem::path normalized = NormalizePath(path);
    auto relativeTo = [&normalized](const std::filesystem::path& root, std::string& out) {
        if (root.empty())
            return false;
        const std::filesystem::path base = NormalizePath(root);
        const std::filesystem::path rel  = normalized.lexically_relative(base);
        if (rel.empty() || rel.is_absolute() || *rel.begin() == "..")
            return false;
        out = PathToGenericUtf8(rel);
        return true;
    };

    std::string rel;
    if (relativeTo(GetEngineAssetDirectory(), rel))
        return "engine:/" + rel;
    if (relativeTo(GetShaderCacheRoot().parent_path(), rel))
        return "root:/" + rel;
    return PathToGenericUtf8(normalized);
}

// -----------------------------------------------------------------------------
// Include expansion
// -----------------------------------------------------------------------------
static bool ParseInclude(std::string_view line, std::string& outInclude)
{
    const std::string trimmed = Trim(line);
    if (trimmed.rfind("#include", 0u) != 0u)
        return false;

    const size_t firstQuote = trimmed.find('"');
    const size_t lastQuote  = trimmed.find_last_of('"');
    if (firstQuote != std::string::npos && lastQuote != std::string::npos && lastQuote > firstQuote)
    {
        outInclude = trimmed.substr(firstQuote + 1u, lastQuote - firstQuote - 1u);
        return !outInclude.empty();
    }

    const size_t firstAngle = trimmed.find('<');
    const size_t lastAngle  = trimmed.find_last_of('>');
    if (firstAngle != std::string::npos && lastAngle != std::string::npos && lastAngle > firstAngle)
    {
        outInclude = trimmed.substr(firstAngle + 1u, lastAngle - firstAngle - 1u);
        return !outInclude.empty();
    }

    return false;
}

static bool ExpandIncludesRecursive(const std::filesystem::path& path,
                                    std::set<std::string>& recursionGuard,
                                    std::set<std::string>& dependencySet,
                                    SourceBundle& outBundle,
                                    std::string* outError);

static bool ExpandSourceIncludes(const std::string& source,
                                 const std::filesystem::path& sourceDirectory,
                                 std::set<std::string>& recursionGuard,
                                 std::set<std::string>& dependencySet,
                                 SourceBundle& outBundle,
                                 std::string* outError)
{
    std::istringstream input(source);
    std::string        line;
    while (std::getline(input, line))
    {
        std::string includePath;
        if (ParseInclude(line, includePath))
        {
            const auto include = PathFromUtf8(includePath);
            std::filesystem::path resolved = NormalizePath(sourceDirectory / include);
            if (sourceDirectory.empty() || !platform::AssetExists(resolved))
                resolved = NormalizePath(GetEngineAssetDirectory() / include);
            const std::string marker = PortableCachePath(resolved);
            outBundle.preprocessedSource += "\n/*BEGIN_INCLUDE:" + marker + "*/\n";
            if (!ExpandIncludesRecursive(resolved, recursionGuard, dependencySet, outBundle, outError))
                return false;
            outBundle.preprocessedSource += "\n/*END_INCLUDE:" + marker + "*/\n";
            continue;
        }
        outBundle.preprocessedSource += line;
        outBundle.preprocessedSource.push_back('\n');
    }

    return true;
}

static bool ExpandIncludesRecursive(const std::filesystem::path& path,
                                    std::set<std::string>& recursionGuard,
                                    std::set<std::string>& dependencySet,
                                    SourceBundle& outBundle,
                                    std::string* outError)
{
    const auto canonical = NormalizePath(path);
    const std::string canonicalKey = PathToGenericUtf8(canonical);
    if (!recursionGuard.insert(canonicalKey).second)
    {
        SetError(outError, "cyclic shader include detected: " + canonicalKey);
        return false;
    }

    std::string source;
    if (!ReadTextFile(canonical, source))
    {
        SetError(outError, "failed to read shader source/include: " + canonicalKey);
        return false;
    }
    if (dependencySet.insert(canonicalKey).second)
        outBundle.dependencies.push_back({PortableCachePath(canonical), HashBytes(source.data(), source.size())});

    const bool expanded = ExpandSourceIncludes(source, canonical.parent_path(), recursionGuard,
                                               dependencySet, outBundle, outError);
    recursionGuard.erase(canonicalKey);
    return expanded;
}

static bool BuildSourceBundle(const assets::ShaderAsset& asset, SourceBundle& bundle, std::string* outError)
{
    std::set<std::string> recursionGuard;
    std::set<std::string> dependencySet;
    if (!asset.resolvedPath.empty())
    {
        bundle.canonicalSourcePath = NormalizePath(PathFromUtf8(asset.resolvedPath));
        if (!ExpandIncludesRecursive(bundle.canonicalSourcePath, recursionGuard, dependencySet, bundle, outError))
            return false;
    }
    else
    {
        const auto& source = asset.sourceCode;
        bundle.dependencies.push_back({asset.path.empty() ? asset.debugName : asset.path,
                                       HashBytes(source.data(), source.size())});
        if (asset.sourceLanguage == assets::ShaderSourceLanguage::HLSL &&
            source.find("#include") != std::string::npos)
        {
            if (!ExpandSourceIncludes(source, {}, recursionGuard, dependencySet, bundle, outError))
                return false;
        }
        else
        {
            bundle.preprocessedSource = source;
        }
    }

    std::sort(bundle.dependencies.begin(), bundle.dependencies.end(),
        [](const auto& a, const auto& b) { return a.path < b.path; });
    return true;
}

// -----------------------------------------------------------------------------
// Artifact cache key construction
// -----------------------------------------------------------------------------
static std::string GetTargetProfileString(assets::ShaderTargetProfile profile)
{
    return ShaderCompiler::ToString(profile);
}

static std::string GetBinaryFormatString(ShaderBinaryFormat format)
{
    switch (format)
    {
    case ShaderBinaryFormat::SourceText: return "source";
    case ShaderBinaryFormat::Spirv:      return "spirv";
    case ShaderBinaryFormat::Dxbc:       return "dxbc";
    case ShaderBinaryFormat::Dxil:       return "dxil";
    default:                             return "none";
    }
}

// How the backend compiler optimizes this format in this build; must match
// ShaderCompilerDXC.cpp / ShaderCompilerSPIRV.cpp. Debug builds compile
// SPIR-V and DXIL with -Od (unless KROM_VULKAN_FORCE_O3 is set), Release with
// -O3. Debug and Release editors share the project cache, so without this in
// the key a Release editor ran shaders a Debug editor had compiled unoptimized.
// FXC (DXBC) uses the same flags in every build.
static uint64_t CompileOptimizationKey(ShaderBinaryFormat format)
{
    if (format != ShaderBinaryFormat::Spirv && format != ShaderBinaryFormat::Dxil)
        return 0u;
#ifndef NDEBUG
    if (const char* value = std::getenv("KROM_VULKAN_FORCE_O3"))
        if (value[0] != '\0' && value[0] != '0')
            return 0u;
    return 1u; // unoptimized, with debug info
#else
    return 0u;
#endif
}

static std::string BuildArtifactCacheKeyForSchema(const assets::ShaderAsset& asset,
                                                  assets::ShaderTargetProfile target,
                                                  ShaderBinaryFormat binaryFormat,
                                                  const ShaderInterfaceLayout& interfaceLayout,
                                                  const SourceBundle& bundle,
                                                  const std::vector<std::string>& defines,
                                                  uint32_t schemaVersion)
{
    uint64_t h0 = 1469598103934665603ull;
    uint64_t h1 = 1099511628211ull;

    auto mix = [&](std::string_view label, uint64_t value)
    {
        h0 = HashCombine(h0, HashString(label));
        h0 = HashCombine(h0, value);
        h1 = HashCombine(h1, value ^ HashString(label));
    };

    mix("schema",          schemaVersion);
    if (const char* generation = std::getenv("KROM_SHADER_CACHE_GENERATION"))
        mix("user_generation", HashString(generation));
    mix("stage",           static_cast<uint64_t>(asset.stage));
    mix("source_language", static_cast<uint64_t>(asset.sourceLanguage));
    mix("target",          static_cast<uint64_t>(target));
    mix("binary_format",   static_cast<uint64_t>(binaryFormat));
    mix("optimization",    CompileOptimizationKey(binaryFormat));
    mix("interface_layout",interfaceLayout.layoutHash);
    mix("entry_point",     HashString(asset.entryPoint.empty()
                               ? std::string_view("main") : std::string_view(asset.entryPoint)));
    mix("source_path",     HashString(PortableCachePath(bundle.canonicalSourcePath)));
    mix("source_text",     HashBytes(bundle.preprocessedSource.data(), bundle.preprocessedSource.size()));

    for (const auto& dep : bundle.dependencies)
    {
        mix("dep_path", HashString(dep.path));
        mix("dep_hash", dep.contentHash);
    }
    for (const auto& def : defines)
        mix("define", HashString(def));

    std::ostringstream oss;
    oss << "v" << schemaVersion
        << '_' << Hex64(h0) << Hex64(h1)
        << '_' << GetTargetProfileString(target)
        << '_' << GetBinaryFormatString(binaryFormat);
    return oss.str();
}

static std::string BuildArtifactCacheKey(const assets::ShaderAsset& asset,
                                         assets::ShaderTargetProfile target,
                                         ShaderBinaryFormat binaryFormat,
                                         const ShaderInterfaceLayout& interfaceLayout,
                                         const SourceBundle& bundle,
                                         const std::vector<std::string>& defines)
{
    return BuildArtifactCacheKeyForSchema(asset, target, binaryFormat, interfaceLayout, bundle,
                                         defines, kShaderArtifactCacheSchemaVersion);
}

// Hash der stabilen Shader-Identität (Pfad + Stage + Target + Defines).
// Ändert sich NICHT wenn nur der Shader-Inhalt geändert wird.
// Dient als Datei-Präfix damit alte Versionen desselben Shaders beim Schreiben gelöscht werden.
static std::string BuildArtifactLogicalKey(const assets::ShaderAsset& asset,
                                           assets::ShaderTargetProfile target,
                                           ShaderBinaryFormat binaryFormat,
                                           const ShaderInterfaceLayout& interfaceLayout,
                                           const std::vector<std::string>& defines)
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](std::string_view label, uint64_t value)
    {
        h = HashCombine(h, HashString(label));
        h = HashCombine(h, value);
    };

    mix("schema",          kShaderArtifactCacheSchemaVersion);
    if (const char* gen = std::getenv("KROM_SHADER_CACHE_GENERATION"))
        mix("user_generation", HashString(gen));
    mix("stage",           static_cast<uint64_t>(asset.stage));
    mix("source_language", static_cast<uint64_t>(asset.sourceLanguage));
    mix("target",          static_cast<uint64_t>(target));
    mix("binary_format",   static_cast<uint64_t>(binaryFormat));
    // Debug and Release artifacts of one shader live side by side; with one
    // logical key each build would delete the other's file on every write.
    mix("optimization",    CompileOptimizationKey(binaryFormat));
    mix("interface_layout", interfaceLayout.layoutHash);
    mix("entry_point",     HashString(asset.entryPoint.empty() ? "main" : asset.entryPoint));
    mix("asset_path",      HashString(asset.path.empty() ? asset.debugName
                                          : PortableCachePath(PathFromUtf8(asset.path))));
    for (const auto& def : defines)
        mix("define", HashString(def));

    return Hex64(h);
}

// -----------------------------------------------------------------------------
// Binary serialisation helpers (artifact cache I/O)
// -----------------------------------------------------------------------------
struct BinaryReader
{
    const std::vector<uint8_t>& bytes;
    size_t offset = 0u;

    template<typename T>
    bool Read(T& out)
    {
        if (offset + sizeof(T) > bytes.size())
            return false;
        std::memcpy(&out, bytes.data() + offset, sizeof(T));
        offset += sizeof(T);
        return true;
    }

    bool ReadString(std::string& out)
    {
        uint32_t size = 0u;
        if (!Read(size) || offset + size > bytes.size())
            return false;
        out.assign(reinterpret_cast<const char*>(bytes.data() + offset), size);
        offset += size;
        return true;
    }

    bool ReadBytes(std::vector<uint8_t>& out)
    {
        uint32_t size = 0u;
        if (!Read(size) || offset + size > bytes.size())
            return false;
        out.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                   bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
        offset += size;
        return true;
    }
};

struct BinaryWriter
{
    std::vector<uint8_t> bytes;

    template<typename T>
    void Write(const T& value)
    {
        const auto* ptr = reinterpret_cast<const uint8_t*>(&value);
        bytes.insert(bytes.end(), ptr, ptr + sizeof(T));
    }

    void WriteString(const std::string& value)
    {
        const uint32_t size = static_cast<uint32_t>(value.size());
        Write(size);
        bytes.insert(bytes.end(), value.begin(), value.end());
    }

    void WriteBytes(const std::vector<uint8_t>& value)
    {
        const uint32_t size = static_cast<uint32_t>(value.size());
        Write(size);
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
};

// -----------------------------------------------------------------------------
// Artifact disk cache
// -----------------------------------------------------------------------------
static bool LoadArtifactFromDisk(const std::filesystem::path& cachePath,
                                 const std::string& expectedCacheKey,
                                 assets::CompiledShaderArtifact& outCompiled)
{
    std::vector<uint8_t> fileBytes;
    if (!ReadBinaryFile(cachePath, fileBytes))
        return false;

    BinaryReader reader{ fileBytes };
    std::string  magic;
    if (!reader.ReadString(magic) || magic != kCacheMagic)
        return false;

    uint32_t schemaVersion = 0u;
    if (!reader.Read(schemaVersion) || schemaVersion != kShaderArtifactCacheSchemaVersion)
        return false;

    uint32_t target = 0u, stage = 0u, binaryFormat = 0u, stageMask = 0u;
    uint64_t sourceHash = 0ull, layoutHash = 0ull, contractHash = 0ull;
    uint8_t  usesBindingModel = 0u;
    if (!reader.Read(target)       || !reader.Read(stage)          ||
        !reader.Read(binaryFormat) || !reader.Read(stageMask)      ||
        !reader.Read(sourceHash)   || !reader.Read(layoutHash)     ||
        !reader.Read(contractHash) || !reader.Read(usesBindingModel))
    {
        return false;
    }

    if (!reader.ReadString(outCompiled.entryPoint)  ||
        !reader.ReadString(outCompiled.debugName)   ||
        !reader.ReadString(outCompiled.cacheKey)    ||
        !reader.ReadString(outCompiled.sourceText)  ||
        !reader.ReadBytes (outCompiled.bytecode))
    {
        return false;
    }

    uint32_t defineCount = 0u;
    if (!reader.Read(defineCount))
        return false;
    outCompiled.defines.clear();
    outCompiled.defines.reserve(defineCount);
    for (uint32_t i = 0; i < defineCount; ++i)
    {
        std::string value;
        if (!reader.ReadString(value))
            return false;
        outCompiled.defines.push_back(std::move(value));
    }

    uint32_t depCount = 0u;
    if (!reader.Read(depCount))
        return false;
    outCompiled.dependencies.clear();
    outCompiled.dependencies.reserve(depCount);
    for (uint32_t i = 0; i < depCount; ++i)
    {
        assets::ShaderDependencyRecord dep{};
        if (!reader.ReadString(dep.path) || !reader.Read(dep.contentHash))
            return false;
        outCompiled.dependencies.push_back(std::move(dep));
    }

    if (outCompiled.cacheKey != expectedCacheKey)
        return false;

    outCompiled.cacheSchemaVersion = schemaVersion;
    outCompiled.target             = static_cast<assets::ShaderTargetProfile>(target);
    outCompiled.stage              = static_cast<assets::ShaderStage>(stage);
    outCompiled.sourceHash         = sourceHash;

    outCompiled.contract.api          = ResolveTargetApiNameSpaceSafe(outCompiled.target);
    outCompiled.contract.binaryFormat = static_cast<ShaderBinaryFormat>(binaryFormat);
    outCompiled.contract.stageMask    = stageMask;
    outCompiled.contract.interfaceLayout = BuildEngineInterfaceLayout(outCompiled.stage);
    outCompiled.contract.interfaceLayout.layoutHash              = layoutHash;
    outCompiled.contract.interfaceLayout.usesEngineBindingModel  = (usesBindingModel != 0u);

    outCompiled.contract.pipelineBinding.bindingLayout     = BuildEnginePipelineBindingLayout();
    outCompiled.contract.pipelineBinding.runtimeLayout     = BuildEngineDescriptorRuntimeLayout();
    outCompiled.contract.pipelineBinding.bindingSignature  =
        DerivePipelineBindingSignatureDesc(outCompiled.contract.pipelineBinding.runtimeLayout);
    outCompiled.contract.pipelineBinding.bindingLayoutHash =
        HashBindingLayoutDescLocal(outCompiled.contract.pipelineBinding.bindingLayout);
    outCompiled.contract.pipelineBinding.runtimeLayoutHash =
        HashDescriptorRuntimeLayoutDescLocal(outCompiled.contract.pipelineBinding.runtimeLayout);
    outCompiled.contract.pipelineBinding.bindingSignatureHash =
        HashPipelineBindingSignatureDesc(outCompiled.contract.pipelineBinding.bindingSignature);
    outCompiled.contract.pipelineBinding.interfaceLayoutHash = layoutHash;
    outCompiled.contract.pipelineBinding.bindingSignatureKey =
        BuildPipelineBindingSignatureKey(outCompiled.contract.pipelineBinding.runtimeLayout,
                                        layoutHash,
                                        outCompiled.contract.pipelineBinding.bindingSignature.staticSamplerPolicy);
    outCompiled.contract.pipelineBinding.computeRuntime     = ComputeRuntimeDesc{};
    outCompiled.contract.pipelineBinding.computeRuntimeHash =
        HashComputeRuntimeDesc(outCompiled.contract.pipelineBinding.computeRuntime);
    outCompiled.contract.pipelineStateKey =
        HashCombine(outCompiled.contract.pipelineBinding.bindingSignatureKey,
            HashCombine(outCompiled.contract.interfaceLayout.layoutHash,
                HashCombine(static_cast<uint64_t>(outCompiled.contract.stageMask),
                    HashCombine(static_cast<uint64_t>(outCompiled.contract.binaryFormat),
                                outCompiled.contract.pipelineBinding.computeRuntimeHash))));
    outCompiled.contract.contractHash = contractHash;
    return outCompiled.IsValid();
}

static bool SaveArtifactToDisk(const std::filesystem::path& cachePath,
                               const assets::CompiledShaderArtifact& compiled)
{
    BinaryWriter writer{};
    writer.WriteString(std::string(kCacheMagic));
    writer.Write(compiled.cacheSchemaVersion);
    writer.Write(static_cast<uint32_t>(compiled.target));
    writer.Write(static_cast<uint32_t>(compiled.stage));
    writer.Write(static_cast<uint32_t>(compiled.contract.binaryFormat));
    writer.Write(compiled.contract.stageMask);
    writer.Write(compiled.sourceHash);
    writer.Write(compiled.contract.interfaceLayout.layoutHash);
    writer.Write(compiled.contract.contractHash);
    const uint8_t usesBindingModel = compiled.contract.interfaceLayout.usesEngineBindingModel ? 1u : 0u;
    writer.Write(usesBindingModel);
    writer.WriteString(compiled.entryPoint);
    writer.WriteString(compiled.debugName);
    writer.WriteString(compiled.cacheKey);
    writer.WriteString(compiled.sourceText);
    writer.WriteBytes(compiled.bytecode);

    const uint32_t defineCount = static_cast<uint32_t>(compiled.defines.size());
    writer.Write(defineCount);
    for (const auto& def : compiled.defines)
        writer.WriteString(def);

    const uint32_t depCount = static_cast<uint32_t>(compiled.dependencies.size());
    writer.Write(depCount);
    for (const auto& dep : compiled.dependencies)
    {
        writer.WriteString(dep.path);
        writer.Write(dep.contentHash);
    }

    std::error_code ec;
    std::filesystem::create_directories(cachePath.parent_path(), ec);

    // Alte Versionen desselben Shaders löschen: gleicher logischer Präfix, anderer Content-Hash.
    // Der logische Präfix ist die ersten 16+1 Zeichen nach "v{schema}_" im Dateinamen.
    const std::string newName = PathToUtf8(cachePath.filename());
    // Format: v{schema}_{logicalhex16}_{rest}.bin  → Präfix = "v{schema}_{logicalhex16}_"
    const size_t secondUnderscore = newName.find('_', newName.find('_') + 1u);
    if (secondUnderscore != std::string::npos)
    {
        const std::string logicalPrefix = newName.substr(0u, secondUnderscore + 1u);
        for (const auto& entry : std::filesystem::directory_iterator(cachePath.parent_path(), ec))
        {
            if (!entry.is_regular_file(ec) || entry.path() == cachePath)
                continue;
            const std::string name = PathToUtf8(entry.path().filename());
            if (name.rfind(logicalPrefix, 0u) != 0u)
                continue;
            // A temporary file may be another worker's, about to be published:
            // only one left behind long ago (crash) goes.
            std::error_code timeError;
            const auto written = entry.last_write_time(timeError);
            const bool leftBehind = entry.path().extension() == ".tmp" && !timeError &&
                written < std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
            if (entry.path().extension() == ".bin" || leftBehind)
                std::filesystem::remove(entry.path(), ec);
        }
    }

    // Two workers (or editors) may compile the same shader at once: each writes its
    // own file, and the rename replaces the published one as a whole. If it fails
    // (someone reads the published file just now) that file stays; it is never
    // deleted to make room.
    const std::filesystem::path tempPath =
        cachePath.parent_path() / PathFromUtf8(MakeUniqueTempStem(newName) + ".tmp");
    std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(writer.bytes.data()),
              static_cast<std::streamsize>(writer.bytes.size()));
    out.close();
    ec.clear();
    if (out)
        std::filesystem::rename(tempPath, cachePath, ec);
    if (!out || ec)
    {
        std::error_code ignored;
        std::filesystem::remove(tempPath, ignored);
        return false;
    }
    return true;
}

// -----------------------------------------------------------------------------
// Backend dispatch
// -----------------------------------------------------------------------------
static bool CompileBackendArtifact(const assets::ShaderAsset& asset,
                                   assets::ShaderTargetProfile target,
                                   const SourceBundle& bundle,
                                   const std::vector<std::string>& defines,
                                   assets::CompiledShaderArtifact& outCompiled,
                                   std::string* outError)
{
    if ((asset.stage == assets::ShaderStage::Task || asset.stage == assets::ShaderStage::Mesh) &&
        target != assets::ShaderTargetProfile::Vulkan_SPIRV)
    {
        SetError(outError, "Task and mesh stages require the Vulkan shader target");
        return false;
    }
    switch (target)
    {
    case assets::ShaderTargetProfile::Vulkan_SPIRV:
        // HLSL primary path: DXC -spirv, register shifts match BindingRegisterRanges.
        // GLSL fallback path: shaderc/glslangValidator for shaders written in GLSL.
        if (asset.sourceLanguage == assets::ShaderSourceLanguage::HLSL)
            return CompileHlslToSpirvWithDxc(asset, bundle, defines, outCompiled, outError);
#if KROM_HAS_SHADERC
        return CompileToSpirv(asset, bundle, defines, outCompiled, outError);
#else
        return CompileToSpirvWithTool(asset, bundle, defines, outCompiled, outError);
#endif
    case assets::ShaderTargetProfile::DirectX11_SM5:
        return CompileToD3DBytecode(asset, target, bundle, defines, outCompiled, outError);
    case assets::ShaderTargetProfile::DirectX12_SM6:
        return CompileToDxilWithTool(asset, bundle, defines, outCompiled, outError);
    case assets::ShaderTargetProfile::Null:
    case assets::ShaderTargetProfile::Generic:
    default:
        // Null/Generic: preprocessedSource unverändert durchreichen.
        // BuildShaderSource ist GLSL-spezifisch; für HLSL-Quellen (kein #version)
        // würde es ein leeres Ergebnis liefern.
        outCompiled.sourceText = bundle.preprocessedSource.empty() ? "// null" : bundle.preprocessedSource;
        outCompiled.bytecode.clear();
        return true;
    }
}

// -----------------------------------------------------------------------------
// CacheFirstCompile — top-level entry point called by ShaderCompiler.cpp
// -----------------------------------------------------------------------------
bool CacheFirstCompile(const assets::ShaderAsset& asset,
                       assets::ShaderTargetProfile target,
                       std::vector<std::string> defines,
                       assets::CompiledShaderArtifact& outCompiled,
                       std::string* outError,
                       bool cacheOnly)
{
    using Clock = std::chrono::steady_clock;
    const auto compileStart = Clock::now();
    const CompilePathsScope pathsOfThisCompile;
    const ShaderBinaryFormat   binaryFormat    = ShaderCompiler::ResolveBinaryFormat(target);
    const ShaderInterfaceLayout interfaceLayout = BuildEngineInterfaceLayout(asset.stage);
    SourceBundle bundle{};
    if (!BuildSourceBundle(asset, bundle, outError))
        return false;

    if (bundle.preprocessedSource.empty() && asset.sourceCode.empty() && asset.bytecode.empty())
    {
        SetError(outError, "shader asset has neither source nor bytecode");
        return false;
    }
    // Keep diagnostic shader variants separate in both cache keys. Only
    // invalidate shaders that include the relevant opt-in code.
    if (target == assets::ShaderTargetProfile::Vulkan_SPIRV ||
        target == assets::ShaderTargetProfile::DirectX11_SM5)
    {
        for (const char* name : { "KROM_OPT_GI_TRACE", "KROM_OPT_CASCADES",
                                  "KROM_OPT_BVH_ACCESS", "KROM_OPT_SURFACE_CACHE",
                                  "KROM_OPT_REUSE_DIRECT", "KROM_OPT_SUN_BLOCKER",
                                  "KROM_OPT_SKIP_SKY", "KROM_OPT_RC_STABLE",
                                  "KROM_OPT_BVH_TRIANGLE" })
        {
            const char* value = std::getenv(name);
            if (value && std::string_view(value) == "1" &&
                bundle.preprocessedSource.find(name) != std::string::npos)
                defines.emplace_back(name);
        }
    }
    outCompiled = {};
    outCompiled.target             = target;
    outCompiled.stage              = asset.stage;
    outCompiled.entryPoint         = asset.entryPoint.empty() ? "main" : asset.entryPoint;
    outCompiled.debugName          = asset.debugName;
    outCompiled.defines            = defines;
    outCompiled.cacheSchemaVersion = kShaderArtifactCacheSchemaVersion;
    outCompiled.dependencies       = bundle.dependencies;
    outCompiled.contract.api          = ResolveTargetApiNameSpaceSafe(target);
    outCompiled.contract.binaryFormat = binaryFormat;
    outCompiled.contract.stageMask    = StageMaskBits(asset.stage);
    outCompiled.contract.interfaceLayout = interfaceLayout;

    outCompiled.contract.pipelineBinding.bindingLayout     = BuildEnginePipelineBindingLayout();
    outCompiled.contract.pipelineBinding.runtimeLayout     = BuildEngineDescriptorRuntimeLayout();
    outCompiled.contract.pipelineBinding.bindingSignature  =
        DerivePipelineBindingSignatureDesc(outCompiled.contract.pipelineBinding.runtimeLayout);
    outCompiled.contract.pipelineBinding.bindingLayoutHash =
        HashBindingLayoutDescLocal(outCompiled.contract.pipelineBinding.bindingLayout);
    outCompiled.contract.pipelineBinding.runtimeLayoutHash =
        HashDescriptorRuntimeLayoutDescLocal(outCompiled.contract.pipelineBinding.runtimeLayout);
    outCompiled.contract.pipelineBinding.bindingSignatureHash =
        HashPipelineBindingSignatureDesc(outCompiled.contract.pipelineBinding.bindingSignature);
    outCompiled.contract.pipelineBinding.interfaceLayoutHash = interfaceLayout.layoutHash;
    outCompiled.contract.pipelineBinding.bindingSignatureKey =
        BuildPipelineBindingSignatureKey(outCompiled.contract.pipelineBinding.runtimeLayout,
                                        interfaceLayout.layoutHash,
                                        outCompiled.contract.pipelineBinding.bindingSignature.staticSamplerPolicy);
    outCompiled.contract.pipelineBinding.computeRuntime     = ComputeRuntimeDesc{};
    outCompiled.contract.pipelineBinding.computeRuntimeHash =
        HashComputeRuntimeDesc(outCompiled.contract.pipelineBinding.computeRuntime);

    outCompiled.cacheKey = BuildArtifactCacheKey(asset, target, binaryFormat, interfaceLayout, bundle, defines);

    // Beim ersten Aufruf: alle .bin-Dateien anderer Schema-Versionen löschen.
    const std::filesystem::path cacheRoot = GetShaderCacheRoot();
    CleanStaleSchemaArtifacts(cacheRoot);

    // Dateiname: "{logicalhex16}_{cachekey}.bin"
    // Logischer Präfix bleibt stabil wenn sich nur der Inhalt ändert → Cleanup findet alte Datei.
    const std::string logicalKey = BuildArtifactLogicalKey(asset, target, binaryFormat, interfaceLayout, defines);
    const std::filesystem::path cachePath = cacheRoot / PathFromUtf8(logicalKey + "_" + outCompiled.cacheKey + ".bin");

    // --- Cache hit ---
    if (LoadArtifactFromDisk(cachePath, outCompiled.cacheKey, outCompiled))
    {
        const auto elapsedMs = std::chrono::duration<double, std::milli>(Clock::now() - compileStart).count();
        Debug::LogVerbose("ShaderCache: HIT target=%s shader='%s' stage=%u defines=%zu time=%.2f ms",
            ShaderCompiler::ToString(target),
            asset.debugName.empty() ? asset.path.c_str() : asset.debugName.c_str(),
            static_cast<unsigned>(asset.stage),
            defines.size(),
            elapsedMs);
        return true;
    }

    if (cacheOnly)
        return false;

    // --- Compile ---
    const auto backendCompileStart = Clock::now();
    if (!asset.bytecode.empty() && defines.empty())
    {
        outCompiled.bytecode = asset.bytecode;
        outCompiled.sourceText.clear();
    }
    else
    {
        if (!CompileBackendArtifact(asset, target, bundle, defines, outCompiled, outError))
            return false;
    }
    const auto backendCompileMs = std::chrono::duration<double, std::milli>(Clock::now() - backendCompileStart).count();

    if (!outCompiled.bytecode.empty())
        outCompiled.sourceHash = HashBytes(outCompiled.bytecode.data(), outCompiled.bytecode.size());
    else
        outCompiled.sourceHash = HashBytes(outCompiled.sourceText.data(), outCompiled.sourceText.size());

    outCompiled.contract.pipelineStateKey =
        HashCombine(outCompiled.contract.pipelineBinding.bindingSignatureKey,
            HashCombine(outCompiled.contract.interfaceLayout.layoutHash,
                HashCombine(static_cast<uint64_t>(outCompiled.contract.stageMask),
                    HashCombine(static_cast<uint64_t>(outCompiled.contract.binaryFormat),
                                outCompiled.contract.pipelineBinding.computeRuntimeHash))));
    outCompiled.contract.contractHash =
        HashCombine(outCompiled.contract.pipelineStateKey,
            HashCombine(static_cast<uint64_t>(outCompiled.contract.api),
                        HashString(outCompiled.cacheKey)));

    if (!ShaderCompiler::IsRuntimeConsumable(outCompiled))
    {
        SetError(outError, "compiled shader artifact is empty");
        return false;
    }

    SaveArtifactToDisk(cachePath, outCompiled);
    const auto totalMs = std::chrono::duration<double, std::milli>(Clock::now() - compileStart).count();
    Debug::LogVerbose("ShaderCache: MISS target=%s shader='%s' stage=%u defines=%zu backend=%.2f ms total=%.2f ms bytes=%zu",
        ShaderCompiler::ToString(target),
        asset.debugName.empty() ? asset.path.c_str() : asset.debugName.c_str(),
        static_cast<unsigned>(asset.stage),
        defines.size(),
        backendCompileMs,
        totalMs,
        outCompiled.bytecode.empty() ? outCompiled.sourceText.size() : outCompiled.bytecode.size());
    return true;
}

} // namespace engine::renderer::internal

namespace engine::renderer {
void ShaderCompiler::SetCacheDirectory(const std::filesystem::path& dir) noexcept
{
    internal::ChangeCompilerPaths([&](internal::CompilerPaths& paths) { paths.shaderCacheDir = dir; });
}

std::filesystem::path ShaderCompiler::GetCacheDirectory()
{
    return internal::GetShaderCacheRoot();
}

void ShaderCompiler::SetEngineAssetDirectory(const std::filesystem::path& dir) noexcept
{
    internal::ChangeCompilerPaths([&](internal::CompilerPaths& paths) { paths.engineAssetDir = dir; });
}
} // namespace engine::renderer
