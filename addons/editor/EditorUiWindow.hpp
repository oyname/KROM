#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorUiWindow.hpp
// Editor for game UI layouts (*.kui): a dockable window with one tab per layout,
// the element tree, and the canvas with grid, snapping and handles. The picture is
// drawn by the game's own UiRenderer. The values of the selected elements are a
// card in the inspector (EditorUiElementCard.cpp). Every edit is one step in the
// editor's undo history. The changes themselves are in addons/ui/UiEdit.hpp.
// =============================================================================
#include "addons/editor/EditorFeature.hpp"
#include "addons/ui/UiEdit.hpp"
#include "addons/ui/UiSystem.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace engine::renderer::addons::editor {

struct AssetPathRelocation;

void DrawUiWindow(EditorFrameContext& ctx);
// Opens the layout (path relative to Assets) in a tab, or brings its tab to the front.
bool OpenUiLayout(EditorFrameContext& ctx, const std::string& assetPath);
// Writes an empty layout into the folder; returns its path relative to Assets.
std::string CreateUiLayoutAsset(EditorFrameContext& ctx, const std::filesystem::path& directory);
// Inspector card for the selected elements; false when nothing is selected or the window is hidden.
bool DrawUiElementCard(EditorFrameContext& ctx);
bool SaveOpenUiLayoutsIfChanged(EditorFrameContext& ctx);
// Open layouts follow files that were renamed or moved.
void RelocateOpenUiLayouts(const AssetPathRelocation& relocation);

// The picture of the canvas for a target of this size; nullptr when the window is hidden.
[[nodiscard]] const engine::addons::ui::UiFrame* UiWindowFrame(EditorFrameContext& ctx, uint32_t width, uint32_t height);

// --- Open layouts (MCP, tests) --------------------------------------------------
// The working copy, with changes that are not saved yet; nullptr if it is not open.
[[nodiscard]] const engine::addons::ui::UiLayout* OpenUiLayoutCopy(const std::string& assetPath);
[[nodiscard]] bool UiLayoutDirty(const std::string& assetPath);
// Any change as one undo step; edit returns false to leave the layout as it is.
bool EditOpenUiLayout(EditorFrameContext& ctx, const std::string& assetPath,
                      const std::function<bool(engine::addons::ui::UiLayout&)>& edit);
void SelectUiElements(const std::string& assetPath, std::vector<std::string> elements);
[[nodiscard]] std::vector<std::string> SelectedUiElements(const std::string& assetPath);

// Where a point of the canvas was drawn last, in screen pixels (tests drive the mouse with it).
bool UiCanvasToScreen(float x, float y, float& screenX, float& screenY);

// --- Shared by the window and the inspector card ----------------------------------
namespace ui_window {

struct Document
{
    uint64_t id = 0u;                          // undo steps refer to it; a path can change
    std::string path;                          // relative to Assets
    std::filesystem::path file;
    bool open = true;                          // has a tab; closed ones stay for undo
    engine::addons::ui::UiLayout layout;       // working copy
    bool dirty = false;
    bool saveFailed = false;                   // no second try before the next change
    uint64_t version = 1u;
    std::filesystem::file_time_type stamp{};   // of the file that was read or written

    std::vector<std::string> selection;        // paths; the last one is the reference

    // Undo: the state before the running edit, recorded once it ends.
    bool editing = false;
    bool dirtyBefore = false;
    engine::addons::ui::UiLayout before;

    // View
    float panX = 0.f, panY = 0.f;
    float zoom = 1.f;
    bool fit = true;

    // Solved for the preview screen
    uint64_t solvedVersion = 0u;
    uint64_t solvedAssets = 0u;                // fonts and pictures
    engine::addons::ui::UiScreen solvedScreen;
    engine::addons::ui::UiSolved solved;
    std::vector<std::string> boxPaths;

    // Box of an element, -1 for a hidden one.
    [[nodiscard]] int Box(const std::string& elementPath) const;
};

// The layout whose tab is in front, while the window is visible.
[[nodiscard]] Document* VisibleDocument();
// Places the elements for the previewed screen if something changed. The boxes point
// into the layout: call it before using them.
void Solve(EditorFrameContext& ctx, Document& doc);
void BeginEdit(Document& doc);
void Select(Document& doc, std::vector<std::string> elements);
// Set by a double click on a text; the card then puts the cursor into the text field.
bool& FocusTextField();
// "Fonts/Inter.ttf" below the asset root, sorted. Extensions in lower case with dot.
[[nodiscard]] std::vector<std::string> ListAssets(EditorFrameContext& ctx, std::initializer_list<std::string_view> extensions);
// Name and icon of a kind of element.
[[nodiscard]] const char* TypeName(engine::addons::ui::UiElementType type);
[[nodiscard]] const char* TypeIcon(engine::addons::ui::UiElementType type);

} // namespace ui_window

} // namespace engine::renderer::addons::editor
