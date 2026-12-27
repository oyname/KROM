#include "EditorExchange.hpp"
#include "EditorLocalization.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/PathUtf8.hpp"
#include <chrono>
#include <cmath>
#include <fstream>
#include <set>
#ifdef KROM_EDITOR_HAS_IMGUI
#include "imgui.h"
#endif

namespace engine::renderer::addons::editor::exchange {
namespace {
namespace fs = std::filesystem;
using namespace serialization;
constexpr size_t MaxBytes = 4 * 1024 * 1024;

// Deliberately limited to fields with no external resource, script or hierarchy effects.
const std::map<std::string, std::set<std::string>> fields{
    {"TransformComponent", {"localPosition", "localRotation", "localScale", "inheritParentScale"}},
    {"NameComponent", {"name"}}, {"ActiveComponent", {"active"}}, {"VisibilityComponent", {"visible"}},
    {"LightComponent", {"intensity", "color", "range", "castShadows"}},
    {"CameraComponent", {"fovYDeg", "clearColor"}}
};

bool Valid(const std::string& key, const JsonValue& value)
{
    if (key == "name") return value.IsString() && value.strVal.size() < 1024 && value.strVal.find('\0') == std::string::npos;
    if (key == "visible" || key == "active" || key == "castShadows" || key == "inheritParentScale") return value.IsBool();
    if (key == "fovYDeg") return value.IsNumber() && value.numVal > 0 && value.numVal < 180;
    if (key == "intensity" || key == "range") return value.IsNumber() && value.numVal >= 0 && value.numVal <= 1e8;
    if (!value.IsArray() || value.arrayVal.size() != (key == "localRotation" || key == "clearColor" ? 4u : 3u)) return false;
    double length = 0;
    for (const auto& item : value.arrayVal)
    {
        if (!item.IsNumber() || !std::isfinite(item.numVal) || std::abs(item.numVal) > 1e8) return false;
        length += item.numVal * item.numVal;
    }
    return key != "localRotation" || std::abs(length - 1) < .001;
}
} // namespace

Snapshot Capture(EditorFrameContext& ctx)
{
    Snapshot result;
    result.scene = ctx.currentEditorSceneName;
    result.project = ctx.currentProjectRoot;
    if (ctx.playActive || IsInPrefabMode(ctx.state) || ctx.sceneLoadActive) return {};
    const auto& world = std::as_const(ctx.world);
    const auto serializer = MakeEditorSceneSerializer(ctx);
    bool duplicate = false;
    world.ForEachAlive([&](EntityID entity) {
        if (IsEditorRuntimeEntity(ctx, entity)) return;
        const auto* tag = world.Get<EditorSceneTagComponent>(entity);
        if (tag && !tag->sceneName.empty() && tag->sceneName != result.scene) return;
        const auto* guid = world.Get<GuidComponent>(entity);
        if (!guid || guid->guid.empty()) { ++result.skipped; return; }
        if (!result.entities.emplace(guid->guid, entity).second) { duplicate = true; return; }
        for (const auto& [type, keys] : fields)
        {
            const auto id = FindComponentTypeId(world, type);
            if (id == UINT32_MAX || !world.Get(entity, id) || !serializer.HasComponentHandler(id)) continue;
            std::string error;
            const auto component = JsonParser::Parse(serializer.SerializeComponent(entity, id), error);
            for (const auto& key : keys)
                if (const auto* value = component.Get(key))
                    result.values[{guid->guid, type, key}] = JsonValueToString(*value);
        }
    });
    return duplicate ? Snapshot{} : result;
}

std::string Export(const Snapshot& base, const Snapshot& now)
{
    if (base.scene.empty() || base.scene != now.scene || base.project != now.project) return {};
    JsonWriter writer(true);
    writer.BeginObject();
    writer.WriteString("format", "krom-scene-fields-1");
    writer.WriteString("scene", now.scene);
    writer.BeginArray("changes");
    size_t count = 0;
    for (const auto& [key, value] : now.values)
    {
        auto it = base.values.find(key);
        if (it == base.values.end() || it->second == value) continue;
        const auto& [guid, type, field] = key;
        writer.BeginObject();
        writer.WriteString("guid", guid);
        writer.WriteString("component", type);
        writer.WriteString("field", field);
        writer.WriteRaw("before", it->second);
        writer.WriteRaw("after", value);
        writer.EndObject();
        ++count;
    }
    writer.EndArray();
    writer.EndObject();
    auto result = writer.GetString();
    return count && result.size() <= MaxBytes ? result : std::string{};
}

bool Preview(const Snapshot& now, const std::string& data, std::vector<Change>& changes)
{
    changes.clear();
    if (now.scene.empty() || data.empty() || data.size() > MaxBytes) return false;
    std::string error;
    const auto doc = JsonParser::Parse(data, error);
    const auto* list = doc.Get("changes");
    if (!error.empty() || !doc.Get("format") || doc.Get("format")->strVal != "krom-scene-fields-1" ||
        !doc.Get("scene") || doc.Get("scene")->strVal != now.scene || !list || !list->IsArray()) return false;
    std::set<Key> seen;
    std::vector<Change> checked;
    for (const auto& row : list->arrayVal)
    {
        const auto* guid = row.Get("guid");
        const auto* type = row.Get("component");
        const auto* field = row.Get("field");
        const auto* old = row.Get("before");
        const auto* next = row.Get("after");
        if (!guid || guid->strVal.empty() || !type || !fields.contains(type->strVal) || !field ||
            !fields.at(type->strVal).contains(field->strVal) || !old || !next ||
            !Valid(field->strVal, *old) || !Valid(field->strVal, *next)) return false;
        Key key{guid->strVal, type->strVal, field->strVal};
        if (!seen.insert(key).second) return false;
        const auto found = now.values.find(key);
        const auto local = found == now.values.end() ? std::string{} : found->second;
        const auto before = JsonValueToString(*old), after = JsonValueToString(*next);
        if (local != after) checked.push_back({key, before, after, local, local != before});
    }
    changes.swap(checked);
    return true;
}

bool Apply(EditorFrameContext& ctx, const std::string& data, const std::vector<Change>& preview)
{
    auto now = Capture(ctx);
    std::vector<Change> verified;
    if (preview.empty() || !Preview(now, data, verified) || verified != preview) return false;
    std::map<std::pair<std::string, std::string>, JsonValue> patches;
    for (const auto& change : verified)
    {
        if (change.conflict) return false;
        const auto& [guid, type, field] = change.key;
        auto& patch = patches[{guid, type}];
        patch.type = JsonType::Object;
        std::string error;
        patch.objectVal.emplace_back(field, JsonParser::Parse(change.after, error));
    }
    if (!BeginEditorTransaction(ctx, "exchange.apply")) return false;
    bool ok = true;
    for (const auto& [target, patch] : patches)
    {
        std::vector<std::string> ignored;
        std::string error;
        if (!EditorActions(ctx).Patch(now.entities.at(target.first), FindComponentTypeId(ctx.world, target.second),
                                      patch, error, ignored) || !ignored.empty()) { ok = false; break; }
    }
    if (!CommitEditorTransaction(ctx)) return false;
    if (!ok) UndoEditorHistory(ctx);
    return ok;
}

#ifdef KROM_EDITOR_HAS_IMGUI
void Draw(EditorFrameContext& ctx, bool& open)
{
    if (!open) return;
    static Snapshot base;
    static std::string data, status;
    static std::vector<Change> changes;
    static char folder[1024]{};
    static std::vector<fs::path> files;
    static std::string project, scene;
    if (project != ctx.currentProjectRoot || scene != ctx.currentEditorSceneName)
    {
        project = ctx.currentProjectRoot;
        scene = ctx.currentEditorSceneName;
        base = {}; data.clear(); status.clear(); changes.clear(); files.clear(); folder[0] = 0;
    }
    ImGui::SetNextWindowSize({620,460}, ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(TranslateLabel("exchange.title", "##exchange").c_str(), &open)) { ImGui::End(); return; }
    ImGui::TextWrapped("%s", Translate("exchange.help"));
    if (ImGui::InputText(Translate("exchange.folder"), folder, sizeof(folder)))
    {
        files.clear(); changes.clear(); data.clear(); status.clear();
    }
    std::error_code ec;
    const auto dir = PathFromUtf8(folder);
    if (ImGui::Button(Translate("exchange.base")))
    {
        base = Capture(ctx);
        status = Translate(base.values.empty() ? "exchange.invalid" : "exchange.ready");
    }
    ImGui::SameLine();
    ImGui::Text(Translate("exchange.count"), int(base.entities.size()), int(base.skipped));
    ImGui::BeginDisabled(base.values.empty() || !dir.is_absolute());
    if (ImGui::Button(Translate("exchange.export")))
    {
        const auto patch = Export(base, Capture(ctx));
        const auto filename = "scene-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + ".kpatch";
        if (!patch.empty() && fs::is_directory(dir, ec) && !fs::exists(dir / filename, ec) && !ec &&
            WriteTextFileAtomically(dir / filename, patch)) status = filename;
        else status = Translate("exchange.failed");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(Translate("exchange.list")))
    {
        files.clear();
        if (dir.is_absolute())
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
                if (it->path().extension() == ".kpatch" && !it->is_symlink(ec) && it->is_regular_file(ec))
                    files.push_back(it->path());
        status = files.empty() ? Translate("exchange.invalid") : "";
    }
    if (ImGui::BeginListBox("##packages", {-1, 84}))
    {
        for (const auto& path : files)
            if (ImGui::Selectable(PathToUtf8(path.filename()).c_str()))
            {
                data.clear(); changes.clear();
                if (fs::file_size(path, ec) <= MaxBytes && !ec)
                {
                    std::ifstream in(path, std::ios::binary);
                    data.assign(std::istreambuf_iterator<char>(in), {});
                }
                status = !Preview(Capture(ctx), data, changes) ? Translate("exchange.invalid") :
                         changes.empty() ? Translate("exchange.same") : PathToUtf8(path.filename());
            }
        ImGui::EndListBox();
    }
    ImGui::TextWrapped("%s", status.c_str());
    bool conflict = false;
    ImGui::BeginChild("##changes", {0, -ImGui::GetFrameHeightWithSpacing()*1.5f});
    for (const auto& row : changes)
    {
        const auto& [guid,type,key] = row.key;
        ImGui::Separator();
        ImGui::TextWrapped("%s · %s / %s", guid.c_str(), type.c_str(), key.c_str());
        ImGui::TextWrapped("%s -> %s", row.before.c_str(), row.after.c_str());
        if (row.conflict)
        {
            conflict = true;
            ImGui::TextColored({1,.4f,.3f,1}, "%s %s", Translate("exchange.conflict"), row.local.c_str());
        }
    }
    ImGui::EndChild();
    ImGui::BeginDisabled(conflict || changes.empty());
    if (ImGui::Button(Translate("exchange.apply")))
    {
        status = Translate(Apply(ctx, data, changes) ? "exchange.done" : "exchange.invalid");
        changes.clear();
    }
    ImGui::EndDisabled();
    ImGui::End();
}
#endif
} // namespace engine::renderer::addons::editor::exchange
