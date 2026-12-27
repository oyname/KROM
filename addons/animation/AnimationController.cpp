// =============================================================================
// KROM Engine - addons/animation/AnimationController.cpp
// =============================================================================
#include "platform/AssetFile.hpp"
#include "addons/animation/AnimationController.hpp"

#include "core/AtomicTextFile.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>

namespace engine::addons::animation {

namespace {

const char* TypeName(AnimationParameterType type)
{
    switch (type)
    {
    case AnimationParameterType::Int:     return "int";
    case AnimationParameterType::Bool:    return "bool";
    case AnimationParameterType::Trigger: return "trigger";
    default:                              return "float";
    }
}

bool ParseType(const std::string& name, AnimationParameterType& out)
{
    if (name == "float")   { out = AnimationParameterType::Float;   return true; }
    if (name == "int")     { out = AnimationParameterType::Int;     return true; }
    if (name == "bool")    { out = AnimationParameterType::Bool;    return true; }
    if (name == "trigger") { out = AnimationParameterType::Trigger; return true; }
    return false;
}

const char* OpName(AnimationConditionOp op)
{
    switch (op)
    {
    case AnimationConditionOp::Less:      return "less";
    case AnimationConditionOp::Equals:    return "equals";
    case AnimationConditionOp::NotEquals: return "notEquals";
    case AnimationConditionOp::IsTrue:    return "isTrue";
    case AnimationConditionOp::IsFalse:   return "isFalse";
    case AnimationConditionOp::Triggered: return "triggered";
    default:                              return "greater";
    }
}

bool ParseOp(const std::string& name, AnimationConditionOp& out)
{
    static const std::pair<const char*, AnimationConditionOp> kOps[] = {
        {"greater", AnimationConditionOp::Greater}, {"less", AnimationConditionOp::Less},
        {"equals", AnimationConditionOp::Equals},   {"notEquals", AnimationConditionOp::NotEquals},
        {"isTrue", AnimationConditionOp::IsTrue},   {"isFalse", AnimationConditionOp::IsFalse},
        {"triggered", AnimationConditionOp::Triggered}};
    for (const auto& [text, op] : kOps)
        if (name == text)
        {
            out = op;
            return true;
        }
    return false;
}

void WritePos(serialization::JsonWriter& w, const char* key, float x, float y)
{
    w.BeginArray(key);
    w.WriteFloat("", x);
    w.WriteFloat("", y);
    w.EndArray();
}

void ReadPos(const serialization::JsonValue* value, float& x, float& y)
{
    if (!value || !value->IsArray() || value->arrayVal.size() != 2u)
        return;
    if (value->At(0).IsNumber()) x = value->At(0).AsFloat();
    if (value->At(1).IsNumber()) y = value->At(1).AsFloat();
}

std::string StringField(const serialization::JsonValue& object, const char* key)
{
    const auto* value = object.Get(key);
    return value && value->IsString() ? value->AsString() : std::string{};
}

float FloatField(const serialization::JsonValue& object, const char* key, float fallback)
{
    const auto* value = object.Get(key);
    return value && value->IsNumber() && std::isfinite(value->numVal) ? value->AsFloat() : fallback;
}

bool BoolField(const serialization::JsonValue& object, const char* key, bool fallback)
{
    const auto* value = object.Get(key);
    return value && value->IsBool() ? value->AsBool() : fallback;
}

bool ConditionHolds(const CompiledAnimationController::Condition& condition, const AnimationControllerInstance& instance) noexcept
{
    if (condition.parameter < 0 || static_cast<size_t>(condition.parameter) >= instance.parameters.size())
        return false;
    const float v = instance.parameters[static_cast<size_t>(condition.parameter)];
    switch (condition.op)
    {
    case AnimationConditionOp::Greater:   return v > condition.value;
    case AnimationConditionOp::Less:      return v < condition.value;
    case AnimationConditionOp::Equals:    return std::lround(v) == std::lround(condition.value);
    case AnimationConditionOp::NotEquals: return std::lround(v) != std::lround(condition.value);
    case AnimationConditionOp::IsTrue:    return v != 0.f;
    case AnimationConditionOp::IsFalse:   return v == 0.f;
    case AnimationConditionOp::Triggered: return v != 0.f;
    }
    return false;
}

bool TransitionReady(const CompiledAnimationController& controller, const CompiledAnimationController::Transition& transition,
                     const AnimationControllerInstance& instance) noexcept
{
    if (!transition.valid || transition.to < 0 || (transition.to == instance.current && transition.from < 0))
        return false;
    if (transition.hasExitTime &&
        NormalizedStateTime(controller, instance.current, instance.currentTime) < transition.exitTime)
        return false;
    for (uint32_t i = 0; i < transition.conditionCount; ++i)
        if (!ConditionHolds(controller.conditions[transition.firstCondition + i], instance))
            return false;
    return true;
}

// Better candidate: higher priority, then earlier in the file.
bool Better(const CompiledAnimationController::Transition& a, const CompiledAnimationController::Transition& b) noexcept
{
    return a.priority != b.priority ? a.priority > b.priority : a.order < b.order;
}

void BeginFade(const CompiledAnimationController& controller, AnimationControllerInstance& instance, int32_t state,
               float blendDuration, bool interruptible)
{
    // A state of the same sync group starts at the phase of the state left.
    float startTime = 0.f;
    const bool inStep = state != instance.current && StatesSync(controller, instance.current, state);
    if (inStep)
    {
        float phase = NormalizedStateTime(controller, instance.current, instance.currentTime);
        phase -= std::floor(phase);
        const auto& entered = controller.states[static_cast<size_t>(state)];
        startTime = IsBlendSpaceKind(entered.kind) ? phase : phase * entered.duration;
    }
    if (blendDuration > 0.f && instance.current >= 0)
    {
        // A fade that is still running becomes a frozen pose to fade out from.
        instance.previousFrozen = instance.Blending();
        instance.previous = instance.previousFrozen ? -1 : instance.current;
        instance.previousTime = instance.currentTime;
        instance.blendElapsed = 0.f;
        instance.blendDuration = blendDuration;
    }
    else
    {
        instance.previous = -1;
        instance.previousFrozen = false;
        instance.blendElapsed = 0.f;
        instance.blendDuration = 0.f;
    }
    instance.synced = inStep && instance.previous >= 0;
    instance.blendInterruptible = interruptible;
    instance.current = state;
    instance.currentTime = startTime;
}

} // namespace

// =============================================================================
// Asset
// =============================================================================

const AnimationStateDesc* AnimationControllerAsset::FindState(const std::string& id) const noexcept
{
    for (const auto& state : states)
        if (state.id == id)
            return &state;
    return nullptr;
}

const AnimationParameterDesc* AnimationControllerAsset::FindParameter(const std::string& id) const noexcept
{
    for (const auto& parameter : parameters)
        if (parameter.id == id)
            return &parameter;
    return nullptr;
}

std::string AnimationControllerAsset::NewId(char prefix) const
{
    static std::mt19937 generator{std::random_device{}()};
    const auto taken = [&](const std::string& id) {
        const auto inGraph = [&](const auto& states, const auto& transitionList) {
            return std::any_of(states.begin(), states.end(), [&](const auto& st) { return st.id == id; }) ||
                   std::any_of(transitionList.begin(), transitionList.end(), [&](const auto& t) { return t.id == id; });
        };
        return id == kAnyStateId || FindParameter(id) || inGraph(states, transitions) ||
               std::any_of(layers.begin(), layers.end(), [&](const AnimationLayerDesc& layer) {
                   return layer.id == id || inGraph(layer.graph.states, layer.graph.transitions);
               });
    };
    for (;;)
    {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "%c%04x", prefix, static_cast<unsigned>(generator() & 0xFFFFu));
        if (!taken(buffer))
            return buffer;
    }
}

void SortBlendSamples(AnimationStateDesc& state)
{
    std::stable_sort(state.samples.begin(), state.samples.end(),
                     [](const AnimationBlendSampleDesc& a, const AnimationBlendSampleDesc& b) { return a.position < b.position; });
}

static void WriteStatesAndTransitions(serialization::JsonWriter& w, const std::vector<AnimationStateDesc>& states,
                               const std::vector<AnimationTransitionDesc>& transitions)
{
    w.BeginArray("states");
    for (const auto& s : states)
    {
        w.BeginObject();
        w.WriteString("id", s.id);
        w.WriteString("name", s.name);
        if (s.kind == AnimationStateKind::BlendSpace1D)
        {
            w.WriteString("kind", "blend1d");
            w.WriteString("param", s.blendParameterId);
            w.WriteFloat("speed", s.speed);
            WritePos(w, "pos", s.posX, s.posY);
            // Written in the user's row order; the runtime sorts when compiling.
            w.BeginArray("samples");
            for (const auto& sample : s.samples)
            {
                w.BeginObject();
                w.WriteString("clip", sample.clipAssetPath);
                w.WriteFloat("at", sample.position);
                w.EndObject();
            }
            w.EndArray();
        }
        else if (s.kind == AnimationStateKind::BlendSpace2D)
        {
            w.WriteString("kind", "blend2d");
            w.WriteString("paramX", s.blendParameterId);
            w.WriteString("paramY", s.blendParameterIdY);
            w.WriteFloat("speed", s.speed);
            WritePos(w, "pos", s.posX, s.posY);
            w.BeginArray("samples");
            for (const auto& sample : s.samples)
            {
                w.BeginObject();
                w.WriteString("clip", sample.clipAssetPath);
                WritePos(w, "at", sample.position, sample.positionY);
                w.EndObject();
            }
            w.EndArray();
        }
        else
        {
            w.WriteString("kind", "clip");
            w.WriteString("clip", s.clipAssetPath);
            w.WriteFloat("speed", s.speed);
            WritePos(w, "pos", s.posX, s.posY);
        }
        if (!s.syncGroup.empty())
            w.WriteString("syncGroup", s.syncGroup);
        w.EndObject();
    }
    w.EndArray();
    w.BeginArray("transitions");
    for (const auto& t : transitions)
    {
        w.BeginObject();
        w.WriteString("id", t.id);
        w.WriteString("from", t.from);
        w.WriteString("to", t.to);
        w.WriteInt("priority", t.priority);
        w.BeginArray("conditions");
        for (const auto& c : t.conditions)
        {
            w.BeginObject();
            w.WriteString("param", c.parameterId);
            if (c.op != AnimationConditionOp::Triggered)
            {
                w.WriteString("op", OpName(c.op));
                if (c.op != AnimationConditionOp::IsTrue && c.op != AnimationConditionOp::IsFalse)
                    w.WriteFloat("value", c.value);
            }
            w.EndObject();
        }
        w.EndArray();
        w.WriteFloat("blend", t.blendDuration);
        if (t.hasExitTime)
            w.WriteFloat("exitTime", t.exitTime);
        w.WriteBool("interruptible", t.interruptible);
        w.EndObject();
    }
    w.EndArray();
}

template <class Graph>
static void WriteGraphEditor(serialization::JsonWriter& w, const Graph& graph)
{
    w.BeginObject("editor");
    WritePos(w, "entryPos", graph.entryPosX, graph.entryPosY);
    WritePos(w, "anyPos", graph.anyPosX, graph.anyPosY);
    w.EndObject();
}

std::string SerializeAnimationController(const AnimationControllerAsset& asset)
{
    // Version 2 only when needed: older builds then refuse the file instead of
    // reading a blend space as an empty clip state (and losing it on save).
    const auto anyBlendSpace = [](const std::vector<AnimationStateDesc>& states) {
        return std::any_of(states.begin(), states.end(), [](const AnimationStateDesc& s) {
            return s.kind == AnimationStateKind::BlendSpace1D;
        });
    };
    const bool hasBlendSpace = anyBlendSpace(asset.states);
    serialization::JsonWriter w;
    w.BeginObject();
    // Version 3 only with layers, 4 only with an additive layer, for the same reason.
    const bool hasAdditive = std::any_of(asset.layers.begin(), asset.layers.end(), [](const AnimationLayerDesc& layer) {
        return layer.blend == AnimationLayerBlend::Additive;
    });
    // Version 5 only with a 2D blend space (in the base graph or a layer).
    const auto anyBlendSpace2D = [](const std::vector<AnimationStateDesc>& states) {
        return std::any_of(states.begin(), states.end(), [](const AnimationStateDesc& s) {
            return s.kind == AnimationStateKind::BlendSpace2D;
        });
    };
    const bool hasBlendSpace2D = anyBlendSpace2D(asset.states) ||
                                 std::any_of(asset.layers.begin(), asset.layers.end(), [&](const AnimationLayerDesc& layer) {
                                     return anyBlendSpace2D(layer.graph.states);
                                 });
    // Version 6 only with a sync group (in the base graph or a layer).
    const auto anySyncGroup = [](const std::vector<AnimationStateDesc>& states) {
        return std::any_of(states.begin(), states.end(), [](const AnimationStateDesc& s) { return !s.syncGroup.empty(); });
    };
    const bool hasSyncGroup = anySyncGroup(asset.states) ||
                              std::any_of(asset.layers.begin(), asset.layers.end(), [&](const AnimationLayerDesc& layer) {
                                  return anySyncGroup(layer.graph.states);
                              });
    w.WriteInt("kromanimctrl", hasSyncGroup ? 6 : hasBlendSpace2D ? 5 : hasAdditive ? 4 : !asset.layers.empty() ? 3 : hasBlendSpace ? 2 : 1);
    w.WriteString("entry", asset.entryState);
    w.BeginArray("parameters");
    for (const auto& p : asset.parameters)
    {
        w.BeginObject();
        w.WriteString("id", p.id);
        w.WriteString("name", p.name);
        w.WriteString("type", TypeName(p.type));
        if (p.type == AnimationParameterType::Bool)
            w.WriteBool("default", p.defaultValue != 0.f);
        else if (p.type == AnimationParameterType::Int)
            w.WriteInt("default", static_cast<int32_t>(std::lround(p.defaultValue)));
        else if (p.type == AnimationParameterType::Float)
            w.WriteFloat("default", p.defaultValue);
        w.EndObject();
    }
    w.EndArray();
    WriteStatesAndTransitions(w, asset.states, asset.transitions);
    WriteGraphEditor(w, asset);
    if (!asset.layers.empty())
    {
        w.BeginArray("layers");
        for (const auto& layer : asset.layers)
        {
            w.BeginObject();
            w.WriteString("id", layer.id);
            w.WriteString("name", layer.name);
            w.WriteFloat("weight", layer.weight);
            if (layer.blend == AnimationLayerBlend::Additive)
                w.WriteString("blend", "additive");
            w.BeginArray("mask");
            for (const auto& bone : layer.maskBones)
                w.WriteString("", bone);
            w.EndArray();
            w.WriteString("entry", layer.graph.entryState);
            WriteStatesAndTransitions(w, layer.graph.states, layer.graph.transitions);
            WriteGraphEditor(w, layer.graph);
            w.EndObject();
        }
        w.EndArray();
    }
    w.EndObject();
    return w.GetString();
}

static void ReadStatesAndTransitions(const serialization::JsonValue& root, std::vector<AnimationStateDesc>& states,
                                     std::vector<AnimationTransitionDesc>& transitions)
{
    if (const auto* list = root.Get("states"); list && list->IsArray())
        for (const auto& item : list->arrayVal)
        {
            AnimationStateDesc s;
            s.id = StringField(item, "id");
            if (s.id.empty() || s.id == kAnyStateId || std::any_of(states.begin(), states.end(), [&](const AnimationStateDesc& o) { return o.id == s.id; }))
                continue;
            s.name = StringField(item, "name");
            const std::string kind = StringField(item, "kind");
            if (kind == "blend1d")
            {
                s.kind = AnimationStateKind::BlendSpace1D;
                s.blendParameterId = StringField(item, "param");
                if (const auto* samples = item.Get("samples"); samples && samples->IsArray())
                    for (const auto& entry : samples->arrayVal)
                        if (entry.IsObject())
                            s.samples.push_back({StringField(entry, "clip"), FloatField(entry, "at", 0.f), 0.f});
            }
            else if (kind == "blend2d")
            {
                s.kind = AnimationStateKind::BlendSpace2D;
                s.blendParameterId = StringField(item, "paramX");
                s.blendParameterIdY = StringField(item, "paramY");
                if (const auto* samples = item.Get("samples"); samples && samples->IsArray())
                    for (const auto& entry : samples->arrayVal)
                        if (entry.IsObject())
                        {
                            AnimationBlendSampleDesc sample;
                            sample.clipAssetPath = StringField(entry, "clip");
                            ReadPos(entry.Get("at"), sample.position, sample.positionY);
                            s.samples.push_back(std::move(sample));
                        }
            }
            else
            {
                // Unknown kinds (a newer file) are read as clip states.
                if (!kind.empty() && kind != "clip")
                    Debug::LogWarning("AnimationController: state '%s' has unknown kind '%s'; read as a clip state",
                                      s.name.c_str(), kind.c_str());
                s.clipAssetPath = StringField(item, "clip");
            }
            s.speed = FloatField(item, "speed", 1.f);
            s.syncGroup = StringField(item, "syncGroup");
            ReadPos(item.Get("pos"), s.posX, s.posY);
            states.push_back(std::move(s));
        }
    if (const auto* list = root.Get("transitions"); list && list->IsArray())
        for (const auto& item : list->arrayVal)
        {
            AnimationTransitionDesc t;
            t.id = StringField(item, "id");
            t.from = StringField(item, "from");
            t.to = StringField(item, "to");
            if (t.id.empty() || t.from.empty() || t.to.empty())
                continue;
            t.priority = static_cast<int32_t>(FloatField(item, "priority", 0.f));
            t.blendDuration = std::max(0.f, FloatField(item, "blend", 0.25f));
            if (const auto* exit = item.Get("exitTime"); exit && exit->IsNumber())
            {
                t.hasExitTime = true;
                t.exitTime = std::max(0.f, exit->AsFloat());
            }
            t.interruptible = BoolField(item, "interruptible", true);
            if (const auto* conditions = item.Get("conditions"); conditions && conditions->IsArray())
                for (const auto& c : conditions->arrayVal)
                {
                    AnimationConditionDesc condition;
                    condition.parameterId = StringField(c, "param");
                    const std::string op = StringField(c, "op");
                    if (op.empty())
                        condition.op = AnimationConditionOp::Triggered;
                    else if (!ParseOp(op, condition.op))
                        continue;
                    condition.value = FloatField(c, "value", 0.f);
                    t.conditions.push_back(std::move(condition));
                }
            transitions.push_back(std::move(t));
        }
}

template <class Graph>
static void ReadGraphEditor(const serialization::JsonValue& root, Graph& graph)
{
    if (const auto* editor = root.Get("editor"); editor && editor->IsObject())
    {
        ReadPos(editor->Get("entryPos"), graph.entryPosX, graph.entryPosY);
        ReadPos(editor->Get("anyPos"), graph.anyPosX, graph.anyPosY);
    }
}

bool ParseAnimationController(const std::string& json, AnimationControllerAsset& out, std::string* error)
{
    std::string parseError;
    const serialization::JsonValue root = serialization::JsonParser::Parse(json, parseError);
    const auto fail = [&](const std::string& message) {
        if (error)
            *error = message;
        return false;
    };
    if (!parseError.empty() || !root.IsObject())
        return fail(parseError.empty() ? "not a JSON object" : parseError);
    const auto* version = root.Get("kromanimctrl");
    if (!version || !version->IsNumber())
        return fail("missing \"kromanimctrl\"");
    if (version->AsInt() < 1 || version->AsInt() > 6)
        return fail("unsupported version " + std::to_string(version->AsInt()));

    AnimationControllerAsset asset;
    asset.entryState = StringField(root, "entry");
    if (const auto* parameters = root.Get("parameters"); parameters && parameters->IsArray())
        for (const auto& item : parameters->arrayVal)
        {
            AnimationParameterDesc p;
            p.id = StringField(item, "id");
            p.name = StringField(item, "name");
            if (p.id.empty() || asset.FindParameter(p.id) || !ParseType(StringField(item, "type"), p.type))
                continue;
            if (const auto* value = item.Get("default"))
                p.defaultValue = value->IsBool() ? (value->AsBool() ? 1.f : 0.f)
                               : value->IsNumber() ? value->AsFloat() : 0.f;
            if (p.type == AnimationParameterType::Trigger)
                p.defaultValue = 0.f;
            asset.parameters.push_back(std::move(p));
        }
    ReadStatesAndTransitions(root, asset.states, asset.transitions);
    ReadGraphEditor(root, asset);
    if (const auto* layers = root.Get("layers"); layers && layers->IsArray())
        for (const auto& item : layers->arrayVal)
        {
            if (!item.IsObject())
                continue;
            AnimationLayerDesc layer;
            layer.id = StringField(item, "id");
            if (layer.id.empty() ||
                std::any_of(asset.layers.begin(), asset.layers.end(), [&](const AnimationLayerDesc& o) { return o.id == layer.id; }))
                continue;
            layer.name = StringField(item, "name");
            layer.weight = std::clamp(FloatField(item, "weight", 1.f), 0.f, 1.f);
            if (StringField(item, "blend") == "additive")
                layer.blend = AnimationLayerBlend::Additive;
            if (const auto* mask = item.Get("mask"); mask && mask->IsArray())
                for (const auto& bone : mask->arrayVal)
                    if (bone.IsString() && !bone.AsString().empty())
                        layer.maskBones.push_back(bone.AsString());
            layer.graph.entryState = StringField(item, "entry");
            ReadStatesAndTransitions(item, layer.graph.states, layer.graph.transitions);
            ReadGraphEditor(item, layer.graph);
            asset.layers.push_back(std::move(layer));
        }
    out = std::move(asset);
    return true;
}

// =============================================================================
// Compile
// =============================================================================

int32_t CompiledAnimationController::FindParameter(const std::string& name) const noexcept
{
    for (size_t i = 0; i < parameters.size(); ++i)
        if (parameters[i].name == name)
            return static_cast<int32_t>(i);
    return -1;
}

int32_t CompiledAnimationController::FindState(const std::string& name) const noexcept
{
    for (size_t i = 0; i < states.size(); ++i)
        if (states[i].name == name)
            return static_cast<int32_t>(i);
    return -1;
}

namespace {

// Delaunay triangulation (Bowyer-Watson) of points in the unit square. Returns
// index triples; none when the points lie on one line.
std::vector<std::array<int32_t, 3>> TriangulateDelaunay(const std::vector<std::array<double, 2>>& input)
{
    std::vector<std::array<int32_t, 3>> triangles;
    const int32_t count = static_cast<int32_t>(input.size());
    if (count < 3)
        return triangles;
    // A triangle around everything; its corners are removed at the end.
    constexpr double kFar = 1000.0;
    std::vector<std::array<double, 2>> p = input;
    p.push_back({0.5 - 2.0 * kFar, 0.5 - kFar});
    p.push_back({0.5 + 2.0 * kFar, 0.5 - kFar});
    p.push_back({0.5, 0.5 + 2.0 * kFar});
    const auto area2 = [&](int32_t a, int32_t b, int32_t c) {
        return (p[b][0] - p[a][0]) * (p[c][1] - p[a][1]) - (p[b][1] - p[a][1]) * (p[c][0] - p[a][0]);
    };
    // Counter-clockwise triangle (a, b, c): is d inside its circumcircle?
    const auto inCircle = [&](const std::array<int32_t, 3>& t, int32_t d) {
        const double ax = p[t[0]][0] - p[d][0], ay = p[t[0]][1] - p[d][1];
        const double bx = p[t[1]][0] - p[d][0], by = p[t[1]][1] - p[d][1];
        const double cx = p[t[2]][0] - p[d][0], cy = p[t[2]][1] - p[d][1];
        const double det = (ax * ax + ay * ay) * (bx * cy - cx * by) - (bx * bx + by * by) * (ax * cy - cx * ay) +
                           (cx * cx + cy * cy) * (ax * by - bx * ay);
        return det > 1e-10;
    };
    triangles.push_back({count, count + 1, count + 2});
    std::vector<std::array<int32_t, 2>> border;
    for (int32_t d = 0; d < count; ++d)
    {
        // Remove every triangle whose circumcircle holds the point; the border of
        // the hole (edges used once) is fanned to the point.
        border.clear();
        for (size_t t = 0; t < triangles.size();)
        {
            if (!inCircle(triangles[t], d))
            {
                ++t;
                continue;
            }
            for (int e = 0; e < 3; ++e)
            {
                const std::array<int32_t, 2> edge{triangles[t][e], triangles[t][(e + 1) % 3]};
                const auto twin = std::find_if(border.begin(), border.end(), [&](const std::array<int32_t, 2>& o) {
                    return o[0] == edge[1] && o[1] == edge[0];
                });
                if (twin != border.end())
                    border.erase(twin);
                else
                    border.push_back(edge);
            }
            triangles[t] = triangles.back();
            triangles.pop_back();
        }
        for (const auto& edge : border)
        {
            const double area = area2(edge[0], edge[1], d);
            if (area > 1e-12)
                triangles.push_back({edge[0], edge[1], d});
            else if (area < -1e-12)
                triangles.push_back({edge[1], edge[0], d});
        }
    }
    triangles.erase(std::remove_if(triangles.begin(), triangles.end(),
                                   [&](const std::array<int32_t, 3>& t) { return t[0] >= count || t[1] >= count || t[2] >= count; }),
                    triangles.end());
    return triangles;
}

// Triangles and border segments of a 2D blend space whose samples are compiled.
void BuildBlendSpaceTriangles(CompiledAnimationController& c, CompiledAnimationController::State& state, const std::string& name)
{
    state.firstTriangle = static_cast<uint32_t>(c.blendTriangles.size() / 3u);
    state.firstEdge = static_cast<uint32_t>(c.blendEdges.size() / 2u);
    if (state.sampleCount == 0u)
        return;
    const auto sample = [&](uint32_t k) -> const CompiledAnimationController::BlendSample& { return c.blendSamples[state.firstSample + k]; };
    float minX = sample(0).position, maxX = minX, minY = sample(0).positionY, maxY = minY;
    for (uint32_t k = 1; k < state.sampleCount; ++k)
    {
        minX = std::min(minX, sample(k).position);
        maxX = std::max(maxX, sample(k).position);
        minY = std::min(minY, sample(k).positionY);
        maxY = std::max(maxY, sample(k).positionY);
    }
    state.blendOriginX = minX;
    state.blendOriginY = minY;
    state.blendScaleX = maxX > minX ? 1.f / (maxX - minX) : 1.f;
    state.blendScaleY = maxY > minY ? 1.f / (maxY - minY) : 1.f;

    // Clips at the same place count once (the first of them plays).
    std::vector<std::array<double, 2>> points;
    std::vector<int32_t> sampleOf;
    bool samePlace = false;
    for (uint32_t k = 0; k < state.sampleCount; ++k)
    {
        const std::array<double, 2> point{(static_cast<double>(sample(k).position) - minX) * state.blendScaleX,
                                          (static_cast<double>(sample(k).positionY) - minY) * state.blendScaleY};
        const bool taken = std::any_of(points.begin(), points.end(), [&](const std::array<double, 2>& o) {
            return std::fabs(o[0] - point[0]) < 1e-6 && std::fabs(o[1] - point[1]) < 1e-6;
        });
        if (taken)
        {
            samePlace = true;
            continue;
        }
        points.push_back(point);
        sampleOf.push_back(static_cast<int32_t>(state.firstSample + k));
    }
    if (samePlace)
        c.problems.push_back("blend space '" + name + "': two clips at the same position, only the first of them plays");

    const auto triangles = TriangulateDelaunay(points);
    std::vector<std::array<int32_t, 2>> edges;
    if (!triangles.empty())
    {
        // Border: the edges that belong to one triangle only.
        for (const auto& t : triangles)
            for (int e = 0; e < 3; ++e)
            {
                const int32_t from = t[e], to = t[(e + 1) % 3];
                const auto twin = std::find_if(edges.begin(), edges.end(), [&](const std::array<int32_t, 2>& o) {
                    return o[0] == to && o[1] == from;
                });
                if (twin != edges.end())
                    edges.erase(twin);
                else
                    edges.push_back({from, to});
            }
    }
    else if (points.size() >= 2u)
    {
        // All on one line: neighbours along it, like a 1D blend space.
        size_t farthest = 1;
        const auto distance2 = [&](size_t i) {
            const double dx = points[i][0] - points[0][0], dy = points[i][1] - points[0][1];
            return dx * dx + dy * dy;
        };
        for (size_t i = 2; i < points.size(); ++i)
            if (distance2(i) > distance2(farthest))
                farthest = i;
        const double dx = points[farthest][0] - points[0][0], dy = points[farthest][1] - points[0][1];
        std::vector<int32_t> order(points.size());
        for (size_t i = 0; i < order.size(); ++i)
            order[i] = static_cast<int32_t>(i);
        std::stable_sort(order.begin(), order.end(), [&](int32_t a, int32_t b) {
            return points[static_cast<size_t>(a)][0] * dx + points[static_cast<size_t>(a)][1] * dy <
                   points[static_cast<size_t>(b)][0] * dx + points[static_cast<size_t>(b)][1] * dy;
        });
        for (size_t i = 1; i < order.size(); ++i)
            edges.push_back({order[i - 1], order[i]});
    }
    for (const auto& t : triangles)
        for (const int32_t corner : t)
            c.blendTriangles.push_back(sampleOf[static_cast<size_t>(corner)]);
    for (const auto& e : edges)
        for (const int32_t end : e)
            c.blendEdges.push_back(sampleOf[static_cast<size_t>(end)]);
    state.triangleCount = static_cast<uint32_t>(triangles.size());
    state.edgeCount = static_cast<uint32_t>(edges.size());
}

} // namespace

CompiledAnimationController CompileAnimationController(const AnimationControllerAsset& asset,
                                                       const AnimationClipResolver& resolveClip)
{
    CompiledAnimationController c;
    std::unordered_map<std::string, int32_t> stateIndex;
    std::unordered_map<std::string, int32_t> parameterIndex;

    for (const auto& p : asset.parameters)
    {
        parameterIndex[p.id] = static_cast<int32_t>(c.parameters.size());
        c.parameters.push_back({p.name, p.type, p.type == AnimationParameterType::Trigger ? 0.f : p.defaultValue});
    }
    for (const auto& s : asset.states)
    {
        stateIndex[s.id] = static_cast<int32_t>(c.states.size());
        CompiledAnimationController::State state;
        state.name = s.name;
        state.kind = s.kind;
        state.speed = s.speed;
        if (IsBlendSpaceKind(s.kind))
        {
            const bool planar = s.kind == AnimationStateKind::BlendSpace2D;
            // 1D: sorted along the axis. 2D: in file order (the triangles hold the layout).
            AnimationStateDesc sorted = s;
            if (!planar)
                SortBlendSamples(sorted);
            state.firstSample = static_cast<uint32_t>(c.blendSamples.size());
            bool allLoop = true;
            for (const auto& sample : sorted.samples)
            {
                CompiledAnimationController::BlendSample compiled;
                compiled.clipAssetPath = sample.clipAssetPath;
                compiled.position = sample.position;
                compiled.positionY = planar ? sample.positionY : 0.f;
                if (resolveClip && !sample.clipAssetPath.empty())
                {
                    const AnimationClipInfo info = resolveClip(sample.clipAssetPath);
                    compiled.clip = info.handle;
                    compiled.duration = info.duration;
                    compiled.looping = info.looping;
                    compiled.found = info.found;
                }
                if (!compiled.found)
                    c.problems.push_back("blend space '" + s.name + "': clip '" + sample.clipAssetPath + "' is missing");
                else
                {
                    state.duration = std::max(state.duration, compiled.duration);
                    allLoop = allLoop && compiled.looping;
                    state.clipFound = true;
                }
                c.blendSamples.push_back(std::move(compiled));
            }
            state.sampleCount = static_cast<uint32_t>(c.blendSamples.size()) - state.firstSample;
            if (planar)
                BuildBlendSpaceTriangles(c, state, s.name);
            for (uint32_t k = 1; k < state.sampleCount && !planar; ++k)
                if (c.blendSamples[state.firstSample + k].position == c.blendSamples[state.firstSample + k - 1].position)
                {
                    c.problems.push_back("blend space '" + s.name + "': two clips at the same position, nothing is mixed between them");
                    break;
                }
            state.looping = state.clipFound && allLoop;
            if (state.sampleCount == 0u)
                c.problems.push_back("blend space '" + s.name + "' has no clips");
            const auto axisParameter = [&](const std::string& id, const char* axis) -> int32_t {
                if (id.empty())
                {
                    if (state.sampleCount > 1u)
                        c.problems.push_back("blend space '" + s.name + "' has no parameter" + axis);
                    return -1;
                }
                const auto parameter = parameterIndex.find(id);
                if (parameter == parameterIndex.end())
                {
                    c.problems.push_back("blend space '" + s.name + "' uses a deleted parameter" + axis);
                    return -1;
                }
                const auto type = c.parameters[static_cast<size_t>(parameter->second)].type;
                if (type != AnimationParameterType::Float && type != AnimationParameterType::Int)
                {
                    c.problems.push_back("blend space '" + s.name + "' needs a float or int parameter" + axis);
                    return -1;
                }
                return parameter->second;
            };
            state.blendParameter = axisParameter(s.blendParameterId, planar ? " for X" : "");
            if (planar)
            {
                state.blendParameterY = axisParameter(s.blendParameterIdY, " for Y");
                if (state.blendParameter >= 0 && state.blendParameter == state.blendParameterY)
                    c.problems.push_back("blend space '" + s.name + "' uses the same parameter for X and Y");
            }
            c.states.push_back(std::move(state));
            continue;
        }
        state.clipAssetPath = s.clipAssetPath;
        if (resolveClip && !s.clipAssetPath.empty())
        {
            const AnimationClipInfo info = resolveClip(s.clipAssetPath);
            state.clip = info.handle;
            state.duration = info.duration;
            state.looping = info.looping;
            state.clipFound = info.found;
        }
        if (!s.clipAssetPath.empty() && !state.clipFound)
            c.problems.push_back("state '" + s.name + "': clip '" + s.clipAssetPath + "' is missing");
        state.empty = s.clipAssetPath.empty();
        c.states.push_back(std::move(state));
    }

    // Sync groups: looping states only (a clip that ends has no cycle to keep in step).
    {
        std::vector<uint32_t> members;
        for (size_t i = 0; i < asset.states.size(); ++i)
        {
            const auto& s = asset.states[i];
            if (s.syncGroup.empty())
                continue;
            auto& state = c.states[i];
            if (state.duration <= 0.f)
                continue; // nothing to play: reported above
            if (!state.looping)
            {
                c.problems.push_back("state '" + s.name + "': sync group '" + s.syncGroup + "' is ignored, the state does not loop");
                continue;
            }
            const auto found = std::find(c.syncGroups.begin(), c.syncGroups.end(), s.syncGroup);
            state.syncGroup = static_cast<int32_t>(found - c.syncGroups.begin());
            if (found == c.syncGroups.end())
            {
                c.syncGroups.push_back(s.syncGroup);
                members.push_back(0u);
            }
            ++members[static_cast<size_t>(state.syncGroup)];
        }
        for (size_t g = 0; g < members.size(); ++g)
            if (members[g] == 1u)
                c.problems.push_back("sync group '" + c.syncGroups[g] + "' has only one looping state; nothing keeps in step with it");
    }

    std::vector<bool> hasExit(c.states.size(), false);
    for (size_t i = 0; i < asset.transitions.size(); ++i)
    {
        const auto& t = asset.transitions[i];
        CompiledAnimationController::Transition transition;
        transition.order = static_cast<uint32_t>(i);
        transition.priority = t.priority;
        transition.blendDuration = t.blendDuration;
        transition.hasExitTime = t.hasExitTime;
        transition.exitTime = t.exitTime;
        transition.interruptible = t.interruptible;
        if (t.from != kAnyStateId)
        {
            const auto from = stateIndex.find(t.from);
            if (from == stateIndex.end())
            {
                c.problems.push_back("transition '" + t.id + "' starts at a missing state");
                continue;
            }
            transition.from = from->second;
        }
        const auto to = stateIndex.find(t.to);
        if (to == stateIndex.end())
        {
            c.problems.push_back("transition '" + t.id + "' leads to a missing state");
            continue;
        }
        transition.to = to->second;
        transition.firstCondition = static_cast<uint32_t>(c.conditions.size());
        for (const auto& condition : t.conditions)
        {
            const auto parameter = parameterIndex.find(condition.parameterId);
            CompiledAnimationController::Condition compiled;
            compiled.op = condition.op;
            compiled.value = condition.value;
            if (parameter == parameterIndex.end())
            {
                transition.valid = false;
                c.problems.push_back("transition '" + t.id + "' uses a deleted parameter");
            }
            else
                compiled.parameter = parameter->second;
            c.conditions.push_back(compiled);
        }
        transition.conditionCount = static_cast<uint32_t>(c.conditions.size()) - transition.firstCondition;
        if (transition.from >= 0)
            hasExit[static_cast<size_t>(transition.from)] = true;
        c.transitions.push_back(transition);
    }

    // Per state its outgoing transitions, best first; Any State separately.
    std::vector<uint32_t> order(c.transitions.size());
    for (uint32_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        return Better(c.transitions[a], c.transitions[b]);
    });
    for (size_t s = 0; s < c.states.size(); ++s)
    {
        c.states[s].firstTransition = static_cast<uint32_t>(c.stateTransitions.size());
        for (const uint32_t t : order)
            if (c.transitions[t].from == static_cast<int32_t>(s))
                c.stateTransitions.push_back(t);
        c.states[s].transitionCount = static_cast<uint32_t>(c.stateTransitions.size()) - c.states[s].firstTransition;
    }
    for (const uint32_t t : order)
        if (c.transitions[t].from < 0)
            c.anyTransitions.push_back(t);

    if (const auto entry = stateIndex.find(asset.entryState); entry != stateIndex.end())
        c.entry = entry->second;
    else if (!c.states.empty())
    {
        c.entry = 0;
        if (!asset.entryState.empty())
            c.problems.push_back("entry state is missing; the first state is used");
    }
    for (size_t s = 0; s < c.states.size(); ++s)
        if ((!c.states[s].clipAssetPath.empty() || c.states[s].sampleCount > 0u) && !hasExit[s] && c.anyTransitions.empty() &&
            !c.states[s].looping && c.states.size() > 1u)
            c.problems.push_back("state '" + c.states[s].name + "' has no way out");

    // Layers: each its own state machine over the same parameters.
    for (const auto& layer : asset.layers)
    {
        AnimationControllerAsset sub;
        sub.parameters = asset.parameters;
        sub.entryState = layer.graph.entryState;
        sub.states = layer.graph.states;
        sub.transitions = layer.graph.transitions;
        auto machine = std::make_shared<CompiledAnimationController>(CompileAnimationController(sub, resolveClip));
        const std::string name = layer.name.empty() ? layer.id : layer.name;
        for (const std::string& problem : machine->problems)
            c.problems.push_back("layer '" + name + "': " + problem);
        machine->problems.clear();
        CompiledAnimationController::Layer compiled;
        compiled.name = name;
        compiled.weight = std::clamp(layer.weight, 0.f, 1.f);
        compiled.blend = layer.blend;
        compiled.maskBones = layer.maskBones;
        compiled.machine = std::move(machine);
        c.layers.push_back(std::move(compiled));
    }

    // A trigger used by several layers is taken by the first that reacts (the base
    // first, then the layers from the bottom up): the others never see it.
    if (!asset.layers.empty())
        for (const auto& p : asset.parameters)
        {
            if (p.type != AnimationParameterType::Trigger)
                continue;
            const auto uses = [&](const std::vector<AnimationTransitionDesc>& transitions) {
                return std::any_of(transitions.begin(), transitions.end(), [&](const AnimationTransitionDesc& t) {
                    return std::any_of(t.conditions.begin(), t.conditions.end(), [&](const AnimationConditionDesc& cd) {
                        return cd.parameterId == p.id && cd.op == AnimationConditionOp::Triggered;
                    });
                });
            };
            std::vector<std::string> users;
            if (uses(asset.transitions))
                users.push_back("the base layer");
            for (const auto& layer : asset.layers)
                if (uses(layer.graph.transitions))
                    users.push_back("layer '" + (layer.name.empty() ? layer.id : layer.name) + "'");
            if (users.size() < 2u)
                continue;
            std::string list;
            for (size_t i = 0; i < users.size(); ++i)
                list += (i == 0 ? "" : i + 1 == users.size() ? " and " : ", ") + users[i];
            c.problems.push_back("trigger '" + p.name + "' is used by " + list + ": only " + users.front() +
                                 " reacts to it, it uses the trigger up");
        }
    return c;
}

// =============================================================================
// Runtime
// =============================================================================

float AnimationControllerInstance::CurrentWeight() const noexcept
{
    if (!Blending() || blendDuration <= 0.f)
        return 1.f;
    return std::clamp(blendElapsed / blendDuration, 0.f, 1.f);
}

void ResetAnimationController(const CompiledAnimationController& controller, AnimationControllerInstance& instance)
{
    instance.parameters.resize(controller.parameters.size());
    for (size_t i = 0; i < controller.parameters.size(); ++i)
        instance.parameters[i] = controller.parameters[i].defaultValue;
    instance.current = controller.entry;
    instance.currentTime = 0.f;
    instance.previous = -1;
    instance.previousTime = 0.f;
    instance.previousFrozen = false;
    instance.blendElapsed = 0.f;
    instance.blendDuration = 0.f;
    instance.blendInterruptible = true;
    instance.lastTransition = -1;
    instance.blendTransition = -1;
    instance.synced = false;
    instance.steppedCurrent = 0.f;
    instance.steppedPrevious = 0.f;
}

float NormalizedStateTime(const CompiledAnimationController& controller, int32_t state, float time) noexcept
{
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return 0.f;
    const auto& s = controller.states[static_cast<size_t>(state)];
    if (s.duration <= 0.f)
        return 1.f;
    return IsBlendSpaceKind(s.kind) ? time : time / s.duration;
}

float StateSampleTime(const CompiledAnimationController& controller, int32_t state, float time) noexcept
{
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return 0.f;
    const auto& s = controller.states[static_cast<size_t>(state)];
    if (s.duration <= 0.f)
        return 0.f;
    if (s.looping)
    {
        float wrapped = std::fmod(time, s.duration);
        return wrapped < 0.f ? wrapped + s.duration : wrapped;
    }
    return std::clamp(time, 0.f, s.duration);
}

BlendSpaceWeights EvaluateBlendSpace1D(const CompiledAnimationController& controller, int32_t state, float value) noexcept
{
    BlendSpaceWeights w;
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return w;
    const auto& s = controller.states[static_cast<size_t>(state)];
    if (s.kind != AnimationStateKind::BlendSpace1D || s.sampleCount == 0u)
        return w;
    const int32_t first = static_cast<int32_t>(s.firstSample);
    const int32_t last = first + static_cast<int32_t>(s.sampleCount) - 1;
    const auto at = [&](int32_t i) { return controller.blendSamples[static_cast<size_t>(i)].position; };
    if (!std::isfinite(value) || value <= at(first))
    {
        w.a = w.b = first;
        return w;
    }
    if (value >= at(last))
    {
        w.a = w.b = last;
        return w;
    }
    int32_t b = first + 1;
    while (b < last && at(b) <= value)
        ++b;
    w.a = b - 1;
    w.b = b;
    const float span = at(b) - at(w.a);   // > 0: at(a) <= value < at(b)
    w.weightB = span > 0.f ? std::clamp((value - at(w.a)) / span, 0.f, 1.f) : 1.f;
    return w;
}

BlendSpaceWeights BlendSpaceWeightsOf(const CompiledAnimationController& controller, int32_t state,
                                      const AnimationControllerInstance& instance) noexcept
{
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return {};
    const auto& s = controller.states[static_cast<size_t>(state)];
    const auto valueOf = [&](int32_t parameter, float missing) {
        return parameter >= 0 && static_cast<size_t>(parameter) < instance.parameters.size()
                   ? instance.parameters[static_cast<size_t>(parameter)]
                   : missing;
    };
    // 2D: an axis without parameter stays at 0.
    if (s.kind == AnimationStateKind::BlendSpace2D)
        return EvaluateBlendSpace2D(controller, state, valueOf(s.blendParameter, 0.f), valueOf(s.blendParameterY, 0.f));
    return EvaluateBlendSpace1D(controller, state, valueOf(s.blendParameter, -std::numeric_limits<float>::infinity()));
}

BlendSpaceWeights EvaluateBlendSpace2D(const CompiledAnimationController& controller, int32_t state, float x, float y) noexcept
{
    BlendSpaceWeights w;
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return w;
    const auto& s = controller.states[static_cast<size_t>(state)];
    if (s.kind != AnimationStateKind::BlendSpace2D || s.sampleCount == 0u)
        return w;
    struct Point { double x, y; };
    const auto at = [&](int32_t sample) {
        const auto& b = controller.blendSamples[static_cast<size_t>(sample)];
        return Point{(static_cast<double>(b.position) - s.blendOriginX) * s.blendScaleX,
                     (static_cast<double>(b.positionY) - s.blendOriginY) * s.blendScaleY};
    };
    // A value that is no number counts as 0.
    const Point p{((std::isfinite(x) ? static_cast<double>(x) : 0.0) - s.blendOriginX) * s.blendScaleX,
                  ((std::isfinite(y) ? static_cast<double>(y) : 0.0) - s.blendOriginY) * s.blendScaleY};
    // Up to three samples with their shares; shares of (almost) nothing drop out.
    const auto result = [&](const int32_t* samples, const double* shares, int count) {
        constexpr double kNone = 1e-6;
        int32_t kept[3];
        double share[3];
        int n = 0;
        double sum = 0.0;
        for (int i = 0; i < count; ++i)
            if (shares[i] > kNone)
            {
                kept[n] = samples[i];
                share[n] = shares[i];
                sum += shares[i];
                ++n;
            }
        if (n == 0)
        {
            // Cannot happen with shares that sum to 1; keep the largest.
            int best = 0;
            for (int i = 1; i < count; ++i)
                if (shares[i] > shares[best])
                    best = i;
            kept[0] = samples[best];
            share[0] = sum = 1.0;
            n = 1;
        }
        w.a = kept[0];
        w.b = n > 1 ? kept[1] : kept[0];
        w.weightB = n > 1 ? static_cast<float>(share[1] / sum) : 0.f;
        w.c = n > 2 ? kept[2] : -1;
        w.weightC = n > 2 ? static_cast<float>(share[2] / sum) : 0.f;
        return w;
    };
    // Inside a triangle: barycentric shares.
    for (uint32_t t = 0; t < s.triangleCount; ++t)
    {
        const int32_t* corners = &controller.blendTriangles[(static_cast<size_t>(s.firstTriangle) + t) * 3u];
        const Point a = at(corners[0]), b = at(corners[1]), c = at(corners[2]);
        const double area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::fabs(area) < 1e-12)
            continue;
        const double shares[3] = {((b.x - p.x) * (c.y - p.y) - (b.y - p.y) * (c.x - p.x)) / area,
                                  ((c.x - p.x) * (a.y - p.y) - (c.y - p.y) * (a.x - p.x)) / area,
                                  ((a.x - p.x) * (b.y - p.y) - (a.y - p.y) * (b.x - p.x)) / area};
        constexpr double kEdge = -1e-9;
        if (shares[0] >= kEdge && shares[1] >= kEdge && shares[2] >= kEdge)
            return result(corners, shares, 3);
    }
    // Outside: the nearest point of the border.
    if (s.edgeCount == 0u)
    {
        w.a = w.b = static_cast<int32_t>(s.firstSample);
        return w;
    }
    double best = std::numeric_limits<double>::max();
    int32_t bestSamples[2] = {static_cast<int32_t>(s.firstSample), static_cast<int32_t>(s.firstSample)};
    double bestShares[2] = {1.0, 0.0};
    for (uint32_t e = 0; e < s.edgeCount; ++e)
    {
        const int32_t* ends = &controller.blendEdges[(static_cast<size_t>(s.firstEdge) + e) * 2u];
        const Point a = at(ends[0]), b = at(ends[1]);
        const double dx = b.x - a.x, dy = b.y - a.y;
        const double length2 = dx * dx + dy * dy;
        const double along = length2 > 0.0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length2, 0.0, 1.0) : 0.0;
        const double ox = a.x + dx * along - p.x, oy = a.y + dy * along - p.y;
        const double distance2 = ox * ox + oy * oy;
        if (distance2 < best)
        {
            best = distance2;
            bestSamples[0] = ends[0];
            bestSamples[1] = ends[1];
            bestShares[0] = 1.0 - along;
            bestShares[1] = along;
        }
    }
    return result(bestSamples, bestShares, 2);
}

float BlendSpaceCycleDuration(const CompiledAnimationController& controller, const BlendSpaceWeights& weights) noexcept
{
    if (weights.a < 0)
        return 0.f;
    const float da = controller.blendSamples[static_cast<size_t>(weights.a)].duration;
    const float db = controller.blendSamples[static_cast<size_t>(weights.b)].duration;
    if (weights.c >= 0)
    {
        // Three clips (2D): the mix of their durations by weight.
        const float dc = controller.blendSamples[static_cast<size_t>(weights.c)].duration;
        const float shares[3] = {weights.WeightA(), weights.weightB, weights.weightC};
        const float durations[3] = {da, db, dc};
        float sum = 0.f, total = 0.f;
        for (int i = 0; i < 3; ++i)
            if (durations[i] > 0.f)
            {
                sum += shares[i] * durations[i];
                total += shares[i];
            }
        return total > 0.f ? sum / total : std::max({da, db, dc});
    }
    // A sample without clip (duration 0) does not shorten the cycle.
    if (da <= 0.f) return db;
    if (db <= 0.f) return da;
    return da + (db - da) * weights.weightB;
}

float BlendSampleTime(const CompiledAnimationController& controller, int32_t state, int32_t sample, float phase,
                      bool unwrapped) noexcept
{
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size() || sample < 0 ||
        static_cast<size_t>(sample) >= controller.blendSamples.size())
        return 0.f;
    const float duration = controller.blendSamples[static_cast<size_t>(sample)].duration;
    if (duration <= 0.f)
        return 0.f;
    const float time = phase * duration;
    if (unwrapped)
        return time;
    if (controller.states[static_cast<size_t>(state)].looping)
    {
        const float wrapped = std::fmod(time, duration);
        return wrapped < 0.f ? wrapped + duration : wrapped;
    }
    return std::clamp(time, 0.f, duration);
}

float StateTimeStep(const CompiledAnimationController& controller, const AnimationControllerInstance& instance,
                    int32_t state, float dt) noexcept
{
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return 0.f;
    const auto& s = controller.states[static_cast<size_t>(state)];
    if (!IsBlendSpaceKind(s.kind) || s.duration <= 0.f)
        return dt * s.speed;
    const float cycle = BlendSpaceCycleDuration(controller, BlendSpaceWeightsOf(controller, state, instance));
    return cycle > 0.f ? dt * s.speed / cycle : 0.f;
}

float StatePhaseRate(const CompiledAnimationController& controller, const AnimationControllerInstance& instance,
                     int32_t state) noexcept
{
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return 0.f;
    const auto& s = controller.states[static_cast<size_t>(state)];
    if (s.duration <= 0.f)
        return 0.f;
    return IsBlendSpaceKind(s.kind) ? StateTimeStep(controller, instance, state, 1.f) : s.speed / s.duration;
}

bool StatesSync(const CompiledAnimationController& controller, int32_t a, int32_t b) noexcept
{
    if (a < 0 || b < 0 || static_cast<size_t>(a) >= controller.states.size() || static_cast<size_t>(b) >= controller.states.size())
        return false;
    const int32_t group = controller.states[static_cast<size_t>(a)].syncGroup;
    return group >= 0 && group == controller.states[static_cast<size_t>(b)].syncGroup;
}

bool StepAnimationController(const CompiledAnimationController& controller, AnimationControllerInstance& instance, float dt)
{
    instance.lastTransition = -1;
    if (instance.current < 0 || static_cast<size_t>(instance.current) >= controller.states.size())
        return false;

    instance.steppedPrevious = 0.f;
    if (instance.synced && instance.previous >= 0)
    {
        // One phase step for both: the cycle lasts the mix of both cycle lengths
        // by the fade weight (as in a blend space), so the pace changes smoothly.
        const float rateCurrent = StatePhaseRate(controller, instance, instance.current);
        const float ratePrevious = StatePhaseRate(controller, instance, instance.previous);
        const float weight = instance.CurrentWeight();
        const float rate = rateCurrent > 0.f && ratePrevious > 0.f
                               ? 1.f / (1.f / ratePrevious + (1.f / rateCurrent - 1.f / ratePrevious) * weight)
                               : ratePrevious + (rateCurrent - ratePrevious) * weight;
        const auto timeOf = [&](int32_t state, float phase) {
            const auto& s = controller.states[static_cast<size_t>(state)];
            return IsBlendSpaceKind(s.kind) ? phase : phase * s.duration;
        };
        instance.steppedCurrent = timeOf(instance.current, dt * rate);
        instance.steppedPrevious = timeOf(instance.previous, dt * rate);
    }
    else
    {
        instance.steppedCurrent = StateTimeStep(controller, instance, instance.current, dt);
        if (instance.previous >= 0)
            instance.steppedPrevious = StateTimeStep(controller, instance, instance.previous, dt);
    }
    instance.currentTime += instance.steppedCurrent;
    if (instance.Blending())
    {
        if (instance.previous >= 0)
            instance.previousTime += instance.steppedPrevious;
        instance.blendElapsed += dt;
        if (instance.blendElapsed >= instance.blendDuration)
        {
            instance.previous = -1;
            instance.previousFrozen = false;
            instance.blendElapsed = 0.f;
            instance.blendDuration = 0.f;
            instance.synced = false;
        }
    }
    if (instance.Blending() && !instance.blendInterruptible)
        return false;

    const CompiledAnimationController::Transition* best = nullptr;
    int32_t bestIndex = -1;
    const auto consider = [&](uint32_t index) {
        const auto& transition = controller.transitions[index];
        if (best && !Better(transition, *best))
            return;
        if (transition.from < 0 && transition.to == instance.current)
            return; // Any State never re-enters the current state
        if (!TransitionReady(controller, transition, instance))
            return;
        best = &transition;
        bestIndex = static_cast<int32_t>(index);
    };
    const auto& state = controller.states[static_cast<size_t>(instance.current)];
    for (uint32_t i = 0; i < state.transitionCount; ++i)
        consider(controller.stateTransitions[state.firstTransition + i]);
    for (const uint32_t index : controller.anyTransitions)
        consider(index);
    if (!best)
        return false;

    // Triggers are consumed by the transition that used them.
    for (uint32_t i = 0; i < best->conditionCount; ++i)
    {
        const auto& condition = controller.conditions[best->firstCondition + i];
        if (condition.parameter >= 0 &&
            controller.parameters[static_cast<size_t>(condition.parameter)].type == AnimationParameterType::Trigger)
            instance.parameters[static_cast<size_t>(condition.parameter)] = 0.f;
    }
    BeginFade(controller, instance, best->to, best->blendDuration, best->interruptible);
    instance.lastTransition = bestIndex;
    instance.blendTransition = bestIndex;
    return true;
}

void CrossFadeToState(const CompiledAnimationController& controller, AnimationControllerInstance& instance,
                      int32_t state, float blendDuration)
{
    if (state < 0 || static_cast<size_t>(state) >= controller.states.size())
        return;
    BeginFade(controller, instance, state, std::max(0.f, blendDuration), true);
    instance.blendTransition = -1;
}

// =============================================================================
// Library
// =============================================================================

void AnimationControllerLibrary::SetAssetRoot(const std::filesystem::path& assetRoot)
{
    if (assetRoot != m_assetRoot)
        m_entries.clear();
    m_assetRoot = assetRoot;
}

void AnimationControllerLibrary::Clear()
{
    m_entries.clear();
}

std::shared_ptr<const CompiledAnimationController> AnimationControllerLibrary::Get(const std::string& assetPath)
{
    if (assetPath.empty())
        return nullptr;
    Entry& entry = m_entries[assetPath];
    const auto now = std::chrono::steady_clock::now();
    if (entry.fromMemory || (entry.loaded && now - entry.checked < std::chrono::milliseconds(500)))
        return entry.compiled;
    entry.checked = now;
    const std::filesystem::path path = m_assetRoot / PathFromUtf8(assetPath);
    std::error_code ec;
    const auto stamp = engine::platform::AssetTime(path, ec);
    if (entry.loaded && stamp == entry.stamp)
        return entry.compiled;
    entry.stamp = ec ? std::filesystem::file_time_type{} : stamp;
    entry.loaded = true;

    engine::platform::AssetInput in(path, std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    AnimationControllerAsset asset;
    std::string error;
    if (source.empty() || !ParseAnimationController(source, asset, &error))
    {
        if (!entry.failed)
            Debug::LogWarning("AnimationController: could not read '%s': %s", assetPath.c_str(),
                              source.empty() ? "file missing or empty" : error.c_str());
        entry.failed = true;
        entry.compiled = nullptr;
        return nullptr;
    }
    entry.failed = false;
    auto compiled = std::make_shared<CompiledAnimationController>(CompileAnimationController(asset, m_resolver));
    for (const std::string& problem : compiled->problems)
        Debug::LogWarning("AnimationController: '%s': %s", assetPath.c_str(), problem.c_str());
    entry.compiled = std::move(compiled);
    return entry.compiled;
}

void AnimationControllerLibrary::Set(const std::string& assetPath, const AnimationControllerAsset& asset)
{
    Entry& entry = m_entries[assetPath];
    entry.compiled = std::make_shared<CompiledAnimationController>(CompileAnimationController(asset, m_resolver));
    entry.failed = false;
    entry.fromMemory = true;
}

} // namespace engine::addons::animation
