#include "addons/ui/UiLayout.hpp"

#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiImageLibrary.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace engine::addons::ui {

using serialization::JsonValue;
using serialization::JsonWriter;

std::array<math::Vec4, 4> UiFill::Corners() const noexcept
{
    switch (mode)
    {
    case UiFillMode::Solid:      return {colors[0], colors[0], colors[0], colors[0]};
    case UiFillMode::Horizontal: return {colors[0], colors[1], colors[0], colors[1]};
    case UiFillMode::Vertical:   return {colors[0], colors[0], colors[1], colors[1]};
    case UiFillMode::Corners:    break;
    }
    return colors;
}

// ---------------------------------------------------------------------------
// File format
// ---------------------------------------------------------------------------
namespace {

constexpr float kMaxUnits = 100000.f;

template<typename T, size_t N>
using Names = std::array<std::pair<const char*, T>, N>;

constexpr Names<UiElementType, 6> kTypes{{{"panel", UiElementType::Panel}, {"text", UiElementType::Text},
                                          {"image", UiElementType::Image}, {"bar", UiElementType::Bar},
                                          {"button", UiElementType::Button}, {"textField", UiElementType::TextField}}};
constexpr Names<UiBarDirection, 4> kBarDirections{{{"right", UiBarDirection::Right}, {"left", UiBarDirection::Left},
                                                   {"up", UiBarDirection::Up}, {"down", UiBarDirection::Down}}};
constexpr Names<UiAnchor, 3> kAnchorsX{{{"left", UiAnchor::Start}, {"center", UiAnchor::Center}, {"right", UiAnchor::End}}};
constexpr Names<UiAnchor, 3> kAnchorsY{{{"top", UiAnchor::Start}, {"center", UiAnchor::Center}, {"bottom", UiAnchor::End}}};
constexpr Names<UiSizeMode, 4> kSizeModes{{{"fixed", UiSizeMode::Fixed}, {"percent", UiSizeMode::Percent},
                                           {"stretch", UiSizeMode::Stretch}, {"content", UiSizeMode::Content}}};
constexpr Names<UiFillMode, 4> kFillModes{{{"solid", UiFillMode::Solid}, {"horizontal", UiFillMode::Horizontal},
                                           {"vertical", UiFillMode::Vertical}, {"corners", UiFillMode::Corners}}};
constexpr Names<UiTextFit, 3> kTextFits{{{"overflow", UiTextFit::Overflow}, {"ellipsis", UiTextFit::Ellipsis},
                                         {"shrink", UiTextFit::Shrink}}};

template<typename T, size_t N>
void ReadName(const JsonValue& v, const char* key, const Names<T, N>& names, T& out)
{
    if (const JsonValue* n = v.Get(key); n && n->IsString())
        for (const auto& [name, value] : names)
            if (n->AsString() == name)
                out = value;
}

template<typename T, size_t N>
const char* NameOf(const Names<T, N>& names, T value)
{
    for (const auto& [name, candidate] : names)
        if (candidate == value)
            return name;
    return names[0].first;
}

void ReadNumber(const JsonValue& v, const char* key, float& out, float low = -kMaxUnits, float high = kMaxUnits)
{
    if (const JsonValue* n = v.Get(key); n && n->IsNumber() && std::isfinite(n->numVal))
        out = static_cast<float>(std::clamp(n->numVal, static_cast<double>(low), static_cast<double>(high)));
}

void ReadFlag(const JsonValue& v, const char* key, bool& out)
{
    if (const JsonValue* n = v.Get(key); n && n->IsBool())
        out = n->AsBool();
}

void ReadText(const JsonValue& v, const char* key, std::string& out)
{
    if (const JsonValue* n = v.Get(key); n && n->IsString())
        out = n->AsString();
}

// "#RRGGBB" or "#RRGGBBAA"
bool ParseColor(const JsonValue& v, math::Vec4& out)
{
    if (!v.IsString())
        return false;
    const std::string& s = v.AsString();
    if ((s.size() != 7u && s.size() != 9u) || s[0] != '#' ||
        s.find_first_not_of("0123456789abcdefABCDEF", 1u) != std::string::npos)
        return false;
    uint32_t value = static_cast<uint32_t>(std::strtoul(s.c_str() + 1, nullptr, 16));
    if (s.size() == 7u)
        value = (value << 8u) | 0xFFu;
    const auto channel = [&](uint32_t shift) { return static_cast<float>((value >> shift) & 0xFFu) / 255.f; };
    out = math::Vec4{channel(24u), channel(16u), channel(8u), channel(0u)};
    return true;
}

void ReadColor(const JsonValue& v, const char* key, math::Vec4& out)
{
    if (const JsonValue* n = v.Get(key))
        (void)ParseColor(*n, out);
}

std::string ColorText(const math::Vec4& c)
{
    const auto channel = [](float f) { return static_cast<unsigned>(std::lround(std::clamp(f, 0.f, 1.f) * 255.f)); };
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X%02X", channel(c.x), channel(c.y), channel(c.z), channel(c.w));
    return buffer;
}

template<size_t N>
void ReadAxis(const JsonValue& parent, const char* key, const Names<UiAnchor, N>& anchors, UiAxis& out)
{
    const JsonValue* v = parent.Get(key);
    if (!v || !v->IsObject())
        return;
    ReadName(*v, "anchor", anchors, out.anchor);
    ReadNumber(*v, "offset", out.offset);
    ReadName(*v, "mode", kSizeModes, out.mode);
    ReadNumber(*v, "size", out.size, 0.f);
    ReadNumber(*v, "min", out.minSize, 0.f);
    ReadNumber(*v, "max", out.maxSize, 0.f);
    ReadNumber(*v, "marginStart", out.marginStart);
    ReadNumber(*v, "marginEnd", out.marginEnd);
}

template<size_t N>
void WriteAxis(JsonWriter& w, const char* key, const Names<UiAnchor, N>& anchors, const UiAxis& a)
{
    w.BeginObject(key);
    w.WriteString("anchor", NameOf(anchors, a.anchor));
    w.WriteFloat("offset", a.offset);
    w.WriteString("mode", NameOf(kSizeModes, a.mode));
    w.WriteFloat("size", a.size);
    if (a.minSize != 0.f) w.WriteFloat("min", a.minSize);
    if (a.maxSize != 0.f) w.WriteFloat("max", a.maxSize);
    if (a.marginStart != 0.f) w.WriteFloat("marginStart", a.marginStart);
    if (a.marginEnd != 0.f) w.WriteFloat("marginEnd", a.marginEnd);
    w.EndObject();
}

void ReadEdges(const JsonValue& parent, const char* key, UiEdges& out, float low = -kMaxUnits)
{
    const JsonValue* v = parent.Get(key);
    if (!v || !v->IsObject())
        return;
    ReadNumber(*v, "left", out.left, low);
    ReadNumber(*v, "top", out.top, low);
    ReadNumber(*v, "right", out.right, low);
    ReadNumber(*v, "bottom", out.bottom, low);
}

void WriteEdges(JsonWriter& w, const char* key, const UiEdges& edges)
{
    if (edges == UiEdges{})
        return;
    w.BeginObject(key);
    w.WriteFloat("left", edges.left);
    w.WriteFloat("top", edges.top);
    w.WriteFloat("right", edges.right);
    w.WriteFloat("bottom", edges.bottom);
    w.EndObject();
}

void ReadFill(const JsonValue& parent, const char* key, UiFill& out)
{
    const JsonValue* v = parent.Get(key);
    if (!v || !v->IsObject())
        return;
    ReadName(*v, "mode", kFillModes, out.mode);
    if (const JsonValue* colors = v->Get("colors"); colors && colors->IsArray())
        for (size_t i = 0; i < std::min(colors->arrayVal.size(), out.colors.size()); ++i)
            (void)ParseColor(colors->At(i), out.colors[i]);
}

void WriteFill(JsonWriter& w, const char* key, const UiFill& fill)
{
    w.BeginObject(key);
    w.WriteString("mode", NameOf(kFillModes, fill.mode));
    w.BeginArray("colors");
    const size_t count = fill.mode == UiFillMode::Solid ? 1u : fill.mode == UiFillMode::Corners ? 4u : 2u;
    for (size_t i = 0; i < count; ++i)
        w.WriteString("", ColorText(fill.colors[i]));
    w.EndArray();
    w.EndObject();
}

bool ReadElement(const JsonValue& v, UiElement& e, int depth, std::string& error)
{
    if (!v.IsObject())
    {
        error = "an element is not an object";
        return false;
    }
    if (depth > kMaxUiDepth)
    {
        error = "elements are nested too deeply";
        return false;
    }
    ReadText(v, "name", e.name);
    ReadName(v, "type", kTypes, e.type);
    ReadFlag(v, "visible", e.visible);
    ReadNumber(v, "opacity", e.opacity, 0.f, 1.f);
    ReadAxis(v, "x", kAnchorsX, e.x);
    ReadAxis(v, "y", kAnchorsY, e.y);
    ReadEdges(v, "padding", e.padding);
    ReadFill(v, "fill", e.fill);
    ReadNumber(v, "cornerRadius", e.cornerRadius, 0.f);
    ReadNumber(v, "borderWidth", e.borderWidth, 0.f);
    ReadColor(v, "borderColor", e.borderColor);
    if (const JsonValue* t = v.Get("text"); t && t->IsObject())
    {
        UiTextStyle& s = e.text;
        ReadText(*t, "text", s.text);
        ReadText(*t, "font", s.font);
        ReadNumber(*t, "size", s.size, 1.f, 2000.f);
        ReadName(*t, "alignX", kAnchorsX, s.alignX);
        ReadName(*t, "alignY", kAnchorsY, s.alignY);
        ReadFlag(*t, "wrap", s.wrap);
        ReadName(*t, "fit", kTextFits, s.fit);
        ReadNumber(*t, "minSize", s.minSize, 1.f, 2000.f);
        ReadNumber(*t, "lineSpacing", s.lineSpacing, 0.1f, 10.f);
        ReadFlag(*t, "fillPerGlyph", s.fillPerGlyph);
        ReadNumber(*t, "outlineWidth", s.outlineWidth, 0.f, 32.f);
        ReadColor(*t, "outlineColor", s.outlineColor);
        ReadNumber(*t, "shadowX", s.shadowOffset.x, -1000.f, 1000.f);
        ReadNumber(*t, "shadowY", s.shadowOffset.y, -1000.f, 1000.f);
        ReadColor(*t, "shadowColor", s.shadowColor);
    }
    if (const JsonValue* i = v.Get("image"); i && i->IsObject())
    {
        ReadText(*i, "path", e.image.path);
        ReadFlag(*i, "keepAspect", e.image.keepAspect);
        ReadEdges(*i, "slice", e.image.slice, 0.f);
    }
    if (const JsonValue* b = v.Get("bar"); b && b->IsObject())
    {
        ReadNumber(*b, "value", e.bar.value, 0.f, 1.f);
        ReadName(*b, "direction", kBarDirections, e.bar.direction);
        ReadFill(*b, "fill", e.bar.fill);
    }
    if (const JsonValue* b = v.Get("button"); b && b->IsObject())
    {
        ReadText(*b, "event", e.button.event);
        ReadFlag(*b, "enabled", e.button.enabled);
        ReadFill(*b, "hover", e.button.hover);
        ReadFill(*b, "pressed", e.button.pressed);
        ReadFill(*b, "disabled", e.button.disabled);
        ReadColor(*b, "textColor", e.button.textColor);
        ReadColor(*b, "disabledTextColor", e.button.disabledTextColor);
    }
    if (const JsonValue* f = v.Get("textField"); f && f->IsObject())
    {
        UiTextFieldStyle& t = e.textField;
        ReadText(*f, "placeholder", t.placeholder);
        ReadColor(*f, "placeholderColor", t.placeholderColor);
        float maxLength = static_cast<float>(t.maxLength);
        ReadNumber(*f, "maxLength", maxLength, 0.f, 100000.f);
        t.maxLength = static_cast<uint32_t>(maxLength);
        ReadFlag(*f, "password", t.password);
        ReadFlag(*f, "numbersOnly", t.numbersOnly);
        ReadColor(*f, "caretColor", t.caretColor);
        ReadColor(*f, "selectionColor", t.selectionColor);
    }
    if (const JsonValue* children = v.Get("children"); children && children->IsArray())
        for (const JsonValue& child : children->arrayVal)
            if (!ReadElement(child, e.children.emplace_back(), depth + 1, error))
                return false;
    return true;
}

void WriteElement(JsonWriter& w, const UiElement& e)
{
    w.BeginObject();
    w.WriteString("name", e.name);
    w.WriteString("type", NameOf(kTypes, e.type));
    w.WriteBool("visible", e.visible);
    if (e.opacity != 1.f) w.WriteFloat("opacity", e.opacity);
    WriteAxis(w, "x", kAnchorsX, e.x);
    WriteAxis(w, "y", kAnchorsY, e.y);
    WriteEdges(w, "padding", e.padding);
    WriteFill(w, "fill", e.fill);
    if (e.type != UiElementType::Text)
    {
        if (e.cornerRadius != 0.f) w.WriteFloat("cornerRadius", e.cornerRadius);
        if (e.borderWidth != 0.f)
        {
            w.WriteFloat("borderWidth", e.borderWidth);
            w.WriteString("borderColor", ColorText(e.borderColor));
        }
    }
    if (UiHasText(e.type))
    {
        const UiTextStyle& s = e.text;
        w.BeginObject("text");
        w.WriteString("text", s.text);
        w.WriteString("font", s.font);
        w.WriteFloat("size", s.size);
        w.WriteString("alignX", NameOf(kAnchorsX, s.alignX));
        w.WriteString("alignY", NameOf(kAnchorsY, s.alignY));
        w.WriteBool("wrap", s.wrap);
        w.WriteString("fit", NameOf(kTextFits, s.fit));
        if (s.fit == UiTextFit::Shrink) w.WriteFloat("minSize", s.minSize);
        if (s.lineSpacing != 1.f) w.WriteFloat("lineSpacing", s.lineSpacing);
        if (s.fillPerGlyph) w.WriteBool("fillPerGlyph", true);
        if (s.outlineWidth != 0.f)
        {
            w.WriteFloat("outlineWidth", s.outlineWidth);
            w.WriteString("outlineColor", ColorText(s.outlineColor));
        }
        if (s.shadowOffset.x != 0.f || s.shadowOffset.y != 0.f)
        {
            w.WriteFloat("shadowX", s.shadowOffset.x);
            w.WriteFloat("shadowY", s.shadowOffset.y);
            w.WriteString("shadowColor", ColorText(s.shadowColor));
        }
        w.EndObject();
    }
    if (e.type == UiElementType::Image || (e.type == UiElementType::Button && !e.image.path.empty()))
    {
        w.BeginObject("image");
        w.WriteString("path", e.image.path);
        w.WriteBool("keepAspect", e.image.keepAspect);
        WriteEdges(w, "slice", e.image.slice);
        w.EndObject();
    }
    if (e.type == UiElementType::Bar)
    {
        w.BeginObject("bar");
        w.WriteFloat("value", e.bar.value);
        w.WriteString("direction", NameOf(kBarDirections, e.bar.direction));
        WriteFill(w, "fill", e.bar.fill);
        w.EndObject();
    }
    if (UiIsControl(e.type))
    {
        w.BeginObject("button");
        w.WriteString("event", e.button.event);
        w.WriteBool("enabled", e.button.enabled);
        WriteFill(w, "hover", e.button.hover);
        WriteFill(w, "pressed", e.button.pressed);
        WriteFill(w, "disabled", e.button.disabled);
        w.WriteString("textColor", ColorText(e.button.textColor));
        w.WriteString("disabledTextColor", ColorText(e.button.disabledTextColor));
        w.EndObject();
    }
    if (e.type == UiElementType::TextField)
    {
        const UiTextFieldStyle& t = e.textField;
        w.BeginObject("textField");
        w.WriteString("placeholder", t.placeholder);
        w.WriteString("placeholderColor", ColorText(t.placeholderColor));
        w.WriteUint("maxLength", t.maxLength);
        w.WriteBool("password", t.password);
        w.WriteBool("numbersOnly", t.numbersOnly);
        w.WriteString("caretColor", ColorText(t.caretColor));
        w.WriteString("selectionColor", ColorText(t.selectionColor));
        w.EndObject();
    }
    if (!e.children.empty())
    {
        w.BeginArray("children");
        for (const UiElement& child : e.children)
            WriteElement(w, child);
        w.EndArray();
    }
    w.EndObject();
}

} // namespace

bool ParseUiLayout(const std::string& json, UiLayout& out, std::string& error)
{
    error.clear();
    const JsonValue root = serialization::JsonParser::Parse(json, error);
    if (!error.empty())
        return false;
    const JsonValue* elements = root.IsObject() ? root.Get("elements") : nullptr;
    if (!elements || !elements->IsArray())
    {
        error = "no UI layout (\"elements\" is missing)";
        return false;
    }
    UiLayout layout;
    ReadFlag(root, "limitAspect", layout.limitAspect);
    ReadText(root, "cancelEvent", layout.cancelEvent);
    for (const JsonValue& value : elements->arrayVal)
        if (!ReadElement(value, layout.elements.emplace_back(), 1, error))
            return false;
    out = std::move(layout);
    return true;
}

namespace {

// Checks of ApplyUiFields.
enum class FieldKind { Flag, Number, Text, Color, Colors, Name, Object };
struct FieldRule
{
    const char* key;
    FieldKind kind;
    std::vector<const char*> names{};   // Name
    std::vector<FieldRule> fields{};    // Object
};

template<typename T, size_t N>
std::vector<const char*> NamesOf(const Names<T, N>& names)
{
    std::vector<const char*> out;
    for (const auto& entry : names)
        out.push_back(entry.first);
    return out;
}

const std::vector<FieldRule>& ElementRules()
{
    using K = FieldKind;
    const auto axis = [](std::vector<const char*> anchors) {
        return std::vector<FieldRule>{{"anchor", K::Name, std::move(anchors)}, {"offset", K::Number},
            {"mode", K::Name, NamesOf(kSizeModes)}, {"size", K::Number}, {"min", K::Number}, {"max", K::Number},
            {"marginStart", K::Number}, {"marginEnd", K::Number}};
    };
    const std::vector<FieldRule> edges{{"left", K::Number}, {"top", K::Number}, {"right", K::Number}, {"bottom", K::Number}};
    const std::vector<FieldRule> fill{{"mode", K::Name, NamesOf(kFillModes)}, {"colors", K::Colors}};
    static const std::vector<FieldRule> rules{
        {"visible", K::Flag}, {"opacity", K::Number},
        {"x", K::Object, {}, axis(NamesOf(kAnchorsX))},
        {"y", K::Object, {}, axis(NamesOf(kAnchorsY))},
        {"padding", K::Object, {}, edges},
        {"fill", K::Object, {}, fill},
        {"cornerRadius", K::Number}, {"borderWidth", K::Number}, {"borderColor", K::Color},
        {"text", K::Object, {}, {{"text", K::Text}, {"font", K::Text}, {"size", K::Number},
            {"alignX", K::Name, NamesOf(kAnchorsX)}, {"alignY", K::Name, NamesOf(kAnchorsY)}, {"wrap", K::Flag},
            {"fit", K::Name, NamesOf(kTextFits)}, {"minSize", K::Number}, {"lineSpacing", K::Number},
            {"fillPerGlyph", K::Flag}, {"outlineWidth", K::Number}, {"outlineColor", K::Color},
            {"shadowX", K::Number}, {"shadowY", K::Number}, {"shadowColor", K::Color}}},
        {"image", K::Object, {}, {{"path", K::Text}, {"keepAspect", K::Flag}, {"slice", K::Object, {}, edges}}},
        {"bar", K::Object, {}, {{"value", K::Number}, {"direction", K::Name, NamesOf(kBarDirections)}, {"fill", K::Object, {}, fill}}},
        {"button", K::Object, {}, {{"event", K::Text}, {"enabled", K::Flag}, {"hover", K::Object, {}, fill},
            {"pressed", K::Object, {}, fill}, {"disabled", K::Object, {}, fill}, {"textColor", K::Color},
            {"disabledTextColor", K::Color}}},
        {"textField", K::Object, {}, {{"placeholder", K::Text}, {"placeholderColor", K::Color}, {"maxLength", K::Number},
            {"password", K::Flag}, {"numbersOnly", K::Flag}, {"caretColor", K::Color}, {"selectionColor", K::Color}}}};
    return rules;
}

bool CheckFields(const JsonValue& v, const std::vector<FieldRule>& rules, const std::string& where, std::string& error)
{
    const auto list = [](std::string& out, const char* name) { out += (out.empty() ? "" : ", ") + std::string(name); };
    if (!v.IsObject())
    {
        error = (where.empty() ? std::string("fields") : where) + ": an object is expected";
        return false;
    }
    for (const auto& entry : v.objectVal)
    {
        const JsonValue& value = entry.second;
        const std::string name = where.empty() ? entry.first : where + "." + entry.first;
        const auto rule = std::find_if(rules.begin(), rules.end(), [&](const FieldRule& r) { return entry.first == r.key; });
        if (rule == rules.end())
        {
            std::string known;
            for (const FieldRule& r : rules)
                list(known, r.key);
            error = "unknown field '" + name + "' (known: " + known + ")";
            return false;
        }
        math::Vec4 color;
        const auto isColor = [&](const JsonValue& c) { return ParseColor(c, color); };
        std::string expected;
        switch (rule->kind)
        {
        case FieldKind::Flag:   if (!value.IsBool()) expected = "true or false"; break;
        case FieldKind::Number: if (!value.IsNumber()) expected = "a number"; break;
        case FieldKind::Text:   if (!value.IsString()) expected = "text"; break;
        case FieldKind::Color:  if (!isColor(value)) expected = "a color like #RRGGBB or #RRGGBBAA"; break;
        case FieldKind::Colors:
            if (!value.IsArray() || value.arrayVal.empty() || value.arrayVal.size() > 4u ||
                !std::all_of(value.arrayVal.begin(), value.arrayVal.end(), isColor))
                expected = "a list of one to four colors like #RRGGBBAA";
            break;
        case FieldKind::Name:
            if (!value.IsString() || std::none_of(rule->names.begin(), rule->names.end(),
                                                  [&](const char* n) { return value.AsString() == n; }))
            {
                for (const char* n : rule->names)
                    list(expected, n);
                expected = "one of " + expected;
            }
            break;
        case FieldKind::Object:
            if (!CheckFields(value, rule->fields, name, error))
                return false;
            break;
        }
        if (!expected.empty())
        {
            error = name + ": expected is " + expected;
            return false;
        }
    }
    return true;
}

} // namespace

bool ApplyUiFields(const JsonValue& fields, UiElement& element, std::string& error)
{
    return CheckFields(fields, ElementRules(), {}, error) && ReadElement(fields, element, 1, error);
}

std::string WriteUiLayout(const UiLayout& layout)
{
    JsonWriter w(true);
    w.BeginObject();
    w.WriteUint("version", 1u);
    w.WriteBool("limitAspect", layout.limitAspect);
    if (!layout.cancelEvent.empty()) w.WriteString("cancelEvent", layout.cancelEvent);
    w.BeginArray("elements");
    for (const UiElement& element : layout.elements)
        WriteElement(w, element);
    w.EndArray();
    w.EndObject();
    return w.GetString();
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
namespace {

constexpr const char* kEllipsis = "\xE2\x80\xA6";
constexpr float kFitTolerance = 0.01f;   // units; a text in its own size must count as fitting

const text::FontFace& FaceFor(uint32_t codepoint, const text::FontFace& face, const text::FontFace* fallback)
{
    return !fallback || fallback == &face || face.HasGlyph(codepoint) ? face : *fallback;
}

// Tabs become four spaces, carriage returns vanish.
std::string CleanText(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text)
    {
        if (c == '\t') out += "    ";
        else if (c != '\r') out += c;
    }
    return out;
}

void TrimRight(std::string& line)
{
    while (!line.empty() && line.back() == ' ')
        line.pop_back();
}

struct TextFaces
{
    const text::FontFace* face = nullptr;
    const text::FontFace* fallback = nullptr;
    [[nodiscard]] float Measure(std::string_view s, float size) const { return MeasureUiText(s, *face, fallback, size); }
};

// Appends one paragraph, broken at spaces; words wider than the line are split.
void WrapParagraph(std::string_view paragraph, const TextFaces& faces, float size, float maxWidth,
                   std::vector<std::string>& lines)
{
    std::string line;
    size_t i = 0;
    while (i < paragraph.size())
    {
        // Next word with the spaces in front of it.
        size_t end = i;
        while (end < paragraph.size() && paragraph[end] == ' ') ++end;
        const size_t wordStart = end;
        while (end < paragraph.size() && paragraph[end] != ' ') ++end;
        const std::string candidate = line + std::string(paragraph.substr(i, end - i));
        if (faces.Measure(candidate, size) <= maxWidth + kFitTolerance || wordStart == end)
        {
            line = candidate;
            i = end;
            continue;
        }
        if (line.find_first_not_of(' ') != std::string::npos)
        {
            TrimRight(line);
            lines.push_back(std::move(line));
            line.clear();
            i = wordStart;
            continue;
        }
        // A single word too wide for the line: as many characters as fit, at least one.
        line.clear();
        size_t cut = wordStart;
        while (cut < end)
        {
            size_t next = cut;
            (void)text::DecodeUtf8(paragraph, next);
            if (cut > wordStart &&
                faces.Measure(paragraph.substr(wordStart, next - wordStart), size) > maxWidth + kFitTolerance)
                break;
            cut = next;
        }
        if (cut >= end)
            line = paragraph.substr(wordStart, end - wordStart);
        else
            lines.emplace_back(paragraph.substr(wordStart, cut - wordStart));
        i = cut;
    }
    TrimRight(line);
    lines.push_back(std::move(line));
}

std::vector<std::string> BreakLines(const std::string& text, const TextFaces& faces, float size, float maxWidth, bool wrap)
{
    std::vector<std::string> lines;
    size_t start = 0;
    for (;;)
    {
        const size_t end = text.find('\n', start);
        const std::string_view paragraph =
            std::string_view(text).substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (wrap && maxWidth > 0.f)
            WrapParagraph(paragraph, faces, size, maxWidth, lines);
        else
            lines.emplace_back(paragraph);
        if (end == std::string::npos)
            return lines;
        start = end + 1u;
    }
}

float BlockHeight(size_t lineCount, float size, float lineAdvance)
{
    return lineCount == 0u ? 0.f : size + static_cast<float>(lineCount - 1u) * lineAdvance;
}

// The line with "..." at its end, shortened until it fits.
std::string WithEllipsis(std::string line, const TextFaces& faces, float size, float maxWidth)
{
    for (;;)
    {
        TrimRight(line);
        std::string candidate = line + kEllipsis;
        if (line.empty() || maxWidth <= 0.f || faces.Measure(candidate, size) <= maxWidth + kFitTolerance)
            return candidate;
        size_t last = line.size() - 1u;   // start of the last character
        while (last > 0u && (static_cast<uint8_t>(line[last]) & 0xC0u) == 0x80u)
            --last;
        line.resize(last);
    }
}

} // namespace

float MeasureUiText(std::string_view utf8, const text::FontFace& face, const text::FontFace* fallback, float size)
{
    float width = 0.f;
    uint32_t previous = 0u;
    const text::FontFace* previousFace = nullptr;
    size_t index = 0;
    while (index < utf8.size())
    {
        const uint32_t codepoint = text::DecodeUtf8(utf8, index);
        const text::FontFace& used = FaceFor(codepoint, face, fallback);
        if (previousFace == &used)
            width += used.Kerning(previous, codepoint);
        width += used.Advance(codepoint);
        previous = codepoint;
        previousFace = &used;
    }
    return width * size;
}

UiTextBlock LayoutUiText(const UiTextStyle& style, text::FontLibrary& fonts, float maxWidth, float maxHeight)
{
    UiTextBlock block;
    block.size = style.size;
    const TextFaces faces{fonts.Get(style.font), fonts.Default()};
    if (!faces.face || style.text.empty())
        return block;
    const std::string text = CleanText(style.text);
    const float spacing = faces.face->LineHeight() * style.lineSpacing;

    std::vector<std::string> lines;
    const auto layoutAt = [&](float size) {
        lines = BreakLines(text, faces, size, maxWidth, style.wrap);
        float width = 0.f;
        for (const std::string& line : lines)
            width = std::max(width, faces.Measure(line, size));
        block.size = size;
        block.width = width;
        block.height = BlockHeight(lines.size(), size, size * spacing);
        return (maxWidth <= 0.f || width <= maxWidth + kFitTolerance) &&
               (maxHeight <= 0.f || block.height <= maxHeight + kFitTolerance);
    };
    bool fits = layoutAt(style.size);

    if (!fits && style.fit == UiTextFit::Shrink && style.minSize < style.size)
    {
        float low = style.minSize, high = style.size;
        if (layoutAt(low))
        {
            for (int i = 0; i < 12; ++i)
            {
                const float middle = 0.5f * (low + high);
                (layoutAt(middle) ? low : high) = middle;
            }
            fits = layoutAt(low);
        }
    }
    else if (!fits && style.fit == UiTextFit::Ellipsis)
    {
        size_t count = lines.size();
        if (maxHeight > 0.f)
            while (count > 1u && BlockHeight(count, block.size, block.size * spacing) > maxHeight + kFitTolerance)
                --count;
        const bool linesCut = count < lines.size();
        lines.resize(count);
        block.width = 0.f;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const bool tooWide = maxWidth > 0.f && faces.Measure(lines[i], block.size) > maxWidth + kFitTolerance;
            if (tooWide || (linesCut && i + 1u == lines.size()))
                lines[i] = WithEllipsis(std::move(lines[i]), faces, block.size, maxWidth);
            block.width = std::max(block.width, faces.Measure(lines[i], block.size));
        }
        block.height = BlockHeight(lines.size(), block.size, block.size * spacing);
    }
    block.truncated = !fits;

    float y = 0.f;
    for (std::string& line : lines)
    {
        UiTextLine& out = block.lines.emplace_back();
        out.width = faces.Measure(line, block.size);
        out.text = std::move(line);
        out.x = style.alignX == UiAnchor::Start ? 0.f
              : (block.width - out.width) * (style.alignX == UiAnchor::Center ? 0.5f : 1.f);
        out.y = y;
        y += block.size * spacing;
    }
    return block;
}

// ---------------------------------------------------------------------------
// Text fields
// ---------------------------------------------------------------------------
namespace {

constexpr const char* kPasswordDot = "\xE2\x80\xA2";

// What a field shows, measured like its text: content or placeholder, one line.
UiTextStyle FieldStyle(const UiElement& e, bool* placeholder = nullptr)
{
    UiTextStyle style = e.text;
    const bool empty = e.text.text.empty();
    style.text = empty ? e.textField.placeholder : UiShownFieldText(e);
    style.wrap = false;
    style.fit = UiTextFit::Overflow;
    if (placeholder)
        *placeholder = empty && !style.text.empty();
    return style;
}

// Byte offset of a character in UTF-8 text, the end if it has fewer.
size_t ByteOfCharacter(std::string_view utf8, size_t character)
{
    size_t index = 0;
    for (size_t i = 0; i < character && index < utf8.size(); ++i)
        (void)text::DecodeUtf8(utf8, index);
    return index;
}

} // namespace

std::string UiShownFieldText(const UiElement& field)
{
    std::string out;
    const std::string& content = field.text.text;
    size_t index = 0;
    while (index < content.size())
    {
        const size_t start = index;
        (void)text::DecodeUtf8(content, index);
        if (field.textField.password)
            out += kPasswordDot;
        else if (content[start] == '\n' || content[start] == '\r' || content[start] == '\t')
            out += ' ';   // one line; one character each, so positions stay the same
        else
            out.append(content, start, index - start);
    }
    return out;
}

float UiFieldWidthTo(const UiElement& field, text::FontLibrary& fonts, size_t characters)
{
    const text::FontFace* face = fonts.Get(field.text.font);
    if (!face)
        return 0.f;
    const std::string shown = UiShownFieldText(field);
    return MeasureUiText(std::string_view(shown).substr(0, ByteOfCharacter(shown, characters)), *face, fonts.Default(),
                         field.text.size);
}

size_t UiFieldCharAt(const UiElement& field, text::FontLibrary& fonts, float x)
{
    const text::FontFace* face = fonts.Get(field.text.font);
    if (!face)
        return 0u;
    const std::string shown = UiShownFieldText(field);
    size_t index = 0, character = 0, best = 0;
    float previous = 0.f;
    while (index < shown.size())
    {
        (void)text::DecodeUtf8(shown, index);
        const float width = MeasureUiText(std::string_view(shown).substr(0, index), *face, fonts.Default(), field.text.size);
        ++character;
        if (x >= (previous + width) * 0.5f)
            best = character;
        else
            break;
        previous = width;
    }
    return best;
}

// ---------------------------------------------------------------------------
// Solver
// ---------------------------------------------------------------------------
UiRect UiInnerRect(const UiElement& e, const UiRect& r)
{
    return {r.x + e.padding.left, r.y + e.padding.top,
            std::max(r.width - e.padding.left - e.padding.right, 0.f),
            std::max(r.height - e.padding.top - e.padding.bottom, 0.f)};
}

UiCanvas ComputeUiCanvas(const UiScreen& screen, bool limitAspect)
{
    UiCanvas canvas;
    const float width = static_cast<float>(std::max(screen.width, 1u));
    const float height = static_cast<float>(std::max(screen.height, 1u));
    const float referenceWidth = std::max(screen.referenceWidth, 1.f);
    const float referenceHeight = std::max(screen.referenceHeight, 1.f);
    canvas.scale = std::min(width / referenceWidth, height / referenceHeight);
    canvas.width = width / canvas.scale;
    canvas.height = height / canvas.scale;
    canvas.area = {0.f, 0.f, canvas.width, canvas.height};
    if (limitAspect)
        canvas.area = {(canvas.width - referenceWidth) * 0.5f, (canvas.height - referenceHeight) * 0.5f,
                       referenceWidth, referenceHeight};
    return canvas;
}

namespace {

float ClampSize(const UiAxis& axis, float size)
{
    if (axis.maxSize > 0.f) size = std::min(size, axis.maxSize);
    return std::max({size, axis.minSize, 0.f});
}

class Solver
{
public:
    Solver(text::FontLibrary& fonts, UiImageLibrary* images, UiSolved& out) : m_fonts(fonts), m_images(images), m_out(out) {}

    void Place(const UiElement& e, const UiRect& inner, float opacity, int32_t parent)
    {
        if (!e.visible)
            return;
        UiBox box;
        box.element = &e;
        box.parent = parent;
        box.opacity = opacity * e.opacity;
        box.rect.width = Width(e, inner.width);
        box.rect.height = Height(e, box.rect.width, inner.height);
        box.rect.x = inner.x + Position(e.x, box.rect.width, inner.width);
        box.rect.y = inner.y + Position(e.y, box.rect.height, inner.height);
        const UiRect content = UiInnerRect(e, box.rect);
        if (UiIsControl(e.type) && !e.button.enabled)
            box.state = UiButtonState::Disabled;
        if (e.type == UiElementType::TextField)
        {
            // One line without a limit; text wider than the field is cut when drawn.
            box.text = LayoutUiText(FieldStyle(e, &box.placeholder), m_fonts, 0.f, 0.f);
            const float dx = content.x + (box.text.width > content.width ? 0.f : (content.width - box.text.width) * Factor(e.text.alignX));
            const float dy = content.y + (content.height - box.text.height) * Factor(e.text.alignY);
            for (UiTextLine& line : box.text.lines)
            {
                line.x += dx;
                line.y += dy;
            }
        }
        else if (UiHasText(e.type))
        {
            box.text = LayoutUiText(e.text, m_fonts,
                                    e.x.mode == UiSizeMode::Content && e.x.maxSize <= 0.f ? 0.f : std::max(content.width, 0.01f),
                                    e.y.mode == UiSizeMode::Content && e.y.maxSize <= 0.f ? 0.f : std::max(content.height, 0.01f));
            const float dx = content.x + (content.width - box.text.width) * Factor(e.text.alignX);
            const float dy = content.y + (content.height - box.text.height) * Factor(e.text.alignY);
            for (UiTextLine& line : box.text.lines)
            {
                line.x += dx;
                line.y += dy;
            }
        }
        const float childOpacity = box.opacity;
        const int32_t index = static_cast<int32_t>(m_out.boxes.size());
        m_out.boxes.push_back(std::move(box));
        for (const UiElement& child : e.children)
            Place(child, content, childOpacity, index);
    }

private:
    static float Factor(UiAnchor anchor) { return anchor == UiAnchor::Start ? 0.f : anchor == UiAnchor::Center ? 0.5f : 1.f; }

    static float Position(const UiAxis& axis, float size, float available)
    {
        if (axis.mode == UiSizeMode::Stretch)
            // Between the margins; a size limit leaves room, which the anchor hands out.
            return axis.marginStart + (available - axis.marginStart - axis.marginEnd - size) * Factor(axis.anchor);
        switch (axis.anchor)
        {
        case UiAnchor::Center: return (available - size) * 0.5f + axis.offset;
        case UiAnchor::End:    return available - size - axis.offset;
        case UiAnchor::Start:  break;
        }
        return axis.offset;
    }

    // Room an element needs in a parent that fits its content.
    static float Extent(const UiAxis& axis, float size)
    {
        if (axis.mode == UiSizeMode::Stretch) return axis.marginStart + axis.marginEnd + size;
        return axis.anchor == UiAnchor::Center ? size + 2.f * std::abs(axis.offset) : size + axis.offset;
    }

    float Width(const UiElement& e, float available)
    {
        switch (e.x.mode)
        {
        case UiSizeMode::Fixed:   return ClampSize(e.x, e.x.size);
        case UiSizeMode::Percent: return ClampSize(e.x, available * e.x.size * 0.01f);
        case UiSizeMode::Stretch: return ClampSize(e.x, available - e.x.marginStart - e.x.marginEnd);
        case UiSizeMode::Content: break;
        }
        return ClampSize(e.x, ContentWidth(e));
    }

    float Height(const UiElement& e, float width, float available)
    {
        switch (e.y.mode)
        {
        case UiSizeMode::Fixed:   return ClampSize(e.y, e.y.size);
        case UiSizeMode::Percent: return ClampSize(e.y, available * e.y.size * 0.01f);
        case UiSizeMode::Stretch: return ClampSize(e.y, available - e.y.marginStart - e.y.marginEnd);
        case UiSizeMode::Content: break;
        }
        return ClampSize(e.y, ContentHeight(e, width));
    }

    [[nodiscard]] const UiImage* ImageOf(const UiElement& e) const
    {
        return m_images && UiHasImage(e.type) ? m_images->Get(e.image.path) : nullptr;
    }

    float ContentWidth(const UiElement& e)
    {
        float width = 0.f;
        if (e.type == UiElementType::TextField)
            width = LayoutUiText(FieldStyle(e), m_fonts, 0.f, 0.f).width;
        else if (UiHasText(e.type))
            width = LayoutUiText(e.text, m_fonts, 0.f, 0.f).width;
        for (const UiElement& child : e.children)
        {
            // Percent depends on the size that is being worked out here.
            if (!child.visible || child.x.mode == UiSizeMode::Percent)
                continue;
            const float own = child.x.mode == UiSizeMode::Fixed ? child.x.size : ContentWidth(child);
            width = std::max(width, Extent(child.x, ClampSize(child.x, own)));
        }
        width += e.padding.left + e.padding.right;
        // A picture fills the whole rectangle. With its aspect ratio it follows a fixed height.
        if (const UiImage* image = ImageOf(e))
            width = std::max(width, e.image.keepAspect && e.y.mode == UiSizeMode::Fixed
                ? ClampSize(e.y, e.y.size) * static_cast<float>(image->width) / static_cast<float>(image->height)
                : static_cast<float>(image->width));
        return width;
    }

    float ContentHeight(const UiElement& e, float width)
    {
        const float inner = std::max(width - e.padding.left - e.padding.right, 0.f);
        float height = 0.f;
        if (e.type == UiElementType::TextField)
            height = e.text.size;   // one line, also while empty
        else if (UiHasText(e.type))
            height = LayoutUiText(e.text, m_fonts, e.x.mode == UiSizeMode::Content && e.x.maxSize <= 0.f ? 0.f : std::max(inner, 0.01f), 0.f).height;
        for (const UiElement& child : e.children)
        {
            if (!child.visible || child.y.mode == UiSizeMode::Percent)
                continue;
            const float own = child.y.mode == UiSizeMode::Fixed ? child.y.size : ContentHeight(child, Width(child, inner));
            height = std::max(height, Extent(child.y, ClampSize(child.y, own)));
        }
        height += e.padding.top + e.padding.bottom;
        if (const UiImage* image = ImageOf(e))
            height = std::max(height, e.image.keepAspect
                ? width * static_cast<float>(image->height) / static_cast<float>(image->width) : static_cast<float>(image->height));
        return height;
    }

    text::FontLibrary& m_fonts;
    UiImageLibrary* m_images;
    UiSolved& m_out;
};

} // namespace

UiSolved SolveUiLayout(const UiLayout& layout, const UiScreen& screen, text::FontLibrary& fonts, UiImageLibrary* images)
{
    UiSolved solved;
    solved.canvas = ComputeUiCanvas(screen, layout.limitAspect);
    Solver solver(fonts, images, solved);
    for (const UiElement& element : layout.elements)
        solver.Place(element, solved.canvas.area, 1.f, -1);
    return solved;
}

namespace {

bool IsInside(const UiSolved& solved, int32_t box, size_t ancestor)
{
    while (box >= 0 && box != static_cast<int32_t>(ancestor))
        box = solved.boxes[static_cast<size_t>(box)].parent;
    return box >= 0;
}

} // namespace

std::vector<UiProblem> FindUiProblems(const UiSolved& solved, text::FontLibrary& fonts, UiImageLibrary* images)
{
    constexpr float kReadablePixels = 12.f;
    std::vector<UiProblem> problems;
    char buffer[64];
    for (size_t index = 0; index < solved.boxes.size(); ++index)
    {
        const UiBox& box = solved.boxes[index];
        const UiElement& e = *box.element;
        constexpr float kSlack = 0.5f;
        if (box.rect.x < -kSlack || box.rect.y < -kSlack || box.rect.Right() > solved.canvas.width + kSlack ||
            box.rect.Bottom() > solved.canvas.height + kSlack)
            problems.push_back({e.name, "reaches outside the screen", UiProblemKind::OutsideScreen, {}});
        if (images && UiHasImage(e.type) && !images->Get(e.image.path) && (e.type == UiElementType::Image || !e.image.path.empty()))
            problems.push_back({e.name, e.image.path.empty() ? "no picture is chosen" : "picture '" + e.image.path + "' is missing or not usable",
                                UiProblemKind::ImageMissing, e.image.path});
        if (UiIsControl(e.type))
            for (size_t i = 0; i < index; ++i)
            {
                const UiBox& other = solved.boxes[i];
                if (UiIsControl(other.element->type) && !IsInside(solved, box.parent, i) &&
                    std::min(box.rect.Right(), other.rect.Right()) - std::max(box.rect.x, other.rect.x) > kSlack &&
                    std::min(box.rect.Bottom(), other.rect.Bottom()) - std::max(box.rect.y, other.rect.y) > kSlack)
                    problems.push_back({e.name, "lies on the button '" + other.element->name + "'", UiProblemKind::ButtonsOverlap,
                                        other.element->name});
            }
        if (!UiHasText(e.type) || e.text.text.empty())
            continue;
        if (box.text.size * solved.canvas.scale < kReadablePixels)
        {
            std::snprintf(buffer, sizeof(buffer), "%.1f", static_cast<double>(box.text.size * solved.canvas.scale));
            problems.push_back({e.name, "text is only " + std::string(buffer) + " pixels high on this screen", UiProblemKind::TextTooSmall, buffer});
        }
        if (box.text.truncated && e.type != UiElementType::TextField)   // a field scrolls
        {
            const bool cut = e.text.fit == UiTextFit::Ellipsis;
            problems.push_back({e.name, cut ? "text is cut off" : "text does not fit its frame",
                                cut ? UiProblemKind::TextCutOff : UiProblemKind::TextDoesNotFit, {}});
        }
        if (!e.text.font.empty() && !fonts.IsUsable(e.text.font))
            problems.push_back({e.name, "font '" + e.text.font + "' is missing or not usable", UiProblemKind::FontMissing, e.text.font});
        else if (const text::FontFace* face = fonts.Get(e.text.font))
        {
            std::string missing;
            size_t next = 0;
            while (next < e.text.text.size())
            {
                const size_t start = next;
                const uint32_t codepoint = text::DecodeUtf8(e.text.text, next);
                const std::string character = e.text.text.substr(start, next - start);
                if (codepoint >= 32u && !face->HasGlyph(codepoint) && missing.find(character) == std::string::npos)
                    missing += character;
            }
            if (!missing.empty())
                problems.push_back({e.name, "the font has no characters for: " + missing, UiProblemKind::CharactersMissing, missing});
        }
    }
    return problems;
}

} // namespace engine::addons::ui
