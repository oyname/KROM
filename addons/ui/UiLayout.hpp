#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiLayout.hpp
// A UI layout (*.kui): a tree of elements in units of the project's reference
// size (default 1920 x 1080), and the solver that turns it into rectangles for a
// screen. Units are not pixels: one factor scales everything, so a layout looks
// the same at every resolution. With another aspect ratio the canvas gets wider
// or higher, and the anchors say where an element goes. No GPU code.
// =============================================================================
#include "core/Math.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace engine::addons::text { class FontFace; class FontLibrary; }

namespace engine::serialization { struct JsonValue; }

namespace engine::addons::ui {

class UiImageLibrary;

enum class UiElementType : uint8_t { Panel, Text, Image, Bar, Button, TextField };
enum class UiAnchor : uint8_t { Start, Center, End };          // left/top, middle, right/bottom
// Content: as large as the text, the picture (a pixel is a unit) or the children plus padding.
enum class UiSizeMode : uint8_t { Fixed, Percent, Stretch, Content };
enum class UiFillMode : uint8_t { Solid, Horizontal, Vertical, Corners };
enum class UiTextFit : uint8_t { Overflow, Ellipsis, Shrink };
enum class UiBarDirection : uint8_t { Right, Left, Up, Down };   // where a bar grows
enum class UiButtonState : uint8_t { Normal, Hover, Pressed, Disabled };

struct UiEdges
{
    float left = 0.f, top = 0.f, right = 0.f, bottom = 0.f;
    bool operator==(const UiEdges&) const = default;
};

// Colors are sRGB with alpha, as in a color picker. Solid uses the first,
// Horizontal (left, right) and Vertical (top, bottom) the first two, Corners all
// four: top left, top right, bottom left, bottom right.
struct UiFill
{
    UiFillMode mode = UiFillMode::Solid;
    std::array<math::Vec4, 4> colors{math::Vec4{1.f, 1.f, 1.f, 1.f}, math::Vec4{1.f, 1.f, 1.f, 1.f},
                                     math::Vec4{1.f, 1.f, 1.f, 1.f}, math::Vec4{1.f, 1.f, 1.f, 1.f}};
    // The colors at the four corners, whatever the mode.
    [[nodiscard]] std::array<math::Vec4, 4> Corners() const noexcept;
};

// One axis of an element's place in its parent.
struct UiAxis
{
    UiAnchor   anchor = UiAnchor::Start;
    float      offset = 0.f;      // from the anchored edge inwards; Center: to the right / down
    UiSizeMode mode = UiSizeMode::Fixed;
    float      size = 100.f;      // units, or percent of the parent
    float      minSize = 0.f;     // 0 = no limit
    float      maxSize = 0.f;
    float      marginStart = 0.f; // Stretch: distance to both edges
    float      marginEnd = 0.f;
};

struct UiTextStyle
{
    std::string text;
    std::string font;             // asset path, empty = default font
    float       size = 32.f;      // line height in units
    UiAnchor    alignX = UiAnchor::Start;
    UiAnchor    alignY = UiAnchor::Start;
    bool        wrap = false;
    UiTextFit   fit = UiTextFit::Overflow;
    float       minSize = 12.f;   // Shrink stops here
    float       lineSpacing = 1.f;
    bool        fillPerGlyph = false;   // gradient over every letter instead of the whole text
    float       outlineWidth = 0.f;
    math::Vec4  outlineColor{0.f, 0.f, 0.f, 1.f};
    math::Vec2  shadowOffset{0.f, 0.f}; // 0,0 = no shadow
    math::Vec4  shadowColor{0.f, 0.f, 0.f, 0.6f};
};

struct UiImageStyle
{
    std::string path;             // asset path
    bool        keepAspect = false;
    // Borders in pixels of the picture that keep their thickness; only the middle is
    // stretched (9-slice). A pixel is a unit. Not together with keepAspect.
    UiEdges     slice;
};

struct UiBarStyle
{
    float          value = 1.f;   // 0 to 1
    UiBarDirection direction = UiBarDirection::Right;
    UiFill         fill;          // the part that grows; a gradient belongs to the full bar and is uncovered
};

// Hover is also the look of the button chosen with keys or gamepad.
struct UiButtonStyle
{
    std::string event;            // sent to the scripts of the object; empty = name of the element
    bool        enabled = true;
    UiFill      hover, pressed, disabled;
    math::Vec4  textColor{1.f, 1.f, 1.f, 1.f};
    math::Vec4  disabledTextColor{1.f, 1.f, 1.f, 0.4f};
};

// A text field takes its look, state and event from UiButtonStyle (event on Enter)
// and its content from UiTextStyle::text. Always one line.
struct UiTextFieldStyle
{
    std::string placeholder;      // shown while it is empty
    math::Vec4  placeholderColor{1.f, 1.f, 1.f, 0.45f};
    uint32_t    maxLength = 0u;   // characters; 0 = no limit
    bool        password = false; // shows a dot for every character
    bool        numbersOnly = false;   // digits, one leading minus and one decimal point
    math::Vec4  caretColor{1.f, 1.f, 1.f, 1.f};
    math::Vec4  selectionColor{0.25f, 0.5f, 1.f, 0.45f};
};

struct UiElement
{
    std::string   name;
    UiElementType type = UiElementType::Panel;
    bool          visible = true;
    float         opacity = 1.f;        // includes the children
    UiAxis        x, y;
    UiEdges       padding;              // space around children and text
    UiFill        fill;                 // color of the area or the text; a picture is multiplied with it
    // Panel, Image, Bar, Button
    float         cornerRadius = 0.f;
    float         borderWidth = 0.f;    // inside the rectangle
    math::Vec4    borderColor{1.f, 1.f, 1.f, 1.f};
    UiTextStyle   text;                 // Text, Button
    UiImageStyle  image;                // Image, Button (instead of a plain area)
    UiBarStyle    bar;                  // Bar; the padding is the space around the growing part
    UiButtonStyle button;               // Button, TextField
    UiTextFieldStyle textField;         // TextField

    std::vector<UiElement> children;    // later ones are drawn on top
};

[[nodiscard]] constexpr bool UiHasText(UiElementType type) noexcept
{
    return type == UiElementType::Text || type == UiElementType::Button || type == UiElementType::TextField;
}
// Chosen with mouse, keys and gamepad in a menu.
[[nodiscard]] constexpr bool UiIsControl(UiElementType type) noexcept
{
    return type == UiElementType::Button || type == UiElementType::TextField;
}
[[nodiscard]] constexpr bool UiHasImage(UiElementType type) noexcept { return type == UiElementType::Image || type == UiElementType::Button; }

struct UiLayout
{
    bool limitAspect = false;   // keep to the reference aspect ratio in the middle of wide screens
    std::string cancelEvent;    // a menu sends it for Escape and the gamepad's B button; empty = none
    std::vector<UiElement> elements;
};

// False with an error for text that is no layout; unknown keys are ignored.
bool ParseUiLayout(const std::string& json, UiLayout& out, std::string& error);
[[nodiscard]] std::string WriteUiLayout(const UiLayout& layout);
// Writes values in the file format into an element; what is not mentioned stays.
// Unlike in a file, unknown keys and values that make no sense are errors. Name,
// type and children are not part of it (see UiEdit.hpp).
bool ApplyUiFields(const serialization::JsonValue& fields, UiElement& element, std::string& error);
inline constexpr int kMaxUiDepth = 32;

// ---------------------------------------------------------------------------
// Solver
// ---------------------------------------------------------------------------
struct UiRect
{
    float x = 0.f, y = 0.f, width = 0.f, height = 0.f;
    [[nodiscard]] float Right() const noexcept { return x + width; }
    [[nodiscard]] float Bottom() const noexcept { return y + height; }
};

// The rectangle without the padding: where children and text go.
[[nodiscard]] UiRect UiInnerRect(const UiElement& element, const UiRect& rect);

struct UiCanvas
{
    float  scale = 1.f;     // pixels per unit
    UiRect area;            // where the layout is placed, in units; the screen starts at 0,0
    float  width = 0.f;     // whole screen in units
    float  height = 0.f;
};

struct UiScreen
{
    uint32_t width = 1920u;          // pixels
    uint32_t height = 1080u;
    float    referenceWidth = 1920.f;
    float    referenceHeight = 1080.f;
    bool operator==(const UiScreen&) const = default;
};

[[nodiscard]] UiCanvas ComputeUiCanvas(const UiScreen& screen, bool limitAspect);

struct UiTextLine
{
    std::string text;
    float x = 0.f, y = 0.f;   // top left, units
    float width = 0.f;
};

struct UiTextBlock
{
    float size = 0.f;         // after Shrink
    float width = 0.f, height = 0.f;
    bool  truncated = false;  // text was cut (Ellipsis) or does not fit (Overflow, Shrink)
    std::vector<UiTextLine> lines;
};

struct UiBox
{
    const UiElement* element = nullptr;
    int32_t     parent = -1;      // index of the parent box
    UiRect      rect;             // units
    float       opacity = 1.f;    // with all parents
    UiTextBlock text;             // Text, Button
    UiButtonState state = UiButtonState::Normal;   // Button, TextField; hover and pressed are set by UiSystem
    // TextField: the text is the placeholder; where the text is moved to keep the caret
    // in view (units, added to the lines); the caret and the selection while it is edited.
    bool        placeholder = false;
    float       textShift = 0.f;
    bool        caretShown = false;
    float       caretX = 0.f;               // units, with the shift
    float       selectionStart = 0.f, selectionEnd = 0.f;   // units, with the shift; equal = none
};

struct UiSolved
{
    UiCanvas canvas;
    std::vector<UiBox> boxes;     // drawing order; hidden elements are left out
};

// Breaks and measures text. maxWidth/maxHeight <= 0: no limit on that axis.
// Lines are placed in a block of the text's own size, at 0,0.
[[nodiscard]] UiTextBlock LayoutUiText(const UiTextStyle& style, text::FontLibrary& fonts,
                                       float maxWidth, float maxHeight);
[[nodiscard]] float MeasureUiText(std::string_view utf8, const text::FontFace& face, const text::FontFace* fallback,
                                  float size);

// What a text field shows for its content: dots for a password.
[[nodiscard]] std::string UiShownFieldText(const UiElement& field);
// Positions in a field count characters (codepoints), so they are the same in the
// content and in the shown text. The character boundary nearest to x (units from the
// start of the text):
[[nodiscard]] size_t UiFieldCharAt(const UiElement& field, text::FontLibrary& fonts, float x);
// Width of the first characters of the shown text, in units.
[[nodiscard]] float UiFieldWidthTo(const UiElement& field, text::FontLibrary& fonts, size_t characters);

// The boxes point into layout, which must outlive the result. Without images the
// pictures have no size of their own.
[[nodiscard]] UiSolved SolveUiLayout(const UiLayout& layout, const UiScreen& screen, text::FontLibrary& fonts,
                                     UiImageLibrary* images = nullptr);

// Things worth fixing, in plain words: text too small to read on this screen, text
// cut off, elements outside the screen, missing fonts, characters or pictures, buttons
// on top of each other.
enum class UiProblemKind : uint8_t { OutsideScreen, TextTooSmall, TextCutOff, TextDoesNotFit, FontMissing, CharactersMissing,
                                     ImageMissing, ButtonsOverlap };
struct UiProblem
{
    std::string   element;
    std::string   message;   // whole sentence in English
    UiProblemKind kind = UiProblemKind::OutsideScreen;
    std::string   detail;    // pixels, font or characters, for a message in another language
};
[[nodiscard]] std::vector<UiProblem> FindUiProblems(const UiSolved& solved, text::FontLibrary& fonts,
                                                    UiImageLibrary* images = nullptr);

} // namespace engine::addons::ui
