#include "addons/ui/UiMenuControl.hpp"

#include "addons/text/FontLibrary.hpp"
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
    return UiIsControl(e.type) || std::any_of(colors.begin(), colors.end(), [](const math::Vec4& c) { return c.w > 0.f; });
}

bool Usable(const UiBox& box)
{
    return UiIsControl(box.element->type) && box.element->button.enabled;
}

// UTF-8 positions in characters.
size_t CharacterCount(std::string_view s)
{
    size_t count = 0, index = 0;
    while (index < s.size())
    {
        (void)text::DecodeUtf8(s, index);
        ++count;
    }
    return count;
}

size_t ByteOf(std::string_view s, size_t character)
{
    size_t index = 0;
    for (size_t i = 0; i < character && index < s.size(); ++i)
        (void)text::DecodeUtf8(s, index);
    return index;
}

constexpr std::pair<const char*, UiFieldKey> kFieldKeys[]{
    {"left", UiFieldKey::Left}, {"right", UiFieldKey::Right}, {"home", UiFieldKey::Home}, {"end", UiFieldKey::End},
    {"backspace", UiFieldKey::Backspace}, {"delete", UiFieldKey::Delete}, {"selectAll", UiFieldKey::SelectAll},
    {"copy", UiFieldKey::Copy}, {"cut", UiFieldKey::Cut}, {"paste", UiFieldKey::Paste}};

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
            if (UiIsControl(solved.boxes[static_cast<size_t>(box)].element->type))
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

const char* UiFieldKeyNames()
{
    return "left, right, home, end, backspace, delete, selectAll, copy, cut, paste";
}

bool ParseUiFieldKey(std::string_view name, UiFieldKey& out)
{
    for (const auto& [key, value] : kFieldKeys)
        if (name == key)
        {
            out = value;
            return true;
        }
    return false;
}

std::string FilterUiFieldText(const UiElement& field, std::string_view existing, size_t at, std::string_view input)
{
    const UiTextFieldStyle& style = field.textField;
    size_t room = style.maxLength == 0u ? SIZE_MAX : style.maxLength - std::min<size_t>(style.maxLength, CharacterCount(existing));
    bool minus = existing.find('-') != std::string_view::npos;
    bool point = existing.find('.') != std::string_view::npos;
    std::string out;
    size_t index = 0;
    while (index < input.size() && room > 0u)
    {
        const size_t start = index;
        uint32_t c = text::DecodeUtf8(input, index);
        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
        if (c < 0x20u || c == 0x7Fu)
            continue;
        if (style.numbersOnly)
        {
            const size_t position = at + CharacterCount(out);
            if (c == ',')
                c = '.';
            const bool digit = c >= '0' && c <= '9';
            const bool sign = c == '-' && !minus && position == 0u;
            const bool decimal = c == '.' && !point;
            if (!digit && !sign && !decimal)
                continue;
            minus |= sign;
            point |= decimal;
            out += static_cast<char>(c);
        }
        else if (c == ' ' && input[start] != ' ')
            out += ' ';
        else
            out.append(input, start, index - start);
        --room;
    }
    return out;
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
    if (m_chosen != m_cursorPath)
    {
        // A field is entered with the caret at its end.
        m_cursorPath = m_chosen;
        const UiElement* field = system.MenuElement(m_chosen);
        const size_t end = field && field->type == UiElementType::TextField ? CharacterCount(field->text.text) : 0u;
        m_cursor = {end, end};
        m_dragging = false;
    }
    system.SetChosenButton(m_menu, m_chosen, pressed, m_cursor);
}

UiElement* UiMenuControl::ChosenField(UiSystem& system, const UiSolved& solved, const UiLayout& layout)
{
    const int box = BoxOf(solved, layout, m_chosen);
    if (box < 0 || !Usable(solved.boxes[static_cast<size_t>(box)]) ||
        solved.boxes[static_cast<size_t>(box)].element->type != UiElementType::TextField)
        return nullptr;
    UiElement* field = system.MenuElement(m_chosen);
    if (field)
    {
        // A script may have changed the text.
        const size_t length = CharacterCount(field->text.text);
        m_cursor.caret = std::min(m_cursor.caret, length);
        m_cursor.anchor = std::min(m_cursor.anchor, length);
    }
    return field;
}

void UiMenuControl::SetFieldText(UiSystem& system, UiElement& field, std::string text)
{
    if (field.text.text == text)
        return;
    field.text.text = std::move(text);
    system.Changed(m_menu);
}

void UiMenuControl::InsertIntoField(UiSystem& system, UiElement& field, std::string_view input)
{
    const std::string& content = field.text.text;
    const size_t from = std::min(m_cursor.caret, m_cursor.anchor), to = std::max(m_cursor.caret, m_cursor.anchor);
    const size_t fromByte = ByteOf(content, from), toByte = ByteOf(content, to);
    std::string rest = content.substr(0, fromByte) + content.substr(toByte);
    const std::string add = FilterUiFieldText(field, rest, from, input);
    if (add.empty() && from == to)
        return;
    rest.insert(fromByte, add);
    m_cursor.caret = m_cursor.anchor = from + CharacterCount(add);
    SetFieldText(system, field, std::move(rest));
}

void UiMenuControl::EditField(UiSystem& system, UiElement& field, UiFieldKey key, bool shift, const platform::IInput* clipboard)
{
    const std::string& content = field.text.text;
    const size_t length = CharacterCount(content);
    const size_t from = std::min(m_cursor.caret, m_cursor.anchor), to = std::max(m_cursor.caret, m_cursor.anchor);
    const bool selected = from != to;
    const auto moveTo = [&](size_t caret, size_t collapsed) {
        m_cursor.caret = shift ? caret : (selected ? collapsed : caret);
        if (!shift)
            m_cursor.anchor = m_cursor.caret;
    };
    switch (key)
    {
    case UiFieldKey::Left:  moveTo(m_cursor.caret > 0u ? m_cursor.caret - 1u : 0u, from); break;
    case UiFieldKey::Right: moveTo(std::min(m_cursor.caret + 1u, length), to); break;
    case UiFieldKey::Home:  moveTo(0u, 0u); break;
    case UiFieldKey::End:   moveTo(length, length); break;
    case UiFieldKey::SelectAll: m_cursor = {length, 0u}; break;
    case UiFieldKey::Backspace:
    case UiFieldKey::Delete:
    {
        size_t a = from, b = to;
        if (!selected)
        {
            if (key == UiFieldKey::Backspace && from > 0u) a = from - 1u;
            if (key == UiFieldKey::Delete && to < length) b = to + 1u;
        }
        if (a == b)
            break;
        std::string text = content.substr(0, ByteOf(content, a)) + content.substr(ByteOf(content, b));
        m_cursor = {a, a};
        SetFieldText(system, field, std::move(text));
        break;
    }
    case UiFieldKey::Copy:
    case UiFieldKey::Cut:
        // A password stays where it is.
        if (!selected || field.textField.password)
            break;
        if (clipboard)
            clipboard->SetClipboardText(std::string_view(content).substr(ByteOf(content, from), ByteOf(content, to) - ByteOf(content, from)));
        if (key == UiFieldKey::Cut)
            InsertIntoField(system, field, {});
        break;
    case UiFieldKey::Paste:
        if (clipboard)
            InsertIntoField(system, field, clipboard->ClipboardText());
        break;
    }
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
    if (m_blocked && m_focusEntity == menu.entity)
    {
        // Asked for by a script (FocusUi), maybe before the menu was shown.
        const std::string path = ResolveUiPath(*menu.layout, m_focusPath);
        m_focusEntity = NULL_ENTITY;
        m_focusPath.clear();
        const int box = BoxOf(*menu.solved, *menu.layout, path);
        if (box >= 0 && Usable(menu.solved->boxes[static_cast<size_t>(box)]))
            Choose(system, path, false);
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
        // A text field keeps the choice while the mouse only moves: typing must not stop
        // because the mouse was bumped.
        const bool inField = chosen >= 0 && solved.boxes[static_cast<size_t>(chosen)].element->type == UiElementType::TextField;
        if ((moved && !inField) || hit)
            chosen = under;
        if (hit)
            m_pressed = PathOf(solved, under);
        // Mouse in a text field: the caret goes where it is pressed, dragging selects.
        const float canvasX = (mouseX - area.x) * toFrameX / solved.canvas.scale;
        if (hit && under >= 0 && solved.boxes[static_cast<size_t>(under)].element->type == UiElementType::TextField)
        {
            const bool shift = m_source->KeyDown(Key::LeftShift) || m_source->KeyDown(Key::RightShift);
            const std::string path = PathOf(solved, under);
            const UiBox& box = solved.boxes[static_cast<size_t>(under)];
            const bool same = path == m_cursorPath;
            Choose(system, path, true);
            const size_t at = box.placeholder || box.text.lines.empty() ? 0u
                : UiFieldCharAt(*box.element, system.Fonts(), canvasX - box.text.lines.front().x - box.textShift);
            m_cursor.caret = at;
            if (!shift || !same)
                m_cursor.anchor = at;
            m_dragging = true;
        }
        else if (m_dragging && m_source->MouseButtonDown(MouseButton::Left) && !hit)
        {
            const int box = BoxOf(solved, *menu.layout, m_cursorPath);
            if (box >= 0 && !solved.boxes[static_cast<size_t>(box)].placeholder && !solved.boxes[static_cast<size_t>(box)].text.lines.empty())
            {
                const UiBox& field = solved.boxes[static_cast<size_t>(box)];
                m_cursor.caret = UiFieldCharAt(*field.element, system.Fonts(), canvasX - field.text.lines.front().x - field.textShift);
                chosen = box;   // the choice stays while selecting, wherever the mouse goes
            }
        }
        if (!m_source->MouseButtonDown(MouseButton::Left))
            m_dragging = false;
        const bool onPressed = under >= 0 && !m_pressed.empty() && PathOf(solved, under) == m_pressed;
        // A click into a text field only chooses it; Enter sends its event.
        if (released && onPressed && solved.boxes[static_cast<size_t>(under)].element->type == UiElementType::Button)
            Fire(menu, *solved.boxes[static_cast<size_t>(under)].element, m_pressed);
        // Also without an event: the release may have happened outside of the window.
        if (released || !m_source->MouseButtonDown(MouseButton::Left))
            m_pressed.clear();

        // A chosen text field takes characters and the keys for editing.
        UiElement* field = nullptr;
        if (chosen >= 0 && solved.boxes[static_cast<size_t>(chosen)].element->type == UiElementType::TextField)
        {
            Choose(system, PathOf(solved, chosen), false);   // the cursor belongs to it
            field = ChosenField(system, solved, *menu.layout);
        }
        if (field)
        {
            const bool shift = m_source->KeyDown(Key::LeftShift) || m_source->KeyDown(Key::RightShift);
            const bool ctrl = m_source->KeyDown(Key::LeftCtrl) || m_source->KeyDown(Key::RightCtrl);
            const bool alt = m_source->KeyDown(Key::LeftAlt) || m_source->KeyDown(Key::RightAlt);
            const auto repeat = [&](Key key, UiFieldKey action) {
                for (uint32_t i = m_source->KeyPresses(key); i > 0u; --i)
                    EditField(system, *field, action, shift, m_source);
            };
            repeat(Key::Backspace, UiFieldKey::Backspace);
            repeat(Key::Delete, UiFieldKey::Delete);
            repeat(Key::Left, UiFieldKey::Left);
            repeat(Key::Right, UiFieldKey::Right);
            repeat(Key::Home, UiFieldKey::Home);
            repeat(Key::End, UiFieldKey::End);
            // Ctrl+Alt is AltGr on many layouts: it types, it is no shortcut.
            if (ctrl && !alt)
            {
                if (m_source->KeyHit(Key::A)) EditField(system, *field, UiFieldKey::SelectAll, false, m_source);
                if (m_source->KeyHit(Key::C)) EditField(system, *field, UiFieldKey::Copy, false, m_source);
                if (m_source->KeyHit(Key::X)) EditField(system, *field, UiFieldKey::Cut, false, m_source);
                if (m_source->KeyHit(Key::V)) EditField(system, *field, UiFieldKey::Paste, false, m_source);
            }
            if (!m_source->TypedText().empty())
                InsertIntoField(system, *field, m_source->TypedText());
        }

        // Keys and gamepad; left and right move the caret in a text field.
        const bool left = !field && m_source->KeyHit(Key::Left), right = !field && m_source->KeyHit(Key::Right);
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
            error = "'" + path + (UiIsControl(target.element->type) ? "' is disabled" : "' is no button or text field");
            return false;
        }
        if (FindUiButtonAt(solved, target.rect.x + target.rect.width * 0.5f, target.rect.y + target.rect.height * 0.5f) != box)
        {
            error = "'" + path + "' is covered by another element at its middle";
            return false;
        }
        // A click in a text field chooses it; there is nothing to send yet.
        fire = command.kind == UiMenuCommand::Kind::Click && target.element->type == UiElementType::Button;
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
    case UiMenuCommand::Kind::Type:
    case UiMenuCommand::Kind::Key:
    {
        UiElement* field = box >= 0 ? ChosenField(system, solved, *menu.layout) : nullptr;
        if (!field)
        {
            error = m_chosen.empty() ? "no text field is chosen (click or point at one first)" : "'" + m_chosen + "' is no text field";
            return false;
        }
        if (command.kind == UiMenuCommand::Kind::Type)
        {
            // Nothing typed changes nothing, also not a selection.
            if (!command.text.empty())
                InsertIntoField(system, *field, command.text);
        }
        else
        {
            UiFieldKey key{};
            if (!ParseUiFieldKey(command.text, key))
            {
                error = "unknown key '" + command.text + "' (known: " + UiFieldKeyNames() + ")";
                return false;
            }
            // Tools have no clipboard of their own: copy, cut and paste use the system's.
            EditField(system, *field, key, command.shift, m_source);
        }
        system.SetChosenButton(m_menu, m_chosen, false, m_cursor);
        return true;
    }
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

bool UiMenuControl::Focus(UiSystem& system, ecs::World& world, EntityID entity, std::string_view nameOrPath, std::string& error)
{
    const UiElement* element = system.Element(world, entity, nameOrPath);
    if (!element)
    {
        error = "the UI layout has no element '" + std::string(nameOrPath) + "'";
        return false;
    }
    if (!UiIsControl(element->type))
    {
        error = "'" + std::string(nameOrPath) + "' is no button or text field";
        return false;
    }
    m_focusEntity = entity;
    m_focusPath = std::string(nameOrPath);
    return true;
}

void UiMenuControl::CloseMenu()
{
    m_menu = NULL_ENTITY;
    m_chosen.clear();
    m_cursorPath.clear();
    m_cursor = {};
    m_dragging = false;
    m_pressed.clear();
    m_events.clear();
}

void UiMenuControl::Reset()
{
    CloseMenu();
    m_focusEntity = NULL_ENTITY;
    m_focusPath.clear();
    m_source = nullptr;
    m_blocked = m_held = false;
    m_heldKeys.fill(false);
    m_heldMouse.fill(false);
    m_heldPad.fill(false);
    m_padDown.fill(false);
}

} // namespace engine::addons::ui
