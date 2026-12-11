#include "addons/editor/EditorUiWindow.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorCard.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorFileHistory.hpp"
#include "addons/editor/EditorFileNaming.hpp"
#include "addons/editor/EditorGraphCanvas.hpp"
#include "addons/editor/EditorIcons.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "addons/editor/EditorTheme.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "assets/AssetPipeline.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/PathUtf8.hpp"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>

namespace engine::renderer::addons::editor {

using namespace engine::addons::ui;
using ui_window::Document;

namespace {

constexpr const char* kElementPayload = "KROM_UI_ELEMENT";
constexpr float kHandle = 4.f;          // half size of a handle, pixels
constexpr float kSnapDistance = 6.f;    // pixels
constexpr float kDragThreshold = 3.f;

struct PreviewSize { uint32_t width, height; const char* label; };
constexpr std::array<PreviewSize, 6> kPreviews{{{1920u, 1080u, "1920 x 1080"}, {1280u, 720u, "1280 x 720"},
    {3840u, 2160u, "3840 x 2160 (4K)"}, {3440u, 1440u, "3440 x 1440 (21:9)"}, {1920u, 1200u, "1920 x 1200 (16:10)"},
    {1600u, 1200u, "1600 x 1200 (4:3)"}}};
constexpr std::array<int, 4> kGrids{5, 10, 20, 40};

enum class Gesture { None, Press, Move, Resize, Band };

struct MovedElement
{
    std::string path;
    UiRect rect;    // at the start
    UiRect area;    // of the parent, at the start
};

struct WindowState
{
    std::vector<std::unique_ptr<Document>> docs;
    uint64_t nextId = 1u;
    uint64_t active = 0u;            // document whose tab is in front
    uint64_t bringToFront = 0u;
    int visibleFrame = -10;          // last frame the canvas was drawn
    double nextCheck = 0.0;
    graph_canvas::View view;         // of the canvas, when it was drawn last

    // Settings of the window
    size_t preview = 0u;
    int grid = 10;                   // 0 = off
    bool snap = true;
    uint64_t other = 0u;             // document shown faintly behind the active one
    bool game = false;               // picture of the game behind the layout

    // Mouse
    Gesture gesture = Gesture::None;
    ImVec2 pressWorld{};
    ImVec2 pressScreen{};
    std::string pressHit;            // selected on release if the mouse did not move
    int handleX = 0, handleY = 0;    // -1, 0, 1
    std::vector<MovedElement> moved;
    std::vector<std::string> bandBase;
    std::vector<float> guidesX, guidesY;
    ImVec2 menuWorld{};

    // Tree
    std::string renaming;
    std::array<char, 256> renameBuffer{};
    bool renameFocus = false;
    bool reveal = false;             // the selection changed: open its parents in the tree

    // Question about unsaved changes: one document, or all of them with the window.
    uint64_t askDoc = 0u;
    bool askWindow = false;
    bool openQuestion = false;

    // Target size: follows the zoom once it rests, as a new target waits for the GPU.
    uint32_t wantedWidth = 0u, wantedHeight = 0u;
    double wantedSince = 0.0;

    // Picture for the renderer
    struct Picture { UiLayout layout; UiSolved solved; } picture, pictureOther;
    UiFrame frame;
    std::array<uint64_t, 7> frameKey{};

    bool focusText = false;
};

WindowState& W()
{
    static WindowState state;
    return state;
}

Document* FindDoc(uint64_t id)
{
    for (const auto& doc : W().docs)
        if (doc->id == id)
            return doc.get();
    return nullptr;
}

Document* FindDoc(const std::string& path)
{
    for (const auto& doc : W().docs)
        if (doc->path == path)
            return doc.get();
    return nullptr;
}

Document* FindOpenDoc(const std::string& path)
{
    Document* doc = FindDoc(path);
    return doc && doc->open ? doc : nullptr;
}

std::filesystem::file_time_type StampOf(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(file, ec);
    return ec ? std::filesystem::file_time_type{} : stamp;
}

void KeepExistingSelection(Document& doc)
{
    std::erase_if(doc.selection, [&](const std::string& path) { return !FindUiElement(doc.layout, path); });
}

// ---------------------------------------------------------------------------
// Files, edits and undo
// ---------------------------------------------------------------------------
bool ReadDoc(EditorFrameContext& ctx, Document& doc)
{
    UiLayout layout;
    std::string error;
    const auto stamp = StampOf(doc.file);
    if (!ctx.gameUi || !ctx.gameUi->LoadLayout(PathToUtf8(doc.file), layout, error))
    {
        ctx.lastFileMessage = TranslateWithValue("ui_editor.invalid", doc.path) + (error.empty() ? "" : " (" + error + ")");
        doc.stamp = stamp;   // no second try before the file changes
        return false;
    }
    (void)MakeUiNamesUnique(layout);
    doc.layout = std::move(layout);
    doc.stamp = stamp;
    doc.dirty = false;
    doc.editing = false;
    ++doc.version;
    KeepExistingSelection(doc);
    return true;
}

bool SaveDoc(EditorFrameContext& ctx, Document& doc)
{
    if (!WriteTextFileAtomically(doc.file, WriteUiLayout(doc.layout)))
    {
        doc.saveFailed = true;
        ctx.lastFileMessage = Translate("status.save_failed");
        return false;
    }
    doc.stamp = StampOf(doc.file);
    doc.dirty = false;
    doc.saveFailed = false;
    return true;
}

void ApplySnapshot(uint64_t id, const UiLayout& layout)
{
    Document* doc = FindDoc(id);
    if (!doc)
        return;
    doc->layout = layout;
    doc->editing = false;
    doc->dirty = true;
    doc->saveFailed = false;
    ++doc->version;
    KeepExistingSelection(*doc);
    // Also for a closed tab: the step must be visible.
    if (!doc->open || W().active != id)
        W().bringToFront = id;
    doc->open = true;
}

void FinishEdit(EditorFrameContext& ctx, Document& doc)
{
    if (!doc.editing)
        return;
    doc.editing = false;
    if (WriteUiLayout(doc.before) == WriteUiLayout(doc.layout))
    {
        doc.dirty = doc.dirtyBefore;
        return;
    }
    RecordEditorValueChange(ctx, "history.edit_ui_layout_file",
        [id = doc.id, layout = doc.before] { ApplySnapshot(id, layout); },
        [id = doc.id, layout = doc.layout] { ApplySnapshot(id, layout); });
}

bool ArrowHeld()
{
    return ImGui::IsKeyDown(ImGuiKey_LeftArrow) || ImGui::IsKeyDown(ImGuiKey_RightArrow) ||
           ImGui::IsKeyDown(ImGuiKey_UpArrow) || ImGui::IsKeyDown(ImGuiKey_DownArrow);
}

// One undo step per finished edit (drag, typing, held arrow key, a command), then
// the automatic save.
void FinishRestingEdits(EditorFrameContext& ctx)
{
    if (ImGui::IsAnyMouseDown() || ImGui::IsAnyItemActive() || ArrowHeld())
        return;
    for (const auto& doc : W().docs)
    {
        FinishEdit(ctx, *doc);
        if (doc->dirty && !doc->saveFailed && GetEditorPreferences().autoSaveEditors)
            SaveDoc(ctx, *doc);
    }
}

// Follows files that were changed or deleted outside, and the open project.
void CheckFiles(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (!ctx.assetPipeline || ImGui::GetTime() < w.nextCheck)
        return;
    w.nextCheck = ImGui::GetTime() + 0.5;
    if (ctx.gameUi && w.visibleFrame >= ImGui::GetFrameCount() - 1)
    {
        ctx.gameUi->Fonts().RetryMissing();
        ctx.gameUi->Images().Refresh();
    }
    const std::filesystem::path root = ctx.assetPipeline->GetAssetRoot();
    std::erase_if(w.docs, [&](const std::unique_ptr<Document>& doc) {
        if (doc->file == root / PathFromUtf8(doc->path))
            return false;
        if (doc->dirty)
            SaveDoc(ctx, *doc);
        return true;   // another project
    });
    for (const auto& doc : w.docs)
    {
        if (!doc->open || doc->dirty || doc->editing)
            continue;
        const auto stamp = StampOf(doc->file);
        if (stamp == doc->stamp)
            continue;
        std::error_code ec;
        if (!std::filesystem::exists(doc->file, ec))
            doc->open = false;
        else
            (void)ReadDoc(ctx, *doc);
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
UiScreen PreviewScreen(EditorFrameContext& ctx)
{
    const PreviewSize& size = kPreviews[W().preview];
    return ctx.gameUi->Screen(size.width, size.height);
}

std::string NameOfPath(const std::string& path) { return path.substr(path.rfind('/') + 1u); }

constexpr std::array<UiElementType, 6> kTypes{UiElementType::Panel, UiElementType::Text, UiElementType::Image,
                                              UiElementType::Bar, UiElementType::Button, UiElementType::TextField};

UiEditSpace PreviewSpace(EditorFrameContext& ctx)
{
    return {PreviewScreen(ctx), ctx.gameUi->Fonts(), &ctx.gameUi->Images()};
}

// New elements go into the selected panel or image; beside another selected one.
std::string ParentForNew(const Document& doc)
{
    if (doc.selection.empty())
        return {};
    const std::string& path = doc.selection.back();
    const UiElement* element = FindUiElement(doc.layout, path);
    return element && (element->type == UiElementType::Panel || element->type == UiElementType::Image) ? path : UiParentPath(path);
}

// at: middle of the new element on the canvas; without it the middle of the parent.
void AddElement(EditorFrameContext& ctx, Document& doc, UiElement element, std::optional<ImVec2> at)
{
    ui_window::BeginEdit(doc);
    const std::string path = AddUiElement(doc.layout, ParentForNew(doc), std::move(element));
    if (path.empty())
        return;
    ++doc.version;
    ui_window::Solve(ctx, doc);
    if (const int box = doc.Box(path); box >= 0)
    {
        const UiRect area = UiParentArea(doc.solved, static_cast<size_t>(box));
        UiRect rect = doc.solved.boxes[static_cast<size_t>(box)].rect;
        rect.x = std::round(at ? at->x - rect.width * 0.5f : area.x + (area.width - rect.width) * 0.5f);
        rect.y = std::round(at ? at->y - rect.height * 0.5f : area.y + (area.height - rect.height) * 0.5f);
        PlaceUiElement(*FindUiElement(doc.layout, path), area, rect, false, false);
        ++doc.version;
    }
    ui_window::Select(doc, {path});
}

void RemoveSelected(Document& doc)
{
    const auto paths = UiTopmostPaths(doc.layout, doc.selection);
    if (paths.empty())
        return;
    ui_window::BeginEdit(doc);
    for (const std::string& path : paths)
        (void)RemoveUiElement(doc.layout, path);
    ui_window::Select(doc, {});
}

void DuplicateSelected(Document& doc)
{
    const auto paths = UiTopmostPaths(doc.layout, doc.selection);
    if (paths.empty())
        return;
    ui_window::BeginEdit(doc);
    std::vector<std::string> copies;
    for (const std::string& path : paths)
        copies.push_back(DuplicateUiElement(doc.layout, path));
    ui_window::Select(doc, std::move(copies));
}

// The clipboard holds a layout in the file format, so elements can be pasted into
// another layout, another editor or a text file.
void CopySelected(const Document& doc)
{
    UiLayout part;
    for (const std::string& path : UiTopmostPaths(doc.layout, doc.selection))
        part.elements.push_back(*FindUiElement(doc.layout, path));
    if (!part.elements.empty())
        ImGui::SetClipboardText(WriteUiLayout(part).c_str());
}

void Paste(Document& doc)
{
    const char* text = ImGui::GetClipboardText();
    UiLayout part;
    std::string error;
    if (!text || !ParseUiLayout(text, part, error) || part.elements.empty())
        return;
    // Beside the selected element, where the copied one was.
    const std::string parent = doc.selection.empty() ? std::string{} : UiParentPath(doc.selection.back());
    ui_window::BeginEdit(doc);
    std::vector<std::string> added;
    for (UiElement& element : part.elements)
    {
        const std::string name = element.name;
        const std::string path = AddUiElement(doc.layout, parent, std::move(element));
        if (path.empty())
            continue;
        if (NameOfPath(path) != name)   // the original is there too
            NudgeUiElement(*FindUiElement(doc.layout, path), 20.f, 20.f);
        added.push_back(path);
    }
    ui_window::Select(doc, std::move(added));
}

void OrderSelected(Document& doc, UiOrder order)
{
    ui_window::BeginEdit(doc);
    for (const std::string& path : UiTopmostPaths(doc.layout, doc.selection))
        (void)OrderUiElement(doc.layout, path, order);
}

void StartRename(Document& doc, const std::string& path)
{
    WindowState& w = W();
    w.renaming = path;
    std::snprintf(w.renameBuffer.data(), w.renameBuffer.size(), "%s", NameOfPath(path).c_str());
    w.renameFocus = true;
    ui_window::Select(doc, {path});
}

void DrawAddItems(EditorFrameContext& ctx, Document& doc, std::optional<ImVec2> at)
{
    for (const UiElementType type : kTypes)
        if (ImGui::MenuItem((std::string(ui_window::TypeIcon(type)) + "  " + ui_window::TypeName(type)).c_str()))
            AddElement(ctx, doc, MakeUiElement(type), at);
}

void DrawElementMenu(EditorFrameContext& ctx, Document& doc, std::optional<ImVec2> at)
{
    if (ImGui::BeginMenu(TranslateLabel("ui_editor.add", "Add").c_str()))
    {
        DrawAddItems(ctx, doc, at);
        ImGui::EndMenu();
    }
    ImGui::Separator();
    const bool any = !doc.selection.empty();
    if (ImGui::MenuItem(TranslateLabel("ui_editor.copy", "Copy").c_str(), "Ctrl+C", false, any))
        CopySelected(doc);
    if (ImGui::MenuItem(TranslateLabel("ui_editor.paste", "Paste").c_str(), "Ctrl+V"))
        Paste(doc);
    if (ImGui::MenuItem(TranslateLabel("common.duplicate", "Duplicate").c_str(), "Ctrl+D", false, any))
        DuplicateSelected(doc);
    if (ImGui::MenuItem(TranslateLabel("common.rename", "Rename").c_str(), "F2", false, doc.selection.size() == 1u))
        StartRename(doc, std::string(doc.selection.back()));
    ImGui::Separator();
    if (ImGui::MenuItem(TranslateLabel("ui_editor.to_front", "Bring to Front").c_str(), nullptr, false, any))
        OrderSelected(doc, UiOrder::Front);
    if (ImGui::MenuItem(TranslateLabel("ui_editor.forward", "Bring Forward").c_str(), nullptr, false, any))
        OrderSelected(doc, UiOrder::Forward);
    if (ImGui::MenuItem(TranslateLabel("ui_editor.backward", "Send Backward").c_str(), nullptr, false, any))
        OrderSelected(doc, UiOrder::Backward);
    if (ImGui::MenuItem(TranslateLabel("ui_editor.to_back", "Send to Back").c_str(), nullptr, false, any))
        OrderSelected(doc, UiOrder::Back);
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
    if (ImGui::MenuItem(TranslateLabel("common.delete", "Delete").c_str(), "Del", false, any))
        RemoveSelected(doc);
    ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------
// Toolbar
// ---------------------------------------------------------------------------
bool IconButton(const char* id, const char* icon, const char* tooltip, bool selected = false, bool enabled = true)
{
    const float side = ImGui::GetFrameHeight();
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, selected ? theme::kToolbarButtonSelected : theme::kToolbarButton);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? theme::kToolbarButtonSelected : theme::kToolbarButtonHover);
    const bool clicked = ImGui::Button(id, ImVec2(side, side));
    ImGui::PopStyleColor(2);
    const ImVec2 min = ImGui::GetItemRectMin();
    DrawIcon(ImGui::GetWindowDrawList(), icon, ImVec2(min.x + side * 0.5f, min.y + side * 0.5f), side * 0.65f,
             ImGui::GetColorU32(selected ? theme::kToolbarIconSelected : theme::kToolbarIcon));
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate(tooltip));
    return clicked;
}

// Continues the row, or starts a new one when the next group does not fit.
void NextGroup(float width)
{
    ImGui::SameLine(0.f, 14.f);
    if (ImGui::GetContentRegionAvail().x < width)
        ImGui::NewLine();
}

void DrawToolbar(EditorFrameContext& ctx, Document& doc)
{
    WindowState& w = W();
    const float button = ImGui::GetFrameHeight() + 3.f;
    if (card::SaveButton(TranslateLabel("common.save", "Save##ui_editor")))
        SaveDoc(ctx, doc);
    ImGui::SameLine();
    if (doc.dirty)
        ImGui::TextColored(theme::kWarning, "%s", Translate("common.unsaved_changes"));
    else
        value_ui::TextDisabled("%s", Translate(GetEditorPreferences().autoSaveEditors ? "material.autosaved" : "material.saved"));

    NextGroup(button + 90.f);
    if (IconButton("##ui_snap", ICON_LC_MAGNET, "ui_editor.snap_tip", w.snap))
        w.snap = !w.snap;
    ImGui::SameLine(0.f, 3.f);
    ImGui::SetNextItemWidth(80.f);
    const std::string gridLabel = w.grid > 0 ? std::to_string(w.grid) : std::string(Translate("ui_editor.grid_off"));
    if (ImGui::BeginCombo("##ui_grid", gridLabel.c_str()))
    {
        for (const int grid : kGrids)
            if (ImGui::Selectable(std::to_string(grid).c_str(), w.grid == grid))
                w.grid = grid;
        if (ImGui::Selectable(Translate("ui_editor.grid_off"), w.grid == 0))
            w.grid = 0;
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("ui_editor.grid_tip"));

    // Align, distribute, same size
    struct AlignButton { const char* id; const char* icon; const char* tip; UiAlign align; };
    constexpr AlignButton kAlign[]{{"##ui_al", ICON_LC_ALIGN_LEFT_EDGES, "ui_editor.align_left", UiAlign::Left},
        {"##ui_ac", ICON_LC_ALIGN_CENTERS_X, "ui_editor.align_center", UiAlign::CenterX},
        {"##ui_ar", ICON_LC_ALIGN_RIGHT_EDGES, "ui_editor.align_right", UiAlign::Right},
        {"##ui_at", ICON_LC_ALIGN_TOP_EDGES, "ui_editor.align_top", UiAlign::Top},
        {"##ui_am", ICON_LC_ALIGN_CENTERS_Y, "ui_editor.align_middle", UiAlign::CenterY},
        {"##ui_ab", ICON_LC_ALIGN_BOTTOM_EDGES, "ui_editor.align_bottom", UiAlign::Bottom}};
    const UiEditSpace space = PreviewSpace(ctx);
    const size_t count = UiTopmostPaths(doc.layout, doc.selection).size();
    NextGroup(button * 6.f);
    for (size_t i = 0; i < std::size(kAlign); ++i)
    {
        if (i > 0u) ImGui::SameLine(0.f, 3.f);
        if (IconButton(kAlign[i].id, kAlign[i].icon, kAlign[i].tip, false, count >= 1u))
        {
            ui_window::BeginEdit(doc);
            (void)AlignUiElements(doc.layout, doc.selection, kAlign[i].align, space);
        }
    }
    NextGroup(button * 4.f);
    const auto directions = [&](const char* idX, const char* iconX, const char* tipX, const char* idY, const char* iconY,
                                const char* tipY, size_t needed, auto&& run) {
        if (IconButton(idX, iconX, tipX, false, count >= needed))
        {
            ui_window::BeginEdit(doc);
            (void)run(doc.layout, doc.selection, UiDirection::Horizontal, space);
        }
        ImGui::SameLine(0.f, 3.f);
        if (IconButton(idY, iconY, tipY, false, count >= needed))
        {
            ui_window::BeginEdit(doc);
            (void)run(doc.layout, doc.selection, UiDirection::Vertical, space);
        }
    };
    directions("##ui_dh", ICON_LC_DISTRIBUTE_X, "ui_editor.distribute_x", "##ui_dv", ICON_LC_DISTRIBUTE_Y,
               "ui_editor.distribute_y", 3u, DistributeUiElements);
    ImGui::SameLine(0.f, 3.f);
    directions("##ui_sw", ICON_LC_MOVE_HORIZONTAL, "ui_editor.same_width", "##ui_sh", ICON_LC_MOVE_VERTICAL,
               "ui_editor.same_height", 2u, MatchUiSizes);

    // Screen, zoom, other layout
    NextGroup(170.f);
    ImGui::SetNextItemWidth(170.f);
    if (ImGui::BeginCombo("##ui_preview", kPreviews[w.preview].label))
    {
        for (size_t i = 0; i < kPreviews.size(); ++i)
            if (ImGui::Selectable(kPreviews[i].label, i == w.preview) && i != w.preview)
            {
                w.preview = i;
                for (const auto& each : w.docs)
                    each->fit = true;
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("ui_editor.preview_tip"));
    NextGroup(button + 60.f);
    if (IconButton("##ui_fit", ICON_LC_EXPAND, "ui_editor.fit_tip"))
        doc.fit = true;
    ImGui::SameLine(0.f, 6.f);
    ImGui::AlignTextToFramePadding();
    value_ui::TextDisabled("%.0f %%", static_cast<double>(doc.zoom / doc.solved.canvas.scale * 100.f));

    NextGroup(button);
    if (IconButton("##ui_game", ICON_LC_IMAGE, "ui_editor.game_tip", w.game))
        w.game = !w.game;

    const bool others = std::any_of(w.docs.begin(), w.docs.end(), [&](const auto& d) { return d->open && d.get() != &doc; });
    if (others)
    {
        NextGroup(150.f);
        const Document* other = FindDoc(w.other);
        const bool shown = other && other->open && other != &doc;
        ImGui::SetNextItemWidth(150.f);
        if (ImGui::BeginCombo("##ui_other", shown ? PathToUtf8(other->file.stem()).c_str() : Translate("ui_editor.other_none")))
        {
            if (ImGui::Selectable(Translate("ui_editor.other_none"), !shown))
                w.other = 0u;
            for (const auto& each : w.docs)
                if (each->open && each.get() != &doc && ImGui::Selectable(each->path.c_str(), each->id == w.other))
                    w.other = each->id;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("ui_editor.other_tip"));
    }
}

// ---------------------------------------------------------------------------
// Element tree
// ---------------------------------------------------------------------------
struct TreeAction
{
    enum class Kind { None, Move, Show, Rename } kind = Kind::None;
    std::string target;      // element
    std::string parent;      // Move
    int index = -1;          // Move: position among the children of parent
};

void Toggle(Document& doc, const std::string& path)
{
    std::vector<std::string> selection = doc.selection;
    const auto it = std::find(selection.begin(), selection.end(), path);
    if (it != selection.end())
        selection.erase(it);
    else
        selection.push_back(path);
    ui_window::Select(doc, std::move(selection));
}

void DrawTreeItem(EditorFrameContext& ctx, Document& doc, const UiElement& element, const std::string& parent, int index,
                  bool shown, TreeAction& action)
{
    WindowState& w = W();
    const std::string path = parent.empty() ? element.name : parent + "/" + element.name;
    const bool selected = std::find(doc.selection.begin(), doc.selection.end(), path) != doc.selection.end();
    shown = shown && element.visible;
    ImGui::PushID(element.name.c_str());

    // What was just selected must be visible in the tree.
    if (w.reveal && std::any_of(doc.selection.begin(), doc.selection.end(), [&](const std::string& s) { return IsUiPathInside(s, path); }))
        ImGui::SetNextItemOpen(true);

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap;
    if (element.children.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
    if (selected) flags |= ImGuiTreeNodeFlags_Selected;
    const bool renaming = w.renaming == path;
    const std::string label = std::string(ui_window::TypeIcon(element.type)) + "  " +
                              (renaming ? "" : element.name) + "##node";
    ImGui::PushStyleColor(ImGuiCol_Text, shown ? theme::kText : theme::kTextDisabled);
    const bool open = ImGui::TreeNodeEx(label.c_str(), flags);
    ImGui::PopStyleColor();
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
    {
        if (ImGui::GetIO().KeyShift || ImGui::GetIO().KeyCtrl)
            Toggle(doc, path);
        else if (!selected)
            ui_window::Select(doc, {path});
    }
    // Several selected: pressing may start a drag of all, a plain click picks this one.
    if (selected && doc.selection.size() > 1u && ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
        !ImGui::GetDragDropPayload() && !ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyCtrl)
        ui_window::Select(doc, {path});
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
        StartRename(doc, path);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !selected)
        ui_window::Select(doc, {path});
    if (ImGui::BeginPopupContextItem("##ui_tree_menu"))
    {
        DrawElementMenu(ctx, doc, std::nullopt);
        ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropSource())
    {
        ImGui::SetDragDropPayload(kElementPayload, path.c_str(), path.size() + 1u);
        ImGui::TextUnformatted(element.name.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget())
    {
        // Upper and lower edge: before or after this one; middle: into it.
        const float part = (ImGui::GetIO().MousePos.y - min.y) / std::max(max.y - min.y, 1.f);
        const int zone = part < 0.28f ? -1 : part > 0.72f ? 1 : 0;
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kElementPayload,
                ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImU32 color = theme::U32(theme::kAccentHover);
            if (zone == 0)
                dl->AddRect(min, max, color);
            else
                dl->AddLine(ImVec2(min.x, zone < 0 ? min.y : max.y), ImVec2(max.x, zone < 0 ? min.y : max.y), color, 2.f);
            if (payload->IsDelivery())
                action = {TreeAction::Kind::Move, static_cast<const char*>(payload->Data), zone == 0 ? path : parent,
                          zone == 0 ? -1 : index + (zone > 0 ? 1 : 0)};
        }
        ImGui::EndDragDropTarget();
    }

    if (renaming)
    {
        ImGui::SameLine(0.f, 0.f);
        ImGui::SetCursorScreenPos(ImVec2(min.x + ImGui::GetTreeNodeToLabelSpacing() + ImGui::CalcTextSize(ICON_LC_TYPE "  ").x, min.y));
        ImGui::SetNextItemWidth(-ImGui::GetFrameHeight());
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.f, 0.f));
        if (w.renameFocus)
            ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText("##ui_rename", w.renameBuffer.data(), w.renameBuffer.size(),
                                            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleVar();
        if (enter || ImGui::IsItemDeactivatedAfterEdit())
            action = {TreeAction::Kind::Rename, path, {}, -1};
        else if (!w.renameFocus && ImGui::IsItemDeactivated())
            w.renaming.clear();
        w.renameFocus = false;
    }

    // Eye: shown or hidden in the game
    const float side = max.y - min.y;
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(max.x - side, min.y));
    if (ImGui::InvisibleButton("##eye", ImVec2(side, side)))
        action = {TreeAction::Kind::Show, path, {}, -1};
    const bool eyeHovered = ImGui::IsItemHovered();
    if (!element.visible || eyeHovered || selected)
        DrawIcon(ImGui::GetWindowDrawList(), element.visible ? ICON_LC_EYE : ICON_LC_EYE_OFF,
                 ImVec2(max.x - side * 0.5f, min.y + side * 0.5f), side * 0.75f,
                 ImGui::GetColorU32(eyeHovered ? theme::kText : theme::kTextSecondary));
    if (eyeHovered)
        ImGui::SetTooltip("%s", Translate("ui_editor.visible_tip"));

    if (open)
    {
        for (size_t i = 0; i < element.children.size(); ++i)
            DrawTreeItem(ctx, doc, element.children[i], path, static_cast<int>(i), shown, action);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void MoveInTree(EditorFrameContext& ctx, Document& doc, const TreeAction& action)
{
    // A selected element takes the other selected ones along.
    std::vector<std::string> paths{action.target};
    if (std::find(doc.selection.begin(), doc.selection.end(), action.target) != doc.selection.end())
        paths = UiTopmostPaths(doc.layout, doc.selection);
    ui_window::BeginEdit(doc);
    const UiEditSpace space = PreviewSpace(ctx);

    // Name of the sibling that comes after the gap; it stays valid while others leave.
    const std::vector<UiElement>* siblings = &doc.layout.elements;
    if (!action.parent.empty())
        siblings = &FindUiElement(doc.layout, action.parent)->children;
    std::string next;
    for (size_t i = static_cast<size_t>(std::max(action.index, 0)); action.index >= 0 && i < siblings->size() && next.empty(); ++i)
    {
        const std::string path = action.parent.empty() ? (*siblings)[i].name : action.parent + "/" + (*siblings)[i].name;
        if (std::find(paths.begin(), paths.end(), path) == paths.end())
            next = (*siblings)[i].name;
    }
    std::vector<std::string> moved;
    for (const std::string& path : paths)
    {
        int index = -1;
        if (!next.empty())
        {
            siblings = action.parent.empty() ? &doc.layout.elements : &FindUiElement(doc.layout, action.parent)->children;
            index = 0;   // counts without the moved element
            for (const UiElement& sibling : *siblings)
            {
                if (sibling.name == next)
                    break;
                if (UiParentPath(path) != action.parent || sibling.name != NameOfPath(path))
                    ++index;
            }
        }
        const std::string now = MoveUiElement(doc.layout, path, action.parent, index, &space);
        moved.push_back(now.empty() ? path : now);
    }
    ui_window::Select(doc, std::move(moved));
}

void DrawTree(EditorFrameContext& ctx, Document& doc)
{
    if (ImGui::Button((ICON_LC_PLUS "  " + TranslateLabel("ui_editor.add", "Add##ui_add")).c_str(), ImVec2(-FLT_MIN, 0.f)))
        ImGui::OpenPopup("##ui_add_menu");
    if (ImGui::BeginPopup("##ui_add_menu"))
    {
        DrawAddItems(ctx, doc, std::nullopt);
        ImGui::EndPopup();
    }
    ImGui::Separator();

    const float footer = ImGui::GetFrameHeightWithSpacing() * 2.f + ImGui::GetStyle().ItemSpacing.y + 2.f;
    if (ImGui::BeginChild("##ui_tree_items", ImVec2(0.f, -footer)))
    {
        TreeAction action;
        for (size_t i = 0; i < doc.layout.elements.size(); ++i)
            DrawTreeItem(ctx, doc, doc.layout.elements[i], {}, static_cast<int>(i), true, action);
        W().reveal = false;
        if (doc.layout.elements.empty())
        {
            ImGui::PushTextWrapPos(0.f);
            value_ui::TextDisabled("%s", Translate("ui_editor.empty_layout"));
            ImGui::PopTextWrapPos();
        }
        // The rest of the list: the top level, in front of everything.
        const ImVec2 rest = ImGui::GetContentRegionAvail();
        if (rest.y > 4.f && rest.x > 4.f)
        {
            if (ImGui::InvisibleButton("##ui_tree_rest", rest))
                ui_window::Select(doc, {});
            if (ImGui::BeginPopupContextItem("##ui_tree_rest_menu"))
            {
                DrawElementMenu(ctx, doc, std::nullopt);
                ImGui::EndPopup();
            }
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kElementPayload))
                    action = {TreeAction::Kind::Move, static_cast<const char*>(payload->Data), {}, -1};
                ImGui::EndDragDropTarget();
            }
        }
        switch (action.kind)
        {
        case TreeAction::Kind::Move:
            MoveInTree(ctx, doc, action);
            break;
        case TreeAction::Kind::Show:
            ui_window::BeginEdit(doc);
            if (UiElement* element = FindUiElement(doc.layout, action.target))
                element->visible = !element->visible;
            break;
        case TreeAction::Kind::Rename:
            ui_window::BeginEdit(doc);
            ui_window::Select(doc, {RenameUiElement(doc.layout, action.target, W().renameBuffer.data())});
            W().renaming.clear();
            break;
        case TreeAction::Kind::None:
            break;
        }
    }
    ImGui::EndChild();
    ImGui::Separator();
    bool limit = doc.layout.limitAspect;
    if (ImGui::Checkbox(TranslateLabel("ui_editor.limit_aspect", "Keep Aspect Ratio##ui_limit").c_str(), &limit))
    {
        ui_window::BeginEdit(doc);
        doc.layout.limitAspect = limit;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("ui_editor.limit_aspect_tip"));
    std::array<char, 128> cancel{};
    std::snprintf(cancel.data(), cancel.size(), "%s", doc.layout.cancelEvent.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##ui_cancel", Translate("ui_editor.cancel_event"), cancel.data(), cancel.size()))
    {
        ui_window::BeginEdit(doc);
        doc.layout.cancelEvent = cancel.data();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("ui_editor.cancel_event_tip"));
}

// ---------------------------------------------------------------------------
// Canvas
// ---------------------------------------------------------------------------
bool Contains(const UiRect& r, ImVec2 p) { return p.x >= r.x && p.x <= r.Right() && p.y >= r.y && p.y <= r.Bottom(); }

// Topmost element at a point, -1 for none.
int HitTest(const Document& doc, ImVec2 world)
{
    for (size_t i = doc.solved.boxes.size(); i-- > 0u;)
        if (Contains(doc.solved.boxes[i].rect, world))
            return static_cast<int>(i);
    return -1;
}

float Tidy(float value, float steps) { return std::round(value * steps) / steps; }

// No endless decimals in the file from dragging.
void TidyAxis(UiAxis& axis)
{
    axis.offset = Tidy(axis.offset, 100.f);
    axis.size = Tidy(axis.size, axis.mode == UiSizeMode::Percent ? 1000.f : 100.f);
    axis.marginStart = Tidy(axis.marginStart, 100.f);
    axis.marginEnd = Tidy(axis.marginEnd, 100.f);
}

void PlaceMoved(Document& doc, const MovedElement& moved, const UiRect& rect, bool resizeX, bool resizeY)
{
    UiElement* element = FindUiElement(doc.layout, moved.path);
    if (!element)
        return;
    PlaceUiElement(*element, moved.area, rect, resizeX, resizeY);
    TidyAxis(element->x);
    TidyAxis(element->y);
}

std::vector<MovedElement> CollectMoved(const Document& doc)
{
    std::vector<MovedElement> moved;
    for (const std::string& path : UiTopmostPaths(doc.layout, doc.selection))
        if (const int box = doc.Box(path); box >= 0)
            moved.push_back({path, doc.solved.boxes[static_cast<size_t>(box)].rect, UiParentArea(doc.solved, static_cast<size_t>(box))});
    return moved;
}

// Edges and centers of the screen, the parent and the siblings: a list of
// coordinates per axis to which moved edges snap.
void CollectSnapLines(const Document& doc, std::vector<float>& xs, std::vector<float>& ys)
{
    const WindowState& w = W();
    const auto add = [&](const UiRect& r) {
        xs.insert(xs.end(), {r.x, r.x + r.width * 0.5f, r.Right()});
        ys.insert(ys.end(), {r.y, r.y + r.height * 0.5f, r.Bottom()});
    };
    add(doc.solved.canvas.area);
    if (w.moved.empty())
        return;
    add(w.moved.front().area);
    const std::string parent = UiParentPath(w.moved.front().path);
    for (size_t i = 0; i < doc.solved.boxes.size(); ++i)
    {
        const std::string& path = doc.boxPaths[i];
        if (UiParentPath(path) == parent &&
            std::none_of(w.moved.begin(), w.moved.end(), [&](const MovedElement& m) { return m.path == path; }))
            add(doc.solved.boxes[i].rect);
    }
}

// Shift that brings one of the edges onto a line; false if none is near.
bool SnapToLines(const std::vector<float>& lines, std::initializer_list<float> edges, float reach, float& shift)
{
    float best = reach;
    bool found = false;
    for (const float edge : edges)
        for (const float line : lines)
            if (const float distance = std::abs(line - edge); distance < best)
            {
                best = distance;
                shift = line - edge;
                found = true;
            }
    return found;
}

float GridShift(float value)
{
    const float grid = static_cast<float>(W().grid);
    return grid > 0.f ? std::round(value / grid) * grid - value : 0.f;
}

void AddGuides(const std::vector<float>& lines, std::initializer_list<float> edges, std::vector<float>& guides)
{
    for (const float edge : edges)
        for (const float line : lines)
            if (std::abs(line - edge) < 0.02f && std::find(guides.begin(), guides.end(), line) == guides.end())
                guides.push_back(line);
}

void DragMove(Document& doc, const graph_canvas::View& view)
{
    WindowState& w = W();
    if (w.moved.empty())
        return;
    const ImVec2 mouse = view.ToWorld(ImGui::GetIO().MousePos);
    float dx = mouse.x - w.pressWorld.x, dy = mouse.y - w.pressWorld.y;
    float left = FLT_MAX, top = FLT_MAX, right = -FLT_MAX, bottom = -FLT_MAX;
    for (const MovedElement& m : w.moved)
    {
        left = std::min(left, m.rect.x);
        top = std::min(top, m.rect.y);
        right = std::max(right, m.rect.Right());
        bottom = std::max(bottom, m.rect.Bottom());
    }
    if (w.snap && !ImGui::GetIO().KeyAlt)
    {
        std::vector<float> xs, ys;
        CollectSnapLines(doc, xs, ys);
        const float reach = kSnapDistance / view.zoom;
        float shift = 0.f;
        dx += SnapToLines(xs, {left + dx, (left + right) * 0.5f + dx, right + dx}, reach, shift) ? shift : GridShift(left + dx);
        dy += SnapToLines(ys, {top + dy, (top + bottom) * 0.5f + dy, bottom + dy}, reach, shift) ? shift : GridShift(top + dy);
        AddGuides(xs, {left + dx, (left + right) * 0.5f + dx, right + dx}, w.guidesX);
        AddGuides(ys, {top + dy, (top + bottom) * 0.5f + dy, bottom + dy}, w.guidesY);
    }
    ui_window::BeginEdit(doc);
    for (const MovedElement& m : w.moved)
        PlaceMoved(doc, m, {m.rect.x + dx, m.rect.y + dy, m.rect.width, m.rect.height}, false, false);
}

// One edge of the rectangle follows the mouse, the opposite one stays.
void ResizeAxis(const UiAxis& axis, int side, float& start, float& length, float delta, const std::vector<float>& lines,
                float reach, bool snap, std::vector<float>& guides)
{
    if (side == 0)
        return;
    const float fixed = side < 0 ? start + length : start;
    float edge = (side < 0 ? start : start + length) + delta;
    if (snap)
    {
        float shift = 0.f;
        edge += SnapToLines(lines, {edge}, reach, shift) ? shift : GridShift(edge);
        AddGuides(lines, {edge}, guides);
    }
    length = std::max(side < 0 ? fixed - edge : edge - fixed, 1.f);
    if (axis.maxSize > 0.f) length = std::min(length, axis.maxSize);
    length = std::max(length, axis.minSize);
    start = side < 0 ? fixed - length : fixed;
}

void DragResize(Document& doc, const graph_canvas::View& view)
{
    WindowState& w = W();
    const UiElement* element = w.moved.empty() ? nullptr : FindUiElement(doc.layout, w.moved.front().path);
    if (!element)
        return;
    const ImVec2 mouse = view.ToWorld(ImGui::GetIO().MousePos);
    const bool snap = w.snap && !ImGui::GetIO().KeyAlt;
    std::vector<float> xs, ys;
    CollectSnapLines(doc, xs, ys);
    const MovedElement& m = w.moved.front();
    UiRect rect = m.rect;
    const float reach = kSnapDistance / view.zoom;
    ResizeAxis(element->x, w.handleX, rect.x, rect.width, mouse.x - w.pressWorld.x, xs, reach, snap, w.guidesX);
    ResizeAxis(element->y, w.handleY, rect.y, rect.height, mouse.y - w.pressWorld.y, ys, reach, snap, w.guidesY);
    // Shift at a corner keeps the proportions; the height follows the width.
    if (ImGui::GetIO().KeyShift && w.handleX != 0 && w.handleY != 0 && m.rect.width > 0.f)
    {
        rect.height = std::max(m.rect.height * rect.width / m.rect.width, 1.f);
        rect.y = w.handleY < 0 ? m.rect.Bottom() - rect.height : m.rect.y;
        w.guidesY.clear();
    }
    ui_window::BeginEdit(doc);
    PlaceMoved(doc, m, rect, w.handleX != 0, w.handleY != 0);
}

struct Handle { ImVec2 at; int x, y; };
std::array<Handle, 8> HandlesOf(const UiRect& rect, const graph_canvas::View& view)
{
    const ImVec2 a = view.ToScreen(ImVec2(rect.x, rect.y)), b = view.ToScreen(ImVec2(rect.Right(), rect.Bottom()));
    const float cx = (a.x + b.x) * 0.5f, cy = (a.y + b.y) * 0.5f;
    // Corners first, they win on small elements.
    return {{{{a.x, a.y}, -1, -1}, {{b.x, a.y}, 1, -1}, {{a.x, b.y}, -1, 1}, {{b.x, b.y}, 1, 1},
             {{cx, a.y}, 0, -1}, {{cx, b.y}, 0, 1}, {{a.x, cy}, -1, 0}, {{b.x, cy}, 1, 0}}};
}

void HandleMouse(Document& doc, const graph_canvas::View& view, bool hovered)
{
    WindowState& w = W();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 world = view.ToWorld(io.MousePos);
    w.guidesX.clear();
    w.guidesY.clear();

    const int single = doc.selection.size() == 1u ? doc.Box(doc.selection.back()) : -1;
    if (hovered && single >= 0 && w.gesture == Gesture::None)
        for (const Handle& h : HandlesOf(doc.solved.boxes[static_cast<size_t>(single)].rect, view))
            if (std::abs(io.MousePos.x - h.at.x) <= kHandle + 2.f && std::abs(io.MousePos.y - h.at.y) <= kHandle + 2.f)
            {
                ImGui::SetMouseCursor(h.x == 0 ? ImGuiMouseCursor_ResizeNS : h.y == 0 ? ImGuiMouseCursor_ResizeEW
                                      : h.x == h.y ? ImGuiMouseCursor_ResizeNWSE : ImGuiMouseCursor_ResizeNESW);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    w.gesture = Gesture::Resize;
                    w.handleX = h.x;
                    w.handleY = h.y;
                    w.moved = CollectMoved(doc);
                    w.pressWorld = world;
                }
                break;
            }

    if (hovered && w.gesture == Gesture::None && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        const int hit = HitTest(doc, world);
        const std::string path = hit >= 0 ? doc.boxPaths[static_cast<size_t>(hit)] : std::string{};
        w.pressWorld = world;
        w.pressScreen = io.MousePos;
        w.pressHit.clear();
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hit >= 0)
        {
            ui_window::Select(doc, {path});
            w.focusText = UiHasText(doc.solved.boxes[static_cast<size_t>(hit)].element->type);
        }
        else if (io.KeyShift || io.KeyCtrl)
        {
            if (hit >= 0)
                Toggle(doc, path);
            else
            {
                w.gesture = Gesture::Band;
                w.bandBase = doc.selection;
            }
        }
        else if (hit < 0)
        {
            ui_window::Select(doc, {});
            w.gesture = Gesture::Band;
            w.bandBase.clear();
        }
        else
        {
            // On a selected element or inside of it: drag the selection; a click
            // without a drag selects what is under the mouse.
            const bool inside = std::any_of(doc.selection.begin(), doc.selection.end(),
                                            [&](const std::string& s) { return s == path || IsUiPathInside(path, s); });
            if (inside)
                w.pressHit = path;
            else
                ui_window::Select(doc, {path});
            w.gesture = Gesture::Press;
        }
    }

    if (w.gesture == Gesture::Press &&
        std::hypot(io.MousePos.x - w.pressScreen.x, io.MousePos.y - w.pressScreen.y) > kDragThreshold)
    {
        w.gesture = Gesture::Move;
        w.moved = CollectMoved(doc);
    }
    if (w.gesture != Gesture::None && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        if (w.gesture == Gesture::Press && !w.pressHit.empty())
            ui_window::Select(doc, {w.pressHit});
        w.gesture = Gesture::None;
        w.moved.clear();
    }
    if (w.gesture == Gesture::Move)
        DragMove(doc, view);
    else if (w.gesture == Gesture::Resize)
        DragResize(doc, view);
    else if (w.gesture == Gesture::Band)
    {
        // Everything that lies inside completely, so a frame around it stays out.
        const ImVec2 a(std::min(world.x, w.pressWorld.x), std::min(world.y, w.pressWorld.y));
        const ImVec2 b(std::max(world.x, w.pressWorld.x), std::max(world.y, w.pressWorld.y));
        std::vector<std::string> selection = w.bandBase;
        for (size_t i = 0; i < doc.solved.boxes.size(); ++i)
        {
            const UiRect& r = doc.solved.boxes[i].rect;
            const std::string& path = doc.boxPaths[i];
            if (r.x >= a.x && r.y >= a.y && r.Right() <= b.x && r.Bottom() <= b.y &&
                std::none_of(selection.begin(), selection.end(), [&](const std::string& s) { return s == path || IsUiPathInside(path, s); }))
                selection.push_back(path);
        }
        if (selection != doc.selection)
            ui_window::Select(doc, std::move(selection));
    }
}

void DrawDashed(ImDrawList& dl, ImVec2 a, ImVec2 b, ImU32 color)
{
    const float length = std::hypot(b.x - a.x, b.y - a.y);
    for (float t = 0.f; t < length; t += 8.f)
    {
        const float e = std::min(t + 4.f, length);
        dl.AddLine(ImVec2(a.x + (b.x - a.x) * t / length, a.y + (b.y - a.y) * t / length),
                   ImVec2(a.x + (b.x - a.x) * e / length, a.y + (b.y - a.y) * e / length), color);
    }
}

// Dashed lines from the element to the edge of the parent it is anchored to.
void DrawAnchor(ImDrawList& dl, const UiElement& e, const UiRect& r, const UiRect& area, const graph_canvas::View& view)
{
    const ImU32 color = theme::U32(theme::Hex(0xE8A33A, 0.9f));
    const float cx = r.x + r.width * 0.5f, cy = r.y + r.height * 0.5f;
    const auto line = [&](float ax, float ay, float bx, float by) {
        if (std::hypot(ax - bx, ay - by) * view.zoom > 2.f)
            DrawDashed(dl, view.ToScreen(ImVec2(ax, ay)), view.ToScreen(ImVec2(bx, by)), color);
    };
    const bool stretchX = e.x.mode == UiSizeMode::Stretch, stretchY = e.y.mode == UiSizeMode::Stretch;
    if (stretchX || e.x.anchor == UiAnchor::Start) line(r.x, cy, area.x, cy);
    if (stretchX || e.x.anchor == UiAnchor::End) line(r.Right(), cy, area.Right(), cy);
    if (!stretchX && e.x.anchor == UiAnchor::Center) line(cx, cy, area.x + area.width * 0.5f, cy);
    if (stretchY || e.y.anchor == UiAnchor::Start) line(cx, r.y, cx, area.y);
    if (stretchY || e.y.anchor == UiAnchor::End) line(cx, r.Bottom(), cx, area.Bottom());
    if (!stretchY && e.y.anchor == UiAnchor::Center) line(cx, cy, cx, area.y + area.height * 0.5f);
}

void DrawOverlay(ImDrawList& dl, const Document& doc, const graph_canvas::View& view, bool hovered)
{
    const WindowState& w = W();
    const UiCanvas& canvas = doc.solved.canvas;
    const auto screenRect = [&](const UiRect& r, ImVec2& a, ImVec2& b) {
        a = view.ToScreen(ImVec2(r.x, r.y));
        b = view.ToScreen(ImVec2(r.Right(), r.Bottom()));
    };
    ImVec2 a, b;
    if (w.grid > 0)
    {
        screenRect({0.f, 0.f, canvas.width, canvas.height}, a, b);
        dl.PushClipRect(a, b, true);
        graph_canvas::DrawGrid(dl, view, static_cast<float>(w.grid), theme::U32(theme::Hex(0xFFFFFF, 0.012f)),
                               theme::U32(theme::Hex(0xFFFFFF, 0.035f)));
        dl.PopClipRect();
    }
    if (doc.layout.limitAspect)
    {
        screenRect(canvas.area, a, b);
        dl.AddRect(a, b, theme::U32(theme::Hex(0xE8A33A, 0.6f)));
    }

    // Without a picture an image shows nothing: its place.
    for (const UiBox& box : doc.solved.boxes)
        if (box.element->type == UiElementType::Image && box.element->image.path.empty())
        {
            screenRect(box.rect, a, b);
            const ImU32 color = theme::U32(theme::kTextDisabled);
            dl.AddRect(a, b, color);
            dl.AddLine(a, b, color);
            dl.AddLine(ImVec2(b.x, a.y), ImVec2(a.x, b.y), color);
        }

    const ImU32 accent = theme::U32(theme::kAccentHover);
    if (hovered && w.gesture == Gesture::None)
        if (const int hit = HitTest(doc, view.ToWorld(ImGui::GetIO().MousePos)); hit >= 0)
        {
            screenRect(doc.solved.boxes[static_cast<size_t>(hit)].rect, a, b);
            dl.AddRect(a, b, theme::U32(theme::Hex(0x24B5F0, 0.5f)));
        }
    for (size_t i = 0; i < doc.selection.size(); ++i)
    {
        const int box = doc.Box(doc.selection[i]);
        if (box < 0)
            continue;
        const UiBox& solved = doc.solved.boxes[static_cast<size_t>(box)];
        screenRect(solved.rect, a, b);
        const bool reference = i + 1u == doc.selection.size();
        dl.AddRect(a, b, accent, 0.f, 0, reference ? 2.f : 1.f);
        if (doc.selection.size() != 1u)
            continue;
        DrawAnchor(dl, *solved.element, solved.rect, UiParentArea(doc.solved, static_cast<size_t>(box)), view);
        for (const Handle& h : HandlesOf(solved.rect, view))
        {
            const ImVec2 min(h.at.x - kHandle, h.at.y - kHandle), max(h.at.x + kHandle, h.at.y + kHandle);
            dl.AddRectFilled(min, max, theme::U32(theme::kText));
            dl.AddRect(min, max, accent);
        }
        if (w.gesture == Gesture::Move || w.gesture == Gesture::Resize)
        {
            char text[96];
            std::snprintf(text, sizeof(text), "%.0f, %.0f   %.0f x %.0f", static_cast<double>(solved.rect.x),
                          static_cast<double>(solved.rect.y), static_cast<double>(solved.rect.width), static_cast<double>(solved.rect.height));
            const ImVec2 size = ImGui::CalcTextSize(text);
            const ImVec2 at(a.x, b.y + 10.f);
            dl.AddRectFilled(ImVec2(at.x - 4.f, at.y - 2.f), ImVec2(at.x + size.x + 4.f, at.y + size.y + 2.f), theme::U32(theme::kSelected), 3.f);
            dl.AddText(at, theme::U32(theme::kText), text);
        }
    }

    const ImU32 guide = theme::U32(theme::Hex(0xFF4FA3));
    const ImVec2 low = view.ToScreen(ImVec2(0.f, 0.f)), high = view.ToScreen(ImVec2(canvas.width, canvas.height));
    for (const float x : w.guidesX)
        dl.AddLine(ImVec2(view.ToScreen(ImVec2(x, 0.f)).x, low.y), ImVec2(view.ToScreen(ImVec2(x, 0.f)).x, high.y), guide);
    for (const float y : w.guidesY)
        dl.AddLine(ImVec2(low.x, view.ToScreen(ImVec2(0.f, y)).y), ImVec2(high.x, view.ToScreen(ImVec2(0.f, y)).y), guide);
    if (w.gesture == Gesture::Band)
    {
        const ImVec2 from = view.ToScreen(w.pressWorld), to = ImGui::GetIO().MousePos;
        const ImVec2 min(std::min(from.x, to.x), std::min(from.y, to.y)), max(std::max(from.x, to.x), std::max(from.y, to.y));
        dl.AddRectFilled(min, max, theme::U32(theme::Hex(0x24B5F0, 0.12f)));
        dl.AddRect(min, max, accent);
    }
}

void AcceptAssets(EditorFrameContext& ctx, Document& doc, const graph_canvas::View& view)
{
    if (!ImGui::BeginDragDropTarget())
        return;
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_FONT"))
    {
        // On a text: its font. Elsewhere: the selected texts.
        std::vector<std::string> targets = doc.selection;
        if (const int hit = HitTest(doc, view.ToWorld(ImGui::GetIO().MousePos));
            hit >= 0 && UiHasText(doc.solved.boxes[static_cast<size_t>(hit)].element->type))
            targets = {doc.boxPaths[static_cast<size_t>(hit)]};
        ui_window::BeginEdit(doc);
        for (const std::string& path : targets)
            if (UiElement* element = FindUiElement(doc.layout, path); element && UiHasText(element->type))
                element->text.font = static_cast<const char*>(payload->Data);
        ui_window::Select(doc, std::move(targets));
    }
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_TEXTURE"); payload && ctx.assetPipeline)
    {
        // On an image or a button: its picture. Elsewhere: a new image as large as the picture.
        const std::string picture = ctx.assetPipeline->ToAssetRelative(PathFromUtf8(static_cast<const char*>(payload->Data)).lexically_normal());
        const ImVec2 at = view.ToWorld(ImGui::GetIO().MousePos);
        const int hit = HitTest(doc, at);
        if (hit >= 0 && UiHasImage(doc.solved.boxes[static_cast<size_t>(hit)].element->type))
        {
            const std::string path = doc.boxPaths[static_cast<size_t>(hit)];
            ui_window::BeginEdit(doc);
            SetUiPicture(*FindUiElement(doc.layout, path), picture);
            ui_window::Select(doc, {path});
        }
        else
        {
            UiElement image = MakeUiElement(UiElementType::Image);
            image.name = PathToUtf8(PathFromUtf8(picture).stem());
            image.image.path = picture;
            image.x.mode = image.y.mode = UiSizeMode::Content;
            ui_window::Select(doc, {});
            AddElement(ctx, doc, std::move(image), at);
        }
    }
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_UI"))
        (void)OpenUiLayout(ctx, static_cast<const char*>(payload->Data));
    ImGui::EndDragDropTarget();
}

// Size of the render target: the pixels on screen, at most those of the previewed
// screen, so a zoomed in picture shows the real pixels.
void RequestTarget(EditorFrameContext& ctx, const Document& doc)
{
    WindowState& w = W();
    const UiScreen& screen = doc.solvedScreen;
    const float part = std::min(doc.zoom / doc.solved.canvas.scale, 1.f);
    const auto width = static_cast<uint32_t>(std::clamp(std::round(static_cast<float>(screen.width) * part), 16.f, 4096.f));
    const auto height = static_cast<uint32_t>(std::clamp(std::round(static_cast<float>(screen.height) * part), 16.f, 4096.f));
    if (width != w.wantedWidth || height != w.wantedHeight)
    {
        w.wantedWidth = width;
        w.wantedHeight = height;
        w.wantedSince = ImGui::GetTime();
    }
    if (ctx.uiWindowRequestWidth == 0u || ImGui::GetTime() - w.wantedSince > 0.15)
    {
        ctx.uiWindowRequestWidth = width;
        ctx.uiWindowRequestHeight = height;
    }
}

void DrawCanvas(EditorFrameContext& ctx, Document& doc)
{
    WindowState& w = W();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size = ImGui::GetContentRegionAvail();
    if (size.x < 20.f || size.y < 20.f)
        return;
    ImGui::InvisibleButton("##ui_canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle)))
        ImGui::SetWindowFocus();

    ui_window::Solve(ctx, doc);
    const UiCanvas canvas = doc.solved.canvas;
    if (doc.fit)
    {
        doc.fit = false;
        constexpr float kBorder = 24.f;
        doc.zoom = std::max(std::min((size.x - 2.f * kBorder) / canvas.width, (size.y - 2.f * kBorder) / canvas.height), 0.05f);
        doc.panX = (size.x / doc.zoom - canvas.width) * 0.5f;
        doc.panY = (size.y / doc.zoom - canvas.height) * 0.5f;
    }
    ImVec2 pan(doc.panX, doc.panY);
    const graph_canvas::View view = graph_canvas::Navigate(origin, size, pan, doc.zoom, hovered, 0.05f, 16.f);
    doc.panX = pan.x;
    doc.panY = pan.y;

    AcceptAssets(ctx, doc, view);
    HandleMouse(doc, view, hovered);
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && w.gesture == Gesture::None)
    {
        w.menuWorld = view.ToWorld(ImGui::GetIO().MousePos);
        if (const int hit = HitTest(doc, w.menuWorld); hit < 0)
            ui_window::Select(doc, {});
        else if (const std::string& path = doc.boxPaths[static_cast<size_t>(hit)];
                 std::find(doc.selection.begin(), doc.selection.end(), path) == doc.selection.end())
            ui_window::Select(doc, {path});
        ImGui::OpenPopup("##ui_canvas_menu");
    }
    if (ImGui::BeginPopup("##ui_canvas_menu"))
    {
        DrawElementMenu(ctx, doc, w.menuWorld);
        ImGui::EndPopup();
    }
    ui_window::Solve(ctx, doc);   // what the mouse changed is in this frame's picture

    ImDrawList& dl = *ImGui::GetWindowDrawList();
    dl.PushClipRect(origin, view.Max(), true);
    dl.AddRectFilled(origin, view.Max(), theme::U32(theme::kField));
    const ImVec2 a = view.ToScreen(ImVec2(0.f, 0.f)), b = view.ToScreen(ImVec2(canvas.width, canvas.height));
    if (ctx.uiWindowTexture)
        dl.AddImage(reinterpret_cast<ImTextureID>(ctx.uiWindowTexture), a, b);
    dl.AddRect(ImVec2(a.x - 1.f, a.y - 1.f), ImVec2(b.x + 1.f, b.y + 1.f), theme::U32(theme::kBorder));
    DrawOverlay(dl, doc, view, hovered);
    dl.PopClipRect();
    RequestTarget(ctx, doc);
    w.view = view;
    w.visibleFrame = ImGui::GetFrameCount();
    ctx.uiWindowWantsGame = w.game;
}

const char* ProblemKey(UiProblemKind kind)
{
    switch (kind)
    {
    case UiProblemKind::OutsideScreen:     return "ui_editor.problem_outside";
    case UiProblemKind::TextTooSmall:      return "ui_editor.problem_small";
    case UiProblemKind::TextCutOff:        return "ui_editor.problem_cut";
    case UiProblemKind::TextDoesNotFit:    return "ui_editor.problem_fit";
    case UiProblemKind::FontMissing:       return "ui_editor.problem_font";
    case UiProblemKind::CharactersMissing: return "ui_editor.problem_characters";
    case UiProblemKind::ImageMissing:      return "ui_editor.problem_image";
    case UiProblemKind::ButtonsOverlap:    return "ui_editor.problem_buttons";
    }
    return "ui_editor.problems";
}

void DrawStatus(EditorFrameContext& ctx, const Document& doc)
{
    const auto problems = FindUiProblems(doc.solved, ctx.gameUi->Fonts(), &ctx.gameUi->Images());
    if (!problems.empty())
    {
        std::string text = std::string(Translate("ui_editor.problems")) + " " + std::to_string(problems.size()) + "   " +
                           problems.front().element + ": " + Translate(ProblemKey(problems.front().kind)) + std::string(" ") + problems.front().detail;
        ImGui::TextColored(theme::kWarning, "%s", text.c_str());
        if (ImGui::IsItemHovered())
        {
            std::string all;
            for (const UiProblem& problem : problems)
                all += (all.empty() ? "" : "\n") + problem.element + ": " + Translate(ProblemKey(problem.kind)) + " " + problem.detail;
            ImGui::SetTooltip("%s", all.c_str());
        }
        return;
    }
    if (const int box = doc.selection.size() == 1u ? doc.Box(doc.selection.back()) : -1; box >= 0)
    {
        const UiRect& r = doc.solved.boxes[static_cast<size_t>(box)].rect;
        value_ui::TextDisabled("%s   X %.0f   Y %.0f   %.0f x %.0f", doc.selection.back().c_str(), static_cast<double>(r.x),
                               static_cast<double>(r.y), static_cast<double>(r.width), static_cast<double>(r.height));
        return;
    }
    value_ui::TextDisabled("%s", Translate("ui_editor.help"));
}

// While the window has the focus and nobody types.
void HandleKeys(Document& doc, bool canvasFocused)
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || W().gesture != Gesture::None)
        return;
    const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    if (pressed(ImGuiKey_Delete))
        RemoveSelected(doc);
    if (pressed(ImGuiKey_F2) && doc.selection.size() == 1u)
        StartRename(doc, std::string(doc.selection.back()));
    if (io.KeyCtrl)
    {
        if (pressed(ImGuiKey_C) || pressed(ImGuiKey_X))
            CopySelected(doc);
        if (pressed(ImGuiKey_X))
            RemoveSelected(doc);
        if (pressed(ImGuiKey_V))
            Paste(doc);
        if (pressed(ImGuiKey_D))
            DuplicateSelected(doc);
        if (pressed(ImGuiKey_A))
        {
            std::vector<std::string> all;
            for (const UiElement& element : doc.layout.elements)
                all.push_back(element.name);
            ui_window::Select(doc, std::move(all));
        }
    }
    else if (pressed(ImGuiKey_F))
        doc.fit = true;
    if (!canvasFocused || doc.selection.empty())
        return;
    const float step = io.KeyShift ? 10.f : 1.f;
    const auto key = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true) ? 1.f : 0.f; };
    const float dx = (key(ImGuiKey_RightArrow) - key(ImGuiKey_LeftArrow)) * step;
    const float dy = (key(ImGuiKey_DownArrow) - key(ImGuiKey_UpArrow)) * step;
    if (dx == 0.f && dy == 0.f)
        return;
    ui_window::BeginEdit(doc);
    for (const std::string& path : UiTopmostPaths(doc.layout, doc.selection))
        NudgeUiElement(*FindUiElement(doc.layout, path), dx, dy);
}

void DrawDocument(EditorFrameContext& ctx, Document& doc)
{
    ui_window::Solve(ctx, doc);
    DrawToolbar(ctx, doc);
    ImGui::Separator();
    const float status = ImGui::GetTextLineHeightWithSpacing() + 4.f;
    const float treeWidth = std::min(230.f, ImGui::GetContentRegionAvail().x * 0.35f);
    if (ImGui::BeginChild("##ui_tree", ImVec2(treeWidth, -status), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        DrawTree(ctx, doc);
    ImGui::EndChild();
    ImGui::SameLine();
    bool canvasFocused = false;
    if (ImGui::BeginChild("##ui_canvas_area", ImVec2(0.f, -status), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavInputs))
    {
        DrawCanvas(ctx, doc);
        canvasFocused = ImGui::IsWindowFocused();
    }
    ImGui::EndChild();
    DrawStatus(ctx, doc);
    HandleKeys(doc, canvasFocused);
}

void DrawUnsavedQuestion(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (w.openQuestion)
    {
        w.openQuestion = false;
        ImGui::OpenPopup("##ui_unsaved");
    }
    if (!ImGui::BeginPopupModal("##ui_unsaved", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        return;
    std::vector<Document*> docs;
    for (const auto& doc : w.docs)
        if (doc->open && doc->dirty && (w.askWindow || doc->id == w.askDoc))
            docs.push_back(doc.get());
    ImGui::TextUnformatted(Translate("ui_editor.unsaved"));
    for (const Document* doc : docs)
        ImGui::BulletText("%s", doc->path.c_str());
    const auto close = [&] {
        ImGui::CloseCurrentPopup();
        if (w.askWindow)
            ctx.state.uiWindowOpen = false;
        else if (Document* doc = FindDoc(w.askDoc))
            doc->open = false;
    };
    if (ImGui::Button(TranslateLabel("common.save", "Save##ui_unsaved_save").c_str()) &&
        std::all_of(docs.begin(), docs.end(), [&](Document* doc) { return SaveDoc(ctx, *doc); }))
        close();
    ImGui::SameLine();
    if (ImGui::Button(TranslateLabel("animation.discard", "Discard").c_str()))
    {
        for (Document* doc : docs)
            (void)ReadDoc(ctx, *doc);   // back to the file on disk
        close();
    }
    ImGui::SameLine();
    if (ImGui::Button(TranslateLabel("common.cancel", "Cancel").c_str()))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void DrawTabs(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (!ImGui::BeginTabBar("##ui_docs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll))
        return;
    Document* shown = nullptr;
    const uint64_t front = w.bringToFront;
    w.bringToFront = 0u;
    for (const auto& doc : w.docs)
    {
        if (!doc->open)
            continue;
        bool keep = true;
        ImGuiTabItemFlags flags = doc->dirty ? ImGuiTabItemFlags_UnsavedDocument : 0;
        if (doc->id == front)
            flags |= ImGuiTabItemFlags_SetSelected;
        const std::string label = PathToUtf8(doc->file.stem()) + "###ui_doc_" + std::to_string(doc->id);
        if (ImGui::BeginTabItem(label.c_str(), &keep, flags))
        {
            shown = doc.get();
            ImGui::EndTabItem();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", doc->path.c_str());
        if (keep)
            continue;
        FinishEdit(ctx, *doc);
        if (doc->dirty && GetEditorPreferences().autoSaveEditors)
            SaveDoc(ctx, *doc);
        if (doc->dirty)
        {
            w.askDoc = doc->id;
            w.askWindow = false;
            w.openQuestion = true;
        }
        else
            doc->open = false;
    }
    ImGui::EndTabBar();
    if (!shown || !shown->open)
        return;
    if (w.active != shown->id)
    {
        w.active = shown->id;
        w.gesture = Gesture::None;
        w.moved.clear();
        w.renaming.clear();
    }
    ImGui::PushID(static_cast<int>(shown->id));
    DrawDocument(ctx, *shown);
    ImGui::PopID();
}

} // namespace

// ---------------------------------------------------------------------------
// Shared with the inspector card
// ---------------------------------------------------------------------------
namespace ui_window {

int Document::Box(const std::string& elementPath) const
{
    const auto it = std::find(boxPaths.begin(), boxPaths.end(), elementPath);
    return it == boxPaths.end() ? -1 : static_cast<int>(it - boxPaths.begin());
}

void Solve(EditorFrameContext& ctx, Document& doc)
{
    const UiScreen screen = PreviewScreen(ctx);
    if (doc.solvedVersion == doc.version && doc.solvedScreen == screen && doc.solvedAssets == ctx.gameUi->AssetGeneration())
        return;
    doc.solved = SolveUiLayout(doc.layout, screen, ctx.gameUi->Fonts(), &ctx.gameUi->Images());
    doc.boxPaths = UiBoxPaths(doc.solved);
    doc.solvedVersion = doc.version;
    doc.solvedScreen = screen;
    doc.solvedAssets = ctx.gameUi->AssetGeneration();
}

Document* VisibleDocument()
{
    const WindowState& w = W();
    Document* doc = w.visibleFrame >= ImGui::GetFrameCount() - 1 ? FindDoc(w.active) : nullptr;
    return doc && doc->open ? doc : nullptr;
}

void BeginEdit(Document& doc)
{
    if (!doc.editing)
    {
        doc.before = doc.layout;
        doc.dirtyBefore = doc.dirty;
        doc.editing = true;
    }
    doc.dirty = true;
    doc.saveFailed = false;
    ++doc.version;
}

void Select(Document& doc, std::vector<std::string> elements)
{
    doc.selection = std::move(elements);
    KeepExistingSelection(doc);
    W().reveal = true;
}

bool& FocusTextField() { return W().focusText; }

const char* TypeName(UiElementType type)
{
    switch (type)
    {
    case UiElementType::Panel:  break;
    case UiElementType::Text:   return Translate("ui_editor.text");
    case UiElementType::Image:  return Translate("ui_editor.image");
    case UiElementType::Bar:    return Translate("ui_editor.bar");
    case UiElementType::Button: return Translate("ui_editor.button");
    case UiElementType::TextField: return Translate("ui_editor.text_field");
    }
    return Translate("ui_editor.panel");
}

const char* TypeIcon(UiElementType type)
{
    switch (type)
    {
    case UiElementType::Panel:  break;
    case UiElementType::Text:   return ICON_LC_TYPE;
    case UiElementType::Image:  return ICON_LC_IMAGE;
    case UiElementType::Bar:    return ICON_LC_ACTIVITY;
    case UiElementType::Button: return ICON_LC_MOUSE_POINTER_2;
    case UiElementType::TextField: return ICON_LC_TEXT_CURSOR_INPUT;
    }
    return ICON_LC_SQUARE;
}

std::vector<std::string> ListAssets(EditorFrameContext& ctx, std::initializer_list<std::string_view> extensions)
{
    std::vector<std::string> files;
    if (!ctx.assetPipeline)
        return files;
    const std::filesystem::path root = ctx.assetPipeline->GetAssetRoot();
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec))
    {
        std::string extension = PathToUtf8(it->path().extension());
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (std::find(extensions.begin(), extensions.end(), extension) != extensions.end())
            files.push_back(PathToGenericUtf8(it->path().lexically_relative(root)));
    }
    std::sort(files.begin(), files.end());
    return files;
}

} // namespace ui_window

// ---------------------------------------------------------------------------
// Public functions
// ---------------------------------------------------------------------------
std::string CreateUiLayoutAsset(EditorFrameContext& ctx, const std::filesystem::path& directory)
{
    if (!ctx.assetPipeline)
        return {};
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const std::filesystem::path file = MakeUniqueFilesystemPath(directory, "NewLayout", ".kui");
    if (!WriteTextFileAtomically(file, WriteUiLayout({})))
    {
        ctx.lastFileMessage = Translate("status.save_failed");
        return {};
    }
    return PathToGenericUtf8(file.lexically_relative(ctx.assetPipeline->GetAssetRoot()));
}

bool OpenUiLayout(EditorFrameContext& ctx, const std::string& assetPath)
{
    if (!ctx.assetPipeline || !ctx.gameUi || assetPath.empty())
        return false;
    WindowState& w = W();
    const std::string path = PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal());
    const std::filesystem::path file = ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(path);
    Document* doc = FindDoc(path);
    if (doc && doc->file != file)   // of a project that was open before
    {
        if (doc->dirty)
            SaveDoc(ctx, *doc);
        std::erase_if(w.docs, [&](const auto& each) { return each.get() == doc; });
        doc = nullptr;
    }
    if (!doc || !doc->open)
    {
        std::unique_ptr<Document> fresh;
        if (!doc)
        {
            fresh = std::make_unique<Document>();
            fresh->id = w.nextId++;
            fresh->path = path;
            fresh->file = file;
            doc = fresh.get();
        }
        if (!doc->dirty && !ReadDoc(ctx, *doc))
            return false;
        if (fresh)
            w.docs.push_back(std::move(fresh));
        doc->open = true;
        doc->fit = true;
    }
    w.bringToFront = doc->id;
    ctx.state.uiWindowOpen = true;
    if (ImGui::GetCurrentContext())
        ImGui::SetWindowFocus(TranslateLabel("ui_editor.title", "UI##editor_ui").c_str());
    return true;
}

bool SaveOpenUiLayoutsIfChanged(EditorFrameContext& ctx)
{
    bool saved = false;
    for (const auto& doc : W().docs)
    {
        FinishEdit(ctx, *doc);
        if (doc->dirty)
            saved |= SaveDoc(ctx, *doc);
    }
    return saved;
}

void RelocateOpenUiLayouts(const AssetPathRelocation& relocation)
{
    const std::function<bool(std::vector<UiElement>&)> follow = [&](std::vector<UiElement>& elements) {
        bool changed = false;
        for (UiElement& element : elements)
        {
            for (std::string* path : {&element.text.font, &element.image.path})
                if (auto moved = RelocateAssetReference(*path, relocation))
                {
                    *path = *moved;
                    changed = true;
                }
            changed |= follow(element.children);
        }
        return changed;
    };
    for (const auto& doc : W().docs)
    {
        if (follow(doc->layout.elements))
            ++doc->version;   // the file was changed as well
        if (auto path = RelocateAssetReference(doc->path, relocation))
        {
            std::filesystem::path root = doc->file;
            for (const auto& part : PathFromUtf8(doc->path))
            {
                (void)part;
                root = root.parent_path();
            }
            doc->path = *path;
            doc->file = root / PathFromUtf8(*path);
        }
    }
}

const UiFrame* UiWindowFrame(EditorFrameContext& ctx, uint32_t width, uint32_t height)
{
    WindowState& w = W();
    const Document* doc = ui_window::VisibleDocument();
    if (!doc || !ctx.gameUi || width == 0u || height == 0u)
        return nullptr;
    const Document* other = FindDoc(w.other);
    if (other == doc || (other && !other->open))
        other = nullptr;
    const UiScreen screen = PreviewScreen(ctx);
    const std::array<uint64_t, 7> key{doc->id, doc->version, (static_cast<uint64_t>(width) << 32u) | height,
                                      w.preview, ctx.gameUi->AssetGeneration(), other ? (other->id << 32u) + other->version : 0u,
                                      ctx.uiWindowGameTexture.value};
    if (key == w.frameKey)
        return &w.frame;
    w.frameKey = key;
    w.frame.layouts.clear();
    // Own copies, as the layouts may change before the picture is drawn. In the size
    // of the target only the scale is another one: lines break where they break on
    // the previewed screen.
    const auto add = [&](const Document& source, WindowState::Picture& picture, float opacity) {
        picture.layout = source.layout;
        picture.solved = SolveUiLayout(picture.layout, screen, ctx.gameUi->Fonts(), &ctx.gameUi->Images());
        picture.solved.canvas.scale = static_cast<float>(width) / std::max(picture.solved.canvas.width, 1.f);
        for (UiBox& box : picture.solved.boxes)
            box.opacity *= opacity;
        w.frame.layouts.push_back(&picture.solved);
    };
    if (other)
        add(*other, w.pictureOther, 0.35f);
    add(*doc, w.picture, 1.f);
    w.frame.width = width;
    w.frame.height = height;
    w.frame.present = true;
    w.frame.backdrop = ctx.uiWindowGameTexture;
    w.frame.backdropAspect = ctx.uiWindowGameAspect;
    ++w.frame.revision;
    return &w.frame;
}

const UiLayout* OpenUiLayoutCopy(const std::string& assetPath)
{
    const Document* doc = FindOpenDoc(assetPath);
    return doc ? &doc->layout : nullptr;
}

bool UiLayoutDirty(const std::string& assetPath)
{
    const Document* doc = FindOpenDoc(assetPath);
    return doc && doc->dirty;
}

bool EditOpenUiLayout(EditorFrameContext& ctx, const std::string& assetPath, const std::function<bool(UiLayout&)>& edit)
{
    Document* doc = FindOpenDoc(assetPath);
    if (!doc)
        return false;
    FinishEdit(ctx, *doc);
    UiLayout work = doc->layout;
    if (!edit(work))
        return false;
    ui_window::BeginEdit(*doc);
    doc->layout = std::move(work);
    KeepExistingSelection(*doc);
    FinishEdit(ctx, *doc);
    return true;
}

void SelectUiElements(const std::string& assetPath, std::vector<std::string> elements)
{
    if (Document* doc = FindOpenDoc(assetPath))
        ui_window::Select(*doc, std::move(elements));
}

std::vector<std::string> SelectedUiElements(const std::string& assetPath)
{
    const Document* doc = FindOpenDoc(assetPath);
    return doc ? doc->selection : std::vector<std::string>{};
}

bool UiCanvasToScreen(float x, float y, float& screenX, float& screenY)
{
    if (!ui_window::VisibleDocument())
        return false;
    const ImVec2 at = W().view.ToScreen(ImVec2(x, y));
    screenX = at.x;
    screenY = at.y;
    return true;
}

void DrawUiWindow(EditorFrameContext& ctx)
{
    WindowState& w = W();
    ctx.uiWindowWantsGame = false;
    FinishRestingEdits(ctx);
    CheckFiles(ctx);
    if (!ctx.state.uiWindowOpen)
    {
        const bool unsaved = std::any_of(w.docs.begin(), w.docs.end(), [](const auto& doc) { return doc->open && doc->dirty; });
        if (unsaved && !GetEditorPreferences().autoSaveEditors && w.visibleFrame == ImGui::GetFrameCount() - 1)
        {
            ctx.state.uiWindowOpen = true;   // closing waits for the answer
            w.askWindow = true;
            w.openQuestion = true;
        }
        else
        {
            ctx.uiWindowRequestWidth = ctx.uiWindowRequestHeight = 0u;
            return;
        }
    }

    // First use: a tab beside the viewport, where the canvas has room.
    if (const auto* viewport = ImGui::FindWindowSettingsByID(ImHashStr("Viewport##editor"));
        viewport && viewport->DockId && ImGui::DockBuilderGetNode(viewport->DockId))
        ImGui::SetNextWindowDockID(viewport->DockId, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(1100.f, 680.f), ImGuiCond_FirstUseEver);
    auto& placement = ctx.state.uiWindowPlacement;
    const auto flags = detail::PrepareEditorWindowPlacement(placement);
    if (ImGui::Begin(TranslateLabel("ui_editor.title", "UI##editor_ui").c_str(), &ctx.state.uiWindowOpen, flags))
    {
        detail::DrawEditorWindowSizeButton(placement);
        if (ctx.gameUi && std::any_of(w.docs.begin(), w.docs.end(), [](const auto& doc) { return doc->open; }))
            DrawTabs(ctx);
        else
        {
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextUnformatted(Translate("ui_editor.empty_hint"));
            ImGui::PopTextWrapPos();
            if (ctx.gameUi && ctx.assetPipeline && ImGui::Button(TranslateLabel("ui_editor.new_layout", "New UI Layout").c_str()))
                if (const std::string path = CreateUiLayoutAsset(ctx, ctx.assetPipeline->GetAssetRoot() / "UI"); !path.empty())
                    (void)OpenUiLayout(ctx, path);
        }
        DrawUnsavedQuestion(ctx);
    }
    ImGui::End();
}

} // namespace engine::renderer::addons::editor

#else

namespace engine::renderer::addons::editor {
void DrawUiWindow(EditorFrameContext&) {}
bool OpenUiLayout(EditorFrameContext&, const std::string&) { return false; }
std::string CreateUiLayoutAsset(EditorFrameContext&, const std::filesystem::path&) { return {}; }
bool DrawUiElementCard(EditorFrameContext&) { return false; }
bool SaveOpenUiLayoutsIfChanged(EditorFrameContext&) { return false; }
void RelocateOpenUiLayouts(const AssetPathRelocation&) {}
const engine::addons::ui::UiFrame* UiWindowFrame(EditorFrameContext&, uint32_t, uint32_t) { return nullptr; }
const engine::addons::ui::UiLayout* OpenUiLayoutCopy(const std::string&) { return nullptr; }
bool UiLayoutDirty(const std::string&) { return false; }
bool EditOpenUiLayout(EditorFrameContext&, const std::string&, const std::function<bool(engine::addons::ui::UiLayout&)>&) { return false; }
void SelectUiElements(const std::string&, std::vector<std::string>) {}
std::vector<std::string> SelectedUiElements(const std::string&) { return {}; }
bool UiCanvasToScreen(float, float, float&, float&) { return false; }
} // namespace engine::renderer::addons::editor

#endif
