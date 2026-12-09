#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiMenuControl.hpp
// Input for menus (UiLayoutComponent::menu): mouse, Tab, arrow keys, Enter, Escape and
// the gamepad's d-pad, A and B. The menu on top gets all input; the game gets none
// while one is open. Works with stopped time. No GPU code.
// =============================================================================
#include "addons/ui/UiSystem.hpp"
#include "platform/IInput.hpp"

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
    enum class Kind : uint8_t { Click, Point, Move, Next, Previous, Confirm, Cancel } kind = Kind::Confirm;
    std::string element;   // Click, Point: name or path
    int dx = 0, dy = 0;    // Move
};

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
    // The chosen button, empty for none.
    [[nodiscard]] const std::string& Chosen() const noexcept { return m_chosen; }
    // The menu is gone (other scene). What is held still waits for its release.
    void CloseMenu();
    void Reset();

private:
    static constexpr size_t kKeys = static_cast<size_t>(platform::Key::Count);
    static constexpr size_t kMouseButtons = static_cast<size_t>(platform::MouseButton::Count);
    static constexpr size_t kPadButtons = static_cast<size_t>(platform::GamepadButton::Count);

    class GameInputView final : public platform::IInput
    {
    public:
        explicit GameInputView(const UiMenuControl& owner) : m_owner(owner) {}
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
    std::string m_chosen;                         // path of the button
    std::string m_pressed;                        // the mouse button went down on it
    float m_mouseX = -1.f, m_mouseY = -1.f;       // a mouse at rest does not take the choice from the keys
    std::vector<UiEvent> m_events;
};

} // namespace engine::addons::ui
