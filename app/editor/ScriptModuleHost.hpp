#pragma once
#include "addons/script/ScriptModuleApi.hpp"
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace engine::ecs { class World; }
namespace engine::app {

class ScriptModuleHost
{
public:
    ScriptModuleHost() = default;
    ~ScriptModuleHost();
    ScriptModuleHost(const ScriptModuleHost&) = delete;
    ScriptModuleHost& operator=(const ScriptModuleHost&) = delete;

    // Erst Kandidaten pruefen/registrieren, dann alte Objekte und Factories freigeben.
    bool Swap(const std::filesystem::path& library, ecs::World& world,
              script::ScriptRegistry& registry, std::string& error,
              const std::filesystem::path& projectRoot = {});
    void Unload(ecs::World* world, script::ScriptRegistry& registry);
    bool IsLoaded() const noexcept { return m_module != nullptr; }
    bool NeedsBuild(const std::filesystem::path& projectRoot,
                    const std::filesystem::path& library) const;
    bool SourceLibraryChanged(const std::filesystem::path& library) const;
    // Nach erfolgreichem Build ohne Neu-Link: Quellen gelten bis buildStart als gebaut.
    void MarkBuilt(const std::filesystem::path& projectRoot, const std::filesystem::path& library,
                   std::filesystem::file_time_type buildStart);
    // PDB-Name aus dem CodeView-Eintrag der DLL (nur Dateiname), leer wenn keiner.
    static std::filesystem::path ReferencedPdb(const std::filesystem::path& library);

    static std::filesystem::path LibraryPath(const std::filesystem::path& buildDir,
                                             const std::string& projectTarget);
    static bool CheckEngineLibraries(const std::filesystem::path& buildDir,
                                    const std::filesystem::path& editorExe, std::string& error);
    // Header, die Editor-Objekte und Script-DLL gemeinsam einbinden und die neuer als
    // die Editor-EXE sind (Ausgaben von `ninja -t inputs <exe>` und `ninja -t deps`).
    static std::vector<std::filesystem::path> FindStaleSharedHeaders(
        std::string_view editorInputs, std::string_view deps, const std::string& scriptTarget,
        const std::filesystem::path& buildDir, const std::filesystem::path& sourceDir,
        std::filesystem::file_time_type editorTime,
        const std::filesystem::path& projectRoot = {});
    // Engine headers (canonical, sorted) shared by the script DLL and editor objects,
    // before any timestamp comparison.
    static std::vector<std::filesystem::path> FindSharedEngineHeaders(
        std::string_view editorInputs, std::string_view deps, const std::string& scriptTarget,
        const std::filesystem::path& buildDir, const std::filesystem::path& sourceDir,
        const std::filesystem::path& projectRoot = {});
    // Headers from the list that are newer than the editor EXE.
    static std::vector<std::filesystem::path> StaleHeaders(
        const std::vector<std::filesystem::path>& headers, std::filesystem::file_time_type editorTime);
    // File that caches FindSharedEngineHeaders for one script target in the build folder.
    static std::filesystem::path SharedHeaderCachePath(const std::filesystem::path& buildDir,
                                                       const std::string& scriptTarget);
    // Fragt Ninja ab (ohne Compiler-Umgebung). Fehlt Ninja, wird nicht geprueft.
    static bool CheckSharedEngineHeaders(const std::filesystem::path& ninja,
                                         const std::filesystem::path& buildDir,
                                         const std::filesystem::path& sourceDir,
                                         const std::filesystem::path& editorExe,
                                         const std::string& scriptTarget, std::string& error,
                                         const std::filesystem::path& projectRoot = {});
    // Explicit and implicit inputs ("| x", not order-only "|| x") of the targets in
    // `ninja -t query` output, one per line.
    static std::vector<std::string> ParseNinjaQueryInputs(std::string_view queryOutput);
    // Transitive inputs like `ninja -t inputs` (Ninja 1.11+) for older Ninja: queries
    // the target, then every static library among its inputs. `query` runs
    // `ninja -t query <targets>`; empty result when a query fails.
    static std::string CollectNinjaInputs(const std::string& target,
        const std::function<bool(const std::vector<std::string>& targets, std::string& output)>& query);
    // Fills `inputs` (`ninja -t inputs <exe>`, exe relative to the build folder) and
    // `deps` (`ninja -t deps`); false when the query failed.
    using NinjaDependencyQuery = std::function<bool(const std::filesystem::path& exe,
                                                    std::string& inputs, std::string& deps)>;
    // CheckSharedEngineHeaders with an exchangeable query. The shared header list is
    // cached (SharedHeaderCachePath) and reused while .ninja_deps, build.ninja, the EXE,
    // target, source folder and project are unchanged; the query then does not run.
    // Header timestamps are always compared against the EXE.
    static bool CheckSharedEngineHeadersWith(const NinjaDependencyQuery& query,
                                             const std::filesystem::path& buildDir,
                                             const std::filesystem::path& sourceDir,
                                             const std::filesystem::path& editorExe,
                                             const std::string& scriptTarget, std::string& error,
                                             const std::filesystem::path& projectRoot = {});
private:
    void* m_module = nullptr;
    std::filesystem::path m_copyDirectory;
    std::filesystem::path m_sourceLibrary;
    std::filesystem::file_time_type m_sourceTime{};
    std::filesystem::path m_builtLibrary;
    std::filesystem::file_time_type m_builtTime{};
    std::vector<std::filesystem::path> m_scriptFiles;
};
}
