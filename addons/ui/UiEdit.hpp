#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiEdit.hpp
// Changes to a UI layout, shared by the UI editor window and the MCP tool ui_edit:
// add, rename, move, reorder, place, align, distribute. An element is addressed by
// its path ("Health/HealthBar"), so names are unique among siblings and contain
// no '/'. No GPU code.
// =============================================================================
#include "addons/ui/UiLayout.hpp"

#include <string>
#include <vector>

namespace engine::addons::ui {

enum class UiAlign : uint8_t { Left, CenterX, Right, Top, CenterY, Bottom };
enum class UiOrder : uint8_t { Front, Forward, Backward, Back };
enum class UiDirection : uint8_t { Horizontal, Vertical };

// What is needed to know where elements are.
struct UiEditSpace
{
    UiScreen screen;
    text::FontLibrary& fonts;
    UiImageLibrary* images = nullptr;
};

// --- Addressing --------------------------------------------------------------
// Gives every element a name that is unique among its siblings. True if one changed.
bool MakeUiNamesUnique(UiLayout& layout);
[[nodiscard]] UiElement* FindUiElement(UiLayout& layout, const std::string& path);
[[nodiscard]] const UiElement* FindUiElement(const UiLayout& layout, const std::string& path);
// The path for a path or for a name that exists only once; empty if there is none.
[[nodiscard]] std::string ResolveUiPath(const UiLayout& layout, const std::string& nameOrPath);
[[nodiscard]] std::string UiParentPath(const std::string& path);   // empty = top level
[[nodiscard]] bool IsUiPathInside(const std::string& path, const std::string& ancestor);
// Paths of the solved boxes, in their order.
[[nodiscard]] std::vector<std::string> UiBoxPaths(const UiSolved& solved);
// The paths that still exist and have no ancestor among them.
[[nodiscard]] std::vector<std::string> UiTopmostPaths(const UiLayout& layout, const std::vector<std::string>& paths);

// --- Structure: results are the new paths, empty = not possible ----------------
// A new element with values that show up, e.g. a dark panel or a text in its own size.
[[nodiscard]] UiElement MakeUiElement(UiElementType type);
// Chooses the picture of an image or a button. A button's first picture replaces the
// dark colors of MakeUiElement by light ones, as a picture is multiplied with them.
void SetUiPicture(UiElement& element, const std::string& path);
[[nodiscard]] const char* DefaultUiName(UiElementType type);
// index < 0: on top of its siblings.
std::string AddUiElement(UiLayout& layout, const std::string& parentPath, UiElement element, int index = -1);
bool RemoveUiElement(UiLayout& layout, const std::string& path);
std::string RenameUiElement(UiLayout& layout, const std::string& path, const std::string& name);
std::string DuplicateUiElement(UiLayout& layout, const std::string& path, float offset = 20.f);
// index counts the siblings without the moved element. With space the element stays
// where it is on the screen.
std::string MoveUiElement(UiLayout& layout, const std::string& path, const std::string& parentPath, int index,
                          const UiEditSpace* space);
bool OrderUiElement(UiLayout& layout, const std::string& path, UiOrder order);

// --- Geometry ------------------------------------------------------------------
// The area in which an element is placed.
[[nodiscard]] UiRect UiParentArea(const UiSolved& solved, size_t box);
// Writes a wanted place into offset or margins; the anchor stays. resize also writes
// the size: percent stays percent, a size by content becomes a fixed one.
void PlaceUiAxis(UiAxis& axis, float parentStart, float parentLength, float start, float length, bool resize);
void PlaceUiElement(UiElement& element, const UiRect& parentArea, const UiRect& rect, bool resizeX, bool resizeY);
// Moves by a distance to the right and down.
void NudgeUiElement(UiElement& element, float dx, float dy);
// Another anchor, same place.
void SetUiAnchor(UiAxis& axis, UiAnchor anchor, float parentStart, float parentLength, float start, float length);
// Fixed and percent start with the current size, stretch fills the parent.
void SetUiSizeMode(UiAxis& axis, UiSizeMode mode, float parentLength, float length);

// One element: to its parent, and it is anchored there. Several: to the last one,
// anchors stay. Hidden elements are left out. True if something could be aligned.
bool AlignUiElements(UiLayout& layout, const std::vector<std::string>& paths, UiAlign align, const UiEditSpace& space);
// Equal gaps between at least three elements; the outer two stay.
bool DistributeUiElements(UiLayout& layout, const std::vector<std::string>& paths, UiDirection direction,
                          const UiEditSpace& space);
// The width or height of the last one for all.
bool MatchUiSizes(UiLayout& layout, const std::vector<std::string>& paths, UiDirection direction, const UiEditSpace& space);

// --- Operations in JSON (MCP) ----------------------------------------------------
// All or nothing: with an error the layout stays as it was. created gets the paths
// of added and duplicated elements. The format is described in doc/MCP.md (ui_edit).
bool ApplyUiOperations(UiLayout& layout, const serialization::JsonValue& operations, const UiEditSpace& space,
                       std::vector<std::string>& created, std::string& error);

} // namespace engine::addons::ui
