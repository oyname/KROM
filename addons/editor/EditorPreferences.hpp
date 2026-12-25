#pragma once

#include <array>
#include <filesystem>
#include <string>

namespace engine::renderer::addons::editor {

inline constexpr float kAssetIconScaleMin = .5f;
inline constexpr float kAssetIconScaleMax = 3.f;

enum EditorThemeKind : int
{
    kEditorThemeDark = 0,
    kEditorThemeLight = 1,
    kEditorThemeGraphite = 2, // neutral grey, flat, orange toolbar
    kEditorThemeCount
};

// When the editor shows tooltips. Drag and drop hints always show.
enum EditorTooltipMode : int
{
    kTooltipsAlways = 0,
    kTooltipsWithKey = 1,   // only while Shift+A is held
    kTooltipsOff = 2,
    kTooltipModeCount
};

struct EditorPreferences
{
    // Colour theme of the editor UI, see EditorThemeKind.
    int theme = 0;
    float uiScale = 1.f;
    // Base font size in pixels before UI scale (editor default 16).
    float fontSize = 16.f;
    bool reopenProject = false;
    float mouseSensitivity = 1.f;
    bool invertMouseY = false;
    float gizmoScale = 1.f;
    // See EditorTooltipMode.
    int tooltipMode = kTooltipsAlways;
    // Frames of the editor window: platform::PresentMode (0 VSync, 1 Smooth VSync,
    // 2 Unlimited). Applied at once, also in Play.
    int presentMode = 1;
    // Tile size in the asset browser (Ctrl + mouse wheel).
    float assetIconScale = 1.f;
    int backupMinutes = 0;
    // Material and animation editor write every change at once. Off: only the
    // Save button writes, and leaving unsaved changes asks first.
    bool autoSaveEditors = true;
    // Local MCP server (http://127.0.0.1:<mcpPort>/mcp) for Claude Code and other
    // MCP clients; tools read the editor or change only the view. Off by default, per machine.
    bool mcpServer = false;
    int mcpPort = 47811;
    // Lets MCP clients (and the assistant window) change the open scene: create,
    // edit and delete entities, each change one undo step. Never saves. Off by default.
    bool mcpAllowSceneEdits = false;
    // Assistant window backend: 0 = Claude Code, 1 = OpenAI-compatible server
    // (OpenAI, Ollama, LM Studio, ...). The API key is stored encrypted for this
    // Windows user (DPAPI) and kept in memory as plain text.
    int assistantBackend = 0;
    std::string assistantBaseUrl = "https://api.openai.com/v1";
    std::string assistantModel;
    std::string assistantApiKey;
    bool assistantSendImages = true;
    std::array<int, 6> shortcutKeys{};
    std::array<std::array<float, 3>, 2> snapPresets{{{.05f, 1.f, .1f}, {1.f, 45.f, .5f}}};
    std::string lastProject;
    // Machine-specific tool overrides (UTF-8 paths); empty = automatic discovery.
    // Stored per user, never in the project's editor.settings.
    std::string toolVisualStudio;
    std::string toolCMake;
    std::string toolNinja;
    std::string toolDxc;
    std::string toolGlslang;
    // claude.exe for the assistant window; empty = PATH, ~/.local/bin or the Claude app.
    std::string toolClaude;
    // Parallel compile jobs for builds the editor starts (Ninja -j): export, game
    // start, script modules. Kept low by default because full parallelism has
    // crashed machines; range 1..64.
    int buildJobs = 2;
};

std::filesystem::path EditorPreferencesDirectory();
const EditorPreferences& GetEditorPreferences();
bool SaveEditorPreferences(const EditorPreferences& preferences);
// Changes the auto-save choice for this session only, without writing the file (tests).
void SetAutoSaveEditorsForSession(bool enabled);
// Hands the shader compiler overrides to the renderer. Called on load and save.
void ApplyEditorToolPreferences(const EditorPreferences& preferences);

} // namespace engine::renderer::addons::editor
