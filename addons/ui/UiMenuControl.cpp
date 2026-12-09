#include "addons/ui/UiMenuControl.hpp"

#include "addons/ui/UiEdit.hpp"

#include <algorithm>
#include <cmath>

namespace engine::addons::ui {

using platform::GamepadButton;
using platform::Key;
using platform::MouseButton;

namespace {

bool Contains(const UiRect& r, float x, float y) { return x >= r.x && x < r.Right() && y >= r.y && y < r.Bottom(); }

// Something of the area can be seen, so it covers what lies below.
bool Covers(const UiBox& box)
{
    const UiElement& e = *box.element;
    if (e.type == UiElementType::Text || box.opacity <= 0.f)
        return false;
    if (e.type == UiElementType::Image && e.image.path.empty())
        return false;
    const auto colors = e.fill.Corners();
    return e.type == UiElementType::Button || std::any_of(colors.begin(), colors.end(), [](const math::Vec4& c) { return c.w > 0.f; });
}

bool Usable(const UiBox& box)
{
    return box.element->type == UiElementType::Button && box.element->button.enabled;
}

int BoxOf(const UiSolved& solved, const UiLayout& layout, const std::string& path)
{
    const UiElement* element = path.empty() ? nullptr : FindUiElement(layout, path);
    for (size_t i = 0; element && i < solved.boxes.size(); ++i)
        if (solved.boxes[i].element == element)
            return static_cast<int>(i);
    return -1;
}

std::string PathOf(const UiSolved& solved, int box)
{
    return box < 0 ? std::string{} : UiBoxPaths(solved)[static_cast<size_t>(box)];
}

} // namespace

int FindUiButtonAt(const UiSolved& solved, float x, float y)
{
    for (int i = static_cast<int>(solved.boxes.size()) - 1; i >= 0; --i)
    {
        if (!Contains(solved.boxes[static_cast<size_t>(i)].rect, x, y) || !Covers(solved.boxes[static_cast<size_t>(i)]))
            continue;
        // A picture inside a button belongs to the button.
        for (int box = i; box >= 0; box = solved.boxes[static_cast<size_t>(box)].parent)
            if (solved.boxes[static_cast<size_t>(box)].element->type == UiElementType::Button)
                return box;
        return -1;
    }
    return -1;
}

int FindUiNextButton(const UiSolved& solved, int current, int step)
{
    const int count = static_cast<int>(solved.boxes.size());
    int box = current >= 0 ? current : step > 0 ? -1 : count;
    for (int i = 0; i < count; ++i)
    {
        box = (box + step + count) % count;
        if (Usable(solved.boxes[static_cast<size_t>(box)]))
            return box;
    }
    return -1;
}

int FindUiNeighbour(const UiSolved& solved, int current, int dx, int dy)
{
    if (current < 0)
        return FindUiNextButton(solved, -1, 1);
    const auto middle = [&](size_t i) {
        const UiRect& r = solved.boxes[i].rect;
        return math::Vec2{r.x + r.width * 0.5f, r.y + r.height * 0.5f};
    };
    const math::Vec2 from = middle(static_cast<size_t>(current));
    int best = -1, around = -1;
    float bestDistance = 0.f, aroundDistance = 0.f;
    for (size_t i = 0; i < solved.boxes.size(); ++i)
    {
        if (static_cast<int>(i) == current || !Usable(solved.boxes[i]))
            continue;
        const math::Vec2 to = middle(i);
        const float along = dx != 0 ? (to.x - from.x) * static_cast<float>(dx) : (to.y - from.y) * static_cast<float>(dy);
        const float aside = std::abs(dx != 0 ? to.y - from.y : to.x - from.x);
        if (along > 0.5f)
        {
            // What lies straight ahead wins over what is nearer but to the side.
            const float distance = along + aside * 2.f;
            if (best < 0 || distance < bestDistance)
            {
                best = static_cast<int>(i);
                bestDistance = distance;
            }
        }
        else if (along < -0.5f && aside <= -along)
        {
            const float distance = along + aside * 2.f;   // the farthest on the other side
            if (around < 0 || distance < aroundDistance)
            {
                around = static_cast<int>(i);
                aroundDistance = distance;
            }
        }
    }
    return best >= 0 ? best : around >= 0 ? around : current;
}

void UiMenuControl::HoldWhatIsDown()
{
    if (!m_blocked && !m_held)
        return;
    m_held = false;
    // The release still belongs to the press in the menu; a new press is for the game.
    const auto update = [&](auto& held, auto&& down, auto&& hit, auto&& released) {
        for (size_t i = 0; i < held.size(); ++i)
        {
            held[i] = m_blocked ? down(i) : held[i] && !hit(i) && (down(i) || released(i));
            m_held |= held[i];
        }
    };
    const auto never = [](size_t) { return false; };
    update(m_heldKeys, [&](size_t i) { return m_source->KeyDown(static_cast<Key>(i)); },
           [&](size_t i) { return m_source->KeyHit(static_cast<Key>(i)); },
           [&](size_t i) { return m_source->KeyReleased(static_cast<Key>(i)); });
    update(m_heldMouse, [&](size_t i) { return m_source->MouseButtonDown(static_cast<MouseButton>(i)); },
           [&](size_t i) { return m_source->MouseButtonHit(static_cast<MouseButton>(i)); },
           [&](size_t i) { return m_source->MouseButtonReleased(static_cast<MouseButton>(i)); });
    update(m_heldPad, [&](size_t i) { return m_source->GamepadDown(static_cast<GamepadButton>(i)); }, never, never);
}

bool UiMenuControl::PadHit(GamepadButton button)
{
    bool& before = m_padDown[static_cast<size_t>(button)];
    const bool down = m_source->GamepadDown(button);
    const bool hit = down && !before;
    before = down;
    return hit;
}

void UiMenuControl::Choose(UiSystem& system, std::string path, bool pressed)
{
    m_chosen = std::move(path);
    system.SetChosenButton(m_menu, m_chosen, pressed);
}

void UiMenuControl::Fire(const UiMenu& menu, const UiElement& button, const std::string& path)
{
    m_events.push_back({menu.entity, button.button.event.empty() ? button.name : button.button.event, path});
}

void UiMenuControl::Update(UiSystem& system, const platform::IInput* input, const UiMouseArea& area, std::vector<UiEvent>& events)
{
    const UiMenu& menu = system.Menu();
    const bool wasBlocked = m_blocked;
    m_source = input;
    m_blocked = menu.solved != nullptr;
    if (m_source)
        HoldWhatIsDown();

    if (!m_blocked)
    {
        m_menu = NULL_ENTITY;
        m_pressed.clear();
        if (!m_chosen.empty())
            Choose(system, {}, false);
    }
    else if (menu.entity != m_menu)
    {
        // A menu starts without a choice, so the key that opened it does nothing in it.
        const bool opened = !wasBlocked;
        m_menu = menu.entity;
        m_pressed.clear();
        Choose(system, {}, false);
        if (m_source)
            for (size_t i = 0; i < kPadButtons; ++i)
                m_padDown[i] = m_source->GamepadDown(static_cast<GamepadButton>(i));
        if (m_source && opened)
        {
            m_mouseX = static_cast<float>(m_source->MouseX());
            m_mouseY = static_cast<float>(m_source->MouseY());
        }
    }

    if (m_blocked && m_source)
    {
        const UiSolved& solved = *menu.solved;
        // A button that was hidden or locked by a script is no longer chosen.
        int chosen = BoxOf(solved, *menu.layout, m_chosen);
        if (chosen >= 0 && !Usable(solved.boxes[static_cast<size_t>(chosen)]))
            chosen = -1;

        // Mouse: a click counts when it ends on the button it began on.
        const float mouseX = static_cast<float>(m_source->MouseX()), mouseY = static_cast<float>(m_source->MouseY());
        const bool hit = m_source->MouseButtonHit(MouseButton::Left);
        const bool released = m_source->MouseButtonReleased(MouseButton::Left);
        const bool moved = mouseX != m_mouseX || mouseY != m_mouseY;
        m_mouseX = mouseX;
        m_mouseY = mouseY;
        const float frameWidth = static_cast<float>(system.Frame().width), frameHeight = static_cast<float>(system.Frame().height);
        const float toFrameX = area.width > 0.f ? frameWidth / area.width : 1.f;
        const float toFrameY = area.height > 0.f ? frameHeight / area.height : 1.f;
        int under = FindUiButtonAt(solved, (mouseX - area.x) * toFrameX / solved.canvas.scale,
                                   (mouseY - area.y) * toFrameY / solved.canvas.scale);
        if (under >= 0 && !Usable(solved.boxes[static_cast<size_t>(under)]))
            under = -1;
        if (moved || hit)
            chosen = under;
        if (hit)
            m_pressed = PathOf(solved, under);
        const bool onPressed = under >= 0 && !m_pressed.empty() && PathOf(solved, under) == m_pressed;
        if (released && onPressed)
            Fire(menu, *solved.boxes[static_cast<size_t>(under)].element, m_pressed);
        // Also without an event: the release may have happened outside of the window.
        if (released || !m_source->MouseButtonDown(MouseButton::Left))
            m_pressed.clear();

        // Keys and gamepad
        const bool left = m_source->KeyHit(Key::Left), right = m_source->KeyHit(Key::Right);
        const bool up = m_source->KeyHit(Key::Up), down = m_source->KeyHit(Key::Down);
        const bool padLeft = PadHit(GamepadButton::DpadLeft), padRight = PadHit(GamepadButton::DpadRight);
        const bool padUp = PadHit(GamepadButton::DpadUp), padDown = PadHit(GamepadButton::DpadDown);
        const bool confirm = PadHit(GamepadButton::South), cancel = PadHit(GamepadButton::East);
        if (left || padLeft)   chosen = FindUiNeighbour(solved, chosen, -1, 0);
        if (right || padRight) chosen = FindUiNeighbour(solved, chosen, 1, 0);
        if (up || padUp)       chosen = FindUiNeighbour(solved, chosen, 0, -1);
        if (down || padDown)   chosen = FindUiNeighbour(solved, chosen, 0, 1);
        if (m_source->KeyHit(Key::Tab))
            chosen = FindUiNextButton(solved, chosen, m_source->KeyDown(Key::LeftShift) || m_source->KeyDown(Key::RightShift) ? -1 : 1);
        std::string path = PathOf(solved, chosen);
        if ((m_source->KeyHit(Key::Enter) || confirm) && chosen >= 0)
            Fire(menu, *solved.boxes[static_cast<size_t>(chosen)].element, path);
        if ((m_source->KeyHit(Key::Escape) || cancel) && !menu.layout->cancelEvent.empty())
            m_events.push_back({menu.entity, menu.layout->cancelEvent, {}});
        Choose(system, std::move(path), !m_pressed.empty() && chosen == under && onPressed);
    }
    events.insert(events.end(), std::make_move_iterator(m_events.begin()), std::make_move_iterator(m_events.end()));
    m_events.clear();
}

bool UiMenuControl::Run(UiSystem& system, const UiMenuCommand& command, std::string& error, UiEvent* fired)
{
    const UiMenu& menu = system.Menu();
    if (!menu.solved)
    {
        error = "no menu is open (a visible UI layout with 'menu' on)";
        return false;
    }
    const UiSolved& solved = *menu.solved;
    m_menu = menu.entity;
    int box = BoxOf(solved, *menu.layout, m_chosen);
    if (box >= 0 && !Usable(solved.boxes[static_cast<size_t>(box)]))
        box = -1;
    bool fire = false;
    switch (command.kind)
    {
    case UiMenuCommand::Kind::Click:
    case UiMenuCommand::Kind::Point:
    {
        const std::string path = ResolveUiPath(*menu.layout, command.element);
        if (path.empty())
        {
            error = "the open menu has no element '" + command.element + "', or several with that name";
            return false;
        }
        box = BoxOf(solved, *menu.layout, path);
        if (box < 0)
        {
            error = "'" + path + "' is hidden";
            return false;
        }
        const UiBox& target = solved.boxes[static_cast<size_t>(box)];
        if (!Usable(target))
        {
            error = "'" + path + (target.element->type == UiElementType::Button ? "' is disabled" : "' is no button");
            return false;
        }
        if (FindUiButtonAt(solved, target.rect.x + target.rect.width * 0.5f, target.rect.y + target.rect.height * 0.5f) != box)
        {
            error = "'" + path + "' is covered by another element at its middle";
            return false;
        }
        fire = command.kind == UiMenuCommand::Kind::Click;
        break;
    }
    case UiMenuCommand::Kind::Move:     box = FindUiNeighbour(solved, box, command.dx, command.dy); break;
    case UiMenuCommand::Kind::Next:     box = FindUiNextButton(solved, box, 1); break;
    case UiMenuCommand::Kind::Previous: box = FindUiNextButton(solved, box, -1); break;
    case UiMenuCommand::Kind::Confirm:
        if (box < 0)
        {
            error = "no button is chosen";
            return false;
        }
        fire = true;
        break;
    case UiMenuCommand::Kind::Cancel:
        if (menu.layout->cancelEvent.empty())
        {
            error = "the layout has no 'cancelEvent'";
            return false;
        }
        m_events.push_back({menu.entity, menu.layout->cancelEvent, {}});
        if (fired)
            *fired = m_events.back();
        return true;
    }
    const std::string path = PathOf(solved, box);
    Choose(system, path, false);
    if (fire)
    {
        Fire(menu, *solved.boxes[static_cast<size_t>(box)].element, path);
        if (fired)
            *fired = m_events.back();
    }
    return true;
}

void UiMenuControl::CloseMenu()
{
    m_menu = NULL_ENTITY;
    m_chosen.clear();
    m_pressed.clear();
    m_events.clear();
}

void UiMenuControl::Reset()
{
    CloseMenu();
    m_source = nullptr;
    m_blocked = m_held = false;
    m_heldKeys.fill(false);
    m_heldMouse.fill(false);
    m_heldPad.fill(false);
    m_padDown.fill(false);
}

} // namespace engine::addons::ui
