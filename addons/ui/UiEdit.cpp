#include "addons/ui/UiEdit.hpp"

#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <optional>

namespace engine::addons::ui {

using serialization::JsonValue;

// ---------------------------------------------------------------------------
// Addressing
// ---------------------------------------------------------------------------
namespace {

struct Location
{
    std::vector<UiElement>* siblings = nullptr;
    size_t index = 0u;
    explicit operator bool() const noexcept { return siblings != nullptr; }
    [[nodiscard]] UiElement& Element() const { return (*siblings)[index]; }
};

Location Locate(UiLayout& layout, const std::string& path)
{
    std::vector<UiElement>* siblings = &layout.elements;
    size_t start = 0u;
    while (!path.empty())
    {
        const size_t end = path.find('/', start);
        const std::string_view name = std::string_view(path).substr(start, end == std::string::npos ? end : end - start);
        const auto it = std::find_if(siblings->begin(), siblings->end(), [&](const UiElement& e) { return e.name == name; });
        if (it == siblings->end())
            return {};
        if (end == std::string::npos)
            return {siblings, static_cast<size_t>(it - siblings->begin())};
        siblings = &it->children;
        start = end + 1u;
    }
    return {};
}

std::vector<UiElement>* ChildrenOf(UiLayout& layout, const std::string& path)
{
    if (path.empty())
        return &layout.elements;
    UiElement* element = FindUiElement(layout, path);
    return element ? &element->children : nullptr;
}

std::string Join(const std::string& parent, const std::string& name)
{
    return parent.empty() ? name : parent + "/" + name;
}

std::string UsableName(std::string name, UiElementType type)
{
    std::replace(name.begin(), name.end(), '/', '-');
    std::erase_if(name, [](char c) { return static_cast<unsigned char>(c) < 32u; });
    const size_t first = name.find_first_not_of(' ');
    if (first == std::string::npos)
        return DefaultUiName(type);
    return name.substr(first, name.find_last_not_of(' ') - first + 1u);
}

// "Panel", "Panel 2", "Panel 3"; a number that is already there counts on.
std::string UniqueName(const std::vector<UiElement>& siblings, const std::string& wanted, const UiElement* except)
{
    const auto taken = [&](const std::string& name) {
        return std::any_of(siblings.begin(), siblings.end(),
                           [&](const UiElement& e) { return &e != except && e.name == name; });
    };
    if (!taken(wanted))
        return wanted;
    std::string base = wanted;
    if (const size_t space = wanted.rfind(' '); space != std::string::npos && space > 0u && space + 1u < wanted.size() &&
        wanted.find_first_not_of("0123456789", space + 1u) == std::string::npos)
        base = wanted.substr(0u, space);
    for (int number = 2;; ++number)
        if (std::string name = base + " " + std::to_string(number); !taken(name))
            return name;
}

bool MakeNamesUnique(std::vector<UiElement>& elements)
{
    bool changed = false;
    std::vector<UiElement> done;   // only the names are looked at
    for (UiElement& element : elements)
    {
        std::string name = UniqueName(done, UsableName(element.name, element.type), nullptr);
        changed |= name != element.name;
        element.name = std::move(name);
        done.emplace_back().name = element.name;
        changed |= MakeNamesUnique(element.children);
    }
    return changed;
}

void FindByName(const std::vector<UiElement>& elements, const std::string& parent, const std::string& name,
                std::vector<std::string>& found)
{
    for (const UiElement& element : elements)
    {
        const std::string path = Join(parent, element.name);
        if (element.name == name)
            found.push_back(path);
        FindByName(element.children, path, name, found);
    }
}

int Depth(const UiElement& element)
{
    int depth = 0;
    for (const UiElement& child : element.children)
        depth = std::max(depth, Depth(child));
    return depth + 1;
}

int DepthOfPath(const std::string& path)
{
    return path.empty() ? 0 : 1 + static_cast<int>(std::count(path.begin(), path.end(), '/'));
}

} // namespace

bool MakeUiNamesUnique(UiLayout& layout) { return MakeNamesUnique(layout.elements); }

UiElement* FindUiElement(UiLayout& layout, const std::string& path)
{
    const Location at = Locate(layout, path);
    return at ? &at.Element() : nullptr;
}

const UiElement* FindUiElement(const UiLayout& layout, const std::string& path)
{
    return FindUiElement(const_cast<UiLayout&>(layout), path);
}

std::string ResolveUiPath(const UiLayout& layout, const std::string& nameOrPath)
{
    if (FindUiElement(layout, nameOrPath))
        return nameOrPath;
    std::vector<std::string> found;
    if (!nameOrPath.empty())
        FindByName(layout.elements, {}, nameOrPath, found);
    return found.size() == 1u ? found[0] : std::string{};
}

std::string UiParentPath(const std::string& path)
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string{} : path.substr(0u, slash);
}

bool IsUiPathInside(const std::string& path, const std::string& ancestor)
{
    return path.size() > ancestor.size() && path[ancestor.size()] == '/' && path.starts_with(ancestor);
}

std::vector<std::string> UiBoxPaths(const UiSolved& solved)
{
    std::vector<std::string> paths;
    paths.reserve(solved.boxes.size());
    for (const UiBox& box : solved.boxes)
        paths.push_back(Join(box.parent < 0 ? std::string{} : paths[static_cast<size_t>(box.parent)], box.element->name));
    return paths;
}

std::vector<std::string> UiTopmostPaths(const UiLayout& layout, const std::vector<std::string>& paths)
{
    std::vector<std::string> topmost;
    for (const std::string& path : paths)
        if (FindUiElement(layout, path) &&
            std::none_of(paths.begin(), paths.end(), [&](const std::string& other) { return IsUiPathInside(path, other); }) &&
            std::find(topmost.begin(), topmost.end(), path) == topmost.end())
            topmost.push_back(path);
    return topmost;
}

// ---------------------------------------------------------------------------
// Structure
// ---------------------------------------------------------------------------
const char* DefaultUiName(UiElementType type)
{
    switch (type)
    {
    case UiElementType::Text:   return "Text";
    case UiElementType::Image:  return "Image";
    case UiElementType::Bar:    return "Bar";
    case UiElementType::Button: return "Button";
    case UiElementType::TextField: return "TextField";
    case UiElementType::Panel:  break;
    }
    return "Panel";
}

namespace {

UiFill SolidFill(uint32_t rgba)
{
    const auto channel = [&](uint32_t shift) { return static_cast<float>((rgba >> shift) & 0xFFu) / 255.f; };
    UiFill fill;
    fill.colors.fill(math::Vec4{channel(24u), channel(16u), channel(8u), channel(0u)});
    return fill;
}

bool SameSolid(const UiFill& a, const UiFill& b)
{
    const auto near = [](float x, float y) { return std::abs(x - y) < 0.5f / 255.f; };
    const math::Vec4& p = a.colors[0];
    const math::Vec4& q = b.colors[0];
    return a.mode == UiFillMode::Solid && b.mode == UiFillMode::Solid &&
           near(p.x, q.x) && near(p.y, q.y) && near(p.z, q.z) && near(p.w, q.w);
}

// After the first picture of a button, see SetUiPicture.
void LightenPictureButton(UiElement& e)
{
    const UiElement plain = MakeUiElement(UiElementType::Button);
    const auto lighten = [](UiFill& fill, const UiFill& from, uint32_t rgba) {
        if (SameSolid(fill, from))
            fill = SolidFill(rgba);
    };
    lighten(e.fill, plain.fill, 0xE0E0E0FFu);
    lighten(e.button.hover, plain.button.hover, 0xFFFFFFFFu);
    lighten(e.button.pressed, plain.button.pressed, 0xB0B0B0FFu);
    lighten(e.button.disabled, plain.button.disabled, 0x808080A0u);
}

bool IsPlainButton(const UiElement& e) { return e.type == UiElementType::Button && e.image.path.empty(); }

} // namespace

void SetUiPicture(UiElement& element, const std::string& path)
{
    const bool first = IsPlainButton(element) && !path.empty();
    element.image.path = path;
    if (first)
        LightenPictureButton(element);
}

UiElement MakeUiElement(UiElementType type)
{
    const auto solid = SolidFill;
    UiElement e;
    e.type = type;
    e.name = DefaultUiName(type);
    switch (type)
    {
    case UiElementType::Panel:
        e.x.size = 320.f;
        e.y.size = 120.f;
        e.fill = solid(0x1B2230E0u);
        break;
    case UiElementType::Text:
        e.text.text = "Text";
        e.x.mode = e.y.mode = UiSizeMode::Content;
        break;
    case UiElementType::Image:
        e.x.size = e.y.size = 128.f;
        e.image.keepAspect = true;
        break;
    case UiElementType::Bar:
        e.x.size = 400.f;
        e.y.size = 32.f;
        e.cornerRadius = 8.f;
        e.padding = {4.f, 4.f, 4.f, 4.f};
        e.fill = solid(0x10151FE0u);
        e.bar.fill = solid(0x4CC46AFFu);
        break;
    case UiElementType::Button:
        e.x.size = 320.f;
        e.y.size = 72.f;
        e.cornerRadius = 10.f;
        e.fill = solid(0x2A3650F0u);
        e.button.hover = solid(0x3E6FC4FFu);
        e.button.pressed = solid(0x2B5096FFu);
        e.button.disabled = solid(0x2A303CB0u);
        e.text.text = "Button";
        e.text.alignX = e.text.alignY = UiAnchor::Center;
        break;
    case UiElementType::TextField:
        e.x.size = 480.f;
        e.y.size = 64.f;
        e.cornerRadius = 8.f;
        e.padding = {16.f, 0.f, 16.f, 0.f};
        e.borderWidth = 2.f;
        e.borderColor = math::Vec4{0.33f, 0.4f, 0.52f, 1.f};
        e.fill = solid(0x10151FF0u);
        e.button.hover = solid(0x18202EFFu);
        e.button.pressed = solid(0x18202EFFu);
        e.button.disabled = solid(0x10151F90u);
        e.text.alignY = UiAnchor::Center;
        e.textField.placeholder = "Name";
        break;
    }
    return e;
}

std::string AddUiElement(UiLayout& layout, const std::string& parentPath, UiElement element, int index)
{
    std::vector<UiElement>* siblings = ChildrenOf(layout, parentPath);
    if (!siblings || DepthOfPath(parentPath) + Depth(element) > kMaxUiDepth)
        return {};
    element.name = UniqueName(*siblings, UsableName(element.name, element.type), nullptr);
    (void)MakeNamesUnique(element.children);
    const std::string path = Join(parentPath, element.name);
    const size_t at = index < 0 ? siblings->size() : std::min(static_cast<size_t>(index), siblings->size());
    siblings->insert(siblings->begin() + static_cast<std::ptrdiff_t>(at), std::move(element));
    return path;
}

bool RemoveUiElement(UiLayout& layout, const std::string& path)
{
    const Location at = Locate(layout, path);
    if (!at)
        return false;
    at.siblings->erase(at.siblings->begin() + static_cast<std::ptrdiff_t>(at.index));
    return true;
}

std::string RenameUiElement(UiLayout& layout, const std::string& path, const std::string& name)
{
    const Location at = Locate(layout, path);
    if (!at)
        return {};
    UiElement& element = at.Element();
    element.name = UniqueName(*at.siblings, UsableName(name, element.type), &element);
    return Join(UiParentPath(path), element.name);
}

std::string DuplicateUiElement(UiLayout& layout, const std::string& path, float offset)
{
    const Location at = Locate(layout, path);
    if (!at)
        return {};
    UiElement copy = at.Element();
    NudgeUiElement(copy, copy.x.mode == UiSizeMode::Stretch ? 0.f : offset, copy.y.mode == UiSizeMode::Stretch ? 0.f : offset);
    return AddUiElement(layout, UiParentPath(path), std::move(copy), static_cast<int>(at.index) + 1);
}

std::string MoveUiElement(UiLayout& layout, const std::string& path, const std::string& parentPath, int index,
                          const UiEditSpace* space)
{
    if (path == parentPath || IsUiPathInside(parentPath, path))
        return {};
    const Location at = Locate(layout, path);
    if (!at || !ChildrenOf(layout, parentPath) || DepthOfPath(parentPath) + Depth(at.Element()) > kMaxUiDepth)
        return {};

    std::optional<UiRect> before;
    if (space && UiParentPath(path) != parentPath)
    {
        const UiSolved solved = SolveUiLayout(layout, space->screen, space->fonts, space->images);
        for (const UiBox& box : solved.boxes)
            if (box.element == &at.Element())
                before = box.rect;
    }

    // Out first: the path of the new parent does not change by that.
    UiElement element = std::move(at.Element());
    at.siblings->erase(at.siblings->begin() + static_cast<std::ptrdiff_t>(at.index));
    const std::string moved = AddUiElement(layout, parentPath, std::move(element), index);
    if (before)
    {
        const UiSolved solved = SolveUiLayout(layout, space->screen, space->fonts, space->images);
        UiElement* now = FindUiElement(layout, moved);
        for (size_t i = 0; i < solved.boxes.size(); ++i)
            if (solved.boxes[i].element == now)
            {
                PlaceUiElement(*now, UiParentArea(solved, i), *before, now->x.mode == UiSizeMode::Percent,
                               now->y.mode == UiSizeMode::Percent);
                break;
            }
    }
    return moved;
}

bool OrderUiElement(UiLayout& layout, const std::string& path, UiOrder order)
{
    const Location at = Locate(layout, path);
    if (!at)
        return false;
    const size_t last = at.siblings->size() - 1u;
    size_t to = at.index;
    switch (order)
    {
    case UiOrder::Front:    to = last; break;
    case UiOrder::Forward:  to = std::min(at.index + 1u, last); break;
    case UiOrder::Backward: to = at.index > 0u ? at.index - 1u : 0u; break;
    case UiOrder::Back:     to = 0u; break;
    }
    const auto begin = at.siblings->begin();
    const auto from = static_cast<std::ptrdiff_t>(at.index);
    const auto target = static_cast<std::ptrdiff_t>(to);
    if (target > from)
        std::rotate(begin + from, begin + from + 1, begin + target + 1);
    else
        std::rotate(begin + target, begin + from, begin + from + 1);
    return true;
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------
UiRect UiParentArea(const UiSolved& solved, size_t box)
{
    const int32_t parent = solved.boxes[box].parent;
    if (parent < 0)
        return solved.canvas.area;
    const UiBox& p = solved.boxes[static_cast<size_t>(parent)];
    return UiInnerRect(*p.element, p.rect);
}

void PlaceUiAxis(UiAxis& axis, float parentStart, float parentLength, float start, float length, bool resize)
{
    if (resize)
    {
        if (axis.mode == UiSizeMode::Content)
            axis.mode = UiSizeMode::Fixed;
        if (axis.mode == UiSizeMode::Fixed)
            axis.size = length;
        else if (axis.mode == UiSizeMode::Percent && parentLength > 0.f)
            axis.size = length / parentLength * 100.f;
    }
    if (axis.mode == UiSizeMode::Stretch)
    {
        axis.marginStart = start - parentStart;
        axis.marginEnd = parentStart + parentLength - (start + length);
        return;
    }
    switch (axis.anchor)
    {
    case UiAnchor::Start:  axis.offset = start - parentStart; break;
    case UiAnchor::Center: axis.offset = start + length * 0.5f - (parentStart + parentLength * 0.5f); break;
    case UiAnchor::End:    axis.offset = parentStart + parentLength - (start + length); break;
    }
}

void PlaceUiElement(UiElement& element, const UiRect& parentArea, const UiRect& rect, bool resizeX, bool resizeY)
{
    PlaceUiAxis(element.x, parentArea.x, parentArea.width, rect.x, rect.width, resizeX);
    PlaceUiAxis(element.y, parentArea.y, parentArea.height, rect.y, rect.height, resizeY);
}

void NudgeUiElement(UiElement& element, float dx, float dy)
{
    const auto nudge = [](UiAxis& axis, float distance) {
        if (axis.mode == UiSizeMode::Stretch)
        {
            axis.marginStart += distance;
            axis.marginEnd -= distance;
        }
        else
            axis.offset += axis.anchor == UiAnchor::End ? -distance : distance;
    };
    nudge(element.x, dx);
    nudge(element.y, dy);
}

void SetUiAnchor(UiAxis& axis, UiAnchor anchor, float parentStart, float parentLength, float start, float length)
{
    axis.anchor = anchor;
    if (axis.mode != UiSizeMode::Stretch)
        PlaceUiAxis(axis, parentStart, parentLength, start, length, false);
}

void SetUiSizeMode(UiAxis& axis, UiSizeMode mode, float parentLength, float length)
{
    if (axis.mode == mode)
        return;
    axis.mode = mode;
    if (mode == UiSizeMode::Fixed)
        axis.size = length;
    else if (mode == UiSizeMode::Percent)
        axis.size = parentLength > 0.f ? length / parentLength * 100.f : 100.f;
    else if (mode == UiSizeMode::Stretch)
        axis.marginStart = axis.marginEnd = 0.f;
}

namespace {

struct Placed
{
    UiElement* element = nullptr;
    UiRect rect;
    UiRect area;   // of the parent
};

// The shown ones of the topmost elements, in the order of paths.
std::vector<Placed> FindPlaced(UiLayout& layout, const std::vector<std::string>& paths, const UiEditSpace& space)
{
    const UiSolved solved = SolveUiLayout(layout, space.screen, space.fonts, space.images);
    std::vector<Placed> placed;
    for (const std::string& path : UiTopmostPaths(layout, paths))
    {
        UiElement* element = FindUiElement(layout, path);
        for (size_t i = 0; i < solved.boxes.size(); ++i)
            if (solved.boxes[i].element == element)
                placed.push_back({element, solved.boxes[i].rect, UiParentArea(solved, i)});
    }
    return placed;
}

UiAxis& AxisOf(const Placed& p, bool horizontal) { return horizontal ? p.element->x : p.element->y; }
float StartOf(const UiRect& r, bool horizontal) { return horizontal ? r.x : r.y; }
float LengthOf(const UiRect& r, bool horizontal) { return horizontal ? r.width : r.height; }

void PlaceOnAxis(const Placed& p, bool horizontal, float start, float length, bool resize)
{
    PlaceUiAxis(AxisOf(p, horizontal), StartOf(p.area, horizontal), LengthOf(p.area, horizontal), start, length, resize);
}

} // namespace

bool AlignUiElements(UiLayout& layout, const std::vector<std::string>& paths, UiAlign align, const UiEditSpace& space)
{
    const std::vector<Placed> placed = FindPlaced(layout, paths, space);
    if (placed.empty())
        return false;
    const bool horizontal = align <= UiAlign::Right;
    const int which = static_cast<int>(align) % 3;   // start, middle, end
    if (placed.size() == 1u)
    {
        UiAxis& axis = AxisOf(placed[0], horizontal);
        axis.anchor = static_cast<UiAnchor>(which);
        axis.offset = 0.f;
        return true;
    }
    const UiRect& reference = placed.back().rect;
    const float factor = static_cast<float>(which) * 0.5f;
    const float line = StartOf(reference, horizontal) + LengthOf(reference, horizontal) * factor;
    for (size_t i = 0; i + 1u < placed.size(); ++i)
    {
        const float length = LengthOf(placed[i].rect, horizontal);
        PlaceOnAxis(placed[i], horizontal, line - length * factor, length, false);
    }
    return true;
}

bool DistributeUiElements(UiLayout& layout, const std::vector<std::string>& paths, UiDirection direction,
                          const UiEditSpace& space)
{
    std::vector<Placed> placed = FindPlaced(layout, paths, space);
    if (placed.size() < 3u)
        return false;
    const bool horizontal = direction == UiDirection::Horizontal;
    const auto middle = [&](const Placed& p) { return StartOf(p.rect, horizontal) + LengthOf(p.rect, horizontal) * 0.5f; };
    std::stable_sort(placed.begin(), placed.end(), [&](const Placed& a, const Placed& b) { return middle(a) < middle(b); });
    const float last = StartOf(placed.back().rect, horizontal) + LengthOf(placed.back().rect, horizontal);
    float used = 0.f;
    for (const Placed& p : placed)
        used += LengthOf(p.rect, horizontal);
    float start = StartOf(placed.front().rect, horizontal);
    const float gap = (last - start - used) / static_cast<float>(placed.size() - 1u);
    for (size_t i = 0; i + 1u < placed.size(); ++i)
    {
        const float length = LengthOf(placed[i].rect, horizontal);
        if (i > 0u)
            PlaceOnAxis(placed[i], horizontal, start, length, false);
        start += length + gap;
    }
    return true;
}

bool MatchUiSizes(UiLayout& layout, const std::vector<std::string>& paths, UiDirection direction, const UiEditSpace& space)
{
    const std::vector<Placed> placed = FindPlaced(layout, paths, space);
    if (placed.size() < 2u)
        return false;
    const bool horizontal = direction == UiDirection::Horizontal;
    const float length = LengthOf(placed.back().rect, horizontal);
    for (size_t i = 0; i + 1u < placed.size(); ++i)
    {
        // The anchored side stays where it is.
        const Placed& p = placed[i];
        const float factor = static_cast<float>(AxisOf(p, horizontal).anchor) * 0.5f;
        PlaceOnAxis(p, horizontal, StartOf(p.rect, horizontal) + (LengthOf(p.rect, horizontal) - length) * factor, length, true);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Operations in JSON
// ---------------------------------------------------------------------------
namespace {

template<typename T, size_t N>
using Choices = std::array<std::pair<const char*, T>, N>;

constexpr Choices<UiElementType, 6> kTypes{{{"panel", UiElementType::Panel}, {"text", UiElementType::Text},
                                            {"image", UiElementType::Image}, {"bar", UiElementType::Bar},
                                            {"button", UiElementType::Button}, {"textField", UiElementType::TextField}}};
constexpr Choices<UiOrder, 4> kOrders{{{"front", UiOrder::Front}, {"forward", UiOrder::Forward},
                                       {"backward", UiOrder::Backward}, {"back", UiOrder::Back}}};
constexpr Choices<UiAlign, 6> kAligns{{{"left", UiAlign::Left}, {"center", UiAlign::CenterX}, {"right", UiAlign::Right},
                                       {"top", UiAlign::Top}, {"middle", UiAlign::CenterY}, {"bottom", UiAlign::Bottom}}};
constexpr Choices<UiDirection, 2> kDirections{{{"horizontal", UiDirection::Horizontal}, {"vertical", UiDirection::Vertical}}};
constexpr Choices<UiDirection, 2> kSides{{{"width", UiDirection::Horizontal}, {"height", UiDirection::Vertical}}};

class Operations
{
public:
    Operations(UiLayout& layout, const UiEditSpace& space, std::vector<std::string>& created, std::string& error)
        : m_layout(layout), m_space(space), m_created(created), m_error(error) {}

    bool Apply(const JsonValue& op)
    {
        const JsonValue* kind = op.IsObject() ? op.Get("op") : nullptr;
        if (!kind || !kind->IsString())
            return Fail("'op' is missing");
        const std::string& name = kind->AsString();
        if (name == "add")        return Add(op);
        if (name == "set")        return Set(op);
        if (name == "remove")     return Remove(op);
        if (name == "rename")     return Rename(op);
        if (name == "move")       return Move(op);
        if (name == "duplicate")  return Duplicate(op);
        if (name == "order")      return Order(op);
        if (name == "align")      return Align(op);
        if (name == "distribute") return Distribute(op);
        if (name == "same_size")  return SameSize(op);
        if (name == "layout")     return Layout(op);
        return Fail("unknown op '" + name + "' (add, set, remove, rename, move, duplicate, order, align, distribute, same_size, layout)");
    }

private:
    bool Fail(std::string message)
    {
        m_error = std::move(message);
        return false;
    }

    // Catches misspelled arguments, which would otherwise do nothing.
    bool Only(const JsonValue& op, std::initializer_list<std::string_view> keys)
    {
        for (const auto& entry : op.objectVal)
            if (entry.first != "op" && std::find(keys.begin(), keys.end(), entry.first) == keys.end())
                return Fail("unknown argument '" + entry.first + "'");
        return true;
    }

    bool Resolve(const JsonValue& value, std::string& path)
    {
        if (!value.IsString())
            return Fail("an element is named by its path, for example \"Health/HealthBar\"");
        path = ResolveUiPath(m_layout, value.AsString());
        return !path.empty() || Fail("element '" + value.AsString() + "' does not exist or the name is not unique (use its path)");
    }

    bool Element(const JsonValue& op, std::string& path)
    {
        const JsonValue* value = op.Get("element");
        return value ? Resolve(*value, path) : Fail("'element' is missing");
    }

    bool Elements(const JsonValue& op, std::vector<std::string>& paths)
    {
        const JsonValue* list = op.Get("elements");
        if (!list || !list->IsArray() || list->arrayVal.empty())
            return Fail("'elements' (a list of paths) is missing");
        for (const JsonValue& value : list->arrayVal)
            if (!Resolve(value, paths.emplace_back()))
                return false;
        return true;
    }

    // "" or missing = top level
    bool Parent(const JsonValue& op, std::string& path)
    {
        const JsonValue* value = op.Get("parent");
        return !value || (value->IsString() && value->AsString().empty()) || Resolve(*value, path);
    }

    bool Index(const JsonValue& op, int& index)
    {
        const JsonValue* value = op.Get("index");
        if (!value)
            return true;
        if (!value->IsNumber() || value->numVal < 0.0 || value->numVal > 100000.0)
            return Fail("'index' is a number from 0 (0 = behind its siblings)");
        index = value->AsInt();
        return true;
    }

    bool Name(const JsonValue& op, std::string& out)
    {
        const JsonValue* value = op.Get("name");
        if (!value || !value->IsString() || value->AsString().empty())
            return Fail("'name' is missing");
        out = value->AsString();
        return true;
    }

    template<typename T, size_t N>
    bool Choice(const JsonValue& op, const char* key, const Choices<T, N>& choices, T& out)
    {
        std::string names;
        const JsonValue* value = op.Get(key);
        for (const auto& [name, candidate] : choices)
        {
            if (value && value->IsString() && value->AsString() == name)
            {
                out = candidate;
                return true;
            }
            names += (names.empty() ? "" : ", ") + std::string(name);
        }
        return Fail(std::string("'") + key + "' is one of: " + names);
    }

    bool GiveName(std::string& path, const std::string& name)
    {
        path = RenameUiElement(m_layout, path, name);
        return path == Join(UiParentPath(path), name) || Fail("the name '" + name + "' is taken by a sibling or not usable");
    }

    bool Add(const JsonValue& op)
    {
        std::string parent;
        int index = -1;
        UiElementType type = UiElementType::Panel;
        if (!Only(op, {"type", "name", "parent", "index", "fields"}) || !Choice(op, "type", kTypes, type) ||
            !Parent(op, parent) || !Index(op, index))
            return false;
        UiElement element = MakeUiElement(type);
        const JsonValue* fields = op.Get("fields");
        if (fields && !ApplyFields(*fields, element))
            return false;
        std::string path = AddUiElement(m_layout, parent, std::move(element), index);
        if (path.empty())
            return Fail("elements are nested too deeply");
        std::string name;
        if (op.Get("name") && (!Name(op, name) || !GiveName(path, name)))
            return false;
        m_created.push_back(path);
        return true;
    }

    bool ApplyFields(const JsonValue& fields, UiElement& element)
    {
        const bool plain = IsPlainButton(element);
        if (!ApplyUiFields(fields, element, m_error))
            return false;
        if (plain && !element.image.path.empty())
            LightenPictureButton(element);
        return true;
    }

    // One or several elements get the same values.
    bool Set(const JsonValue& op)
    {
        std::vector<std::string> paths;
        if (!Only(op, {"element", "elements", "fields"}) ||
            !(op.Get("elements") ? Elements(op, paths) : Element(op, paths.emplace_back())))
            return false;
        const JsonValue* fields = op.Get("fields");
        if (!fields)
            return Fail("'fields' is missing");
        for (const std::string& path : paths)
            if (!ApplyFields(*fields, *FindUiElement(m_layout, path)))
                return false;
        return true;
    }

    bool Remove(const JsonValue& op)
    {
        std::string path;
        return Only(op, {"element"}) && Element(op, path) && RemoveUiElement(m_layout, path);
    }

    bool Rename(const JsonValue& op)
    {
        std::string path, name;
        return Only(op, {"element", "name"}) && Element(op, path) && Name(op, name) && GiveName(path, name);
    }

    bool Move(const JsonValue& op)
    {
        std::string path, parent;
        int index = -1;
        if (!Only(op, {"element", "parent", "index", "keepPlace"}) || !Element(op, path) || !Parent(op, parent) || !Index(op, index))
            return false;
        const JsonValue* keep = op.Get("keepPlace");
        if (keep && !keep->IsBool())
            return Fail("'keepPlace' is true or false");
        return !MoveUiElement(m_layout, path, parent, index, !keep || keep->AsBool() ? &m_space : nullptr).empty() ||
               Fail("'" + path + "' cannot be moved into itself or that deep");
    }

    bool Duplicate(const JsonValue& op)
    {
        std::string path, name;
        if (!Only(op, {"element", "name"}) || !Element(op, path))
            return false;
        path = DuplicateUiElement(m_layout, path);
        if (op.Get("name") && (!Name(op, name) || !GiveName(path, name)))
            return false;
        m_created.push_back(path);
        return true;
    }

    bool Order(const JsonValue& op)
    {
        std::string path;
        UiOrder order = UiOrder::Front;
        return Only(op, {"element", "to"}) && Element(op, path) && Choice(op, "to", kOrders, order) &&
               OrderUiElement(m_layout, path, order);
    }

    bool Align(const JsonValue& op)
    {
        std::vector<std::string> paths;
        UiAlign align = UiAlign::Left;
        return Only(op, {"elements", "to"}) && Elements(op, paths) && Choice(op, "to", kAligns, align) &&
               (AlignUiElements(m_layout, paths, align, m_space) || Fail("hidden elements cannot be aligned"));
    }

    bool Distribute(const JsonValue& op)
    {
        std::vector<std::string> paths;
        UiDirection direction = UiDirection::Horizontal;
        return Only(op, {"elements", "direction"}) && Elements(op, paths) && Choice(op, "direction", kDirections, direction) &&
               (DistributeUiElements(m_layout, paths, direction, m_space) || Fail("distribute needs at least three shown elements"));
    }

    bool SameSize(const JsonValue& op)
    {
        std::vector<std::string> paths;
        UiDirection direction = UiDirection::Horizontal;
        return Only(op, {"elements", "side"}) && Elements(op, paths) && Choice(op, "side", kSides, direction) &&
               (MatchUiSizes(m_layout, paths, direction, m_space) || Fail("same_size needs at least two shown elements"));
    }

    bool Layout(const JsonValue& op)
    {
        const JsonValue* limit = op.Get("limitAspect");
        const JsonValue* cancel = op.Get("cancelEvent");
        if (!Only(op, {"limitAspect", "cancelEvent"}))
            return false;
        if ((!limit && !cancel) || (limit && !limit->IsBool()) || (cancel && !cancel->IsString()))
            return Fail("'limitAspect' is true or false, 'cancelEvent' a name");
        if (limit) m_layout.limitAspect = limit->AsBool();
        if (cancel) m_layout.cancelEvent = cancel->AsString();
        return true;
    }

    UiLayout& m_layout;
    const UiEditSpace& m_space;
    std::vector<std::string>& m_created;
    std::string& m_error;
};

} // namespace

bool ApplyUiOperations(UiLayout& layout, const JsonValue& operations, const UiEditSpace& space,
                       std::vector<std::string>& created, std::string& error)
{
    created.clear();
    error.clear();
    if (!operations.IsArray())
    {
        error = "'operations' is a list";
        return false;
    }
    UiLayout work = layout;
    (void)MakeUiNamesUnique(work);
    Operations run(work, space, created, error);
    for (size_t i = 0; i < operations.arrayVal.size(); ++i)
        if (!run.Apply(operations.arrayVal[i]))
        {
            error = "operation " + std::to_string(i + 1u) + ": " + error;
            created.clear();
            return false;
        }
    layout = std::move(work);
    return true;
}

} // namespace engine::addons::ui
