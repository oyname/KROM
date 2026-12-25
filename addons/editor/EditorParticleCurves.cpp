#include "addons/editor/EditorParticleCurves.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorLocalization.hpp"
#include "addons/editor/EditorTheme.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace engine::renderer::addons::editor {
namespace {

constexpr float kPad = 6.f;         // keeps the end points inside the frame
constexpr float kPickRadius = 7.f;  // pixels around a point that pick it
constexpr size_t kMaxKeys = 64u;    // as many as a file keeps

// 1, 2 or 5 times a power of ten, at least 'value'.
float NiceCeil(float value)
{
    if (!(value > 0.f) || !std::isfinite(value))
        return 1.f;
    const float power = std::pow(10.f, std::floor(std::log10(value)));
    for (const float step : {1.f, 2.f, 5.f, 10.f})
        if (step * power >= value * 0.9999f)
            return step * power;
    return 10.f * power;
}

ImU32 Linear(const math::Vec3& srgb, float alpha)
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(theme::SrgbToLinear(std::clamp(srgb.x, 0.f, 1.f)),
                                                 theme::SrgbToLinear(std::clamp(srgb.y, 0.f, 1.f)),
                                                 theme::SrgbToLinear(std::clamp(srgb.z, 0.f, 1.f)), alpha));
}

float LinearToSrgb(float c)
{
    c = std::clamp(c, 0.f, 1.f);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
}

// Keeps a point between its neighbours, so the order never changes while dragging.
template<typename Key>
float ClampTime(const std::vector<Key>& keys, int index, float time)
{
    const float low = index > 0 ? keys[static_cast<size_t>(index) - 1u].time : 0.f;
    const float high = index + 1 < static_cast<int>(keys.size()) ? keys[static_cast<size_t>(index) + 1u].time : 1.f;
    return std::clamp(time, low, high);
}

template<typename Key>
int InsertSorted(std::vector<Key>& keys, const Key& key)
{
    const auto at = std::upper_bound(keys.begin(), keys.end(), key.time,
                                     [](float t, const Key& k) { return t < k.time; });
    // Insertion can reallocate the vector. Compute the index while both
    // iterators still refer to the same storage.
    const int index = static_cast<int>(at - keys.begin());
    keys.insert(at, key);
    return index;
}

// A number field that takes typed values right away (a click starts typing).
bool NumberField(const char* id, float& value, const char* format)
{
    return ImGui::InputFloat(id, &value, 0.f, 0.f, format);
}

// Unity's mode arrow at the right end of the row: Constant, or the other way
// the row can be filled. Returns true when the mode was switched.
bool ModeButton(bool& curve, const char* other, const char* tip)
{
    bool switched = false;
    if (ImGui::ArrowButton("##mode", ImGuiDir_Down))
        ImGui::OpenPopup("##mode_menu");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate(tip));
    if (ImGui::BeginPopup("##mode_menu"))
    {
        if (ImGui::MenuItem(Translate("particles.mode_constant"), nullptr, !curve) && curve)
        {
            curve = false;
            switched = true;
        }
        if (ImGui::MenuItem(Translate(other), nullptr, curve) && !curve)
        {
            curve = true;
            switched = true;
        }
        ImGui::EndPopup();
    }
    return switched;
}

// The arrow at the row's right end for values with one or two ends. Leaves the
// cursor at the value column and gives the width that is left for the fields.
struct RangeMode
{
    bool  random = false;
    bool  switched = false;
    float width = 0.f;
};
RangeMode DrawRangeMode(bool random)
{
    RangeMode mode;
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID modeId = ImGui::GetID("##wants_random");
    mode.random = random || storage->GetBool(modeId, false);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    mode.width = std::max(60.f, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - spacing);
    ImGui::SetCursorScreenPos({start.x + mode.width + spacing, start.y});
    mode.switched = ModeButton(mode.random, "particles.mode_random", "particles.random_mode_tip");
    if (mode.switched)
        storage->SetBool(modeId, mode.random);
    ImGui::SetCursorScreenPos(start);
    return mode;
}

void Tooltip(const char* tip = nullptr)
{
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
    {
        if (tip)
            ImGui::SetTooltip("%s\n\n%s", tip, Translate("particles.curve_tip"));
        else
            ImGui::SetTooltip("%s", Translate("particles.curve_tip"));
    }
}

} // namespace

bool DrawParticleCurve(const char* label, const char* id, std::vector<ParticleCurveKey>& keys,
                       float minValue, float minTop, const char* format, const char* tip)
{
    bool changed = false;
    ImGui::PushID(id);
    ImGui::PushID(&keys);   // the mode belongs to this emitter's curve
    value_ui::RowLabel(label, nullptr, false);

    // Constant or curve, as Unity's MinMaxCurve: a flat curve shows as one value
    // unless the curve was asked for.
    const bool flat = keys.empty() || std::all_of(keys.begin(), keys.end(),
                                                  [&](const ParticleCurveKey& k) { return k.value == keys.front().value; });
    // ImGuiStorage may move entries on any insertion. Keep values across
    // widget calls, never references into the storage.
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID modeId = ImGui::GetID("##wants_curve");
    bool curve = !flat || storage->GetBool(modeId, false);
    const float arrow = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
    const float fieldWidth = std::max(60.f, ImGui::GetContentRegionAvail().x - arrow - spacing);
    ImGui::SetCursorScreenPos({rowStart.x + fieldWidth + spacing, rowStart.y});
    if (ModeButton(curve, "particles.mode_curve", "particles.curve_mode_tip"))
    {
        storage->SetBool(modeId, curve);
        if (!curve)
        {
            const float value = keys.empty() ? std::max(minValue, 0.f) : keys.front().value;
            keys = {{0.f, value}, {1.f, value}};
            changed = true;
        }
    }
    ImGui::SetCursorScreenPos(rowStart);

    if (!curve)
    {
        float value = keys.empty() ? std::max(minValue, 0.f) : keys.front().value;
        ImGui::SetNextItemWidth(fieldWidth);
        if (NumberField("##constant", value, format))
            keys = {{0.f, std::max(minValue, value)}, {1.f, std::max(minValue, value)}};
        if (tip && ImGui::IsItemHovered() && !ImGui::IsItemActive())
            ImGui::SetTooltip("%s", tip);
        ImGui::PopID();
        ImGui::PopID();
        return changed;
    }

    // The values at birth and death sit in a strip at the bottom of the graph,
    // below the plotted area, so they read as part of the curve and hide no point.
    const float width = fieldWidth;
    const float strip = ImGui::GetFrameHeight() + 4.f;
    const float height = std::round(ImGui::GetFrameHeight() * 3.f) + strip;
    const ImVec2 p0 = rowStart;
    const ImVec2 p1{p0.x + width, p0.y + height};
    const float plotBottom = p1.y - strip;
    // Value at birth (left, under the first point) and at death (right, under the
    // last one), typed in without picking a point first. They come before the graph
    // so they get the mouse first, and are drawn on top of it.
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImDrawListSplitter layers;   // own splitter: the card around may split the list too
    layers.Split(draw, 2);
    layers.SetCurrentChannel(draw, 1);
    if (!keys.empty())
    {
        const float inset = 2.f;
        const float ends = std::max(1.f, std::min(std::round(width * 0.32f), (width - 2.f * inset - spacing) * 0.5f));
        float first = keys.front().value, last = keys.back().value;
        ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::kPanel);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
        ImGui::SetCursorScreenPos({p0.x + inset, plotBottom + inset});
        ImGui::SetNextItemWidth(ends);
        const bool firstChanged = NumberField("##first", first, format);
        ImGui::SetItemTooltip("%s", Translate("particles.curve_first_tip"));
        ImGui::SetCursorScreenPos({p1.x - inset - ends, plotBottom + inset});
        ImGui::SetNextItemWidth(ends);
        const bool lastChanged = NumberField("##last", last, format);
        ImGui::SetItemTooltip("%s", Translate("particles.curve_last_tip"));
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::SetCursorScreenPos(p0);
        if ((firstChanged || lastChanged) && keys.size() == 1u)
            keys = {{0.f, keys.front().value}, {1.f, keys.front().value}};
        if (firstChanged)
            keys.front().value = std::max(minValue, first);
        if (lastChanged)
            keys.back().value = std::max(minValue, last);
    }
    layers.SetCurrentChannel(draw, 0);
    ImGui::InvisibleButton("##curve", ImVec2(width, height), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const ImGuiID item = ImGui::GetItemID();
    const bool active = ImGui::IsItemActive();
    int picked = storage->GetInt(item, -1);
    if (picked >= static_cast<int>(keys.size()))
        picked = -1;

    // The scale holds still while a point is dragged; it fits again on release.
    float top = storage->GetFloat(item + 1u, 0.f);
    if (!active || !(top > minValue))
    {
        float highest = minTop;
        for (const auto& key : keys)
            highest = std::max(highest, key.value);
        top = std::max(NiceCeil(highest), minValue + 1e-3f);
        storage->SetFloat(item + 1u, top);
    }
    const float bottom = minValue;
    const auto toX = [&](float t) { return p0.x + kPad + t * (width - 2.f * kPad); };
    const auto toY = [&](float v) { return plotBottom - kPad - (v - bottom) / (top - bottom) * (plotBottom - p0.y - 2.f * kPad); };
    const auto fromX = [&](float x) { return std::clamp((x - p0.x - kPad) / (width - 2.f * kPad), 0.f, 1.f); };
    const auto fromY = [&](float y) { return bottom + (plotBottom - kPad - y) / (plotBottom - p0.y - 2.f * kPad) * (top - bottom); };
    const auto nearest = [&](const ImVec2& mouse) {
        int best = -1;
        float bestDistance = kPickRadius * kPickRadius;
        for (size_t i = 0; i < keys.size(); ++i)
        {
            const float dx = toX(keys[i].time) - mouse.x, dy = toY(keys[i].value) - mouse.y;
            if (dx * dx + dy * dy <= bestDistance)
            {
                bestDistance = dx * dx + dy * dy;
                best = static_cast<int>(i);
            }
        }
        return best;
    };

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        picked = nearest(mouse);
        if (picked < 0 && keys.size() < kMaxKeys)
        {
            picked = InsertSorted(keys, ParticleCurveKey{fromX(mouse.x), std::max(minValue, fromY(mouse.y))});
            changed = true;
        }
    }
    else if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        if (const int hit = nearest(mouse); hit >= 0 && keys.size() > 1u)
        {
            keys.erase(keys.begin() + hit);
            picked = -1;
            changed = true;
        }
    }
    else if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left) && picked >= 0)
    {
        auto& key = keys[static_cast<size_t>(picked)];
        key.time = ClampTime(keys, picked, fromX(mouse.x));
        key.value = std::max(minValue, fromY(mouse.y));
    }
    Tooltip(tip);

    draw->AddRectFilled(p0, p1, ImGui::GetColorU32(ImGuiCol_FrameBg), ImGui::GetStyle().FrameRounding);
    const ImU32 grid = theme::U32(theme::kBorder);
    for (const float t : {0.25f, 0.5f, 0.75f})
        draw->AddLine({toX(t), p0.y + 1.f}, {toX(t), plotBottom}, grid);
    draw->AddLine({p0.x + 1.f, toY((top + bottom) * 0.5f)}, {p1.x - 1.f, toY((top + bottom) * 0.5f)}, grid);
    char scale[32];
    std::snprintf(scale, sizeof(scale), format, top);
    draw->AddText({p0.x + 4.f, p0.y + 2.f}, theme::U32(theme::kTextDisabled), scale);

    if (!keys.empty())
    {
        const ImU32 line = theme::U32(theme::kAccentHover);
        ImVec2 previous{toX(0.f), toY(keys.front().value)};
        for (const auto& key : keys)
        {
            const ImVec2 point{toX(key.time), toY(key.value)};
            draw->AddLine(previous, point, line, 2.f);
            previous = point;
        }
        draw->AddLine(previous, {toX(1.f), previous.y}, line, 2.f);
        for (size_t i = 0; i < keys.size(); ++i)
        {
            const ImVec2 point{toX(keys[i].time), toY(keys[i].value)};
            if (static_cast<int>(i) == picked)
                draw->AddCircleFilled(point, 5.f, theme::U32(theme::kText));
            else
            {
                draw->AddCircleFilled(point, 4.f, ImGui::GetColorU32(ImGuiCol_FrameBg));
                draw->AddCircle(point, 4.f, theme::U32(theme::kText), 0, 1.5f);
            }
        }
    }
    draw->AddLine({p0.x + 1.f, plotBottom}, {p1.x - 1.f, plotBottom}, grid);
    draw->AddRect(p0, p1, theme::U32(theme::kBorder), ImGui::GetStyle().FrameRounding);
    layers.Merge(draw);

    storage->SetInt(item, picked);

    // The picked point's exact values, typed in: time over the life and the value.
    if (picked >= 0)
    {
        auto& key = keys[static_cast<size_t>(picked)];
        value_ui::RowLabel(Translate("particles.curve_point"), nullptr, false);
        const float half = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;
        float percent = key.time * 100.f;
        ImGui::SetNextItemWidth(half);
        if (NumberField("##time", percent, "%.0f %%"))
            key.time = ClampTime(keys, picked, std::clamp(percent, 0.f, 100.f) / 100.f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("particles.curve_time_tip"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (NumberField("##value", key.value, format))
            key.value = std::max(minValue, key.value);
    }
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

bool DrawParticleRangeRow(const char* label, const char* id, float* value, float* random, const ParticleRangeRow& row)
{
    ImGui::PushID(id);
    ImGui::PushID(value);   // the choice belongs to this emitter's value
    value_ui::RowLabel(label, nullptr, false);
    const int count = std::clamp(row.components, 1, 3);
    const bool isRandom = std::any_of(random, random + count, [](float r) { return r > 0.f; });
    const RangeMode mode = DrawRangeMode(isRandom);
    if (mode.switched && !mode.random)
        std::fill_n(random, count, 0.f);

    const auto field = [&](const char* fieldId, float* shown, float width) {
        ImGui::SetNextItemWidth(width);
        return count == 3 ? value_ui::DragFloat3(fieldId, shown, row.speed, row.min, row.max, row.format, ImGuiSliderFlags_AlwaysClamp)
                          : value_ui::DragFloat(fieldId, shown, row.speed, row.min, row.max, row.format, ImGuiSliderFlags_AlwaysClamp);
    };
    if (!mode.random)
    {
        (void)field("##value", value, mode.width);
        ImGui::PopID();
        ImGui::PopID();
        return mode.switched;
    }

    float low[3]{}, high[3]{};
    for (int i = 0; i < count; ++i)
    {
        const float distance = row.relative ? std::fabs(value[i]) * std::min(random[i], 1.f) : random[i];
        low[i] = value[i] - distance;
        high[i] = value[i] + distance;
    }
    const std::array shownLow = std::to_array(low), shownHigh = std::to_array(high);
    const value_ui::LastRowInfo labelRow = value_ui::LastRow();
    bool lowChanged = false, highChanged = false;
    if (count == 3)   // two rows, X/Y/Z below each other
    {
        lowChanged = field("##low", low, mode.width);
        ImGui::SetItemTooltip("%s", Translate("particles.range_low"));
        ImGui::SetCursorScreenPos({labelRow.max.x + ImGui::GetStyle().ItemSpacing.x, ImGui::GetCursorScreenPos().y});
        highChanged = field("##high", high, mode.width);
        ImGui::SetItemTooltip("%s", Translate("particles.range_high"));
    }
    else
    {
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float half = std::floor((mode.width - spacing) * 0.5f);
        lowChanged = field("##low", low, half);
        ImGui::SetItemTooltip("%s", Translate("particles.range_low"));
        ImGui::SameLine();
        highChanged = field("##high", high, mode.width - half - spacing);
        ImGui::SetItemTooltip("%s", Translate("particles.range_high"));
    }
    if (lowChanged || highChanged)
        for (int i = 0; i < count; ++i)
        {
            if (low[i] == shownLow[i] && high[i] == shownHigh[i])
                continue;
            // The end that is dragged takes the other one along.
            if (lowChanged)
                high[i] = std::max(high[i], low[i]);
            else
                low[i] = std::min(low[i], high[i]);
            const float middle = (low[i] + high[i]) * 0.5f, distance = (high[i] - low[i]) * 0.5f;
            value[i] = middle;
            random[i] = !row.relative ? distance : middle > 0.f ? std::min(distance / middle, 1.f) : 0.f;
        }
    value_ui::LastRow() = labelRow;
    ImGui::PopID();
    ImGui::PopID();
    return mode.switched;
}

bool DrawParticleCountRow(const char* label, const char* id, uint32_t& count, uint32_t& most, int max)
{
    ImGui::PushID(id);
    ImGui::PushID(&count);
    value_ui::RowLabel(label, nullptr, false);
    const RangeMode mode = DrawRangeMode(most > count);
    if (mode.switched)
        most = 0u;
    int low = static_cast<int>(std::min(count, static_cast<uint32_t>(max)));
    if (!mode.random)
    {
        ImGui::SetNextItemWidth(mode.width);
        if (value_ui::DragInt("##value", &low, 1.f, 0, max, "%d", ImGuiSliderFlags_AlwaysClamp))
        {
            count = static_cast<uint32_t>(std::max(low, 0));
            most = 0u;
        }
    }
    else
    {
        int high = static_cast<int>(std::min(std::max(count, most), static_cast<uint32_t>(max)));
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float half = std::floor((mode.width - spacing) * 0.5f);
        ImGui::SetNextItemWidth(half);
        const bool lowChanged = value_ui::DragInt("##low", &low, 1.f, 0, max, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate("particles.range_low"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(mode.width - half - spacing);
        const bool highChanged = value_ui::DragInt("##high", &high, 1.f, 0, max, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate("particles.range_high"));
        if (lowChanged || highChanged)
        {
            if (lowChanged)
                high = std::max(high, low);
            else
                low = std::min(low, high);
            count = static_cast<uint32_t>(std::max(low, 0));
            most = high > low ? static_cast<uint32_t>(high) : 0u;
        }
    }
    ImGui::PopID();
    ImGui::PopID();
    return mode.switched;
}

bool DrawParticleTintRow(const char* label, const char* id, math::Vec3& first, math::Vec3& second)
{
    ImGui::PushID(id);
    ImGui::PushID(&first);
    value_ui::RowLabel(label, nullptr, false);
    const RangeMode mode = DrawRangeMode(!(first == second));
    if (mode.switched && !mode.random)
        first = second;
    const value_ui::LastRowInfo labelRow = value_ui::LastRow();
    ImGui::SetNextItemWidth(mode.width);
    if (value_ui::ColorEdit3("##first", &first.x) && !mode.random)
        second = first;
    if (mode.random)
    {
        ImGui::SetCursorScreenPos({labelRow.max.x + ImGui::GetStyle().ItemSpacing.x, ImGui::GetCursorScreenPos().y});
        ImGui::SetNextItemWidth(mode.width);
        value_ui::ColorEdit3("##second", &second.x);
    }
    value_ui::LastRow() = labelRow;
    ImGui::PopID();
    ImGui::PopID();
    return mode.switched;
}

// Unity's gradient: opacity points above the bar, color points below it.
// A click above or below sets a point of that kind; the picked point's values
// follow in one row (a wide color field or the opacity, and the location).
// A double click on a color point opens the color picker at once.
bool DrawParticleGradient(const char* label, const char* id, std::vector<ParticleColorKey>& colors,
                          std::vector<ParticleCurveKey>& alphas)
{
    bool changed = false;
    ImGui::PushID(id);
    value_ui::RowLabel(label, nullptr, false);
    const float width = std::max(60.f, ImGui::GetContentRegionAvail().x);
    const float barHeight = ImGui::GetFrameHeight();
    const float markerHeight = 10.f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 barStart{p0.x, p0.y + markerHeight};
    const ImVec2 barEnd{p0.x + width, barStart.y + barHeight};
    ImGui::InvisibleButton("##gradient", ImVec2(width, barHeight + 2.f * markerHeight),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const ImGuiID item = ImGui::GetItemID();
    const bool active = ImGui::IsItemActive();
    ImGuiStorage* storage = ImGui::GetStateStorage();
    int pickedColor = storage->GetInt(item, -1);
    int pickedAlpha = storage->GetInt(item + 1u, -1);
    if (pickedColor >= static_cast<int>(colors.size()))
        pickedColor = -1;
    if (pickedAlpha >= static_cast<int>(alphas.size()))
        pickedAlpha = -1;

    const float left = p0.x + kPad, span = width - 2.f * kPad;
    const auto toX = [&](float t) { return left + t * span; };
    const auto fromX = [&](float x) { return std::clamp((x - left) / span, 0.f, 1.f); };
    const auto nearest = [&](const auto& keys, float x) {
        int best = -1;
        float bestDistance = kPickRadius;
        for (size_t i = 0; i < keys.size(); ++i)
            if (const float d = std::fabs(toX(keys[i].time) - x); d <= bestDistance)
            {
                bestDistance = d;
                best = static_cast<int>(i);
            }
        return best;
    };

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool upper = mouse.y < barStart.y + barHeight * 0.5f;   // opacity side
    bool openPicker = false;
    if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        pickedColor = pickedAlpha = -1;
        if (upper)
        {
            pickedAlpha = nearest(alphas, mouse.x);
            if (pickedAlpha < 0 && alphas.size() < kMaxKeys)
            {
                const float t = fromX(mouse.x);
                pickedAlpha = InsertSorted(alphas, ParticleCurveKey{t, EvaluateParticleCurve(alphas, t, 1.f)});
                changed = true;
            }
        }
        else
        {
            pickedColor = nearest(colors, mouse.x);
            if (pickedColor >= 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                openPicker = true;
            else if (pickedColor < 0 && colors.size() < kMaxKeys)
            {
                const float t = fromX(mouse.x);
                pickedColor = InsertSorted(colors, ParticleColorKey{t, EvaluateParticleColor(colors, t)});
                changed = true;
            }
        }
    }
    else if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        if (upper)
        {
            if (const int hit = nearest(alphas, mouse.x); hit >= 0 && alphas.size() > 1u)
            {
                alphas.erase(alphas.begin() + hit);
                pickedAlpha = -1;
                changed = true;
            }
        }
        else if (const int hit = nearest(colors, mouse.x); hit >= 0 && colors.size() > 1u)
        {
            colors.erase(colors.begin() + hit);
            pickedColor = -1;
            changed = true;
        }
    }
    else if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        if (pickedAlpha >= 0)
            alphas[static_cast<size_t>(pickedAlpha)].time = ClampTime(alphas, pickedAlpha, fromX(mouse.x));
        else if (pickedColor >= 0)
            colors[static_cast<size_t>(pickedColor)].time = ClampTime(colors, pickedColor, fromX(mouse.x));
    }
    if (ImGui::IsItemHovered() && !active)
        ImGui::SetTooltip("%s", Translate("particles.gradient_tip"));

    // Checkerboard under the bar shows the opacity.
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float cell = barHeight * 0.5f;
    for (int row = 0; row < 2; ++row)
        for (int column = 0; barStart.x + column * cell < barEnd.x; ++column)
        {
            const ImVec2 a{barStart.x + column * cell, barStart.y + row * cell};
            const ImVec2 b{std::min(a.x + cell, barEnd.x), a.y + cell};
            draw->AddRectFilled(a, b, ((row + column) & 1) ? IM_COL32(70, 70, 70, 255) : IM_COL32(150, 150, 150, 255));
        }
    // The bar in slices: color and opacity points change at different places.
    constexpr int kSlices = 64;
    const auto colorAt = [&](float t) {
        return Linear(EvaluateParticleColor(colors, t), std::clamp(EvaluateParticleCurve(alphas, t, 1.f), 0.f, 1.f));
    };
    for (int i = 0; i < kSlices; ++i)
    {
        const float t0 = float(i) / kSlices, t1 = float(i + 1) / kSlices;
        const float x0 = i == 0 ? barStart.x : toX(t0), x1 = i + 1 == kSlices ? barEnd.x : toX(t1);
        const ImU32 a = colorAt(t0), b = colorAt(t1);
        draw->AddRectFilledMultiColor({x0, barStart.y}, {x1, barEnd.y}, a, b, b, a);
    }
    draw->AddRect(barStart, barEnd, theme::U32(theme::kBorder));

    // Opacity markers point down onto the bar, gray by their value; color markers point up.
    for (size_t i = 0; i < alphas.size(); ++i)
    {
        const float x = toX(alphas[i].time);
        const bool isPicked = static_cast<int>(i) == pickedAlpha;
        const ImU32 outline = isPicked ? theme::U32(theme::kText) : theme::U32(theme::kTextDisabled);
        const float a = std::clamp(alphas[i].value, 0.f, 1.f);
        const ImVec2 tip{x, barStart.y - 1.f}, l{x - 5.f, p0.y}, r{x + 5.f, p0.y};
        draw->AddTriangleFilled(l, r, tip, ImGui::ColorConvertFloat4ToU32(ImVec4(a, a, a, 1.f)));
        draw->AddTriangle(l, r, tip, outline, isPicked ? 2.f : 1.f);
    }
    for (size_t i = 0; i < colors.size(); ++i)
    {
        const float x = toX(colors[i].time);
        const bool isPicked = static_cast<int>(i) == pickedColor;
        const ImU32 outline = isPicked ? theme::U32(theme::kText) : theme::U32(theme::kTextDisabled);
        const ImVec2 tip{x, barEnd.y + 1.f}, l{x - 5.f, barEnd.y + markerHeight}, r{x + 5.f, barEnd.y + markerHeight};
        draw->AddTriangleFilled(tip, l, r, Linear(colors[i].color, 1.f));
        draw->AddTriangle(tip, l, r, outline, isPicked ? 2.f : 1.f);
    }

    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float locationWidth = std::max(50.f, ImGui::CalcTextSize("100 %").x + ImGui::GetStyle().FramePadding.x * 4.f);
    storage->SetInt(item, pickedColor);
    storage->SetInt(item + 1u, pickedAlpha);
    if (pickedColor >= 0)
    {
        auto& key = colors[static_cast<size_t>(pickedColor)];
        value_ui::RowLabel(Translate("particles.curve_point"), nullptr, false);
        // The values are sRGB; the editor draws linear colors, so the field gets a converted one.
        const ImVec4 shown(theme::SrgbToLinear(key.color.x), theme::SrgbToLinear(key.color.y),
                           theme::SrgbToLinear(key.color.z), 1.f);
        const float colorWidth = std::max(20.f, ImGui::GetContentRegionAvail().x - locationWidth - spacing);
        if (ImGui::ColorButton("##color", shown, ImGuiColorEditFlags_NoTooltip, ImVec2(colorWidth, ImGui::GetFrameHeight())) || openPicker)
            ImGui::OpenPopup("##picker");
        if (ImGui::BeginPopup("##picker"))
        {
            float linear[3]{shown.x, shown.y, shown.z};
            if (ImGui::ColorPicker3("##pick", linear, ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_InputRGB))
                key.color = {LinearToSrgb(linear[0]), LinearToSrgb(linear[1]), LinearToSrgb(linear[2])};
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        float percent = key.time * 100.f;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (NumberField("##time", percent, "%.0f %%"))
            key.time = ClampTime(colors, pickedColor, std::clamp(percent, 0.f, 100.f) / 100.f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("particles.curve_time_tip"));
    }
    else if (pickedAlpha >= 0)
    {
        auto& key = alphas[static_cast<size_t>(pickedAlpha)];
        value_ui::RowLabel(Translate("particles.alpha_point"), nullptr, false);
        // 0..255 as in Unity's gradient editor.
        int alpha = static_cast<int>(std::lround(std::clamp(key.value, 0.f, 1.f) * 255.f));
        ImGui::SetNextItemWidth(std::max(20.f, ImGui::GetContentRegionAvail().x - locationWidth - spacing));
        if (ImGui::SliderInt("##alpha", &alpha, 0, 255, "%d", ImGuiSliderFlags_AlwaysClamp))
            key.value = float(alpha) / 255.f;
        ImGui::SameLine();
        float percent = key.time * 100.f;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (NumberField("##time", percent, "%.0f %%"))
            key.time = ClampTime(alphas, pickedAlpha, std::clamp(percent, 0.f, 100.f) / 100.f);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("particles.curve_time_tip"));
    }
    ImGui::PopID();
    return changed;
}

} // namespace engine::renderer::addons::editor

#endif
