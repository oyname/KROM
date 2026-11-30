#include "addons/editor/EditorPreferences.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace engine::renderer::addons::editor {
namespace {

EditorPreferences LoadPreferences()
{
    EditorPreferences result;
    const auto directory = EditorPreferencesDirectory();
    if (directory.empty()) return result;
    std::ifstream in(directory / "editor-preferences.json", std::ios::binary);
    if (!in) return result;
    const std::string json((std::istreambuf_iterator<char>(in)), {});
    std::string error;
    const auto root = serialization::JsonParser::Parse(json, error);
    if (!error.empty() || !root.IsObject()) return result;
    const auto flag = [&](const char* key) {
        const auto* value = root.Get(key);
        return value && value->IsBool() && value->AsBool();
    };
    const auto number = [&](const char* key, double fallback, double min, double max) {
        const auto* value = root.Get(key);
        return value && value->IsNumber() && std::isfinite(value->numVal)
            ? std::clamp(value->numVal, min, max) : fallback;
    };
    result.lightTheme = flag("lightTheme");
    result.reopenProject = flag("reopenProject");
    result.invertMouseY = flag("invertMouseY");
    result.uiScale = static_cast<float>(number("uiScale", 1, .8, 1.5));
    result.fontSize = static_cast<float>(number("fontSize", 16, 12, 24));
    result.mouseSensitivity = static_cast<float>(number("mouseSensitivity", 1, .1, 4));
    result.gizmoScale = static_cast<float>(number("gizmoScale", 1, .5, 2));
    result.assetIconScale = static_cast<float>(number("assetIconScale", 1, kAssetIconScaleMin, kAssetIconScaleMax));
    result.backupMinutes = static_cast<int>(number("backupMinutes", 0, 0, 120));
    if (const auto* value = root.Get("autoSaveEditors"); value && value->IsBool())
        result.autoSaveEditors = value->AsBool();
    result.mcpServer = flag("mcpServer");
    result.mcpAllowSceneEdits = flag("mcpAllowSceneEdits");
    result.mcpPort = static_cast<int>(number("mcpPort", 47811, 1024, 65535));
    const auto text = [&](const char* key, std::string& target) {
        if (const auto* value = root.Get(key); value && value->IsString())
            target = value->AsString();
    };
    text("lastProject", result.lastProject);
    text("toolVisualStudio", result.toolVisualStudio);
    text("toolCMake", result.toolCMake);
    text("toolNinja", result.toolNinja);
    text("toolDxc", result.toolDxc);
    text("toolGlslang", result.toolGlslang);
    text("toolClaude", result.toolClaude);
    if (const auto* keys = root.Get("shortcuts"); keys && keys->IsArray())
        for (size_t i = 0; i < result.shortcutKeys.size(); ++i)
            if (const auto& key = keys->At(i); key.IsNumber() && key.numVal >= 0 && key.numVal <= 10000)
                result.shortcutKeys[i] = key.AsInt();
    if (const auto* presets = root.Get("snapPresets"); presets && presets->IsArray())
        for (size_t i = 0; i < result.snapPresets.size(); ++i)
            for (size_t j = 0; j < result.snapPresets[i].size(); ++j)
                if (const auto& value = presets->At(i).At(j); value.IsNumber() && value.numVal > 0 && value.numVal <= 1000)
                    result.snapPresets[i][j] = value.AsFloat();
    return result;
}

EditorPreferences& CurrentPreferences()
{
    static EditorPreferences preferences = [] {
        auto loaded = LoadPreferences();
        ApplyEditorToolPreferences(loaded);
        return loaded;
    }();
    return preferences;
}

} // namespace

const EditorPreferences& GetEditorPreferences() { return CurrentPreferences(); }

void ApplyEditorToolPreferences(const EditorPreferences& preferences)
{
    SetShaderToolOverride(ShaderTool::Dxc, PathFromUtf8(preferences.toolDxc));
    SetShaderToolOverride(ShaderTool::Glslang, PathFromUtf8(preferences.toolGlslang));
}

bool SaveEditorPreferences(const EditorPreferences& preferences)
{
    const auto directory = EditorPreferencesDirectory();
    if (directory.empty()) return false;
    serialization::JsonWriter out;
    out.BeginObject();
    out.WriteBool("lightTheme", preferences.lightTheme);
    out.WriteFloat("uiScale", preferences.uiScale);
    out.WriteFloat("fontSize", preferences.fontSize);
    out.WriteBool("reopenProject", preferences.reopenProject);
    out.WriteFloat("mouseSensitivity", preferences.mouseSensitivity);
    out.WriteBool("invertMouseY", preferences.invertMouseY);
    out.WriteFloat("gizmoScale", preferences.gizmoScale);
    out.WriteFloat("assetIconScale", preferences.assetIconScale);
    out.WriteInt("backupMinutes", preferences.backupMinutes);
    out.WriteBool("autoSaveEditors", preferences.autoSaveEditors);
    out.WriteBool("mcpServer", preferences.mcpServer);
    out.WriteBool("mcpAllowSceneEdits", preferences.mcpAllowSceneEdits);
    out.WriteInt("mcpPort", preferences.mcpPort);
    out.WriteString("lastProject", preferences.lastProject);
    out.WriteString("toolVisualStudio", preferences.toolVisualStudio);
    out.WriteString("toolCMake", preferences.toolCMake);
    out.WriteString("toolNinja", preferences.toolNinja);
    out.WriteString("toolDxc", preferences.toolDxc);
    out.WriteString("toolGlslang", preferences.toolGlslang);
    out.WriteString("toolClaude", preferences.toolClaude);
    out.BeginArray("shortcuts");
    for (int key : preferences.shortcutKeys) out.WriteInt("", key);
    out.EndArray();
    out.BeginArray("snapPresets");
    for (const auto& preset : preferences.snapPresets)
    {
        out.BeginArray("");
        for (float value : preset) out.WriteFloat("", value);
        out.EndArray();
    }
    out.EndArray();
    out.EndObject();
    if (!WriteTextFileAtomically(directory / "editor-preferences.json", out.GetString()))
        return false;
    CurrentPreferences() = preferences;
    ApplyEditorToolPreferences(preferences);
    return true;
}

void SetAutoSaveEditorsForSession(bool enabled)
{
    CurrentPreferences().autoSaveEditors = enabled;
}

} // namespace engine::renderer::addons::editor
