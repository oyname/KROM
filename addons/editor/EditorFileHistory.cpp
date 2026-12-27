#include "addons/editor/EditorFileHistory.hpp"

#include "addons/editor/EditorAssetBrowser.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/editor/EditorScriptAssets.hpp"
#include "addons/editor/EditorThumbnailCache.hpp"
#include "addons/editor/EditorUiWindow.hpp"
#include "addons/editor/EditorParticleWindow.hpp"
#include "addons/editor/EditorMaterialLibrary.hpp"
#include "addons/editor/EditorControllerGraph.hpp"
#include "addons/ui/UiLayout.hpp"
#include "addons/prefab/Prefab.hpp"
#include "assets/MaterialProperties.hpp"
#include "assets/AssetPipeline.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace engine::renderer::addons::editor {
namespace {

namespace fs = std::filesystem;

std::string QuoteJson(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 2u);
    out += '"';
    for (const char ch : text)
    {
        switch (ch)
        {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (static_cast<unsigned char>(ch) < 0x20u)
            {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(ch)));
                out += escaped;
            }
            else
                out += ch;
        }
    }
    out += '"';
    return out;
}

bool LooksLikeJsonDocument(std::string_view text)
{
    const size_t first = text.find_first_not_of(" \t\r\n");
    return first != std::string_view::npos && (text[first] == '{' || text[first] == '[');
}

struct TextEdit
{
    size_t offset;
    size_t length;
    std::string text;
};

// Keep comments, indentation, numeric formatting, line endings and graph metadata.
// The quoted string of a Parameter node is a script name, not a texture.
std::optional<std::string> MaterialLinks(const std::string& text, const AssetPathRelocation& move,
                                         std::set<std::string>* links = nullptr)
{
    std::vector<TextEdit> edits;
    for (size_t start = 0; start < text.size();)
    {
        const auto end = text.find('\n', start);
        const auto offset = start;
        const auto line = text.substr(start, end - start);
        start = end == std::string::npos ? text.size() : end + 1;
        std::istringstream input(line);
        std::string key, name, path;
        input >> key;
        const bool graph = key == "graphNode";
        if (graph)
        {
            int type = -1;
            if (!(input >> name >> type) || type != int(assets::MaterialNodeType::Texture)) continue;
            for (int i = 0; i < 7; ++i) input >> name;
        }
        else if (key == "texture") input >> name;
        else if (key != "vertex" && key != "fragment" && key != "baseColorTexture" &&
                 key != "normalTexture" && key != "emissiveTexture" &&
                 key != "occlusionTexture" && key != "metallicRoughnessTexture") continue;
        input >> std::ws;
        if (!input.good()) continue;
        const size_t pos = size_t(input.tellg());
        size_t length = line.find_last_not_of(" \t\r") + 1 - pos;
        if (graph)
        {
            if (!(input >> std::quoted(path))) continue;
            if (!input.eof()) length = size_t(input.tellg()) - pos;
        }
        else path = line.substr(pos, length);
        if (path.empty()) continue;
        std::replace(path.begin(), path.end(), '\\', '/');
        if (links) links->insert(path.substr(0, path.find('#')));
        if (auto changed = RelocateAssetReference(path, move))
        {
            std::ostringstream value;
            if (graph) value << std::quoted(*changed);
            else value << *changed;
            edits.push_back({offset + pos, length, value.str()});
        }
    }
    if (edits.empty()) return std::nullopt;
    std::string result = text;
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) result.replace(it->offset, it->length, it->text);
    return result;
}

void CollectReferenceEdits(const serialization::JsonValue& value, const AssetPathRelocation& relocation,
                           std::vector<TextEdit>& edits)
{
    if (value.IsString())
    {
        if (auto replaced = RelocateAssetReference(value.AsString(), relocation))
            edits.push_back({value.stringOffset, value.stringLength, QuoteJson(*replaced)});
        else if (LooksLikeJsonDocument(value.AsString()))
        {
            if (auto nested = RelocateJsonAssetReferences(value.AsString(), relocation))
                edits.push_back({value.stringOffset, value.stringLength, QuoteJson(*nested)});
        }
        else if (value.strVal.starts_with("template ") || value.strVal.find('\n') != std::string::npos)
        {
            if (auto material = MaterialLinks(value.strVal, relocation))
                edits.push_back({value.stringOffset, value.stringLength, QuoteJson(*material)});
        }
        return;
    }
    for (const auto& item : value.arrayVal)
        CollectReferenceEdits(item, relocation, edits);
    for (const auto& [key, item] : value.objectVal)
        if (key != "name" && key != "guid" && key != "tag" && key != "text" && key != "id")
            CollectReferenceEdits(item, relocation, edits);
}

fs::path EditorAssetRoot(const EditorFrameContext& ctx)
{
    const fs::path root = ctx.assetPipeline ? ctx.assetPipeline->GetAssetRoot() : fs::current_path() / "assets";
    std::error_code ec;
    const fs::path absolute = fs::absolute(root, ec);
    return (ec ? root : absolute).lexically_normal();
}

// Path below root, generic and UTF-8; nullopt outside root. Use lexical
// paths: the old name no longer exists after a move, and the new name need
// not exist while preparing it. Neither lookup may depend on canonicalising it.
std::optional<std::string> RelativeBelow(const fs::path& root, const fs::path& path)
{
    std::error_code ec;
    const fs::path absoluteRoot = fs::absolute(root, ec).lexically_normal();
    if (ec)
        return std::nullopt;
    const fs::path absolutePath = fs::absolute(path, ec).lexically_normal();
    if (ec)
        return std::nullopt;
    fs::path relative = absolutePath.lexically_relative(absoluteRoot);
    if (relative.has_relative_path() && relative.filename().empty())
        relative = relative.parent_path();
    if (relative.empty() || relative.is_absolute() || relative == "." || *relative.begin() == "..")
        return std::nullopt;
    return PathToGenericUtf8(relative);
}

// path itself or something inside it, mapped below replacement; nullopt otherwise.
std::optional<fs::path> MapBelow(const fs::path& path, const fs::path& from, const fs::path& to)
{
    if (path.empty())
        return std::nullopt;
    const fs::path relative = path.lexically_normal().lexically_relative(from.lexically_normal());
    if (relative.empty() || *relative.begin() == "..")
        return std::nullopt;
    return relative == "." ? to : (to / relative).lexically_normal();
}

bool IsInside(const fs::path& path, const fs::path& folder)
{
    return MapBelow(path, folder, folder).has_value();
}

bool IsReferenceFile(const fs::path& path)
{
    std::string ext = PathToUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return ext == ".sprite" || ext == ".clips" || ext == ".json" || ext == ".kscene" || ext == ".mat" || ext == ".prefab" ||
           ext == ".animctrl" || ext == ".particle" || ext == ".retarget" || ext == ".kui";
}

bool IsScriptSource(const fs::path& path)
{
    const std::string ext = PathToUtf8(path.extension());
    return ext == ".hpp" || ext == ".h" || ext == ".cpp" || ext == ".cxx";
}

bool ContainsScriptSource(const fs::path& path)
{
    std::error_code ec;
    if (!fs::is_directory(path, ec))
        return IsScriptSource(path);
    for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec))
    {
        if (IsScriptSource(it->path()))
            return true;
    }
    return false;
}

bool ReadTextFile(const fs::path& path, std::string& text)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    text.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return !input.bad();
}

// Rename; a different volume falls back to copy and delete.
bool MovePath(const fs::path& from, const fs::path& to, std::error_code& ec)
{
    fs::rename(from, to, ec);
    if (!ec)
        return true;
    if (ec != std::errc::cross_device_link)
        return false;
    std::error_code copyError;
    fs::copy(from, to, fs::copy_options::recursive, copyError);
    if (copyError)
    {
        std::error_code ignored;
        fs::remove_all(to, ignored);
        ec = copyError;
        return false;
    }
    fs::remove_all(from, ec);
    return !ec;
}

std::string ThumbnailRel(const EditorFrameContext& ctx, const fs::path& asset)
{
    if (ctx.currentProjectRoot.empty())
        return {};
    return RelativeBelow(PathFromUtf8(ctx.currentProjectRoot) / "Assets", asset).value_or(std::string{});
}

void MoveThumbnails(const EditorFrameContext& ctx, const fs::path& from, const fs::path& to, bool directory)
{
    if (ctx.currentProjectRoot.empty())
        return;
    const fs::path project = PathFromUtf8(ctx.currentProjectRoot);
    const auto move = [&](const fs::path& oldPath, const fs::path& newPath) {
        const std::string oldRel = ThumbnailRel(ctx, oldPath);
        const std::string newRel = ThumbnailRel(ctx, newPath);
        if (!oldRel.empty() && !newRel.empty())
            RenameCachedThumbnail(project, oldRel, newRel);
    };
    if (!directory)
    {
        move(from, to);
        return;
    }
    std::error_code ec;
    for (fs::recursive_directory_iterator it(to, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec))
    {
        if (it->is_regular_file(ec))
            move(from / it->path().lexically_relative(to), it->path());
    }
}

void ForgetThumbnails(const EditorFrameContext& ctx, const std::vector<std::string>& relativePaths)
{
    if (ctx.currentProjectRoot.empty())
        return;
    const fs::path project = PathFromUtf8(ctx.currentProjectRoot);
    for (const auto& rel : relativePaths)
        RemoveCachedThumbnail(project, rel);
}

std::vector<std::string> CollectThumbnailPaths(const EditorFrameContext& ctx, const fs::path& path)
{
    std::vector<std::string> paths;
    std::error_code ec;
    if (!fs::is_directory(path, ec))
    {
        if (auto rel = ThumbnailRel(ctx, path); !rel.empty())
            paths.push_back(std::move(rel));
        return paths;
    }
    for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec))
    {
        if (it->is_regular_file(ec))
            if (auto rel = ThumbnailRel(ctx, it->path()); !rel.empty())
                paths.push_back(std::move(rel));
    }
    return paths;
}

void RefreshScripts(EditorFrameContext& ctx)
{
    const EditorScriptAssetResult result = RefreshCppScriptProject(ctx);
    if (!result.message.empty())
        ctx.lastFileMessage = result.message;
}

// Browser and editor state that names the moved path, in both directions.
void UpdateLiveState(EditorFrameContext& ctx, const fs::path& from, const fs::path& to,
                     const AssetPathRelocation& relocation)
{
    if (!relocation.from.empty())
    {
        if (auto material = RelocateAssetReference(ctx.state.selectedMaterialAssetPath, relocation))
        {
            ctx.state.selectedMaterialAssetPath = *material;
            ctx.state.selectedMaterialAssetNameDraft = PathToUtf8(PathFromUtf8(*material).stem());
        }
        if (auto environment = RelocateAssetReference(ctx.state.environmentTexturePath, relocation))
            ctx.state.environmentTexturePath = *environment;
        RelocateOpenUiLayouts(relocation);
        RelocateOpenParticleEffects(relocation);
    }

    if (AssetBrowserState* browser = ctx.state.assetBrowser)
    {
        for (fs::path* path : {&browser->selectedPath, &browser->currentDir, &browser->highlightPath,
                               &browser->renamingPath})
        {
            if (auto mapped = MapBelow(*path, from, to))
                *path = *mapped;
        }
        std::unordered_set<std::string> expanded;
        for (const auto& key : browser->expandedDirs)
        {
            const auto mapped = MapBelow(PathFromUtf8(key), from, to);
            expanded.insert(mapped ? PathToUtf8(*mapped) : key);
        }
        browser->expandedDirs = std::move(expanded);
        browser->listedDir.clear();
    }
}

// Paths that disappeared: browser state falls back to the parent folder.
void ForgetLiveState(EditorFrameContext& ctx, const fs::path& removed)
{
    AssetBrowserState* browser = ctx.state.assetBrowser;
    if (!browser)
        return;
    for (fs::path* path : {&browser->selectedPath, &browser->highlightPath, &browser->renamingPath})
    {
        if (IsInside(*path, removed))
            path->clear();
    }
    if (IsInside(browser->currentDir, removed))
        browser->currentDir = removed.parent_path();
    for (auto it = browser->expandedDirs.begin(); it != browser->expandedDirs.end();)
        it = IsInside(PathFromUtf8(*it), removed) ? browser->expandedDirs.erase(it) : std::next(it);
    browser->listedDir.clear();
}

fs::path ClipSettingsPath(const fs::path& model)
{
    fs::path sidecar = model;
    sidecar += ".clips";
    return sidecar;
}

bool ApplyRelocation(EditorFrameContext& ctx, const fs::path& source, const fs::path& destination,
                     const fs::path& root, const AssetPathRelocation& relocation, std::string& error)
{
    std::error_code ec;
    if (!fs::exists(source, ec))
    {
        error = Translate("history.failed_prefix") + PathToUtf8(source.filename());
        return false;
    }
    // Windows: a case-only rename names the same file.
    const bool sameFile = fs::exists(destination, ec) && fs::equivalent(source, destination, ec) && !ec;
    const bool directory = fs::is_directory(source, ec);

    std::vector<std::pair<fs::path, fs::path>> moves{{source, destination}};
    if (!directory)
    {
        const fs::path sidecar = ClipSettingsPath(source);
        if (fs::exists(sidecar, ec))
            moves.emplace_back(sidecar, ClipSettingsPath(destination));
    }
    for (const auto& [from, to] : moves)
    {
        if (fs::exists(to, ec) && !sameFile)
        {
            error = TranslateWithValue("common.rename_exists", PathToUtf8(to.filename()));
            return false;
        }
    }

    size_t moved = 0;
    const auto revertMoves = [&] {
        while (moved > 0)
        {
            const auto& [from, to] = moves[--moved];
            std::error_code revertError;
            if (!MovePath(to, from, revertError))
                Debug::LogError("Editor: moving %s back failed: %s", PathToUtf8(to).c_str(),
                                revertError.message().c_str());
        }
    };
    for (const auto& [from, to] : moves)
    {
        if (!MovePath(from, to, ec))
        {
            revertMoves();
            error = Translate("assets.move_failed") + ec.message();
            return false;
        }
        ++moved;
    }

    if (!relocation.from.empty() && relocation.from != relocation.to)
    {
        std::vector<fs::path> candidates;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec))
        {
            std::error_code typeError;
            if (it->is_regular_file(typeError) && IsReferenceFile(it->path()))
                candidates.push_back(it->path());
        }

        std::vector<std::pair<fs::path, std::string>> written;
        const auto revertWrites = [&] {
            for (auto it = written.rbegin(); it != written.rend(); ++it)
                if (!WriteTextFileAtomically(it->first, it->second))
                    Debug::LogError("Editor: restoring %s failed", PathToUtf8(it->first).c_str());
        };
        for (const fs::path& file : candidates)
        {
            std::string text;
            if (!ReadTextFile(file, text))
                continue;
            auto updated = RelocateJsonAssetReferences(text, relocation);
            if (!updated)
                continue;
            if (!WriteTextFileAtomically(file, *updated))
            {
                revertWrites();
                revertMoves();
                error = Translate("assets.move_failed") + PathToUtf8(file);
                return false;
            }
            written.emplace_back(file, std::move(text));
        }
    }

    for (const auto& [from, to] : moves)
        MoveThumbnails(ctx, from, to, directory && from == source);
    UpdateLiveState(ctx, source, destination, relocation);
    if (ContainsScriptSource(destination))
        RefreshScripts(ctx);
    return true;
}

std::atomic<uint64_t> g_trashCounter{0};

} // namespace

std::optional<std::string> RelocateAssetReference(std::string_view value, const AssetPathRelocation& relocation)
{
    if (relocation.from.empty() || value.size() < relocation.from.size())
        return std::nullopt;
    std::string normalized(value);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    if (!normalized.starts_with(relocation.from))
        return std::nullopt;
    const std::string_view rest = std::string_view(normalized).substr(relocation.from.size());
    if (rest.empty() || rest.front() == '#' || (relocation.directory && rest.front() == '/'))
        return relocation.to + std::string(rest);
    return std::nullopt;
}

std::optional<std::string> RelocateJsonAssetReferences(const std::string& json, const AssetPathRelocation& relocation)
{
    if (relocation.from.empty())
        return std::nullopt;
    if (json.find(relocation.from) == std::string::npos && json.find("\\\\") == std::string::npos)
    {
        // Stored with backslashes, escaped once per JSON level.
        std::string escaped;
        for (const char ch : relocation.from)
            escaped += ch == '/' ? std::string("\\\\") : std::string(1, ch);
        if (json.find(escaped) == std::string::npos)
            return std::nullopt;
    }
    std::string error;
    const auto root = serialization::JsonParser::Parse(json, error);
    if (!error.empty())
        return std::nullopt;
    std::vector<TextEdit> edits;
    CollectReferenceEdits(root, relocation, edits);
    if (edits.empty())
        return std::nullopt;
    std::sort(edits.begin(), edits.end(), [](const TextEdit& a, const TextEdit& b) { return a.offset > b.offset; });
    std::string result = json;
    for (const auto& edit : edits)
        result.replace(edit.offset, edit.length, edit.text);
    return result;
}

namespace {

using Paths = std::set<std::string>;
using Links = std::map<std::string, Paths>;

void ReadLinks(const serialization::JsonValue& value, Paths& links, const Paths& files)
{
    if (value.IsString())
    {
        auto path = value.AsString();
        if (LooksLikeJsonDocument(path))
        {
            std::string error;
            auto nested = serialization::JsonParser::Parse(path, error);
            if (error.empty()) ReadLinks(nested, links, files);
            return;
        }
        if (path.starts_with("template ") || path.find('\n') != std::string::npos)
        {
            MaterialLinks(path, {}, &links);
            return;
        }
        path = path.substr(0, path.find('#'));
        std::replace(path.begin(), path.end(), '\\', '/');
        if (path.empty() || path.find_first_of("\r\n:") != std::string::npos) return;
        auto ext = PathToUtf8(PathFromUtf8(path).extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
        static const Paths known{".png",".jpg",".jpeg",".tga",".dds",".hdr",".bmp",".ktx2",".wav",".mp3",
            ".ogg",".glb",".gltf",".obj",".fbx",".anim",".ttf",".otf",".hlsl",".vert",".frag",".spv",".cpp",".hpp"};
        if (files.contains(path) || known.contains(ext) || IsReferenceFile(PathFromUtf8(path)))
            links.insert(path);
    }
    for (const auto& item : value.arrayVal) ReadLinks(item, links, files);
    for (const auto& [key, item] : value.objectVal)
        if (key != "name" && key != "guid" && key != "tag" && key != "text" && key != "id")
            ReadLinks(item, links, files);
}

Paths Reach(const Links& graph, Paths seeds)
{
    std::vector<std::string> todo(seeds.begin(), seeds.end());
    while (!todo.empty())
    {
        auto it = graph.find(todo.back());
        todo.pop_back();
        if (it != graph.end())
            for (const auto& path : it->second)
                if (seeds.insert(path).second) todo.push_back(path);
    }
    return seeds;
}

bool LockedReferenceFile(EditorFrameContext& ctx, const fs::path& root, const std::string& path)
{
    const auto& s = ctx.state;
    const auto absolute = root / PathFromUtf8(path);
    return (s.selectedMaterialAssetPath == path && s.materialAssetLoadInFlight) ||
        (s.prefabEditorOpen && absolute == PathFromUtf8(s.prefabEditorAssetPath)) ||
        absolute == PathFromUtf8(s.prefabModePath) || ControllerGraphPath() == path ||
        OpenUiLayoutCopy(path) || (path.ends_with(".prefab") && ParticleEffectWorkingCopy(ctx, path));
}

bool ReplayReferences(EditorFrameContext& ctx, const ReferenceReport& report, bool forward)
{
    const auto& root = report.root;
    if (root != EditorAssetRoot(ctx)) return false;
    std::error_code ec;
    const auto& state = ctx.state;
    const auto& expected = forward ? report.before : report.after;
    if (expected && (state.selectedMaterialAssetPath != report.openMaterial ||
        !state.selectedMaterialAssetDirty || assets::SerializeMaterialProperties(*expected) !=
        assets::SerializeMaterialProperties(state.selectedMaterialAssetData))) return false;
    if (state.selectedMaterialAssetDirty && !expected && report.changes.contains(state.selectedMaterialAssetPath))
        return false;
    for (const auto& [path, pair] : report.changes)
    {
        std::string text;
        const auto absolute = root / PathFromUtf8(path);
        if (LockedReferenceFile(ctx, root, path) || !IsInside(fs::canonical(absolute, ec), root) || ec ||
            !ReadTextFile(absolute, text) || text != (forward ? pair.first : pair.second))
        {
            ctx.lastFileMessage = Translate("refs.conflict") + path;
            return false;
        }
    }
    Paths materials;
    for (auto it = report.changes.begin(); it != report.changes.end(); ++it)
    {
        const auto& [path, pair] = *it;
        if (path.ends_with(".mat")) materials.insert(path);
        if (WriteTextFileAtomically(root / PathFromUtf8(path), forward ? pair.second : pair.first)) continue;
        ctx.lastFileMessage = Translate("refs.conflict") + path;
        while (it != report.changes.begin())
        {
            --it;
            if (!WriteTextFileAtomically(root / PathFromUtf8(it->first), forward ? it->second.first : it->second.second))
                Debug::LogError("Cannot restore %s", it->first.c_str());
        }
        return false;
    }
    if (expected)
    {
        ctx.state.selectedMaterialAssetData = *(forward ? report.after : report.before);
        materials.insert(report.openMaterial);
    }
    if (!materials.empty()) RefreshMaterialFiles(ctx, materials);
    return true;
}

} // namespace

ReferenceReport InspectReferences(EditorFrameContext& ctx, const fs::path& source, const std::string& replacement)
{
    ReferenceReport report;
    const auto root = report.root = EditorAssetRoot(ctx);
    const auto absolute = source.is_absolute() ? source : root / source;
    report.source = RelativeBelow(root, absolute).value_or("");
    report.replacement = replacement;
    std::error_code ec;
    report.directory = fs::is_directory(absolute, ec);
    Links outgoing, incoming;
    Paths roots{"<live>"};
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        if (it->is_symlink(ec)) { it.disable_recursion_pending(); continue; }
        if (it->is_regular_file(ec))
            if (auto rel = RelativeBelow(root, it->path())) report.files.insert(*rel);
    }
    if (ec) report.unreadable.insert(PathToUtf8(root));
    const AssetPathRelocation move{report.source, replacement, false};
    const auto scan = [&](const std::string& owner, const std::string& json, bool disk) {
        std::string error;
        auto value = serialization::JsonParser::Parse(json, error);
        if (!error.empty()) { report.unreadable.insert(owner); return; }
        ReadLinks(value, outgoing[owner], report.files);
        if (replacement.empty()) return;
        if (auto changed = RelocateJsonAssetReferences(json, move))
        {
            if (disk)
            {
                report.changes[owner] = {json, *changed};
                if (LockedReferenceFile(ctx, root, owner)) report.blocked = true;
            }
            else if (owner == "<live>") report.live.push_back(json);
            else report.blocked = true;
        }
    };
    for (const auto& path : report.files)
    {
        const auto file = root / PathFromUtf8(path);
        if (IsScriptSource(file)) { report.scripts.insert(path); continue; }
        if (!IsReferenceFile(file)) continue;
        if (path.ends_with(".kscene") || path.ends_with(".json")) roots.insert(path);
        std::string json;
        if (!ReadTextFile(file, json)) report.unreadable.insert(path);
        else if (path.ends_with(".mat") && !LooksLikeJsonDocument(json))
        {
            auto change = MaterialLinks(json, move, &outgoing[path]);
            if (change && !replacement.empty())
            {
                report.changes[path] = {json, *change};
                if (LockedReferenceFile(ctx, root, path)) report.blocked = true;
            }
        }
        else scan(path, json, true);
        // Keep disk edges as well: closing a document without saving can restore them.
        if (path == ControllerGraphPath() && ControllerGraphDirty() && ControllerGraphAsset())
            scan(path, engine::addons::animation::SerializeAnimationController(*ControllerGraphAsset()), false);
        if (path.ends_with(".kui") && UiLayoutDirty(path))
            if (const auto* layout = OpenUiLayoutCopy(path))
                scan(path, engine::addons::ui::WriteUiLayout(*layout), false);
        if (path.ends_with(".prefab") && ParticleEffectDirty(path))
            if (const auto* effect = ParticleEffectWorkingCopy(ctx, path))
                scan(path, engine::addons::prefab::SerializePrefabToJson(*effect), false);
    }
    const auto serializer = MakeEditorSceneSerializer(ctx);
    ctx.world.ForEachAlive([&](EntityID entity) {
        if (IsEditorRuntimeEntity(ctx, entity)) return;
        for (uint32_t t = 0; t < ctx.world.GetComponentMetaRegistry().Count(); ++t)
            if (serializer.HasComponentHandler(t) && std::as_const(ctx.world).Get(entity, t))
            {
                const auto json = serializer.SerializeComponent(entity, t);
                if (!json.empty()) scan("<live>", json, false);
            }
    });
    if (ctx.state.selectedMaterialAssetDirty)
    {
        const auto& asset = ctx.state.selectedMaterialAssetData;
        report.openMaterial = ctx.state.selectedMaterialAssetPath;
        auto& links = outgoing[report.openMaterial];
        auto changed = MaterialLinks(assets::SerializeMaterialProperties(asset), move, &links);
        if (!replacement.empty() && (changed || report.changes.contains(report.openMaterial)))
        {
            report.before = std::make_shared<assets::MaterialAsset>(asset);
            report.after = std::make_shared<assets::MaterialAsset>(asset);
            auto& copy = *report.after;
            const auto update = [&](std::string& path) {
                if (auto result = RelocateAssetReference(path, move)) path = *result;
            };
            for (auto* field : {&copy.vertexShaderPath, &copy.fragmentShaderPath, &copy.baseColorTexture.path,
                    &copy.normalTexture.path, &copy.emissiveTexture.path, &copy.occlusionTexture.path,
                    &copy.metallicRoughnessTexture.path}) update(*field);
            for (auto& param : copy.params)
                if (param.type == assets::MaterialParam::Type::Texture) update(param.texturePath);
            for (auto& node : copy.graph.nodes)
                if (node.type == assets::MaterialNodeType::Texture) update(node.texturePath);
        }
    }
    report.environment = !report.source.empty() && ctx.state.environmentTexturePath == report.source;
    if (!ctx.state.environmentTexturePath.empty())
        outgoing["<live>"].insert(ctx.state.environmentTexturePath);
    Paths selected{report.source};
    if (report.directory)
        for (const auto& path : report.files)
            if (path.starts_with(report.source + "/")) selected.insert(path);
    for (const auto& [owner, links] : outgoing)
        for (const auto& link : links)
        {
            incoming[link].insert(owner);
            if (!report.files.contains(link)) report.missing.insert(owner + " -> " + link);
            if (report.directory && link.starts_with(report.source + "/")) selected.insert(link);
        }
    report.references = Reach(incoming, selected);
    report.dependencies = Reach(outgoing, selected);
    for (const auto& path : selected)
    {
        report.references.erase(path);
        report.dependencies.erase(path);
    }
    const Paths used = Reach(outgoing, roots);
    for (const auto& path : report.files)
        if (!used.contains(path) && !report.scripts.contains(path)) report.unused.insert(path);
    return report;
}

bool ReplaceReferences(EditorFrameContext& ctx, const ReferenceReport& preview)
{
    const auto& from = preview.source;
    const auto& to = preview.replacement;
    if (ctx.playActive || preview.root != EditorAssetRoot(ctx) || preview.blocked || from.empty() || to.empty() ||
        from == to || preview.directory || PathFromUtf8(from).extension() != PathFromUtf8(to).extension()) return false;
    auto current = std::make_shared<ReferenceReport>(InspectReferences(ctx, PathFromUtf8(from), to));
    if (current->blocked || !current->files.contains(to) || current->changes != preview.changes ||
        current->live != preview.live || !current->unreadable.empty()) return false;
    if (current->environment != preview.environment || bool(current->before) != bool(preview.before) ||
        (current->before && (current->openMaterial != preview.openMaterial ||
         assets::SerializeMaterialProperties(*current->before) != assets::SerializeMaterialProperties(*preview.before)))) return false;
    const bool environment = preview.environment;
    if (!current->before && current->live.empty() && current->changes.empty() && !environment) return false;
    if (!BeginEditorTransaction(ctx, "refs.replace")) return false;
    if (!ReplayReferences(ctx, *current, true))
    {
        CommitEditorTransaction(ctx);
        return false;
    }
    AddEditorTransactionOperation(ctx, {
        [current](EditorFrameContext& c) { return ReplayReferences(c, *current, false); },
        [current](EditorFrameContext& c) { return ReplayReferences(c, *current, true); }});
    if (environment)
    {
        ctx.state.environmentTexturePath = to;
        AddEditorTransactionOperation(ctx, {
            [from, to](EditorFrameContext& c) {
                if (c.state.environmentTexturePath != to) return false;
                c.state.environmentTexturePath = from;
                return true;
            },
            [from, to](EditorFrameContext& c) {
                if (c.state.environmentTexturePath != from) return false;
                c.state.environmentTexturePath = to;
                return true;
            }});
    }
    RewriteEditorComponents(ctx, "refs.replace", [&](const std::string& json) {
        return RelocateJsonAssetReferences(json, {from, to, false});
    });
    return CommitEditorTransaction(ctx);
}

EditorTrash::EditorTrash(fs::path folder, std::vector<fs::path> originals)
    : m_folder(std::move(folder)), m_originals(std::move(originals)), m_present(m_originals.size(), false)
{
}

EditorTrash::~EditorTrash()
{
    std::error_code ec;
    fs::remove_all(m_folder, ec);
    if (ec)
        Debug::LogError("Editor: removing deleted files failed: %s", PathToUtf8(m_folder).c_str());
    fs::remove(m_folder.parent_path(), ec); // only succeeds once the trash root is empty
}

bool EditorTrash::Store(std::string& error)
{
    if (m_stored)
        return true;
    std::vector<size_t> moved;
    const auto stored = [&](size_t index) {
        return m_folder / std::to_string(index) / m_originals[index].filename();
    };
    const auto revert = [&] {
        for (auto it = moved.rbegin(); it != moved.rend(); ++it)
        {
            std::error_code ec;
            if (!MovePath(stored(*it), m_originals[*it], ec))
                Debug::LogError("Editor: restoring %s failed: %s", PathToUtf8(m_originals[*it]).c_str(),
                                ec.message().c_str());
        }
    };
    for (size_t index = 0; index < m_originals.size(); ++index)
    {
        std::error_code ec;
        m_present[index] = fs::exists(m_originals[index], ec);
        if (!m_present[index])
            continue;
        fs::create_directories(stored(index).parent_path(), ec);
        if (ec || !MovePath(m_originals[index], stored(index), ec))
        {
            revert();
            error = PathToUtf8(m_originals[index].filename()) + " - " + ec.message();
            return false;
        }
        moved.push_back(index);
    }
    m_stored = true;
    return true;
}

bool EditorTrash::Restore(std::string& error)
{
    if (!m_stored)
        return true;
    for (size_t index = 0; index < m_originals.size(); ++index)
    {
        std::error_code ec;
        if (m_present[index] && fs::exists(m_originals[index], ec))
        {
            error = TranslateWithValue("history.restore_exists", PathToUtf8(m_originals[index].filename()));
            return false;
        }
    }
    std::vector<size_t> moved;
    for (size_t index = 0; index < m_originals.size(); ++index)
    {
        if (!m_present[index])
            continue;
        const fs::path stored = m_folder / std::to_string(index) / m_originals[index].filename();
        std::error_code ec;
        fs::create_directories(m_originals[index].parent_path(), ec);
        if (!MovePath(stored, m_originals[index], ec))
        {
            for (auto it = moved.rbegin(); it != moved.rend(); ++it)
            {
                std::error_code revertError;
                MovePath(m_originals[*it], m_folder / std::to_string(*it) / m_originals[*it].filename(), revertError);
            }
            error = PathToUtf8(m_originals[index].filename()) + " - " + ec.message();
            return false;
        }
        moved.push_back(index);
    }
    m_stored = false;
    return true;
}

std::shared_ptr<EditorTrash> CreateEditorTrash(const EditorFrameContext& ctx, std::vector<fs::path> originals)
{
    const fs::path root = !ctx.currentProjectRoot.empty()
        ? PathFromUtf8(ctx.currentProjectRoot) / "editor" / ".history-trash"
        : EditorAssetRoot(ctx).parent_path() / ".krom-history-trash";
    const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
    const std::string name = std::to_string(stamp) + "-" + std::to_string(g_trashCounter.fetch_add(1));
    return std::make_shared<EditorTrash>(root / name, std::move(originals));
}

bool RecordEditorFileOperation(EditorFrameContext& ctx, const char* label, EditorHistoryOperation operation)
{
    if (AddEditorTransactionOperation(ctx, operation))
        return true;
    if (!BeginEditorTransaction(ctx, label))
        return false;
    AddEditorTransactionOperation(ctx, std::move(operation));
    return CommitEditorTransaction(ctx);
}

bool MoveEditorAssetPath(EditorFrameContext& ctx, const fs::path& source, const fs::path& destination,
                         const char* label)
{
    if (source.empty() || destination.empty())
        return false;
    std::error_code ec;
    const fs::path from = fs::absolute(source, ec).lexically_normal();
    if (ec)
    {
        ctx.lastFileMessage = Translate("assets.move_failed") + ec.message();
        return false;
    }
    const fs::path to = fs::absolute(destination, ec).lexically_normal();
    if (ec)
    {
        ctx.lastFileMessage = Translate("assets.move_failed") + ec.message();
        return false;
    }
    if (from == to)
        return false;

    // Prepare the mapping once, before touching the files or the history.
    // Reuse it for disk references, live components and both replay directions.
    const fs::path root = EditorAssetRoot(ctx);
    const auto fromRel = RelativeBelow(root, from);
    const auto toRel = RelativeBelow(root, to);
    if (!fromRel || !toRel)
    {
        ctx.lastFileMessage = Translate("assets.move_outside_root");
        return false;
    }
    const AssetPathRelocation relocation{*fromRel, *toRel, fs::is_directory(from, ec)};
    const AssetPathRelocation reverseRelocation{relocation.to, relocation.from, relocation.directory};
    if (fs::is_directory(from, ec) && IsInside(to, from))
    {
        ctx.lastFileMessage = Translate("assets.move_self");
        return false;
    }

    const bool ownTransaction = BeginEditorTransaction(ctx, label);
    std::string error;
    if (!ApplyRelocation(ctx, from, to, root, relocation, error))
    {
        if (ownTransaction)
            CommitEditorTransaction(ctx);
        ctx.lastFileMessage = error;
        Debug::LogError("Editor: moving %s failed: %s", PathToUtf8(from).c_str(), error.c_str());
        return false;
    }

    AddEditorTransactionOperation(ctx, EditorHistoryOperation{
        [from, to, root, reverseRelocation](EditorFrameContext& context) {
            std::string message;
            if (ApplyRelocation(context, to, from, root, reverseRelocation, message))
                return true;
            context.lastFileMessage = message;
            return false;
        },
        [from, to, root, relocation](EditorFrameContext& context) {
            std::string message;
            if (ApplyRelocation(context, from, to, root, relocation, message))
                return true;
            context.lastFileMessage = message;
            return false;
        }});

    if (relocation.from != relocation.to)
    {
        RewriteEditorComponents(ctx, label, [&relocation](const std::string& json) {
            return RelocateJsonAssetReferences(json, relocation);
        });
    }
    if (ownTransaction)
        CommitEditorTransaction(ctx);
    return true;
}

bool DeleteEditorAssetPath(EditorFrameContext& ctx, const fs::path& path)
{
    const fs::path target = path.lexically_normal();
    std::error_code ec;
    if (target.empty() || !fs::exists(target, ec))
        return false;
    std::vector<fs::path> originals{target};
    if (!fs::is_directory(target, ec) && fs::exists(ClipSettingsPath(target), ec))
        originals.push_back(ClipSettingsPath(target));

    const bool scripts = ContainsScriptSource(target);
    const std::vector<std::string> thumbnails = CollectThumbnailPaths(ctx, target);
    auto trash = CreateEditorTrash(ctx, std::move(originals));
    std::string error;
    if (!trash->Store(error))
    {
        ctx.lastFileMessage = Translate("common.delete_failed_prefix") + error;
        return false;
    }
    ForgetThumbnails(ctx, thumbnails);
    ForgetLiveState(ctx, target);
    if (scripts)
        RefreshScripts(ctx);

    RecordEditorFileOperation(ctx, "history.delete_asset", EditorHistoryOperation{
        [trash, scripts](EditorFrameContext& context) {
            std::string message;
            if (!trash->Restore(message))
            {
                context.lastFileMessage = message;
                return false;
            }
            if (context.state.assetBrowser)
                context.state.assetBrowser->listedDir.clear();
            if (scripts)
                RefreshScripts(context);
            return true;
        },
        [trash, target, scripts](EditorFrameContext& context) {
            std::string message;
            if (!trash->Store(message))
            {
                context.lastFileMessage = Translate("common.delete_failed_prefix") + message;
                return false;
            }
            ForgetLiveState(context, target);
            if (scripts)
                RefreshScripts(context);
            return true;
        }});
    return true;
}

} // namespace engine::renderer::addons::editor
