#include "app/editor/ScriptModuleHost.hpp"
#include "app/editor/BuildProcess.hpp"
#include "app/editor/BuildTools.hpp"
#include "platform/DynamicModule.hpp"
#include "BuildTargetNames.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/script/ScriptList.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/World.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <charconv>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string_view>
#include <system_error>
#include <unordered_set>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace engine::app {
using renderer::addons::editor::Translate;
using renderer::addons::editor::TranslateWithValue;

namespace {
namespace fs = std::filesystem;
std::vector<fs::path> ScriptFiles(const fs::path& root)
{
    std::vector<fs::path> files;
    for (const auto& folder : {root / "Assets/Scripts", root / "scripts"})
    {
        std::error_code ec;
        if (!fs::exists(folder, ec)) continue;
        // Verzeichnis-Zeitstempel erfassen auch entfernte/umbenannte Quellen,
        // wenn der Editor erst danach geoeffnet wurde.
        files.push_back(folder);
        for (const auto& entry : fs::recursive_directory_iterator(folder))
        {
            if (entry.is_directory()) { files.push_back(entry.path()); continue; }
            const auto ext = entry.path().extension();
            if (entry.is_regular_file() && (ext == ".h" || ext == ".hpp" || ext == ".cpp" || ext == ".cxx"))
                files.push_back(entry.path());
        }
    }
    if (fs::exists(root / "generated/ScriptBindings.cpp"))
        files.push_back(root / "generated/ScriptBindings.cpp");
    std::sort(files.begin(), files.end());
    return files;
}

// Eindeutiger Link-PDB-Suffix aus WriteScriptModulePdb.cmake: JJJJMMTT_hhmmss_<16 hex>.
bool IsLinkPdbSuffix(std::string_view suffix)
{
    if (suffix.size() != 32u || suffix[8] != '_' || suffix[15] != '_') return false;
    for (size_t i = 0; i < suffix.size(); ++i)
    {
        if (i == 8u || i == 15u) continue;
        const char c = suffix[i];
        const bool digit = c >= '0' && c <= '9';
        if (i < 15u ? !digit : !(digit || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// Jeder Link hinterlaesst eine neue PDB. Alte dieses Ziels entfernen; vom Debugger
// gesperrte bleiben liegen und werden beim naechsten Laden erneut versucht.
void RemoveStaleLinkPdbs(const fs::path& library, const fs::path& keep)
{
    const auto prefix = PathToUtf8(library.stem()) + "_";
    std::vector<fs::path> stale;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(library.parent_path(), ec))
    {
        const auto name = PathToUtf8(entry.path().filename());
        if (entry.path().extension() != ".pdb" || entry.path().filename() == keep ||
            name.size() <= prefix.size() + 4u || name.rfind(prefix, 0) != 0 ||
            !IsLinkPdbSuffix(std::string_view(name).substr(prefix.size(), name.size() - prefix.size() - 4u)))
            continue;
        stale.push_back(entry.path());
    }
    for (const auto& path : stale)
    {
        std::error_code ignored;
        fs::remove(path, ignored);
    }
}

std::string NinjaPathKey(std::string_view path)
{
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

void CloseModule(void* module)
{
    platform::UnloadDynamicModule(module);
}

void ForwardLog(LogLevel level, const char* message)
{
    Debug::NotifyLog(level, message);
}

uint64_t CurrentProcessId()
{
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return uint64_t(::getpid());
#endif
}

bool SessionOwnerMayBeAlive(const fs::path& directory)
{
    const auto name = PathToUtf8(directory.filename());
    const auto end = name.find('_', 8);
    if (end == std::string::npos) return true;
#ifdef _WIN32
    DWORD pid = 0;
#else
    pid_t pid = 0;
#endif
    const auto parsed = std::from_chars(name.data() + 8, name.data() + end, pid);
    if (parsed.ec != std::errc{} || parsed.ptr != name.data() + end) return true;
#ifdef _WIN32
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return GetLastError() != ERROR_INVALID_PARAMETER;
    const bool alive = WaitForSingleObject(process, 0) != WAIT_OBJECT_0;
    CloseHandle(process);
    return alive;
#else
    // Only "no such process" counts as gone (EPERM: alive, owned by another user).
    return pid <= 0 || ::kill(pid, 0) == 0 || errno != ESRCH;
#endif
}
}

ScriptModuleHost::~ScriptModuleHost()
{
    // App muss alle Instanzen/Factories vorher abloesen. Im Fehlerfall die DLL lieber
    // geladen lassen als spaeter aus deren bereits entladenem Code zu zerstoeren.
    if (m_module) Debug::LogError("ScriptModuleHost: Unload vor Zerstoerung fehlt.");
}

std::filesystem::path ScriptModuleHost::LibraryPath(const fs::path& buildDir, const std::string& target)
{
    if (const auto path = build::TargetPath(buildDir, "krom_scripts_" + target); !path.empty()) return path;
    return buildDir / "bin" / PathFromUtf8(std::string(build::ModulePrefix) + "krom_scripts_" + target + build::ModuleSuffix);
}

bool ScriptModuleHost::NeedsBuild(const fs::path& root, const fs::path& library) const
{
    if (!fs::exists(library)) return true;
    const auto stamp = fs::last_write_time(library);
    for (const auto& name : {std::string(build::StaticLibraryPrefix) + "engine_core" + build::StaticLibrarySuffix,
                             std::string(build::StaticLibraryPrefix) + "engine_script" + build::StaticLibrarySuffix})
    {
        const auto dependency = library.parent_path().parent_path() / "lib" / name;
        if (fs::exists(dependency) && fs::last_write_time(dependency) > stamp) return true;
    }
    // Ein Build ohne Neu-Link (z.B. nur ein neuer Ordner oder ein ungenutzter
    // Header) aendert die DLL nicht; bis zu dessen Start gelten die Quellen als gebaut.
    const auto scriptStamp = library == m_builtLibrary ? (std::max)(stamp, m_builtTime) : stamp;
    const auto files = ScriptFiles(root);
    if (m_module && library == m_sourceLibrary && files != m_scriptFiles) return true;
    for (const auto& file : files)
        if (fs::last_write_time(file) > scriptStamp) return true;
    return false;
}

void ScriptModuleHost::MarkBuilt(const fs::path& projectRoot, const fs::path& library,
                                 fs::file_time_type buildStart)
{
    m_builtLibrary = library;
    m_builtTime = buildStart;
    if (m_module && library == m_sourceLibrary)
        m_scriptFiles = ScriptFiles(projectRoot);
}

fs::path ScriptModuleHost::ReferencedPdb(const fs::path& library)
{
#ifdef _WIN32
    std::ifstream in(library, std::ios::binary);
    if (!in) return {};
    const std::string image((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto read = [&](size_t offset, auto& out) {
        if (offset > image.size() || image.size() - offset < sizeof(out)) return false;
        std::memcpy(&out, image.data() + offset, sizeof(out));
        return true;
    };
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!read(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
        !read(size_t(dos.e_lfanew), nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return {};
    const auto& debug = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (!debug.VirtualAddress || !debug.Size) return {};
    // RVA des Debug-Verzeichnisses ueber die Sektionstabelle in einen Dateioffset umrechnen.
    const size_t sectionTable = size_t(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
        nt.FileHeader.SizeOfOptionalHeader;
    size_t debugOffset = 0;
    bool mapped = false;
    for (WORD i = 0; i < nt.FileHeader.NumberOfSections && !mapped; ++i)
    {
        IMAGE_SECTION_HEADER section{};
        if (!read(sectionTable + i * sizeof(section), section)) return {};
        if (debug.VirtualAddress >= section.VirtualAddress &&
            debug.VirtualAddress < section.VirtualAddress + section.SizeOfRawData)
        {
            debugOffset = size_t(section.PointerToRawData) + (debug.VirtualAddress - section.VirtualAddress);
            mapped = true;
        }
    }
    if (!mapped) return {};
    constexpr uint32_t kCodeViewRsds = 0x53445352u; // "RSDS"
    for (DWORD i = 0; i < debug.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i)
    {
        IMAGE_DEBUG_DIRECTORY entry{};
        if (!read(debugOffset + i * sizeof(entry), entry)) return {};
        uint32_t signature = 0;
        if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry.SizeOfData <= 24u ||
            !read(entry.PointerToRawData, signature) || signature != kCodeViewRsds)
            continue;
        // RSDS: Signatur, GUID, Age, danach nullterminierter UTF-8-Pfad.
        const size_t begin = size_t(entry.PointerToRawData) + 24u;
        const size_t end = (std::min)(image.size(), size_t(entry.PointerToRawData) + entry.SizeOfData);
        if (begin >= end) continue;
        const std::string path(image.data() + begin, ::strnlen(image.data() + begin, end - begin));
        return PathFromUtf8(path).filename();
    }
#else
    (void)library;
#endif
    return {};
}

bool ScriptModuleHost::SourceLibraryChanged(const fs::path& library) const
{
    return !m_module || library != m_sourceLibrary || !fs::exists(library) ||
        fs::last_write_time(library) != m_sourceTime;
}

bool ScriptModuleHost::CheckEngineLibraries(const fs::path& buildDir, const fs::path& exe, std::string& error)
{
    std::error_code ec;
    const auto exeTime = fs::last_write_time(exe, ec);
    if (ec) { error = Translate("script.editor_timestamp_failed"); return false; }
    for (const auto& name : {std::string(build::StaticLibraryPrefix) + "engine_core" + build::StaticLibrarySuffix,
                             std::string(build::StaticLibraryPrefix) + "engine_script" + build::StaticLibrarySuffix})
    {
        const auto path = buildDir / "lib" / name;
        const auto time = fs::last_write_time(path, ec);
        if (ec) { error = Translate("script.engine_library_missing") + PathToUtf8(path); return false; }
        if (time > exeTime)
        {
            error = TranslateWithValue("script.engine_changed", name);
            return false;
        }
    }
    return true;
}

std::vector<fs::path> ScriptModuleHost::FindStaleSharedHeaders(
    std::string_view editorInputs, std::string_view deps, const std::string& scriptTarget,
    const fs::path& buildDir, const fs::path& sourceDir, fs::file_time_type editorTime,
    const fs::path& projectRoot)
{
    return StaleHeaders(FindSharedEngineHeaders(editorInputs, deps, scriptTarget, buildDir, sourceDir, projectRoot),
                        editorTime);
}

std::vector<fs::path> ScriptModuleHost::StaleHeaders(const std::vector<fs::path>& headers,
                                                     fs::file_time_type editorTime)
{
    std::vector<fs::path> stale;
    for (const auto& path : headers)
    {
        std::error_code ec;
        const auto time = fs::last_write_time(path, ec);
        if (!ec && time > editorTime) stale.push_back(path);
    }
    return stale;
}

std::vector<fs::path> ScriptModuleHost::FindSharedEngineHeaders(
    std::string_view editorInputs, std::string_view deps, const std::string& scriptTarget,
    const fs::path& buildDir, const fs::path& sourceDir, const fs::path& projectRoot)
{
    auto forEachLine = [](std::string_view text, auto&& visit) {
        while (!text.empty())
        {
            const auto end = text.find('\n');
            auto line = text.substr(0, end);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            visit(line);
            if (end == std::string_view::npos) break;
            text.remove_prefix(end + 1);
        }
    };
    std::unordered_set<std::string> editorObjects;
    forEachLine(editorInputs, [&](std::string_view line) {
        // MSVC objects end in .obj, GCC/Clang objects in .o.
        if ((line.size() > 4 && line.substr(line.size() - 4) == ".obj") ||
            (line.size() > 2 && line.substr(line.size() - 2) == ".o"))
            editorObjects.insert(NinjaPathKey(line));
    });
    // Header der Script-DLL und der in die Editor-EXE gelinkten Objekte getrennt sammeln.
    const std::string scriptDir = "CMakeFiles/" + scriptTarget + ".dir/";
    std::unordered_set<std::string> scriptHeaders, editorHeaders;
    std::unordered_set<std::string>* current = nullptr;
    forEachLine(deps, [&](std::string_view line) {
        if (line.empty()) { current = nullptr; return; }
        if (line.front() != ' ')
        {
            const auto object = NinjaPathKey(line.substr(0, line.find(": #deps")));
            current = object.rfind(scriptDir, 0) == 0 ? &scriptHeaders
                    : editorObjects.count(object) ? &editorHeaders : nullptr;
            return;
        }
        if (const auto first = line.find_first_not_of(' '); current && first != std::string_view::npos)
            current->insert(NinjaPathKey(line.substr(first)));
    });
    // Nur Engine-Quellen: Projekt-Scripts und Code ausserhalb des Repos ignorieren.
    auto canonical = [](const fs::path& path) {
        std::error_code ec;
        auto resolved = fs::weakly_canonical(path, ec);
        return ec ? path.lexically_normal() : resolved;
    };
    const auto source = canonical(sourceDir);
    const auto projects = canonical(sourceDir / "projects");
    const auto activeProject = projectRoot.empty() ? fs::path{} : canonical(projectRoot);
    auto under = [](const fs::path& path, const fs::path& base) {
        const auto relative = path.lexically_relative(base);
        return !relative.empty() && *relative.begin() != "..";
    };
    std::vector<fs::path> shared;
    for (const auto& header : scriptHeaders)
    {
        if (!editorHeaders.count(header)) continue;
        auto path = PathFromUtf8(header);
        if (path.is_relative()) path = buildDir / path;
        path = canonical(path);
        if (!under(path, source) || under(path, projects) ||
            (!activeProject.empty() && under(path, activeProject))) continue;
        shared.push_back(path);
    }
    std::sort(shared.begin(), shared.end());
    shared.erase(std::unique(shared.begin(), shared.end()), shared.end());
    return shared;
}

fs::path ScriptModuleHost::SharedHeaderCachePath(const fs::path& buildDir, const std::string& scriptTarget)
{
    return buildDir / "script_modules" / PathFromUtf8(scriptTarget + ".shared_headers");
}

namespace {
constexpr std::string_view kSharedHeaderCacheMagic = "krom-shared-engine-headers 1\n";

// Everything the cached header list depends on. Empty when a part cannot be read:
// then the cache is neither used nor written.
std::string SharedHeaderCacheKey(const fs::path& buildDir, const fs::path& sourceDir, const fs::path& editorExe,
                                 const std::string& scriptTarget, const fs::path& projectRoot)
{
    std::string key(kSharedHeaderCacheMagic);
    for (const char* name : {".ninja_deps", "build.ninja"})
    {
        std::error_code ec;
        const auto time = fs::last_write_time(buildDir / name, ec);
        if (ec) return {};
        const auto size = fs::file_size(buildDir / name, ec);
        if (ec) return {};
        key += std::string(name) + " " + std::to_string(time.time_since_epoch().count()) + " " +
            std::to_string(size) + "\n";
    }
    std::error_code ec;
    const auto exeTime = fs::last_write_time(editorExe, ec);
    if (ec) return {};
    key += "exe " + std::to_string(exeTime.time_since_epoch().count()) + " " + PathToGenericUtf8(editorExe.lexically_normal()) + "\n";
    key += "target " + scriptTarget + "\n";
    key += "source " + PathToGenericUtf8(sourceDir.lexically_normal()) + "\n";
    key += "project " + PathToGenericUtf8(projectRoot.lexically_normal()) + "\n";
    return key;
}

// Format: key, "headers <n>", n UTF-8 paths, "end". Anything else counts as missing.
bool ReadSharedHeaderCache(const fs::path& file, const std::string& key, std::vector<fs::path>& headers)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.size() < key.size() || text.compare(0, key.size(), key) != 0) return false;
    std::string_view rest(text);
    rest.remove_prefix(key.size());
    auto nextLine = [&rest](std::string_view& line) {
        const auto end = rest.find('\n');
        if (end == std::string_view::npos) return false;
        line = rest.substr(0, end);
        rest.remove_prefix(end + 1);
        return true;
    };
    std::string_view line;
    constexpr std::string_view kHeaders = "headers ";
    if (!nextLine(line) || line.substr(0, kHeaders.size()) != kHeaders) return false;
    size_t count = 0;
    const auto digits = line.substr(kHeaders.size());
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), count);
    if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) return false;
    std::vector<fs::path> result;
    for (size_t i = 0; i < count; ++i)
    {
        if (!nextLine(line) || line.empty()) return false;
        result.push_back(PathFromUtf8(std::string(line)));
    }
    if (!nextLine(line) || line != "end" || !rest.empty()) return false;
    headers = std::move(result);
    return true;
}

void WriteSharedHeaderCache(const fs::path& file, const std::string& key, const std::vector<fs::path>& headers)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    // Write beside the target and rename: editors sharing a build folder never read half a file.
    auto temp = file;
    temp += PathFromUtf8(".tmp" + std::to_string(CurrentProcessId()));
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << key << "headers " << headers.size() << "\n";
        for (const auto& header : headers) out << PathToGenericUtf8(header) << "\n";
        out << "end\n";
        if (!out) { out.close(); fs::remove(temp, ec); return; }
    }
    fs::rename(temp, file, ec);
    if (ec) fs::remove(temp, ec);
}
}

std::vector<std::string> ScriptModuleHost::ParseNinjaQueryInputs(std::string_view text)
{
    std::vector<std::string> inputs;
    bool inInputs = false;
    while (!text.empty())
    {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with("  input:")) { inInputs = true; continue; }
        if (!line.starts_with("    ")) { inInputs = false; continue; }
        if (!inInputs) continue;
        line.remove_prefix(4);
        if (line.starts_with("|| ")) continue; // order-only: not linked
        if (line.starts_with("| ")) line.remove_prefix(2);
        if (!line.empty()) inputs.emplace_back(line);
    }
    return inputs;
}

std::string ScriptModuleHost::CollectNinjaInputs(const std::string& target,
    const std::function<bool(const std::vector<std::string>& targets, std::string& output)>& query)
{
    const std::string_view suffix = build::StaticLibrarySuffix;
    std::unordered_set<std::string> seen{target};
    std::vector<std::string> pending{target};
    std::string inputs;
    while (!pending.empty())
    {
        std::string output;
        if (!query(pending, output)) return {};
        pending.clear();
        for (auto& input : ParseNinjaQueryInputs(output))
        {
            if (!seen.insert(input).second) continue;
            inputs += input + "\n";
            if (!suffix.empty() && input.size() > suffix.size() && input.ends_with(suffix)) pending.push_back(input);
        }
    }
    return inputs;
}

bool ScriptModuleHost::CheckSharedEngineHeaders(const fs::path& ninja, const fs::path& buildDir,
    const fs::path& sourceDir, const fs::path& editorExe, const std::string& scriptTarget, std::string& error,
    const fs::path& projectRoot)
{
    std::error_code ec;
    if (!fs::exists(ninja, ec)) return true;
    const NinjaDependencyQuery query = [&](const fs::path& exe, std::string& inputs, std::string& deps) {
        if (!build::CaptureProcessOutput({ninja, {"-C", PathToUtf8(buildDir), "-t", "inputs", PathToGenericUtf8(exe)}, buildDir}, inputs).Succeeded())
        {
            // Ninja before 1.11 has no inputs tool (Ubuntu 22.04: 1.10).
            inputs = CollectNinjaInputs(PathToGenericUtf8(exe), [&](const std::vector<std::string>& targets, std::string& output) {
                build::ProcessCommand command{ninja, {"-C", PathToUtf8(buildDir), "-t", "query"}, buildDir};
                command.arguments.insert(command.arguments.end(), targets.begin(), targets.end());
                return build::CaptureProcessOutput(command, output).Succeeded();
            });
            if (inputs.empty()) return false;
        }
        return build::CaptureProcessOutput({ninja, {"-C", PathToUtf8(buildDir), "-t", "deps"}, buildDir}, deps).Succeeded();
    };
    return CheckSharedEngineHeadersWith(query, buildDir, sourceDir, editorExe, scriptTarget, error, projectRoot);
}

bool ScriptModuleHost::CheckSharedEngineHeadersWith(const NinjaDependencyQuery& query, const fs::path& buildDir,
    const fs::path& sourceDir, const fs::path& editorExe, const std::string& scriptTarget, std::string& error,
    const fs::path& projectRoot)
{
    std::error_code ec;
    const auto editorTime = fs::last_write_time(editorExe, ec);
    if (ec) { error = Translate("script.editor_timestamp_failed"); return false; }
    const auto exe = editorExe.lexically_normal().lexically_relative(buildDir.lexically_normal());
    if (exe.empty() || *exe.begin() == "..") return true; // EXE nicht aus diesem Buildverzeichnis
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto elapsed = [&start] {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    // The list of shared headers only changes with the build graph; cache it. Their
    // timestamps are compared against the EXE on every check, cache hit or not.
    const auto cacheFile = SharedHeaderCachePath(buildDir, scriptTarget);
    const auto key = SharedHeaderCacheKey(buildDir, sourceDir, editorExe, scriptTarget, projectRoot);
    std::vector<fs::path> shared;
    if (!key.empty() && ReadSharedHeaderCache(cacheFile, key, shared))
    {
        Debug::Log("ScriptModuleHost: shared header check: cached list (%zu headers) %.0f ms",
            shared.size(), elapsed());
    }
    else
    {
        std::string inputs, deps;
        if (!query(exe, inputs, deps))
        {
            error = Translate("script.ninja_dependencies_failed");
            return false;
        }
        const double queried = elapsed();
        shared = FindSharedEngineHeaders(inputs, deps, scriptTarget, buildDir, sourceDir, projectRoot);
        if (!key.empty()) WriteSharedHeaderCache(cacheFile, key, shared);
        Debug::Log("ScriptModuleHost: shared header check: ninja query %.0f ms (%zu + %zu bytes), evaluation %.0f ms (%zu headers)",
            queried, inputs.size(), deps.size(), elapsed() - queried, shared.size());
    }
    const auto stale = StaleHeaders(shared, editorTime);
    if (stale.empty()) return true;
    std::string dependencies = PathToUtf8(stale.front().filename());
    if (stale.size() > 1)
        dependencies += TranslateWithValue("script.more_dependencies", std::to_string(stale.size() - 1));
    error = TranslateWithValue("script.engine_changed", dependencies);
    return false;
}

bool ScriptModuleHost::Swap(const fs::path& library, ecs::World& world,
                            script::ScriptRegistry& registry, std::string& error, const fs::path& projectRoot)
{
    void* candidate = nullptr;
    script::ScriptRegistry candidateRegistry;
    fs::path copyDirectory;
    try
    {
        static std::atomic<uint64_t> serial{0};
        const auto stamp = fs::last_write_time(library);
        for (const auto& name : {std::string(build::StaticLibraryPrefix) + "engine_core" + build::StaticLibrarySuffix,
                             std::string(build::StaticLibraryPrefix) + "engine_script" + build::StaticLibrarySuffix})
        {
            const auto dependency = library.parent_path().parent_path() / "lib" / name;
            if (fs::exists(dependency) && fs::last_write_time(dependency) > stamp)
                throw std::runtime_error(Translate("script.dll_stale"));
        }
        const auto copyRoot = library.parent_path().parent_path() / "script_modules" / library.stem();
        fs::create_directories(copyRoot);
        // Nur verwaiste Kopien dieses Projekts entfernen. Geladene Dateien sind unter
        // Windows gesperrt; Verzeichnisse lebender Editoren bleiben ueberall bestehen.
        if (!m_module)
            for (const auto& entry : fs::directory_iterator(copyRoot))
            {
                if (!entry.is_directory() || PathToUtf8(entry.path().filename()).rfind("session_", 0) != 0 ||
                    SessionOwnerMayBeAlive(entry.path())) continue;
                std::error_code ignored;
                fs::remove_all(entry.path(), ignored);
            }
        copyDirectory = copyRoot / ("session_" + std::to_string(CurrentProcessId()) + "_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(++serial));
        fs::create_directories(copyDirectory);
        const auto copy = copyDirectory / library.filename();
        fs::copy_file(library, copy);
        // PDBALTPATH enthaelt nur den Basisnamen: der Debugger findet diese private
        // Kopie neben der Schatten-DLL und sperrt nie die Build-Ausgabe. Nur die
        // zur DLL gehoerende PDB kopieren, nicht die aller frueheren Links.
        const auto pdb = ReferencedPdb(library);
        if (!pdb.empty() && fs::exists(library.parent_path() / pdb))
            fs::copy_file(library.parent_path() / pdb, copyDirectory / pdb);
        std::string loadError;
        candidate = platform::LoadDynamicModule(copy, loadError);
        if (!candidate) throw std::runtime_error(TranslateWithValue("script.dll_load_failed", loadError));
        const auto module = candidate;
        if (!projectRoot.empty())
        {
            const auto origin = reinterpret_cast<const char* (*)()>(platform::FindDynamicSymbol(module, "KromScriptModuleProjectRoot"));
            const char* root = origin ? origin() : nullptr;
            std::error_code ec;
            if (!root || !*root || !fs::equivalent(PathFromUtf8(root), projectRoot, ec) || ec)
                throw std::runtime_error(Translate("script.dll_wrong_project"));
        }
        const auto version = reinterpret_cast<script::ScriptModuleVersionFn>(platform::FindDynamicSymbol(module, "KromScriptModuleApiVersion"));
        const auto abi = reinterpret_cast<script::ScriptModuleAbiFn>(platform::FindDynamicSymbol(module, "KromScriptModuleAbi"));
        const auto init = reinterpret_cast<script::ScriptModuleInitFn>(platform::FindDynamicSymbol(module, "KromScriptModuleInit"));
        const auto registerScripts = reinterpret_cast<script::RegisterGameScriptsFn>(platform::FindDynamicSymbol(module, "KromRegisterGameScripts"));
        if (!version || version() != script::ScriptModuleAbiVersion || !abi || !init || !registerScripts ||
            !script::CompatibleScriptModuleAbi(abi()))
            throw std::runtime_error(Translate("script.dll_incompatible"));
        script::ScriptHostApi api;
        api.resolveComponent = &ResolveComponentTypeId;
        api.log = &ForwardLog;
        api.minLogLevel = Debug::MinLevel;
        if (!init(&api)) throw std::runtime_error(Translate("script.dll_init_failed"));
        registerScripts(candidateRegistry);
        // Alles, was vor dem Detach scheitern kann, vorbereiten; alte DLL bleibt aktiv.
        auto scriptFiles = projectRoot.empty() ? std::vector<fs::path>{} : ScriptFiles(projectRoot);
        script::DetachScriptObjects(world, registry);
        registry.Clear();
        CloseModule(m_module);
        if (!m_copyDirectory.empty()) { std::error_code ignored; fs::remove_all(m_copyDirectory, ignored); }
        m_module = candidate;
        candidate = nullptr;
        m_copyDirectory = std::move(copyDirectory);
        m_sourceLibrary = library;
        m_sourceTime = stamp;
        m_scriptFiles = std::move(scriptFiles);
        registry = std::move(candidateRegistry);
        script::ReattachScriptObjects(world, registry);
        RemoveStaleLinkPdbs(library, pdb);
        return true;
    }
    catch (const std::exception& exception) { error = exception.what(); }
    catch (...) { error = Translate("script.dll_load_unknown"); }
    candidateRegistry.Clear();
    CloseModule(candidate);
    if (!copyDirectory.empty()) { std::error_code ignored; fs::remove_all(copyDirectory, ignored); }
    return false;
}

void ScriptModuleHost::Unload(ecs::World* world, script::ScriptRegistry& registry)
{
    if (world) script::DetachScriptObjects(*world, registry);
    registry.Clear();
    CloseModule(m_module);
    m_module = nullptr;
    m_sourceLibrary.clear();
    m_scriptFiles.clear();
    if (!m_copyDirectory.empty()) { std::error_code ignored; fs::remove_all(m_copyDirectory, ignored); }
    m_copyDirectory.clear();
}
}
