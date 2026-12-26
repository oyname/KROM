#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiMenuControl.hpp
// Input for menus (UiLayoutComponent::menu): mouse, Tab, arrow keys, Enter, Escape and
// the gamepad's d-pad, A and B. A chosen text field takes the typed characters and the
// keys for editing (arrows left/right, Home, End, Backspace, Delete, Ctrl+A/C/X/V). The menu on top gets all input; the game gets none
// while one is open. Works with stopped time. No GPU code.
// =============================================================================
#include "addons/ui/UiSystem.hpp"
#include "platform/IInput.hpp"
#ifdef __EMSCRIPTEN__
#include "platform/ITouchInput.hpp"
#endif

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace engine::addons::ui {

// Where the picture of the game is in the window, in the units of IInput::MouseX.
// Without a size it fills the window, one to one.
struct UiMouseArea
{
    float x = 0.f, y = 0.f, width = 0.f, height = 0.f;
};

// A button was used, or the menu was cancelled (element is then empty).
struct UiEvent
{
    EntityID entity = NULL_ENTITY;   // object with the layout
    std::string name;
    std::string element;             // path
};

// The button at a point of the canvas, -1 for none. What is seen on top gets the
// mouse: areas and pictures cover buttons below them, texts and invisible areas do not.
[[nodiscard]] int FindUiButtonAt(const UiSolved& solved, float x, float y);
// The next usable button from a box in a direction (one of dx, dy is -1 or 1), from the
// other side if there is none; with current < 0 the first one. -1 for no button.
[[nodiscard]] int FindUiNeighbour(const UiSolved& solved, int current, int dx, int dy);
// In drawing order, step 1 or -1, around the end.
[[nodiscard]] int FindUiNextButton(const UiSolved& solved, int current, int step);

// What a menu is told to do by a tool instead of the player (MCP: ui_input).
struct UiMenuCommand
{
    enum class Kind : uint8_t { Click, Point, Move, Next, Previous, Confirm, Cancel, Type, Key } kind = Kind::Confirm;
    std::string element;   // Click, Point: name or path
    int dx = 0, dy = 0;    // Move
    std::string text;      // Type: characters for the chosen text field; Key: one of UiFieldKeyNames
    bool shift = false;    // Key: extends the selection
};

// Editing keys of a text field, as named for tools.
enum class UiFieldKey : uint8_t { Left, Right, Home, End, Backspace, Delete, SelectAll, Copy, Cut, Paste };
[[nodiscard]] const char* UiFieldKeyNames();   // "left, right, ..."
[[nodiscard]] bool ParseUiFieldKey(std::string_view name, UiFieldKey& out);

// Text as a field takes it: control characters out, numbers only and length limit
// applied. `existing` is the content without the part that is replaced; `at` is the
// character where the text goes in.
[[nodiscard]] std::string FilterUiFieldText(const UiElement& field, std::string_view existing, size_t at, std::string_view text);

class UiMenuControl
{
public:
    UiMenuControl() : m_gameInput(*this) {}
    UiMenuControl(const UiMenuControl&) = delete;
    UiMenuControl& operator=(const UiMenuControl&) = delete;

    // Once per frame before the game reads its input. input may be null.
    void Update(UiSystem& system, const platform::IInput* input, const UiMouseArea& area, std::vector<UiEvent>& events);
    // The input for the game in this frame; null without input. Nothing is pressed while
    // a menu is open, and what was held when it closed counts again after its release.
    [[nodiscard]] const platform::IInput* GameInput() const noexcept { return m_source ? &m_gameInput : nullptr; }
    [[nodiscard]] bool MenuOpen() const noexcept { return m_blocked; }

    // Done at once on the open menu; events come with the next Update. False with an
    // error. fired gets the event, if there is one.
    bool Run(UiSystem& system, const UiMenuCommand& command, std::string& error, UiEvent* fired = nullptr);
    // The chosen button or text field, empty for none.
    [[nodiscard]] const std::string& Chosen() const noexcept { return m_chosen; }
    // Caret and selection in the chosen text field.
    [[nodiscard]] const UiFieldCursor& FieldCursor() const noexcept { return m_cursor; }
    // Chooses a button or text field of the layout at the entity as soon as it is the open
    // menu (also when it is shown later). False with an error for no such control.
    bool Focus(UiSystem& system, ecs::World& world, EntityID entity, std::string_view nameOrPath, std::string& error);
    // The menu is gone (other scene). What is held still waits for its release.
    void CloseMenu();
    void Reset();

private:
    static constexpr size_t kKeys = static_cast<size_t>(platform::Key::Count);
    static constexpr size_t kMouseButtons = static_cast<size_t>(platform::MouseButton::Count);
    static constexpr size_t kPadButtons = static_cast<size_t>(platform::GamepadButton::Count);

    class GameInputView final : public platform::IInput
#ifdef __EMSCRIPTEN__
                              , public platform::ITouchInput
#endif
    {
    public:
        explicit GameInputView(const UiMenuControl& owner) : m_owner(owner) {}
#ifdef __EMSCRIPTEN__
        std::span<const platform::TouchPoint> Contacts() const override
        {
            if (!Passes(platform::MouseButton::Left))
                return {};
            return platform::ActiveTouches(m_owner.m_source);
        }
#endif
        // Events come in at the source.
        void BeginFrame() override {}
        void OnKeyEvent(const platform::InputKeyEvent&) override {}
        void OnMouseButtonEvent(const platform::InputMouseButtonEvent&) override {}
        void OnMouseMoveEvent(const platform::InputMouseMoveEvent&) override {}
        void OnMouseScrollEvent(const platform::InputMouseScrollEvent&) override {}

        bool KeyDown(platform::Key key) const override { return Passes(key) && Source().KeyDown(key); }
        bool KeyHit(platform::Key key) const override { return Passes(key) && Source().KeyHit(key); }
        bool KeyReleased(platform::Key key) const override { return Passes(key) && Source().KeyReleased(key); }
        bool MouseButtonDown(platform::MouseButton b) const override { return Passes(b) && Source().MouseButtonDown(b); }
        bool MouseButtonHit(platform::MouseButton b) const override { return Passes(b) && Source().MouseButtonHit(b); }
        bool MouseButtonReleased(platform::MouseButton b) const override { return Passes(b) && Source().MouseButtonReleased(b); }
        int32_t MouseX() const override { return Source().MouseX(); }
        int32_t MouseY() const override { return Source().MouseY(); }
        int32_t MouseDeltaX() const override { return m_owner.m_blocked ? 0 : Source().MouseDeltaX(); }
        int32_t MouseDeltaY() const override { return m_owner.m_blocked ? 0 : Source().MouseDeltaY(); }
        float MouseScrollDelta() const override { return m_owner.m_blocked ? 0.f : Source().MouseScrollDelta(); }
        platform::MousePosition GetMousePosition() const override { return Source().GetMousePosition(); }
        bool GamepadDown(platform::GamepadButton b) const override { return Passes(b) && Source().GamepadDown(b); }
        std::string_view TypedText() const override { return m_owner.m_blocked ? std::string_view{} : Source().TypedText(); }
        uint32_t KeyPresses(platform::Key key) const override { return Passes(key) ? Source().KeyPresses(key) : 0u; }
        std::string ClipboardText() const override { return Source().ClipboardText(); }
        void SetClipboardText(std::string_view utf8) const override { Source().SetClipboardText(utf8); }

    private:
        [[nodiscard]] const platform::IInput& Source() const { return *m_owner.m_source; }
        [[nodiscard]] bool Passes(platform::Key key) const { return Free(m_owner.m_heldKeys, static_cast<size_t>(key)); }
        [[nodiscard]] bool Passes(platform::MouseButton b) const { return Free(m_owner.m_heldMouse, static_cast<size_t>(b)); }
        [[nodiscard]] bool Passes(platform::GamepadButton b) const { return Free(m_owner.m_heldPad, static_cast<size_t>(b)); }
        template<size_t N>
        [[nodiscard]] bool Free(const std::array<bool, N>& held, size_t index) const
        {
            return !m_owner.m_blocked && index < N && !held[index];
        }
        const UiMenuControl& m_owner;
    };

    void HoldWhatIsDown();
    bool PadHit(platform::GamepadButton button);
    void Choose(UiSystem& system, std::string path, bool pressed);
    // Editing of the chosen text field; false if no field is chosen.
    UiElement* ChosenField(UiSystem& system, const UiSolved& solved, const UiLayout& layout);
    void EditField(UiSystem& system, UiElement& field, UiFieldKey key, bool shift, const platform::IInput* clipboard);
    void InsertIntoField(UiSystem& system, UiElement& field, std::string_view text);
    void SetFieldText(UiSystem& system, UiElement& field, std::string text);
    void Fire(const UiMenu& menu, const UiElement& button, const std::string& path);

    const platform::IInput* m_source = nullptr;
    GameInputView m_gameInput;
    bool m_blocked = false;
    bool m_held = false;                          // something is in the three lists
    std::array<bool, kKeys> m_heldKeys{};
    std::array<bool, kMouseButtons> m_heldMouse{};
    std::array<bool, kPadButtons> m_heldPad{};
    std::array<bool, kPadButtons> m_padDown{};    // in the last frame with a menu

    EntityID m_menu = NULL_ENTITY;                // the one that was open last
    std::string m_chosen;                         // path of the button or text field
    UiFieldCursor m_cursor;                       // in m_chosen, if it is a text field
    std::string m_cursorPath;                     // the field m_cursor belongs to
    bool m_dragging = false;                      // the mouse selects in the field
    EntityID m_focusEntity = NULL_ENTITY;         // Focus waits for this menu
    std::string m_focusPath;
    std::string m_pressed;                        // the mouse button went down on it
    float m_mouseX = -1.f, m_mouseY = -1.f;       // a mouse at rest does not take the choice from the keys
    std::vector<UiEvent> m_events;
};

} // namespace engine::addons::ui
