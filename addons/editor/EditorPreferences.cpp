#include "addons/editor/EditorPreferences.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/PathUtf8.hpp"
#include "platform/IWindow.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#endif

namespace engine::renderer::addons::editor {
namespace {

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string ToBase64(const unsigned char* data, size_t size)
{
    std::string out;
    for (size_t i = 0; i < size; i += 3)
    {
        const uint32_t v = (uint32_t(data[i]) << 16) | (i + 1 < size ? uint32_t(data[i + 1]) << 8 : 0u) |
                           (i + 2 < size ? uint32_t(data[i + 2]) : 0u);
        out += kBase64[(v >> 18) & 63u];
        out += kBase64[(v >> 12) & 63u];
        out += i + 1 < size ? kBase64[(v >> 6) & 63u] : '=';
        out += i + 2 < size ? kBase64[v & 63u] : '=';
    }
    return out;
}

std::string FromBase64(const std::string& text)
{
    std::string out;
    uint32_t buffer = 0u;
    int bits = 0;
    for (const char c : text)
    {
        const char* p = std::find(kBase64, kBase64 + 64, c);
        if (p == kBase64 + 64) continue;
        buffer = (buffer << 6) | static_cast<uint32_t>(p - kBase64);
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out += static_cast<char>((buffer >> bits) & 0xFFu);
        }
    }
    return out;
}

// API keys are never written as plain text: DPAPI binds them to this Windows user.
std::string ProtectSecret(const std::string& secret)
{
    if (secret.empty()) return {};
#ifdef _WIN32
    DATA_BLOB in{static_cast<DWORD>(secret.size()), reinterpret_cast<BYTE*>(const_cast<char*>(secret.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"KROM editor", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    std::string encoded = ToBase64(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return encoded;
#else
    return {};
#endif
}

std::string UnprotectSecret(const std::string& encoded)
{
    if (encoded.empty()) return {};
#ifdef _WIN32
    std::string raw = FromBase64(encoded);
    DATA_BLOB in{static_cast<DWORD>(raw.size()), reinterpret_cast<BYTE*>(raw.data())};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    std::string secret(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return secret;
#else
    return {};
#endif
}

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
    // Older files only know "lightTheme".
    result.theme = flag("lightTheme") ? kEditorThemeLight : kEditorThemeDark;
    result.theme = static_cast<int>(number("theme", result.theme, 0, kEditorThemeCount - 1));
    result.reopenProject = flag("reopenProject");
    result.invertMouseY = flag("invertMouseY");
    result.uiScale = static_cast<float>(number("uiScale", 1, .8, 1.5));
    result.fontSize = static_cast<float>(number("fontSize", 16, 12, 24));
    result.mouseSensitivity = static_cast<float>(number("mouseSensitivity", 1, .1, 4));
    result.gizmoScale = static_cast<float>(number("gizmoScale", 1, .5, 2));
    result.tooltipMode = static_cast<int>(number("tooltipMode", kTooltipsAlways, 0, kTooltipModeCount - 1));
    result.presentMode = static_cast<int>(number("presentMode", 1, 0, engine::platform::kPresentModeCount - 1));
    result.assetIconScale = static_cast<float>(number("assetIconScale", 1, kAssetIconScaleMin, kAssetIconScaleMax));
    result.backupMinutes = static_cast<int>(number("backupMinutes", 0, 0, 120));
    if (const auto* value = root.Get("autoSaveEditors"); value && value->IsBool())
        result.autoSaveEditors = value->AsBool();
    result.mcpServer = flag("mcpServer");
    result.mcpAllowSceneEdits = flag("mcpAllowSceneEdits");
    result.assistantBackend = static_cast<int>(number("assistantBackend", 0, 0, 1));
    if (const auto* value = root.Get("assistantSendImages"); value && value->IsBool())
        result.assistantSendImages = value->AsBool();
    result.mcpPort = static_cast<int>(number("mcpPort", 47811, 1024, 65535));
    result.buildJobs = static_cast<int>(number("buildJobs", 2, 1, 64));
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
    text("assistantBaseUrl", result.assistantBaseUrl);
    text("assistantModel", result.assistantModel);
    std::string protectedKey;
    text("assistantApiKeyProtected", protectedKey);
    result.assistantApiKey = UnprotectSecret(protectedKey);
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
    out.WriteInt("theme", preferences.theme);
    out.WriteBool("lightTheme", preferences.theme == kEditorThemeLight); // for older editors
    out.WriteFloat("uiScale", preferences.uiScale);
    out.WriteFloat("fontSize", preferences.fontSize);
    out.WriteBool("reopenProject", preferences.reopenProject);
    out.WriteFloat("mouseSensitivity", preferences.mouseSensitivity);
    out.WriteBool("invertMouseY", preferences.invertMouseY);
    out.WriteFloat("gizmoScale", preferences.gizmoScale);
    out.WriteInt("tooltipMode", preferences.tooltipMode);
    out.WriteInt("presentMode", preferences.presentMode);
    out.WriteFloat("assetIconScale", preferences.assetIconScale);
    out.WriteInt("backupMinutes", preferences.backupMinutes);
    out.WriteBool("autoSaveEditors", preferences.autoSaveEditors);
    out.WriteBool("mcpServer", preferences.mcpServer);
    out.WriteBool("mcpAllowSceneEdits", preferences.mcpAllowSceneEdits);
    out.WriteInt("assistantBackend", preferences.assistantBackend);
    out.WriteString("assistantBaseUrl", preferences.assistantBaseUrl);
    out.WriteString("assistantModel", preferences.assistantModel);
    out.WriteString("assistantApiKeyProtected", ProtectSecret(preferences.assistantApiKey));
    out.WriteBool("assistantSendImages", preferences.assistantSendImages);
    out.WriteInt("mcpPort", preferences.mcpPort);
    out.WriteString("lastProject", preferences.lastProject);
    out.WriteString("toolVisualStudio", preferences.toolVisualStudio);
    out.WriteString("toolCMake", preferences.toolCMake);
    out.WriteString("toolNinja", preferences.toolNinja);
    out.WriteString("toolDxc", preferences.toolDxc);
    out.WriteString("toolGlslang", preferences.toolGlslang);
    out.WriteString("toolClaude", preferences.toolClaude);
    out.WriteInt("buildJobs", preferences.buildJobs);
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
