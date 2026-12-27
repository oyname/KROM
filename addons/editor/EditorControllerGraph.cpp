#include "addons/editor/EditorControllerGraph.hpp"
#include <utility>

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/animation/AnimationComponents.hpp"
#include "addons/editor/EditorAnimationControllers.hpp"
#include "addons/editor/EditorAnimationWindow.hpp"
#include "addons/editor/EditorCard.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorGraphCanvas.hpp"
#include "addons/editor/EditorIcons.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/editor/EditorModelClips.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "addons/editor/EditorTheme.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "animation/ModelClipSettings.hpp"
#include "assets/SkeletonAsset.hpp"
#include "assets/AssetPipeline.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/PathUtf8.hpp"
#include "imgui_internal.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>

namespace engine::renderer::addons::editor {

namespace {

namespace anim = ::engine::addons::animation;
using anim::AnimationConditionOp;
using anim::AnimationParameterType;

constexpr float kNodeWidth = 170.f;
constexpr float kNodeHeight = 46.f;
constexpr float kSpecialWidth = 110.f;
constexpr float kGrid = graph_canvas::kGrid;
constexpr const char* kEntryNode = "#entry";

struct GraphState
{
    std::string path;                         // relative to Assets
    anim::AnimationControllerAsset asset;     // working copy
    bool dirty = false;
    uint64_t version = 0;                     // bumped by every change (compile cache)
    std::string selection;                    // state, transition, parameter or layer id
    std::string layer;                        // layer whose graph is shown, "" = base layer

    // View
    ImVec2 pan{40.f, 40.f};
    float zoom = 1.f;

    // Interaction
    std::string dragNode;                     // state id, kEntryNode or kAnyStateId
    ImVec2 dragOffset{};
    std::string linkFrom;                     // pending "create transition"
    ImVec2 popupWorld{};
    std::string popupNode;
    std::string popupTransition;

    // Undo: the state before the running edit, recorded once it ends.
    bool gestureActive = false;
    anim::AnimationControllerAsset gestureBefore;

    // Unsaved changes question on close
    bool askUnsaved = false;

    // Screen positions of the last frame (state centres, arrow middles).
    std::vector<std::pair<std::string, ImVec2>> drawnAt;

    // Blend space axis: a clip tick being dragged (sample index), with the
    // axis range frozen while it moves.
    std::string blendDragState;
    int blendDragSample = -1;
    float blendDragLo = 0.f, blendDragHi = 1.f;
    float blendDragLoY = 0.f, blendDragHiY = 1.f;   // 2D: the second axis

    // Compiled view for problems (clip missing etc.)
    uint64_t compiledVersion = ~0ull;
    anim::CompiledAnimationController compiled;
};

GraphState& G()
{
    static GraphState state;
    return state;
}

// The layer whose graph is shown; nullptr for the base layer (also when the
// layer was deleted, e.g. by undo).
anim::AnimationLayerDesc* ActiveLayer()
{
    GraphState& g = G();
    if (g.layer.empty())
        return nullptr;
    for (auto& layer : g.asset.layers)
        if (layer.id == g.layer)
            return &layer;
    return nullptr;
}

int32_t ActiveLayerIndex()
{
    const anim::AnimationLayerDesc* layer = ActiveLayer();
    return layer ? static_cast<int32_t>(layer - G().asset.layers.data()) : -1;
}

anim::AnimationLayerDesc* FindLayer(const std::string& id)
{
    for (auto& layer : G().asset.layers)
        if (layer.id == id)
            return &layer;
    return nullptr;
}

std::string LayerLabel(const anim::AnimationLayerDesc& layer)
{
    return layer.name.empty() ? layer.id : layer.name;
}

// The state machine being edited: the base graph or the active layer's.
struct GraphView
{
    std::string&                               entryState;
    std::vector<anim::AnimationStateDesc>&     states;
    std::vector<anim::AnimationTransitionDesc>& transitions;
    float& entryPosX;
    float& entryPosY;
    float& anyPosX;
    float& anyPosY;

    [[nodiscard]] const anim::AnimationStateDesc* FindState(const std::string& id) const
    {
        for (const auto& state : states)
            if (state.id == id)
                return &state;
        return nullptr;
    }
};

GraphView Graph()
{
    if (anim::AnimationLayerDesc* layer = ActiveLayer())
    {
        auto& l = layer->graph;
        return {l.entryState, l.states, l.transitions, l.entryPosX, l.entryPosY, l.anyPosX, l.anyPosY};
    }
    auto& a = G().asset;
    return {a.entryState, a.states, a.transitions, a.entryPosX, a.entryPosY, a.anyPosX, a.anyPosY};
}

// ---------------------------------------------------------------------------
// Edits and undo
// ---------------------------------------------------------------------------

void BeginEdit()
{
    GraphState& g = G();
    if (!g.gestureActive)
    {
        g.gestureBefore = g.asset;
        g.gestureActive = true;
    }
    g.dirty = true;
    ++g.version;
}

void ApplySnapshot(const std::string& path, const anim::AnimationControllerAsset& asset)
{
    GraphState& g = G();
    if (g.path != path)
        return;
    g.asset = asset;
    g.gestureActive = false;
    g.dirty = true;
    ++g.version;
}

bool SaveGraph(EditorFrameContext& ctx)
{
    GraphState& g = G();
    if (g.path.empty() || !ctx.assetPipeline)
        return false;
    const std::filesystem::path file = ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(g.path);
    if (!WriteTextFileAtomically(file, anim::SerializeAnimationController(g.asset)))
    {
        ctx.lastFileMessage = Translate("status.save_failed");
        return false;
    }
    g.dirty = false;
    return true;
}

// One undo step per finished edit (drag, typing, a menu command).
void CommitEdit(EditorFrameContext& ctx)
{
    GraphState& g = G();
    if (!g.gestureActive || ImGui::IsAnyMouseDown() || ImGui::IsAnyItemActive())
        return;
    g.gestureActive = false;
    if (g.gestureBefore == g.asset)
        return;
    RecordEditorValueChange(ctx, "history.edit_controller",
        [path = g.path, before = g.gestureBefore] { ApplySnapshot(path, before); },
        [path = g.path, after = g.asset] { ApplySnapshot(path, after); });
    if (GetEditorPreferences().autoSaveEditors)
        SaveGraph(ctx);
}

anim::AnimationStateDesc* FindState(const std::string& id)
{
    for (auto& state : Graph().states)
        if (state.id == id)
            return &state;
    return nullptr;
}

anim::AnimationTransitionDesc* FindTransition(const std::string& id)
{
    for (auto& transition : Graph().transitions)
        if (transition.id == id)
            return &transition;
    return nullptr;
}

anim::AnimationParameterDesc* FindParameter(const std::string& id)
{
    for (auto& parameter : G().asset.parameters)
        if (parameter.id == id)
            return &parameter;
    return nullptr;
}

std::string UniqueStateName(const std::string& base)
{
    const auto taken = [](const std::string& name) {
        const auto& states = Graph().states;
        return std::any_of(states.begin(), states.end(), [&](const auto& s) { return s.name == name; });
    };
    if (!taken(base))
        return base;
    for (int i = 2;; ++i)
        if (const std::string name = base + " " + std::to_string(i); !taken(name))
            return name;
}

std::string UniqueParameterName(const std::string& base)
{
    const auto taken = [](const std::string& name) {
        const auto& parameters = G().asset.parameters;
        return std::any_of(parameters.begin(), parameters.end(), [&](const auto& p) { return p.name == name; });
    };
    if (!taken(base))
        return base;
    for (int i = 2;; ++i)
        if (const std::string name = base + std::to_string(i); !taken(name))
            return name;
}

float Snap(float value)
{
    return graph_canvas::Snap(value);
}

// Operators that fit a parameter type, first = default.
std::vector<AnimationConditionOp> OpsFor(AnimationParameterType type)
{
    switch (type)
    {
    case AnimationParameterType::Int:
        return {AnimationConditionOp::Greater, AnimationConditionOp::Less, AnimationConditionOp::Equals, AnimationConditionOp::NotEquals};
    case AnimationParameterType::Bool:    return {AnimationConditionOp::IsTrue, AnimationConditionOp::IsFalse};
    case AnimationParameterType::Trigger: return {AnimationConditionOp::Triggered};
    default:                              return {AnimationConditionOp::Greater, AnimationConditionOp::Less};
    }
}

const char* OpSymbol(AnimationConditionOp op)
{
    switch (op)
    {
    case AnimationConditionOp::Greater:   return ">";
    case AnimationConditionOp::Less:      return "<";
    case AnimationConditionOp::Equals:    return "==";
    case AnimationConditionOp::NotEquals: return "!=";
    case AnimationConditionOp::IsTrue:    return "= true";
    case AnimationConditionOp::IsFalse:   return "= false";
    default:                              return "";
    }
}

const char* TypeLabel(AnimationParameterType type)
{
    switch (type)
    {
    case AnimationParameterType::Int:     return "Int";
    case AnimationParameterType::Bool:    return "Bool";
    case AnimationParameterType::Trigger: return "Trigger";
    default:                              return "Float";
    }
}

bool TransitionValid(const anim::AnimationTransitionDesc& t)
{
    return std::all_of(t.conditions.begin(), t.conditions.end(), [](const auto& c) { return FindParameter(c.parameterId) != nullptr; });
}

// Short form of the conditions for the arrow: "speed > 2.5 & attack".
std::string ConditionText(const anim::AnimationTransitionDesc& t)
{
    std::string text;
    for (const auto& c : t.conditions)
    {
        if (!text.empty())
            text += " & ";
        const auto* p = FindParameter(c.parameterId);
        const std::string name = p ? p->name : std::string("?");
        if (c.op == AnimationConditionOp::Triggered)
            text += name;
        else if (c.op == AnimationConditionOp::IsTrue)
            text += name;
        else if (c.op == AnimationConditionOp::IsFalse)
            text += "!" + name;
        else
        {
            char value[32];
            if (p && p->type == AnimationParameterType::Int)
                std::snprintf(value, sizeof(value), "%d", static_cast<int>(std::lround(c.value)));
            else
                std::snprintf(value, sizeof(value), "%g", c.value);
            text += name + " " + OpSymbol(c.op) + " " + value;
        }
    }
    if (t.hasExitTime)
    {
        char exit[32];
        std::snprintf(exit, sizeof(exit), "%s@%g", text.empty() ? "" : " ", t.exitTime);
        text += exit;
    }
    return text;
}

const anim::CompiledAnimationController& CompiledAll(EditorFrameContext& ctx)
{
    GraphState& g = G();
    if (g.compiledVersion != g.version)
    {
        g.compiled = anim::CompileAnimationController(g.asset, MakeEditorClipResolver(ctx));
        g.compiledVersion = g.version;
    }
    return g.compiled;
}

// The compiled state machine of the graph shown (base or active layer).
const anim::CompiledAnimationController& Compiled(EditorFrameContext& ctx)
{
    const auto& all = CompiledAll(ctx);
    const int32_t layer = ActiveLayerIndex();
    if (layer >= 0 && static_cast<size_t>(layer) < all.layers.size() && all.layers[static_cast<size_t>(layer)].machine)
        return *all.layers[static_cast<size_t>(layer)].machine;
    return all;
}

bool StateClipFound(EditorFrameContext& ctx, const std::string& stateId)
{
    const auto& c = Compiled(ctx);
    const auto& states = Graph().states;
    for (size_t i = 0; i < states.size() && i < c.states.size(); ++i)
        if (states[i].id == stateId)
            return c.states[i].clipFound;
    return false;
}

bool IsBlendSpace(const anim::AnimationStateDesc& state)
{
    return anim::IsBlendSpaceKind(state.kind);
}

bool IsBlendSpace2D(const anim::AnimationStateDesc& state)
{
    return state.kind == anim::AnimationStateKind::BlendSpace2D;
}

// A new clip goes one step past the highest one on the axis; rows keep the user's order.
float NextBlendPosition(const anim::AnimationStateDesc& state)
{
    if (state.samples.empty())
        return 0.f;
    float hi = state.samples.front().position;
    for (const auto& sample : state.samples)
        hi = std::max(hi, sample.position);
    return hi + 1.f;
}

// A clip of the state (or of one of its blend samples) is set but cannot be found.
bool StateMissingClip(EditorFrameContext& ctx, const anim::AnimationStateDesc& state)
{
    if (!IsBlendSpace(state))
        return !state.clipAssetPath.empty() && !StateClipFound(ctx, state.id);
    const auto& c = Compiled(ctx);
    const auto& states = Graph().states;
    for (size_t i = 0; i < states.size() && i < c.states.size(); ++i)
        if (states[i].id == state.id)
            for (uint32_t k = 0; k < c.states[i].sampleCount; ++k)
                if (!c.blendSamples[c.states[i].firstSample + k].found)
                    return true;
    return false;
}

bool StateHasClips(const anim::AnimationStateDesc& state)
{
    return IsBlendSpace(state) ? !state.samples.empty() : !state.clipAssetPath.empty();
}

// Float and int parameters can drive a blend space.
bool IsAxisParameter(const anim::AnimationParameterDesc& p)
{
    return p.type == AnimationParameterType::Float || p.type == AnimationParameterType::Int;
}

bool StateHasExit(EditorFrameContext& ctx, const anim::AnimationStateDesc& state)
{
    const auto& g = G();
    if (!StateHasClips(state) || Graph().states.size() < 2u)
        return true;
    for (const auto& t : Graph().transitions)
        if (t.from == state.id || t.from == anim::kAnyStateId)
            return true;
    const auto& c = Compiled(ctx);
    for (size_t i = 0; i < Graph().states.size() && i < c.states.size(); ++i)
        if (Graph().states[i].id == state.id)
            return c.states[i].looping;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Public edit functions
// ---------------------------------------------------------------------------

const std::string& ControllerGraphPath() { return G().path; }

const anim::AnimationControllerAsset* ControllerGraphAsset()
{
    return G().path.empty() ? nullptr : &G().asset;
}

bool ControllerGraphDirty() { return G().dirty; }

uint64_t ControllerGraphVersion() { return G().version; }

std::string ControllerGraphAddState(EditorFrameContext& ctx, const std::string& clipAssetPath, float x, float y)
{
    GraphState& g = G();
    if (g.path.empty())
        return {};
    BeginEdit();
    anim::AnimationStateDesc state;
    state.id = g.asset.NewId('s');
    const std::string label = EditorClipLabel(ctx, clipAssetPath);
    state.name = UniqueStateName(label.empty() ? "State" : label);
    state.clipAssetPath = clipAssetPath;
    state.posX = x;
    state.posY = y;
    if (Graph().states.empty() || !Graph().FindState(Graph().entryState))
        Graph().entryState = state.id;
    Graph().states.push_back(state);
    g.selection = state.id;
    return state.id;
}

std::string ControllerGraphAddBlendSpace(EditorFrameContext&, float x, float y, bool planar)
{
    GraphState& g = G();
    if (g.path.empty())
        return {};
    BeginEdit();
    anim::AnimationStateDesc state;
    state.id = g.asset.NewId('s');
    state.kind = planar ? anim::AnimationStateKind::BlendSpace2D : anim::AnimationStateKind::BlendSpace1D;
    state.name = UniqueStateName("Blend Space");
    // The first float/int parameter drives it (2D: the first two).
    for (const auto& p : g.asset.parameters)
        if (IsAxisParameter(p))
        {
            if (state.blendParameterId.empty())
                state.blendParameterId = p.id;
            else if (planar && state.blendParameterIdY.empty())
                state.blendParameterIdY = p.id;
        }
    state.posX = x;
    state.posY = y;
    if (Graph().states.empty() || !Graph().FindState(Graph().entryState))
        Graph().entryState = state.id;
    Graph().states.push_back(state);
    g.selection = state.id;
    return state.id;
}

bool ControllerGraphAddBlendSample(EditorFrameContext&, const std::string& stateId, const std::string& clipAssetPath)
{
    auto* state = FindState(stateId);
    if (!state || !IsBlendSpace(*state) || clipAssetPath.empty())
        return false;
    BeginEdit();
    state->samples.push_back({clipAssetPath, NextBlendPosition(*state)});
    return true;
}

bool ControllerGraphConvertToBlendSpace(EditorFrameContext& ctx, const std::string& stateId)
{
    auto* state = FindState(stateId);
    if (!state || IsBlendSpace(*state))
        return false;
    BeginEdit();
    state->kind = anim::AnimationStateKind::BlendSpace1D;
    if (!state->clipAssetPath.empty())
        state->samples.push_back({state->clipAssetPath, 0.f});
    state->clipAssetPath.clear();
    if (state->blendParameterId.empty())
        for (const auto& p : G().asset.parameters)
            if (IsAxisParameter(p))
            {
                state->blendParameterId = p.id;
                break;
            }
    (void)ctx;
    return true;
}

std::string ControllerGraphAddTransition(EditorFrameContext&, const std::string& fromId, const std::string& toId)
{
    GraphState& g = G();
    if (g.path.empty() || !Graph().FindState(toId) || (fromId != anim::kAnyStateId && !Graph().FindState(fromId)))
        return {};
    BeginEdit();
    anim::AnimationTransitionDesc transition;
    transition.id = g.asset.NewId('t');
    transition.from = fromId;
    transition.to = toId;
    Graph().transitions.push_back(transition);
    g.selection = transition.id;
    return transition.id;
}

std::string ControllerGraphAddParameter(EditorFrameContext&, AnimationParameterType type)
{
    GraphState& g = G();
    if (g.path.empty())
        return {};
    BeginEdit();
    anim::AnimationParameterDesc parameter;
    parameter.id = g.asset.NewId('p');
    parameter.type = type;
    parameter.name = UniqueParameterName(type == AnimationParameterType::Trigger ? "trigger"
                                       : type == AnimationParameterType::Bool    ? "flag"
                                       : type == AnimationParameterType::Int     ? "count" : "value");
    g.asset.parameters.push_back(parameter);
    g.selection = parameter.id;
    return parameter.id;
}

bool ControllerGraphSetEntry(EditorFrameContext&, const std::string& stateId)
{
    GraphState& g = G();
    if (!Graph().FindState(stateId) || Graph().entryState == stateId)
        return false;
    BeginEdit();
    Graph().entryState = stateId;
    return true;
}

std::string ControllerGraphAddLayer(EditorFrameContext&)
{
    GraphState& g = G();
    if (g.path.empty())
        return {};
    BeginEdit();
    anim::AnimationLayerDesc layer;
    layer.id = g.asset.NewId('l');
    for (int i = static_cast<int>(g.asset.layers.size()) + 1;; ++i)
    {
        const std::string name = "Layer " + std::to_string(i);
        if (std::none_of(g.asset.layers.begin(), g.asset.layers.end(), [&](const auto& l) { return l.name == name; }))
        {
            layer.name = name;
            break;
        }
    }
    // Starts empty: the layer shows the ones below until a transition leaves it.
    anim::AnimationStateDesc empty;
    empty.id = g.asset.NewId('s');
    empty.name = "Empty";
    empty.posX = Snap(200.f);
    empty.posY = Snap(100.f);
    layer.graph.states.push_back(empty);
    layer.graph.entryState = empty.id;
    layer.graph.entryPosY = 20.f;
    layer.graph.anyPosY = 200.f;
    g.asset.layers.push_back(std::move(layer));
    g.layer = g.asset.layers.back().id;
    g.selection = g.layer;
    return g.layer;
}

void ControllerGraphShowLayer(const std::string& layerId)
{
    GraphState& g = G();
    if (!layerId.empty() && !FindLayer(layerId))
        return;
    if (g.layer != layerId)
    {
        g.dragNode.clear();
        g.linkFrom.clear();
        g.blendDragState.clear();
        g.blendDragSample = -1;
    }
    g.layer = layerId;
}

const std::string& ControllerGraphShownLayer()
{
    return G().layer;
}

bool ControllerGraphEdit(EditorFrameContext&, const std::function<void(anim::AnimationControllerAsset&)>& edit)
{
    GraphState& g = G();
    if (g.path.empty() || !edit)
        return false;
    BeginEdit();
    edit(g.asset);
    return true;
}

void ControllerGraphSelect(const std::string& id)
{
    G().selection = id;
}

const std::string& ControllerGraphSelection()
{
    return G().selection;
}

bool ControllerGraphDeleteSelection(EditorFrameContext&)
{
    GraphState& g = G();
    const GraphView a = Graph();
    const std::string id = g.selection;
    if (id.empty())
        return false;
    if (FindLayer(id))
    {
        BeginEdit();
        auto& layers = g.asset.layers;
        layers.erase(std::remove_if(layers.begin(), layers.end(), [&](const auto& l) { return l.id == id; }), layers.end());
        if (g.layer == id)
            g.layer.clear();
    }
    else if (a.FindState(id))
    {
        BeginEdit();
        a.states.erase(std::remove_if(a.states.begin(), a.states.end(), [&](const auto& s) { return s.id == id; }), a.states.end());
        a.transitions.erase(std::remove_if(a.transitions.begin(), a.transitions.end(),
                                           [&](const auto& t) { return t.from == id || t.to == id; }), a.transitions.end());
        if (a.entryState == id)
            a.entryState = a.states.empty() ? std::string{} : a.states.front().id;
    }
    else if (FindTransition(id))
    {
        BeginEdit();
        a.transitions.erase(std::remove_if(a.transitions.begin(), a.transitions.end(), [&](const auto& t) { return t.id == id; }),
                            a.transitions.end());
    }
    else if (FindParameter(id))
    {
        // Conditions keep the id: they show up red instead of disappearing silently.
        BeginEdit();
        auto& parameters = g.asset.parameters;
        parameters.erase(std::remove_if(parameters.begin(), parameters.end(), [&](const auto& p) { return p.id == id; }),
                         parameters.end());
    }
    else
        return false;
    g.selection.clear();
    return true;
}

bool ControllerGraphScreenPosition(const std::string& id, float& x, float& y)
{
    for (const auto& [drawn, at] : G().drawnAt)
        if (drawn == id)
        {
            x = at.x;
            y = at.y;
            return true;
        }
    return false;
}

bool SaveOpenControllerIfChanged(EditorFrameContext& ctx)
{
    return G().dirty && SaveGraph(ctx);
}

bool OpenControllerGraph(EditorFrameContext& ctx, const std::string& assetPath)
{
    GraphState& g = G();
    if (!ctx.assetPipeline)
        return false;
    ctx.state.controllerWindowOpen = true;
    ImGui::SetWindowFocus(TranslateLabel("controller.title", "Controller##editor").c_str());
    // The figure plays at once in the animation window (as Unreal's animation
    // blueprint opens with its preview): the selected animator, else the first
    // figure of the scene with this controller.
    const auto startPreview = [&] {
        if (!ctx.playActive && !ControllerPreviewRunning(assetPath) && ControllerPreviewCandidate(ctx, assetPath).IsValid())
            StartControllerPreview(ctx);
    };
    if (g.path == assetPath)
    {
        startPreview();
        return true;
    }
    if (g.dirty)
        SaveGraph(ctx);
    std::ifstream in(ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(assetPath), std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    anim::AnimationControllerAsset asset;
    std::string error;
    if (source.empty() || !anim::ParseAnimationController(source, asset, &error))
    {
        ctx.lastFileMessage = Translate("animation.controller_invalid") + std::string(" ") + assetPath + (error.empty() ? "" : " (" + error + ")");
        return false;
    }
    g = GraphState{};
    g.path = assetPath;
    g.asset = std::move(asset);
    startPreview();
    return true;
}

namespace {

// ---------------------------------------------------------------------------
// Canvas
// ---------------------------------------------------------------------------

struct NodeView
{
    std::string id;          // state id, kEntryNode or kAnyStateId
    ImVec2 min, max;
};

ImVec2 NodeWorldPos(const std::string& id)
{
    const GraphView a = Graph();
    if (id == kEntryNode)
        return {a.entryPosX, a.entryPosY};
    if (id == anim::kAnyStateId)
        return {a.anyPosX, a.anyPosY};
    if (const auto* s = a.FindState(id))
        return {s->posX, s->posY};
    return {};
}

void SetNodeWorldPos(const std::string& id, ImVec2 pos)
{
    const GraphView a = Graph();
    if (id == kEntryNode)       { a.entryPosX = pos.x; a.entryPosY = pos.y; }
    else if (id == anim::kAnyStateId) { a.anyPosX = pos.x; a.anyPosY = pos.y; }
    else if (auto* s = FindState(id)) { s->posX = pos.x; s->posY = pos.y; }
}

ImVec2 ClipToRect(const ImVec2& center, const ImVec2& towards, const ImVec2& half)
{
    const float dx = towards.x - center.x, dy = towards.y - center.y;
    if (std::fabs(dx) < 1e-4f && std::fabs(dy) < 1e-4f)
        return center;
    const float sx = std::fabs(dx) > 1e-4f ? half.x / std::fabs(dx) : FLT_MAX;
    const float sy = std::fabs(dy) > 1e-4f ? half.y / std::fabs(dy) : FLT_MAX;
    const float s = std::min(sx, sy);
    return {center.x + dx * s, center.y + dy * s};
}

float DistanceToSegment(const ImVec2& p, const ImVec2& a, const ImVec2& b)
{
    const ImVec2 ab(b.x - a.x, b.y - a.y);
    const float len2 = ab.x * ab.x + ab.y * ab.y;
    float t = len2 > 0.f ? ((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / len2 : 0.f;
    t = std::clamp(t, 0.f, 1.f);
    const float x = a.x + ab.x * t - p.x, y = a.y + ab.y * t - p.y;
    return std::sqrt(x * x + y * y);
}

void DrawArrowHead(ImDrawList& dl, const ImVec2& at, const ImVec2& dir, float size, ImU32 color)
{
    const ImVec2 n(-dir.y, dir.x);
    dl.AddTriangleFilled(ImVec2(at.x + dir.x * size, at.y + dir.y * size),
                         ImVec2(at.x - dir.x * size * 0.6f + n.x * size * 0.7f, at.y - dir.y * size * 0.6f + n.y * size * 0.7f),
                         ImVec2(at.x - dir.x * size * 0.6f - n.x * size * 0.7f, at.y - dir.y * size * 0.6f - n.y * size * 0.7f), color);
}

void DrawDashed(ImDrawList& dl, ImVec2 a, ImVec2 b, ImU32 color, float thickness)
{
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    const int dashes = std::max(1, static_cast<int>(len / 8.f));
    for (int i = 0; i < dashes; i += 2)
    {
        const float t0 = static_cast<float>(i) / dashes, t1 = std::min(1.f, static_cast<float>(i + 1) / dashes);
        dl.AddLine(ImVec2(a.x + dx * t0, a.y + dy * t0), ImVec2(a.x + dx * t1, a.y + dy * t1), color, thickness);
    }
}

// What the graph shows live: the animation window's preview copy outside Play,
// the selected object in Play. Its compiled controller may be older than the
// working copy (Play reads the saved file), so states and transitions are
// matched by name and target, parameters by name.
constexpr float kEventShowSeconds = 1.2f;   // a fired clip event stays visible this long

struct LiveView
{
    AnimationPlayerComponent* player = nullptr;
    const anim::CompiledAnimationController* compiled = nullptr;   // of the graph shown (base or layer)
    bool statesLive = true;       // false: the shown layer does not run yet (parameters only)
    std::string currentState;     // state ids in the working copy, "" when unknown
    std::string previousState;
    std::string transition;       // transition of the running cross-fade
    float currentFraction = 0.f;  // normalized time in [0, 1] (one pass)
    float previousFraction = 0.f;
    float blend = 0.f;            // cross-fade progress
    std::string eventName;        // clip event the preview fired lately
    float eventAge = 0.f;         // seconds since

    explicit operator bool() const noexcept { return player != nullptr; }
};

std::string LiveStateId(const anim::CompiledAnimationController& c, int32_t index)
{
    if (index < 0 || static_cast<size_t>(index) >= c.states.size())
        return {};
    const auto& states = Graph().states;
    const std::string& name = c.states[static_cast<size_t>(index)].name;
    if (static_cast<size_t>(index) < states.size() && states[static_cast<size_t>(index)].name == name)
        return states[static_cast<size_t>(index)].id;
    for (const auto& s : states)
        if (s.name == name)
            return s.id;
    return {};
}

std::string LiveTransitionId(const anim::CompiledAnimationController& c, int32_t index)
{
    if (index < 0 || static_cast<size_t>(index) >= c.transitions.size())
        return {};
    const auto& compiled = c.transitions[static_cast<size_t>(index)];
    const auto& transitions = Graph().transitions;
    if (compiled.order >= transitions.size())
        return {};
    const auto& t = transitions[compiled.order];
    const std::string from = compiled.from < 0 ? std::string(anim::kAnyStateId) : LiveStateId(c, compiled.from);
    return t.to == LiveStateId(c, compiled.to) && t.from == from ? t.id : std::string{};
}

float StateFraction(const anim::CompiledAnimationController& c, int32_t state, float time)
{
    if (state < 0 || static_cast<size_t>(state) >= c.states.size())
        return 0.f;
    const float normalized = anim::NormalizedStateTime(c, state, time);
    return c.states[static_cast<size_t>(state)].looping ? normalized - std::floor(normalized)
                                                        : std::clamp(normalized, 0.f, 1.f);
}

LiveView Live(EditorFrameContext& ctx)
{
    LiveView live;
    live.player = ControllerLivePlayer(ctx, G().path);
    if (!live.player)
        return live;
    const auto& rt = live.player->controllerState;
    if (!rt.controller)
    {
        live.player = nullptr;
        return live;
    }
    live.compiled = rt.controller.get();
    const anim::AnimationControllerInstance* instance = &rt.instance;
    // A layer: its machine and instance in the running copy, matched by name.
    if (const anim::AnimationLayerDesc* layer = ActiveLayer())
    {
        const std::string name = LayerLabel(*layer);
        size_t k = 0;
        while (k < rt.controller->layers.size() && rt.controller->layers[k].name != name)
            ++k;
        if (k >= rt.controller->layers.size() || k >= rt.layers.size() || !rt.controller->layers[k].machine)
        {
            // Not running (yet): parameters still show live values, states nothing.
            live.statesLive = false;
            return live;
        }
        live.compiled = rt.controller->layers[k].machine.get();
        instance = &rt.layers[k].instance;
    }
    const auto& in = *instance;
    live.currentState = LiveStateId(*live.compiled, in.current);
    live.currentFraction = StateFraction(*live.compiled, in.current, in.currentTime);
    if (in.Blending())
    {
        live.previousState = LiveStateId(*live.compiled, in.previous);
        live.previousFraction = StateFraction(*live.compiled, in.previous, in.previousTime);
        live.transition = LiveTransitionId(*live.compiled, in.blendTransition);
        live.blend = in.CurrentWeight();
    }
    if (!ctx.playActive && ControllerPreviewLastEvent(live.eventName, live.eventAge) && live.eventAge > kEventShowSeconds)
        live.eventName.clear();
    return live;
}

// While a preview or game runs, the value field shows and sets the value it uses
// (in place of the default). False when the running version lacks the parameter.
bool DrawLiveParameter(const LiveView& live, const anim::AnimationParameterDesc& p)
{
    const int32_t index = live.compiled->FindParameter(p.name);
    if (index < 0)
        return false;
    const AnimationParameterType type = live.compiled->parameters[static_cast<size_t>(index)].type;
    float value = live.player->GetParameter(index);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::kSelected);
    switch (type)
    {
    case AnimationParameterType::Float:
        if (ImGui::DragFloat("##live", &value, 0.01f, 0.f, 0.f, "%.2f"))
            live.player->SetParameter(index, value);
        break;
    case AnimationParameterType::Int:
    {
        int v = static_cast<int>(std::lround(value));
        if (ImGui::DragInt("##live", &v, 0.1f))
            live.player->SetParameter(index, static_cast<float>(v));
        break;
    }
    case AnimationParameterType::Bool:
    {
        bool v = value != 0.f;
        if (ImGui::Checkbox("##live", &v))
            live.player->SetParameter(index, v ? 1.f : 0.f);
        break;
    }
    case AnimationParameterType::Trigger:
    {
        // Set until a transition consumes it; the button shows that it waits.
        const bool pending = value != 0.f;
        if (pending)
            ImGui::PushStyleColor(ImGuiCol_Button, theme::kAccent);
        if (ImGui::Button((std::string(Translate("controller.fire")) + "##live").c_str(), ImVec2(-FLT_MIN, 0.f)))
            live.player->SetParameter(index, 1.f);
        if (pending)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate(pending ? "controller.fire_pending" : "controller.fire_tip"));
        break;
    }
    }
    ImGui::PopStyleColor();
    return true;
}

// Layers, lowest first: a click shows its graph and its card in the inspector.
void DrawLayerList(EditorFrameContext& ctx)
{
    GraphState& g = G();
    ImGui::TextUnformatted(Translate("controller.layers"));
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() + ImGui::GetCursorPosX() - 4.f);
    if (ImGui::Button("+##ctrl_add_layer", ImVec2(ImGui::GetFrameHeight(), 0.f)))
        ControllerGraphAddLayer(ctx);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.add_layer_tip"));
    ImGui::Separator();
    const std::string shown = ActiveLayer() ? g.layer : std::string{};
    if (ImGui::Selectable((std::string(Translate("controller.base_layer")) + "##ctrl_base_layer").c_str(), shown.empty()))
    {
        ControllerGraphShowLayer({});
        g.selection.clear();
    }
    std::string remove;
    int moveFrom = -1, moveTo = -1;
    for (size_t i = 0; i < g.asset.layers.size(); ++i)
    {
        const auto& layer = g.asset.layers[i];
        ImGui::PushID(layer.id.c_str());
        char label[96];
        // An additive layer carries a "+" before its name.
        std::snprintf(label, sizeof(label), "%s%s   %.0f %%", layer.blend == anim::AnimationLayerBlend::Additive ? "+ " : "",
                      LayerLabel(layer).c_str(), layer.weight * 100.f);
        if (ImGui::Selectable(label, shown == layer.id))
        {
            ControllerGraphShowLayer(layer.id);
            g.selection = layer.id;
        }
        if (ImGui::BeginPopupContextItem("##layer_ctx"))
        {
            if (i > 0 && ImGui::MenuItem(Translate("controller.move_up")))
                moveFrom = static_cast<int>(i), moveTo = static_cast<int>(i) - 1;
            if (i + 1 < g.asset.layers.size() && ImGui::MenuItem(Translate("controller.move_down")))
                moveFrom = static_cast<int>(i), moveTo = static_cast<int>(i) + 1;
            if (ImGui::MenuItem(TranslateLabel("common.delete", "Delete").c_str()))
                remove = layer.id;
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (moveFrom >= 0)
    {
        BeginEdit();
        std::swap(g.asset.layers[static_cast<size_t>(moveFrom)], g.asset.layers[static_cast<size_t>(moveTo)]);
    }
    if (!remove.empty())
    {
        g.selection = remove;
        ControllerGraphDeleteSelection(ctx);
    }
}

void DrawParameterPanel(EditorFrameContext& ctx)
{
    GraphState& g = G();
    const LiveView live = Live(ctx);
    DrawLayerList(ctx);
    ImGui::Spacing();
    ImGui::Spacing();
    ImGui::TextUnformatted(Translate("animation.parameters"));
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() + ImGui::GetCursorPosX() - 4.f);
    if (ImGui::Button("+##ctrl_add_param", ImVec2(ImGui::GetFrameHeight(), 0.f)))
        ImGui::OpenPopup("##ctrl_param_types");
    if (ImGui::BeginPopup("##ctrl_param_types"))
    {
        for (const AnimationParameterType type : {AnimationParameterType::Float, AnimationParameterType::Int,
                                                  AnimationParameterType::Bool, AnimationParameterType::Trigger})
            if (ImGui::MenuItem(TypeLabel(type)))
                ControllerGraphAddParameter(ctx, type);
        ImGui::EndPopup();
    }
    ImGui::Separator();
    if (live)
    {
        // The value fields show the preview's values, or the running game's in Play.
        ImGui::TextColored(theme::kAccentHover, "%s", Translate(ctx.playActive ? "controller.live_play" : "controller.live_preview"));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate(ctx.playActive ? "controller.live_play_tip" : "controller.live_preview_tip"));
        ImGui::Separator();
    }
    if (g.asset.parameters.empty())
        value_ui::TextDisabled("%s", Translate("animation.no_parameters"));

    std::string remove;
    for (auto& p : g.asset.parameters)
    {
        ImGui::PushID(p.id.c_str());
        const bool selected = g.selection == p.id;
        // Name (committed when the field is left), type, default value.
        char name[64];
        std::snprintf(name, sizeof(name), "%s", p.name.c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.48f);
        if (selected)
            ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::kSelected);
        ImGui::InputText("##name", name, sizeof(name));
        if (selected)
            ImGui::PopStyleColor();
        if (ImGui::IsItemActivated())
            g.selection = p.id;
        if (ImGui::IsItemDeactivatedAfterEdit())
        {
            std::string next(name);
            if (!next.empty() && next != p.name)
            {
                BeginEdit();
                p.name = UniqueParameterName(next);
            }
        }
        if (ImGui::BeginPopupContextItem("##param_ctx"))
        {
            if (ImGui::MenuItem(TranslateLabel("common.delete", "Delete").c_str()))
                remove = p.id;
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (live && DrawLiveParameter(live, p))
        {
            ImGui::PopID();
            continue;
        }
        switch (p.type)
        {
        case AnimationParameterType::Float:
        {
            float value = p.defaultValue;
            if (ImGui::DragFloat("##default", &value, 0.05f, 0.f, 0.f, "%.2f") && value != p.defaultValue)
            {
                BeginEdit();
                p.defaultValue = value;
            }
            break;
        }
        case AnimationParameterType::Int:
        {
            int value = static_cast<int>(std::lround(p.defaultValue));
            if (ImGui::DragInt("##default", &value, 0.1f) && value != static_cast<int>(std::lround(p.defaultValue)))
            {
                BeginEdit();
                p.defaultValue = static_cast<float>(value);
            }
            break;
        }
        case AnimationParameterType::Bool:
        {
            bool value = p.defaultValue != 0.f;
            if (ImGui::Checkbox("##default", &value))
            {
                BeginEdit();
                p.defaultValue = value ? 1.f : 0.f;
            }
            break;
        }
        case AnimationParameterType::Trigger:
            value_ui::TextDisabled("Trigger");
            break;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", TypeLabel(p.type));
        ImGui::PopID();
    }
    if (!remove.empty())
    {
        g.selection = remove;
        ControllerGraphDeleteSelection(ctx);
    }
}

void DrawCanvas(EditorFrameContext& ctx)
{
    GraphState& g = G();
    ImGuiIO& io = ImGui::GetIO();
    const LiveView live = Live(ctx);
    const ImU32 liveColor = theme::U32(theme::kAccent);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size(std::max(64.f, ImGui::GetContentRegionAvail().x), std::max(64.f, ImGui::GetContentRegionAvail().y));
    ImGui::InvisibleButton("##ctrl_canvas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool activated = ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    ImDrawList& dl = *ImGui::GetWindowDrawList();
    const ImVec2 canvasMax(origin.x + size.x, origin.y + size.y);
    dl.PushClipRect(origin, canvasMax, true);
    // Background, grid, pan and zoom: the same canvas as the material graph.
    if (graph_canvas::WantsFrame(hovered))
    {
        graph_canvas::NodeBounds bounds;
        bounds.Include(NodeWorldPos(kEntryNode), {kSpecialWidth, kNodeHeight});
        bounds.Include(NodeWorldPos(anim::kAnyStateId), {kSpecialWidth, kNodeHeight});
        for (const auto& state : Graph().states)
            bounds.Include(NodeWorldPos(state.id), {kNodeWidth, kNodeHeight});
        bounds.Fit(size, g.pan, g.zoom, .35f, 2.5f);
    }
    const graph_canvas::View view = graph_canvas::Update(dl, origin, size, g.pan, g.zoom, hovered);
    const auto toScreen = [&](ImVec2 w) { return view.ToScreen(w); };
    const auto toWorld = [&](ImVec2 s) { return view.ToWorld(s); };
    {
        const anim::AnimationLayerDesc* shownLayer = ActiveLayer();
        const std::string label = shownLayer ? LayerLabel(*shownLayer) : std::string(Translate("controller.base_layer"));
        dl.AddText(ImVec2(origin.x + 8.f, origin.y + 6.f), theme::U32(shownLayer ? theme::kAccentHover : theme::kTextDisabled),
                   label.c_str());
    }

    // Nodes
    std::vector<NodeView> nodes;
    const auto addNode = [&](const std::string& id, float width) {
        const ImVec2 p = toScreen(NodeWorldPos(id));
        nodes.push_back({id, p, ImVec2(p.x + width * g.zoom, p.y + kNodeHeight * g.zoom)});
    };
    addNode(kEntryNode, kSpecialWidth);
    addNode(anim::kAnyStateId, kSpecialWidth);
    for (const auto& s : Graph().states)
        addNode(s.id, kNodeWidth);
    const auto findNode = [&](const std::string& id) -> const NodeView* {
        for (const auto& n : nodes)
            if (n.id == id)
                return &n;
        return nullptr;
    };
    const auto center = [](const NodeView& n) { return ImVec2((n.min.x + n.max.x) * 0.5f, (n.min.y + n.max.y) * 0.5f); };
    const auto half = [](const NodeView& n) { return ImVec2((n.max.x - n.min.x) * 0.5f, (n.max.y - n.min.y) * 0.5f); };

    std::string hoveredNode;
    for (const auto& n : nodes)
        if (hovered && ImGui::IsMouseHoveringRect(n.min, n.max))
            hoveredNode = n.id;
    g.drawnAt.clear();
    g.drawnAt.emplace_back("#canvasMin", origin);
    g.drawnAt.emplace_back("#canvasMax", canvasMax);
    for (const auto& n : nodes)
        g.drawnAt.emplace_back(n.id, ImVec2((n.min.x + n.max.x) * 0.5f, (n.min.y + n.max.y) * 0.5f));

    // Transitions: arrows between node borders; several between the same pair sit side by side.
    const ImU32 lineColor = theme::U32(theme::kTextSecondary);
    const ImU32 selectedColor = theme::U32(theme::kAccentHover);
    const ImU32 dangerColor = theme::U32(theme::kDanger);
    std::string hoveredTransition;
    const auto pairKey = [](const std::string& a, const std::string& b) { return a < b ? a + "|" + b : b + "|" + a; };
    // Geometry and hover first, drawing second: the arrow under the mouse is highlighted.
    struct Arrow { size_t index; ImVec2 a, b; bool loop; ImVec2 loopCenter; float loopRadius; };
    std::vector<Arrow> arrows;
    for (size_t i = 0; i < Graph().transitions.size(); ++i)
    {
        const auto& t = Graph().transitions[i];
        const NodeView* from = findNode(t.from);
        const NodeView* to = findNode(t.to);
        if (!from || !to)
            continue;
        if (t.from == t.to)
        {
            // Self transition: a loop above the node.
            const ImVec2 c = center(*from);
            const float r = 12.f * g.zoom;
            const ImVec2 loop(c.x + half(*from).x * 0.5f, from->min.y - r * 0.6f);
            arrows.push_back({i, {}, {}, true, loop, r});
            const float d = std::sqrt((io.MousePos.x - loop.x) * (io.MousePos.x - loop.x) + (io.MousePos.y - loop.y) * (io.MousePos.y - loop.y));
            if (hovered && hoveredNode.empty() && std::fabs(d - r) < 7.f)
                hoveredTransition = t.id;
            continue;
        }
        // Offset among the arrows of this pair, perpendicular to the canonical direction.
        int index = 0, count = 0;
        const std::string key = pairKey(t.from, t.to);
        for (size_t j = 0; j < Graph().transitions.size(); ++j)
        {
            const auto& o = Graph().transitions[j];
            if (o.from == o.to || pairKey(o.from, o.to) != key)
                continue;
            if (j < i)
                ++index;
            ++count;
        }
        const ImVec2 ca = t.from < t.to ? center(*from) : center(*to);
        const ImVec2 cb = t.from < t.to ? center(*to) : center(*from);
        float dx = cb.x - ca.x, dy = cb.y - ca.y;
        const float len = std::max(1e-3f, std::sqrt(dx * dx + dy * dy));
        dx /= len; dy /= len;
        const float offset = (static_cast<float>(index) - (count - 1) * 0.5f) * 12.f * g.zoom;
        const ImVec2 shift(-dy * offset, dx * offset);
        const ImVec2 fromC(center(*from).x + shift.x, center(*from).y + shift.y);
        const ImVec2 toC(center(*to).x + shift.x, center(*to).y + shift.y);
        const ImVec2 a = ClipToRect(fromC, toC, half(*from));
        const ImVec2 b = ClipToRect(toC, fromC, half(*to));
        arrows.push_back({i, a, b, false, {}, 0.f});
        if (hovered && hoveredNode.empty() && DistanceToSegment(io.MousePos, a, b) < 7.f)
            hoveredTransition = t.id;
    }
    for (const Arrow& arrow : arrows)
    {
        const auto& t = Graph().transitions[arrow.index];
        const bool valid = TransitionValid(t);
        const bool selected = g.selection == t.id;
        const bool hot = hoveredTransition == t.id;
        const ImU32 color = !valid ? dangerColor : (selected || hot) ? selectedColor : lineColor;
        const float thickness = selected ? 2.5f : hot ? 2.f : 1.5f;
        // A running cross-fade fills its arrow up to its progress.
        const bool fading = live && !live.transition.empty() && live.transition == t.id;
        if (arrow.loop)
        {
            dl.AddCircle(arrow.loopCenter, arrow.loopRadius, color, 16, thickness);
            if (fading)
            {
                constexpr float kPi = 3.14159265f;
                dl.PathArcTo(arrow.loopCenter, arrow.loopRadius, kPi, kPi + 2.f * kPi * live.blend, 24);
                dl.PathStroke(liveColor, 0, 4.f);
            }
            DrawArrowHead(dl, ImVec2(arrow.loopCenter.x - arrow.loopRadius, arrow.loopCenter.y), ImVec2(0.f, 1.f), 5.f * g.zoom, color);
            g.drawnAt.emplace_back(t.id, ImVec2(arrow.loopCenter.x, arrow.loopCenter.y - arrow.loopRadius));
            continue;
        }
        const ImVec2 a = arrow.a, b = arrow.b;
        if (valid)
            dl.AddLine(a, b, color, thickness);
        else
            DrawDashed(dl, a, b, color, thickness);
        if (fading)
        {
            const ImVec2 fill(a.x + (b.x - a.x) * live.blend, a.y + (b.y - a.y) * live.blend);
            dl.AddLine(a, fill, liveColor, 4.f);
            g.drawnAt.emplace_back(t.id + "#fill", fill);
        }
        float ux = b.x - a.x, uy = b.y - a.y;
        const float ulen = std::max(1e-3f, std::sqrt(ux * ux + uy * uy));
        ux /= ulen; uy /= ulen;
        const ImVec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        g.drawnAt.emplace_back(t.id, mid);
        DrawArrowHead(dl, mid, ImVec2(ux, uy), 6.f * g.zoom, color);
        // Condition text and priority beside the arrow.
        std::string label = ConditionText(t);
        if (t.priority != 0)
            label = "P" + std::to_string(t.priority) + (label.empty() ? "" : "  " + label);
        if (!label.empty() && g.zoom > 0.55f)
            dl.AddText(ImVec2(mid.x + uy * 8.f + 4.f, mid.y - ux * 8.f - ImGui::GetFontSize() * 0.5f),
                       valid ? theme::U32(theme::kTextDisabled) : dangerColor, label.c_str());
        if (!valid && hot)
            ImGui::SetTooltip("%s", Translate("controller.deleted_parameter"));
    }

    // Entry arrow (not a transition).
    if (const NodeView* entry = findNode(kEntryNode))
        if (const NodeView* target = findNode(Graph().entryState))
        {
            const ImVec2 a = ClipToRect(center(*entry), center(*target), half(*entry));
            const ImVec2 b = ClipToRect(center(*target), center(*entry), half(*target));
            const ImU32 green = theme::U32(theme::kSuccess);
            dl.AddLine(a, b, green, 1.5f);
            // Not a transition: it only marks the start state.
            if (hovered && hoveredNode.empty() && hoveredTransition.empty() && DistanceToSegment(io.MousePos, a, b) < 7.f)
                ImGui::SetTooltip("%s", Translate("controller.entry_arrow_tip"));
            float ux = b.x - a.x, uy = b.y - a.y;
            const float ulen = std::max(1e-3f, std::sqrt(ux * ux + uy * uy));
            DrawArrowHead(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), ImVec2(ux / ulen, uy / ulen), 6.f * g.zoom, green);
        }

    // Node boxes
    for (const auto& n : nodes)
    {
        const bool isEntry = n.id == kEntryNode, isAny = n.id == anim::kAnyStateId;
        const anim::AnimationStateDesc* state = (isEntry || isAny) ? nullptr : Graph().FindState(n.id);
        const bool selected = g.selection == n.id;
        const float rounding = 6.f * g.zoom;
        // Dark fills with light text; Entry and Any State are told apart by a colored edge.
        ImU32 fill = theme::U32(theme::kButton);
        if (isEntry) fill = theme::U32(theme::Hex(0x1F3F2E));
        if (isAny)   fill = theme::U32(theme::Hex(0x1C3A3F));
        dl.AddRectFilled(n.min, n.max, fill, rounding);
        const bool missingClip = state && StateMissingClip(ctx, *state);
        ImU32 border = theme::U32(theme::kBorder);
        if (isEntry) border = theme::U32(theme::kSuccess);
        if (isAny)   border = theme::U32(theme::Hex(0x3FA7B0));
        if (missingClip) border = dangerColor;
        if (selected)    border = selectedColor;
        if (state && state->id == Graph().entryState && !selected && !missingClip)
            border = theme::U32(theme::kSuccess);
        // Live: the active state is outlined, a bar shows its normalized time.
        const bool active = live && state && state->id == live.currentState;
        const bool fadingOut = live && state && !active && state->id == live.previousState;
        if (active && !selected)
            border = liveColor;
        dl.AddRect(n.min, n.max, border, rounding, 0,
                   active ? 3.f : selected || missingClip ? 2.5f : (isEntry || isAny) ? 1.5f : 1.f);
        if (active || fadingOut)
        {
            const float inset = 4.f * g.zoom, height = std::max(2.f, 3.f * g.zoom);
            const ImVec2 barMin(n.min.x + inset, n.max.y - inset - height);
            const ImVec2 barMax(n.max.x - inset, n.max.y - inset);
            const float fraction = active ? live.currentFraction : live.previousFraction;
            dl.AddRectFilled(barMin, barMax, theme::U32(theme::kField), height * 0.5f);
            dl.AddRectFilled(barMin, ImVec2(barMin.x + (barMax.x - barMin.x) * fraction, barMax.y),
                             active ? liveColor : theme::U32(theme::kTextDisabled), height * 0.5f);
            g.drawnAt.emplace_back(state->id + "#bar", ImVec2(barMin.x + (barMax.x - barMin.x) * fraction, barMin.y));
        }
        // A clip event the preview just fired shows above the active state and fades out.
        if (active && !live.eventName.empty())
        {
            const float alpha = std::clamp(1.f - live.eventAge / kEventShowSeconds, 0.f, 1.f);
            ImVec4 color = theme::kWarning;
            color.w = alpha;
            const std::string label = std::string(ICON_LC_ACTIVITY " ") + live.eventName;
            const ImVec2 at(n.min.x, n.min.y - ImGui::GetFontSize() - 4.f * g.zoom);
            dl.AddText(at, theme::U32(color), label.c_str());
            g.drawnAt.emplace_back("#event", at);
        }
        dl.PushClipRect(n.min, n.max, true);
        const char* title = isEntry ? Translate("controller.entry") : isAny ? Translate("controller.any_state") : state->name.c_str();
        const ImVec2 titleSize = ImGui::CalcTextSize(title);
        const float pad = 6.f * g.zoom;
        if (state)
        {
            std::string clip;
            if (IsBlendSpace(*state))
            {
                // A blend space: icon before the name, "1D: <parameter>  (<clips>)" below.
                const std::string named = std::string(ICON_LC_LAYERS " ") + title;
                dl.AddText(ImVec2(n.min.x + pad, n.min.y + pad * 0.6f), theme::U32(theme::kText), named.c_str());
                const auto* p = g.asset.FindParameter(state->blendParameterId);
                const auto named1 = [&](const anim::AnimationParameterDesc* parameter) {
                    return parameter ? parameter->name : std::string(Translate("controller.blend_no_parameter"));
                };
                clip = IsBlendSpace2D(*state)
                           ? "2D: " + named1(p) + " / " + named1(g.asset.FindParameter(state->blendParameterIdY))
                           : "1D: " + named1(p);
                clip += "  (" + std::to_string(state->samples.size()) + ")";
            }
            else
            {
                dl.AddText(ImVec2(n.min.x + pad, n.min.y + pad * 0.6f), theme::U32(theme::kText), title);
                clip = state->clipAssetPath.empty() ? std::string(Translate("controller.no_clip"))
                                                    : EditorClipLabel(ctx, state->clipAssetPath);
            }
            // States of a sync group name it behind the clip.
            if (!state->syncGroup.empty())
                clip += std::string("   " ICON_LC_REFRESH_CW " ") + state->syncGroup;
            dl.AddText(ImVec2(n.min.x + pad, n.min.y + pad * 0.6f + ImGui::GetFontSize() + 2.f),
                       missingClip ? dangerColor : theme::U32(theme::kTextDisabled), clip.c_str());
        }
        else
        {
            dl.AddText(ImVec2((n.min.x + n.max.x - titleSize.x) * 0.5f, (n.min.y + n.max.y - titleSize.y) * 0.5f),
                       theme::U32(theme::kText), title);
        }
        dl.PopClipRect();
        if (state && !StateHasExit(ctx, *state))
        {
            const ImVec2 at(n.max.x - 10.f * g.zoom, n.min.y + 4.f * g.zoom);
            dl.AddText(at, theme::U32(theme::kWarning), "!");
            if (hoveredNode == n.id && io.MousePos.x > at.x - 6.f)
                ImGui::SetTooltip("%s", Translate("controller.no_exit"));
        }
        if (missingClip && hoveredNode == n.id)
            ImGui::SetTooltip("%s", Translate("controller.clip_missing"));
    }

    // Pending "create transition": a line to the mouse until a state is clicked.
    if (!g.linkFrom.empty())
    {
        if (const NodeView* from = findNode(g.linkFrom))
            dl.AddLine(center(*from), io.MousePos, selectedColor, 2.f);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape) || (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
            g.linkFrom.clear();
        else if (activated)
        {
            if (!hoveredNode.empty() && hoveredNode != kEntryNode && hoveredNode != anim::kAnyStateId)
                ControllerGraphAddTransition(ctx, g.linkFrom, hoveredNode);
            g.linkFrom.clear();
        }
        dl.PopClipRect();
        return;
    }

    // Selection and dragging
    if (activated)
    {
        if (!hoveredNode.empty())
        {
            if (hoveredNode != kEntryNode && hoveredNode != anim::kAnyStateId)
                g.selection = hoveredNode;
            else
                g.selection.clear();
            g.dragNode = hoveredNode;
            const ImVec2 world = toWorld(io.MousePos);
            const ImVec2 pos = NodeWorldPos(hoveredNode);
            g.dragOffset = ImVec2(world.x - pos.x, world.y - pos.y);
        }
        else
            g.selection = hoveredTransition;
    }
    if (!g.dragNode.empty())
    {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            g.dragNode.clear();
        else if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.f))
        {
            const ImVec2 world = toWorld(io.MousePos);
            const ImVec2 next = graph_canvas::DragPosition(world, g.dragOffset, 100000.f);
            const ImVec2 current = NodeWorldPos(g.dragNode);
            if (next.x != current.x || next.y != current.y)
            {
                BeginEdit();
                SetNodeWorldPos(g.dragNode, next);
            }
        }
    }

    // Context menus
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        g.popupWorld = toWorld(io.MousePos);
        g.popupNode = hoveredNode;
        g.popupTransition = hoveredNode.empty() ? hoveredTransition : std::string{};
        if (!hoveredNode.empty() && hoveredNode != kEntryNode && hoveredNode != anim::kAnyStateId)
            g.selection = hoveredNode;
        else if (!g.popupTransition.empty())
            g.selection = g.popupTransition;
        ImGui::OpenPopup("##ctrl_canvas_menu");
    }
    if (ImGui::BeginPopup("##ctrl_canvas_menu"))
    {
        const bool onState = !g.popupNode.empty() && g.popupNode != kEntryNode && g.popupNode != anim::kAnyStateId;
        if (g.popupNode.empty() && g.popupTransition.empty())
        {
            if (ImGui::MenuItem(TranslateLabel("controller.new_state", "New State").c_str()))
                ControllerGraphAddState(ctx, {}, Snap(g.popupWorld.x), Snap(g.popupWorld.y));
            if (ImGui::MenuItem(TranslateLabel("controller.new_blend_space", "New Blend Space (1D)").c_str()))
                ControllerGraphAddBlendSpace(ctx, Snap(g.popupWorld.x), Snap(g.popupWorld.y));
            if (ImGui::MenuItem(TranslateLabel("controller.new_blend_space_2d", "New Blend Space (2D)").c_str()))
                ControllerGraphAddBlendSpace(ctx, Snap(g.popupWorld.x), Snap(g.popupWorld.y), true);
        }
        if (onState || g.popupNode == anim::kAnyStateId)
            if (ImGui::MenuItem(TranslateLabel("controller.make_transition", "Make Transition").c_str()))
                g.linkFrom = g.popupNode;
        if (onState)
        {
            if (ImGui::MenuItem(TranslateLabel("controller.set_entry", "Set as Start State").c_str(), nullptr, false,
                                Graph().entryState != g.popupNode))
                ControllerGraphSetEntry(ctx, g.popupNode);
            if (const auto* s = Graph().FindState(g.popupNode); s && !IsBlendSpace(*s))
                if (ImGui::MenuItem(TranslateLabel("controller.convert_blend_space", "Convert to Blend Space").c_str()))
                    ControllerGraphConvertToBlendSpace(ctx, g.popupNode);
            if (ImGui::MenuItem(TranslateLabel("controller.duplicate", "Duplicate").c_str()))
                if (const auto* s = Graph().FindState(g.popupNode))
                {
                    const anim::AnimationStateDesc copy = *s;
                    const std::string id = ControllerGraphAddState(ctx, copy.clipAssetPath, copy.posX + 2.f * kGrid, copy.posY + 2.f * kGrid);
                    if (auto* added = FindState(id))
                    {
                        // Everything but id, name and place (blend spaces keep their clips).
                        const std::string addedId = added->id;
                        const float x = added->posX, y = added->posY;
                        *added = copy;
                        added->id = addedId;
                        added->posX = x;
                        added->posY = y;
                        added->name = UniqueStateName(copy.name);
                    }
                }
        }
        if (onState || !g.popupTransition.empty())
        {
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
            if (ImGui::MenuItem(TranslateLabel("common.delete", "Delete").c_str(), "Del"))
                ControllerGraphDeleteSelection(ctx);
            ImGui::PopStyleColor();
        }
        ImGui::EndPopup();
    }

    // A clip dropped from the asset browser becomes a state with that clip; dropped
    // on a blend space it becomes one more clip of it.
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_ANIMATION"))
            if (const char* dropped = static_cast<const char*>(payload->Data); dropped && dropped[0] != '\0')
            {
                std::string blendTarget;
                for (const auto& n : nodes)
                    if (ImGui::IsMouseHoveringRect(n.min, n.max))
                        if (const auto* s = Graph().FindState(n.id); s && IsBlendSpace(*s))
                            blendTarget = n.id;
                if (!blendTarget.empty())
                    ControllerGraphAddBlendSample(ctx, blendTarget, dropped);
                else
                {
                    const ImVec2 world = toWorld(io.MousePos);
                    ControllerGraphAddState(ctx, dropped, Snap(world.x), Snap(world.y));
                }
            }
        ImGui::EndDragDropTarget();
    }

    dl.PopClipRect();
}

// ---------------------------------------------------------------------------
// Inspector cards
// ---------------------------------------------------------------------------

// A clip of the same file: model clips by name, .anim clips by name.
void DrawClipChoice(EditorFrameContext& ctx, std::string& clipAssetPath, const char* comboId = "##state_clip", bool rowLabel = true)
{
    if (rowLabel)
        value_ui::RowLabel("Clip");
    const char* noClip = Translate("controller.no_clip");
    const std::string label = clipAssetPath.empty() ? std::string(noClip) : EditorClipLabel(ctx, clipAssetPath);
    if (ImGui::BeginCombo(comboId, label.c_str()))
    {
        const std::string file = clipAssetPath.substr(0, clipAssetPath.rfind('#'));
        if (::engine::animation::IsModelFilePath(file) && ctx.assetPipeline)
        {
            for (const auto& entry : GetModelClips(ctx.assetPipeline->GetAssetRoot(), file).settings.clips)
            {
                const std::string path = ::engine::animation::ModelClipAssetPath(file, entry.id);
                if (ImGui::Selectable(entry.name.c_str(), path == clipAssetPath) && path != clipAssetPath)
                {
                    (void)PersistModelClips(ctx.assetPipeline->GetAssetRoot(), file);
                    BeginEdit();
                    clipAssetPath = path;
                }
            }
        }
        else if (AnimationFileExists(ctx, file))
        {
            const auto names = AnimationClipNames(ctx, file);
            for (size_t i = 0; i < names.size(); ++i)
            {
                const std::string& name = names[i];
                const std::string path = file + "#" + name;
                const bool selected = path == clipAssetPath || (i == 0u && file == clipAssetPath);
                if (ImGui::Selectable(name.c_str(), selected) && !selected)
                {
                    BeginEdit();
                    clipAssetPath = path;
                }
            }
        }
        else
            value_ui::TextDisabled("%s", Translate("controller.drop_clip_hint"));
        if (ImGui::Selectable(noClip, clipAssetPath.empty()) && !clipAssetPath.empty())
        {
            BeginEdit();
            clipAssetPath.clear();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered() && !clipAssetPath.empty())
        ImGui::SetTooltip("%s", clipAssetPath.c_str());
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_ANIMATION"))
            if (const char* dropped = static_cast<const char*>(payload->Data); dropped && dropped[0] != '\0')
            {
                BeginEdit();
                clipAssetPath = dropped;
            }
        ImGui::EndDragDropTarget();
    }
}

// The axis of a blend space. Each clip is a tick with its name below the line;
// dragging a tick moves the clip along the axis (snapped to 0.05, one undo
// step). Clicking or dragging anywhere else sets the parameter, shown as the
// marker above the line: the preview's or game's live value while one runs,
// otherwise the default in the file (marker muted). The axis spans the first
// to the last clip (frozen while a tick moves); values beyond show at its ends.
// Returns each clip's current weight (by row, 0..1) in `weights`.
void DrawBlendAxis(EditorFrameContext& ctx, anim::AnimationStateDesc& state, std::vector<float>& weights)
{
    weights.assign(state.samples.size(), 0.f);
    if (state.samples.empty())
        return;
    GraphState& g = G();
    const bool draggingTick = g.blendDragState == state.id && g.blendDragSample >= 0 &&
                              static_cast<size_t>(g.blendDragSample) < state.samples.size();
    float lo = state.samples.front().position, hi = state.samples.back().position;
    for (const auto& sample : state.samples)
    {
        lo = std::min(lo, sample.position);
        hi = std::max(hi, sample.position);
    }
    if (hi - lo < 1e-4f)
    {
        lo -= 0.5f;
        hi += 0.5f;
    }
    if (draggingTick)
    {
        lo = g.blendDragLo;
        hi = g.blendDragHi;
    }

    // Where the value comes from: the running preview/game, else the default in the file.
    const LiveView live = Live(ctx);
    const anim::CompiledAnimationController* compiled = nullptr;
    int32_t compiledState = -1;
    int32_t liveParameter = -1;
    if (live && live.statesLive)
    {
        const int32_t index = live.compiled->FindState(state.name);
        if (index >= 0 && live.compiled->states[static_cast<size_t>(index)].kind == anim::AnimationStateKind::BlendSpace1D)
        {
            compiled = live.compiled;
            compiledState = index;
            liveParameter = live.compiled->states[static_cast<size_t>(index)].blendParameter;
        }
    }
    const bool liveMode = compiled != nullptr;
    if (!liveMode)
    {
        compiled = &Compiled(ctx);
        for (size_t i = 0; i < Graph().states.size() && i < compiled->states.size(); ++i)
            if (Graph().states[i].id == state.id)
                compiledState = static_cast<int32_t>(i);
    }
    anim::AnimationParameterDesc* parameter = FindParameter(state.blendParameterId);
    if (parameter && !IsAxisParameter(*parameter))
        parameter = nullptr;
    const bool hasValue = liveMode ? liveParameter >= 0 : parameter != nullptr;
    float value = liveMode ? live.player->GetParameter(liveParameter) : parameter ? parameter->defaultValue : 0.f;

    ImDrawList& dl = *ImGui::GetWindowDrawList();
    const float width = ImGui::GetContentRegionAvail().x;
    const float fontSize = ImGui::GetFontSize();
    const float height = fontSize * 2.6f;
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + width, min.y + height);
    const float inset = 10.f;
    const float span = std::max(1.f, width - 2.f * inset);
    const float lineY = min.y + fontSize * 0.9f;
    const auto xOf = [&](float v) { return min.x + inset + span * std::clamp((v - lo) / (hi - lo), 0.f, 1.f); };
    const auto valueAt = [&](float mouseX) { return lo + (hi - lo) * (mouseX - min.x - inset) / span; };

    ImGui::InvisibleButton("##blend_axis", ImVec2(width, height));
    const ImGuiIO& io = ImGui::GetIO();
    // The tick under the mouse: near its x, at or below the line.
    int hoveredTick = -1;
    if (ImGui::IsItemHovered() && io.MousePos.y >= lineY - 4.f)
    {
        float best = 7.f;
        for (size_t i = 0; i < state.samples.size(); ++i)
            if (const float d = std::fabs(io.MousePos.x - xOf(state.samples[i].position)); d < best)
            {
                best = d;
                hoveredTick = static_cast<int>(i);
            }
    }
    if (ImGui::IsItemActivated())
    {
        g.blendDragState = hoveredTick >= 0 ? state.id : std::string{};
        g.blendDragSample = hoveredTick;
        g.blendDragLo = lo;
        g.blendDragHi = hi;
    }
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (hoveredTick >= 0 || hasValue)
            ImGui::SetTooltip("%s", Translate(hoveredTick >= 0 ? "controller.blend_tick_tip" : "controller.blend_axis_tip"));
    }
    if (ImGui::IsItemActive())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (g.blendDragState == state.id && g.blendDragSample >= 0 && static_cast<size_t>(g.blendDragSample) < state.samples.size())
        {
            // Moves the clip; beyond the frozen range the axis grows on release.
            const float next = std::round(valueAt(io.MousePos.x) / 0.05f) * 0.05f;
            auto& sample = state.samples[static_cast<size_t>(g.blendDragSample)];
            if (std::fabs(next - sample.position) > 1e-5f)
            {
                BeginEdit();   // one undo step once the mouse is released
                sample.position = next;
            }
        }
        else if (hasValue)
        {
            float next = std::clamp(valueAt(io.MousePos.x), lo, hi);
            const bool isInt = liveMode ? live.compiled->parameters[static_cast<size_t>(liveParameter)].type == AnimationParameterType::Int
                                        : parameter->type == AnimationParameterType::Int;
            if (isInt)
                next = std::round(next);
            if (next != value)
            {
                if (liveMode)
                    live.player->SetParameter(liveParameter, next);
                else
                {
                    BeginEdit();
                    parameter->defaultValue = next;
                }
                value = next;
            }
        }
    }
    if (ImGui::IsItemDeactivated())
    {
        g.blendDragState.clear();
        g.blendDragSample = -1;
    }

    // Weights of the clips (compiled samples matched to rows by clip and position).
    if (hasValue && compiledState >= 0)
    {
        const auto w = anim::EvaluateBlendSpace1D(*compiled, compiledState, value);
        const auto give = [&](int32_t sample, float amount) {
            if (sample < 0 || amount <= 0.f)
                return;
            const auto& cs = compiled->blendSamples[static_cast<size_t>(sample)];
            for (size_t i = 0; i < state.samples.size(); ++i)
                if (state.samples[i].clipAssetPath == cs.clipAssetPath && std::fabs(state.samples[i].position - cs.position) < 1e-5f &&
                    weights[i] == 0.f)
                {
                    weights[i] = amount;
                    return;
                }
        };
        give(w.a, w.a == w.b ? 1.f : 1.f - w.weightB);
        if (w.b != w.a)
            give(w.b, w.weightB);
    }

    dl.AddRectFilled(min, max, theme::U32(theme::kField), 4.f);
    dl.AddLine(ImVec2(min.x + inset, lineY), ImVec2(max.x - inset, lineY), theme::U32(theme::kBorder), 2.f);
    const ImU32 activeColor = theme::U32(liveMode ? theme::kAccent : theme::kTextSecondary);
    for (size_t i = 0; i < state.samples.size(); ++i)
    {
        const float x = xOf(state.samples[i].position);
        const float w = weights[i];
        const bool hot = static_cast<int>(i) == hoveredTick || (draggingTick && g.blendDragSample == static_cast<int>(i));
        const ImU32 color = hot ? theme::U32(theme::kAccentHover) : w > 0.f ? activeColor : theme::U32(theme::kTextSecondary);
        dl.AddLine(ImVec2(x, lineY - 6.f), ImVec2(x, lineY + 6.f), color, w > 0.f ? 1.5f + 2.f * w : 2.f);
        dl.AddCircleFilled(ImVec2(x, lineY + 6.f), hot ? 4.f : 3.f, color);
        g.drawnAt.emplace_back(state.id + "#sample" + std::to_string(i), ImVec2(x, lineY));
        // Clip name below its tick.
        const std::string label = state.samples[i].clipAssetPath.empty() ? std::string("?")
                                                                         : EditorClipLabel(ctx, state.samples[i].clipAssetPath);
        const ImVec2 size = ImGui::CalcTextSize(label.c_str());
        dl.AddText(ImVec2(std::clamp(x - size.x * 0.5f, min.x + 2.f, max.x - size.x - 2.f), lineY + 11.f),
                   w > 0.f || hot ? theme::U32(theme::kText) : theme::U32(theme::kTextDisabled), label.c_str());
    }
    if (!hasValue)
        return;
    const float x = xOf(value);
    dl.AddTriangleFilled(ImVec2(x - 6.f, min.y + 1.f), ImVec2(x + 6.f, min.y + 1.f), ImVec2(x, lineY - 2.f),
                         theme::U32(liveMode ? theme::kAccentHover : theme::kTextSecondary));
    g.drawnAt.emplace_back(state.id + "#axis", ImVec2(x, lineY));

    // "speed = 0.50"
    std::string text = (parameter ? parameter->name : live.compiled->parameters[static_cast<size_t>(liveParameter)].name) + " = ";
    char number[32];
    std::snprintf(number, sizeof(number), "%.2f", value);
    text += number;
    if (liveMode)
        ImGui::TextColored(theme::kAccentHover, "%s", text.c_str());
    else
    {
        value_ui::TextDisabled("%s", text.c_str());
        value_ui::TextDisabled("%s", Translate("controller.blend_axis_default_hint"));
    }
}

// The plane of a 2D blend space, the axis strip in two dimensions. Each clip is
// a point with its name; dragging a point moves the clip (snapped to 0.05, one
// undo step). Clicking or dragging anywhere else sets both parameters, shown as
// the ring: live while a preview/game runs, otherwise the defaults in the file
// (ring muted). The lines are the triangles the runtime mixes in. The plane
// spans the clips plus a margin (frozen while a point moves).
// Returns each clip's current weight (by row, 0..1) in `weights`.
void DrawBlendPlane(EditorFrameContext& ctx, anim::AnimationStateDesc& state, std::vector<float>& weights)
{
    weights.assign(state.samples.size(), 0.f);
    if (state.samples.empty())
        return;
    GraphState& g = G();
    const bool draggingPoint = g.blendDragState == state.id && g.blendDragSample >= 0 &&
                               static_cast<size_t>(g.blendDragSample) < state.samples.size();
    float loX = state.samples.front().position, hiX = loX;
    float loY = state.samples.front().positionY, hiY = loY;
    for (const auto& sample : state.samples)
    {
        loX = std::min(loX, sample.position);
        hiX = std::max(hiX, sample.position);
        loY = std::min(loY, sample.positionY);
        hiY = std::max(hiY, sample.positionY);
    }
    const auto widen = [](float& lo, float& hi) {
        const float margin = hi - lo < 1e-4f ? 0.5f : (hi - lo) * 0.1f;
        lo -= margin;
        hi += margin;
    };
    widen(loX, hiX);
    widen(loY, hiY);
    if (draggingPoint)
    {
        loX = g.blendDragLo;
        hiX = g.blendDragHi;
        loY = g.blendDragLoY;
        hiY = g.blendDragHiY;
    }

    // Where the values come from: the running preview/game, else the defaults in the file.
    const LiveView live = Live(ctx);
    const anim::CompiledAnimationController* compiled = nullptr;
    int32_t compiledState = -1;
    int32_t liveX = -1, liveY = -1;
    if (live && live.statesLive)
    {
        const int32_t index = live.compiled->FindState(state.name);
        if (index >= 0 && live.compiled->states[static_cast<size_t>(index)].kind == anim::AnimationStateKind::BlendSpace2D)
        {
            compiled = live.compiled;
            compiledState = index;
            liveX = live.compiled->states[static_cast<size_t>(index)].blendParameter;
            liveY = live.compiled->states[static_cast<size_t>(index)].blendParameterY;
        }
    }
    const bool liveMode = compiled != nullptr;
    if (!liveMode)
    {
        compiled = &Compiled(ctx);
        for (size_t i = 0; i < Graph().states.size() && i < compiled->states.size(); ++i)
            if (Graph().states[i].id == state.id)
                compiledState = static_cast<int32_t>(i);
    }
    const auto axisParameter = [&](const std::string& id) {
        anim::AnimationParameterDesc* parameter = FindParameter(id);
        return parameter && IsAxisParameter(*parameter) ? parameter : nullptr;
    };
    anim::AnimationParameterDesc* parameterX = axisParameter(state.blendParameterId);
    anim::AnimationParameterDesc* parameterY = axisParameter(state.blendParameterIdY);
    const bool hasX = liveMode ? liveX >= 0 : parameterX != nullptr;
    const bool hasY = liveMode ? liveY >= 0 : parameterY != nullptr;
    const bool hasValue = hasX || hasY;
    // An axis without parameter stays at 0, as in the runtime.
    float valueX = !hasX ? 0.f : liveMode ? live.player->GetParameter(liveX) : parameterX->defaultValue;
    float valueY = !hasY ? 0.f : liveMode ? live.player->GetParameter(liveY) : parameterY->defaultValue;

    ImDrawList& dl = *ImGui::GetWindowDrawList();
    const float width = ImGui::GetContentRegionAvail().x;
    const float fontSize = ImGui::GetFontSize();
    const float height = std::min(width, fontSize * 13.f);
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + width, min.y + height);
    const float inset = 10.f;
    const float spanX = std::max(1.f, width - 2.f * inset);
    const float spanY = std::max(1.f, height - 2.f * inset);
    // y grows upwards.
    const auto at = [&](float x, float y) {
        return ImVec2(min.x + inset + spanX * std::clamp((x - loX) / (hiX - loX), 0.f, 1.f),
                      max.y - inset - spanY * std::clamp((y - loY) / (hiY - loY), 0.f, 1.f));
    };
    const auto valueXAt = [&](float mouseX) { return loX + (hiX - loX) * (mouseX - min.x - inset) / spanX; };
    const auto valueYAt = [&](float mouseY) { return loY + (hiY - loY) * (max.y - inset - mouseY) / spanY; };

    ImGui::InvisibleButton("##blend_plane", ImVec2(width, height));
    const ImGuiIO& io = ImGui::GetIO();
    int hoveredPoint = -1;
    if (ImGui::IsItemHovered())
    {
        float best = 8.f;
        for (size_t i = 0; i < state.samples.size(); ++i)
        {
            const ImVec2 point = at(state.samples[i].position, state.samples[i].positionY);
            if (const float d = std::hypot(io.MousePos.x - point.x, io.MousePos.y - point.y); d < best)
            {
                best = d;
                hoveredPoint = static_cast<int>(i);
            }
        }
    }
    if (ImGui::IsItemActivated())
    {
        g.blendDragState = hoveredPoint >= 0 ? state.id : std::string{};
        g.blendDragSample = hoveredPoint;
        g.blendDragLo = loX;
        g.blendDragHi = hiX;
        g.blendDragLoY = loY;
        g.blendDragHiY = hiY;
    }
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (hoveredPoint >= 0 || hasValue)
            ImGui::SetTooltip("%s", Translate(hoveredPoint >= 0 ? "controller.blend_point_tip" : "controller.blend_plane_tip"));
    }
    if (ImGui::IsItemActive())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (g.blendDragState == state.id && g.blendDragSample >= 0 && static_cast<size_t>(g.blendDragSample) < state.samples.size())
        {
            // Moves the clip; beyond the frozen range the plane grows on release.
            const float nextX = std::round(valueXAt(io.MousePos.x) / 0.05f) * 0.05f;
            const float nextY = std::round(valueYAt(io.MousePos.y) / 0.05f) * 0.05f;
            auto& sample = state.samples[static_cast<size_t>(g.blendDragSample)];
            if (std::fabs(nextX - sample.position) > 1e-5f || std::fabs(nextY - sample.positionY) > 1e-5f)
            {
                BeginEdit();   // one undo step once the mouse is released
                sample.position = nextX;
                sample.positionY = nextY;
            }
        }
        else if (hasValue)
        {
            const auto set = [&](bool has, int32_t liveParameter, anim::AnimationParameterDesc* parameter, float next, float& value) {
                if (!has)
                    return;
                const bool isInt = liveMode ? live.compiled->parameters[static_cast<size_t>(liveParameter)].type == AnimationParameterType::Int
                                            : parameter->type == AnimationParameterType::Int;
                if (isInt)
                    next = std::round(next);
                if (next == value)
                    return;
                if (liveMode)
                    live.player->SetParameter(liveParameter, next);
                else
                {
                    BeginEdit();
                    parameter->defaultValue = next;
                }
                value = next;
            };
            set(hasX, liveX, parameterX, std::clamp(valueXAt(io.MousePos.x), loX, hiX), valueX);
            set(hasY, liveY, parameterY, std::clamp(valueYAt(io.MousePos.y), loY, hiY), valueY);
        }
    }
    if (ImGui::IsItemDeactivated())
    {
        g.blendDragState.clear();
        g.blendDragSample = -1;
    }

    // Compiled samples keep the row order: row i is sample firstSample + i.
    const anim::CompiledAnimationController::State* cs =
        compiledState >= 0 ? &compiled->states[static_cast<size_t>(compiledState)] : nullptr;
    const auto rowOf = [&](int32_t sample) {
        const int32_t row = cs ? sample - static_cast<int32_t>(cs->firstSample) : -1;
        return row >= 0 && static_cast<size_t>(row) < state.samples.size() ? row : -1;
    };
    if (hasValue && cs)
    {
        const auto w = anim::EvaluateBlendSpace2D(*compiled, compiledState, valueX, valueY);
        for (const int32_t sample : {w.a, w.b, w.c})
            if (const int32_t row = rowOf(sample); row >= 0)
                weights[static_cast<size_t>(row)] = w.WeightOf(sample);
    }

    dl.AddRectFilled(min, max, theme::U32(theme::kField), 4.f);
    const auto pointOf = [&](int32_t row) {
        return at(state.samples[static_cast<size_t>(row)].position, state.samples[static_cast<size_t>(row)].positionY);
    };
    if (cs)
    {
        const auto line = [&](int32_t from, int32_t to) {
            const int32_t a = rowOf(from), b = rowOf(to);
            if (a >= 0 && b >= 0)
                dl.AddLine(pointOf(a), pointOf(b), theme::U32(theme::kBorder), 1.f);
        };
        for (uint32_t t = 0; t < cs->triangleCount; ++t)
        {
            const int32_t* corners = &compiled->blendTriangles[(static_cast<size_t>(cs->firstTriangle) + t) * 3u];
            line(corners[0], corners[1]);
            line(corners[1], corners[2]);
            line(corners[2], corners[0]);
        }
        if (cs->triangleCount == 0u)
            for (uint32_t e = 0; e < cs->edgeCount; ++e)
            {
                const int32_t* ends = &compiled->blendEdges[(static_cast<size_t>(cs->firstEdge) + e) * 2u];
                line(ends[0], ends[1]);
            }
    }
    const ImU32 activeColor = theme::U32(liveMode ? theme::kAccent : theme::kTextSecondary);
    for (size_t i = 0; i < state.samples.size(); ++i)
    {
        const ImVec2 point = pointOf(static_cast<int32_t>(i));
        const float w = weights[i];
        const bool hot = static_cast<int>(i) == hoveredPoint || (draggingPoint && g.blendDragSample == static_cast<int>(i));
        const ImU32 color = hot ? theme::U32(theme::kAccentHover) : w > 0.f ? activeColor : theme::U32(theme::kTextSecondary);
        dl.AddCircleFilled(point, (hot ? 4.f : 3.f) + 3.f * w, color);
        g.drawnAt.emplace_back(state.id + "#sample" + std::to_string(i), point);
        // Clip name below its point, above it at the lower edge.
        const std::string label = state.samples[i].clipAssetPath.empty() ? std::string("?")
                                                                         : EditorClipLabel(ctx, state.samples[i].clipAssetPath);
        const ImVec2 size = ImGui::CalcTextSize(label.c_str());
        const float labelY = point.y + 8.f + size.y <= max.y - 2.f ? point.y + 8.f : point.y - 8.f - size.y;
        dl.AddText(ImVec2(std::clamp(point.x - size.x * 0.5f, min.x + 2.f, std::max(min.x + 2.f, max.x - size.x - 2.f)), labelY),
                   w > 0.f || hot ? theme::U32(theme::kText) : theme::U32(theme::kTextDisabled), label.c_str());
    }
    if (!hasValue)
        return;
    const ImVec2 marker = at(valueX, valueY);
    const ImU32 markerColor = theme::U32(liveMode ? theme::kAccentHover : theme::kTextSecondary);
    dl.AddCircle(marker, 6.f, markerColor, 0, 2.f);
    dl.AddLine(ImVec2(marker.x - 9.f, marker.y), ImVec2(marker.x + 9.f, marker.y), markerColor, 1.f);
    dl.AddLine(ImVec2(marker.x, marker.y - 9.f), ImVec2(marker.x, marker.y + 9.f), markerColor, 1.f);
    g.drawnAt.emplace_back(state.id + "#axis", marker);

    // "strafe = 0.50, forward = 1.00"
    std::string text;
    const auto append = [&](bool has, int32_t liveParameter, const anim::AnimationParameterDesc* parameter, float value) {
        if (!has)
            return;
        char number[32];
        std::snprintf(number, sizeof(number), "%.2f", value);
        if (!text.empty())
            text += ", ";
        text += (parameter ? parameter->name : live.compiled->parameters[static_cast<size_t>(liveParameter)].name) + " = " + number;
    };
    append(hasX, liveX, liveMode ? nullptr : parameterX, valueX);
    append(hasY, liveY, liveMode ? nullptr : parameterY, valueY);
    if (liveMode)
        ImGui::TextColored(theme::kAccentHover, "%s", text.c_str());
    else
    {
        value_ui::TextDisabled("%s", text.c_str());
        value_ui::TextDisabled("%s", Translate("controller.blend_axis_default_hint"));
    }
}

// Axes, parameter(s), the clips and the axis (1D) or plane (2D) of a blend space.
void DrawBlendSpaceSection(EditorFrameContext& ctx, anim::AnimationStateDesc& state)
{
    GraphState& g = G();
    const bool planar = IsBlendSpace2D(state);
    // One axis or two; switching keeps the clips (1 -> 2: y = 0, 2 -> 1: y is dropped).
    value_ui::RowLabel(Translate("controller.blend_axes"));
    if (ImGui::BeginCombo("##blend_axes", Translate(planar ? "controller.blend_axes_2" : "controller.blend_axes_1")))
    {
        if (ImGui::Selectable(Translate("controller.blend_axes_1"), !planar) && planar)
        {
            BeginEdit();
            state.kind = anim::AnimationStateKind::BlendSpace1D;
            state.blendParameterIdY.clear();
            for (auto& sample : state.samples)
                sample.positionY = 0.f;
        }
        if (ImGui::Selectable(Translate("controller.blend_axes_2"), planar) && !planar)
        {
            BeginEdit();
            state.kind = anim::AnimationStateKind::BlendSpace2D;
            for (auto& sample : state.samples)
                sample.positionY = 0.f;
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.blend_axes_tip"));
    if (planar != IsBlendSpace2D(state))
        return;   // drawn in its new form next frame

    const auto parameterChoice = [&](const char* label, const char* comboId, std::string& parameterId, const std::string& other) {
        value_ui::RowLabel(label);
        const auto* current = g.asset.FindParameter(parameterId);
        const bool bad = parameterId.empty() || !current || !IsAxisParameter(*current) || (planar && parameterId == other);
        if (bad)
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
        const char* parameterLabel = current ? current->name.c_str()
                                   : parameterId.empty() ? Translate("controller.blend_no_parameter")
                                                         : Translate("controller.deleted");
        if (ImGui::BeginCombo(comboId, parameterLabel))
        {
            for (const auto& candidate : g.asset.parameters)
                if (IsAxisParameter(candidate) &&
                    ImGui::Selectable((candidate.name + "##" + candidate.id).c_str(), candidate.id == parameterId) &&
                    candidate.id != parameterId)
                {
                    BeginEdit();
                    parameterId = candidate.id;
                    break;   // BeginEdit may have moved the parameter list
                }
            ImGui::EndCombo();
        }
        if (bad)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate(planar ? "controller.blend_parameter_2d_tip" : "controller.blend_parameter_tip"));
    };
    if (planar)
    {
        parameterChoice(Translate("controller.blend_parameter_x"), "##blend_param", state.blendParameterId, state.blendParameterIdY);
        parameterChoice(Translate("controller.blend_parameter_y"), "##blend_param_y", state.blendParameterIdY, state.blendParameterId);
        if (std::count_if(g.asset.parameters.begin(), g.asset.parameters.end(), IsAxisParameter) < 2)
            value_ui::TextDisabled("%s", Translate("controller.blend_need_parameters"));
    }
    else
    {
        parameterChoice(Translate("controller.blend_parameter"), "##blend_param", state.blendParameterId, std::string{});
        if (std::none_of(g.asset.parameters.begin(), g.asset.parameters.end(), IsAxisParameter))
            value_ui::TextDisabled("%s", Translate("controller.blend_need_parameter"));
    }

    ImGui::Spacing();
    value_ui::TextDisabled("%s", Translate(planar ? "controller.blend_samples_2d" : "controller.blend_samples"));
    std::vector<float> weights;
    if (planar)
        DrawBlendPlane(ctx, state, weights);
    else
        DrawBlendAxis(ctx, state, weights);
    // Clips at the same position cannot be mixed: the rows show it.
    const auto samePosition = [&](size_t i) {
        for (size_t k = 0; k < state.samples.size(); ++k)
            if (k != i && std::fabs(state.samples[k].position - state.samples[i].position) < 1e-5f &&
                (!planar || std::fabs(state.samples[k].positionY - state.samples[i].positionY) < 1e-5f))
                return true;
        return false;
    };
    bool anySame = false;
    const auto& c = Compiled(ctx);
    int32_t compiledState = -1;
    for (size_t i = 0; i < Graph().states.size() && i < c.states.size(); ++i)
        if (Graph().states[i].id == state.id)
            compiledState = static_cast<int32_t>(i);
    int remove = -1;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float percentWidth = ImGui::CalcTextSize("100 %").x;
    const auto columns = [&](float& clipWidth, float& atWidth) {
        // 2D: two value columns of atWidth each.
        const float rowWidth = ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - percentWidth -
                               (planar ? 4.f : 3.f) * spacing;
        clipWidth = rowWidth * (planar ? 0.46f : 0.62f);
        atWidth = planar ? (rowWidth - clipWidth) * 0.5f : rowWidth - clipWidth;
    };
    const float valueColumns = planar ? 2.f : 1.f;
    if (!state.samples.empty())
    {
        // Column heads: "Clip", "at speed =", "share".
        float clipWidth = 0.f, atWidth = 0.f;
        columns(clipWidth, atWidth);
        const float x0 = ImGui::GetCursorPosX();
        const auto* p = g.asset.FindParameter(state.blendParameterId);
        value_ui::TextDisabled("%s", "Clip");
        ImGui::SameLine(x0 + clipWidth + spacing);
        if (planar)
        {
            // The parameter names head their columns.
            const auto* py = g.asset.FindParameter(state.blendParameterIdY);
            value_ui::TextDisabled("%s", p ? p->name.c_str() : "X");
            ImGui::SameLine(x0 + clipWidth + atWidth + 2.f * spacing);
            value_ui::TextDisabled("%s", py ? py->name.c_str() : "Y");
        }
        else
            value_ui::TextDisabled("%s", TranslateWithValue("controller.blend_at_head", p ? p->name : std::string("?")).c_str());
        ImGui::SameLine(x0 + clipWidth + valueColumns * (atWidth + spacing) + spacing);
        value_ui::TextDisabled("%s", Translate("controller.blend_share_head"));
    }
    for (size_t i = 0; i < state.samples.size(); ++i)
    {
        auto& sample = state.samples[i];
        ImGui::PushID(static_cast<int>(i));
        float clipWidth = 0.f, atWidth = 0.f;
        columns(clipWidth, atWidth);
        ImGui::SetNextItemWidth(clipWidth);
        const bool missing = compiledState >= 0 && i < c.states[static_cast<size_t>(compiledState)].sampleCount &&
                             !c.blendSamples[c.states[static_cast<size_t>(compiledState)].firstSample + i].found;
        if (missing)
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
        DrawClipChoice(ctx, sample.clipAssetPath, "##sample_clip", false);
        if (missing)
            ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(atWidth);
        const bool same = samePosition(i);
        anySame = anySame || same;
        if (same)
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
        float position = sample.position;
        if (ImGui::DragFloat("##sample_at", &position, 0.05f, 0.f, 0.f, "%.2f") && position != sample.position)
        {
            BeginEdit();
            sample.position = position;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate(same ? "controller.blend_same_position" : "controller.blend_position_tip"));
        if (planar)
        {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(atWidth);
            float positionY = sample.positionY;
            if (ImGui::DragFloat("##sample_at_y", &positionY, 0.05f, 0.f, 0.f, "%.2f") && positionY != sample.positionY)
            {
                BeginEdit();
                sample.positionY = positionY;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Translate(same ? "controller.blend_same_position" : "controller.blend_position_tip"));
        }
        if (same)
            ImGui::PopStyleColor();
        // Share of this clip right now (preview/game value, else the default).
        ImGui::SameLine();
        char share[16];
        std::snprintf(share, sizeof(share), "%d %%", static_cast<int>(std::lround(i < weights.size() ? weights[i] * 100.f : 0.f)));
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + percentWidth - ImGui::CalcTextSize(share).x);
        if (i < weights.size() && weights[i] > 0.f)
            ImGui::TextColored(theme::kAccentHover, "%s", share);
        else
            value_ui::TextDisabled("%s", share);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight());
        if (ImGui::Button("x##sample_remove", ImVec2(ImGui::GetFrameHeight(), 0.f)))
            remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0)
    {
        BeginEdit();
        state.samples.erase(state.samples.begin() + remove);
    }
    // "+ Clip" adds an empty row; a clip dropped on it adds that clip.
    if (ImGui::Button(TranslateLabel("controller.blend_add_sample", "+ Clip").c_str(), ImVec2(-FLT_MIN, 0.f)))
    {
        BeginEdit();
        state.samples.push_back({std::string{}, NextBlendPosition(state)});
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.blend_drop_hint"));
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_ANIMATION"))
            if (const char* dropped = static_cast<const char*>(payload->Data); dropped && dropped[0] != '\0')
                ControllerGraphAddBlendSample(ctx, state.id, dropped);
        ImGui::EndDragDropTarget();
    }
    if (anySame)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
        ImGui::TextWrapped("%s", Translate("controller.blend_same_position"));
        ImGui::PopStyleColor();
        g.drawnAt.emplace_back(state.id + "#samePosition", ImGui::GetItemRectMin());
    }
    if (StateMissingClip(ctx, state))
        ImGui::TextColored(theme::kDanger, "%s", Translate("controller.clip_missing"));
}

void DrawStateCard(EditorFrameContext& ctx, anim::AnimationStateDesc& state)
{
    GraphState& g = G();
    value_ui::RowLabel(Translate("common.name"));
    char name[64];
    std::snprintf(name, sizeof(name), "%s", state.name.c_str());
    ImGui::InputText("##state_name", name, sizeof(name));
    if (ImGui::IsItemDeactivatedAfterEdit() && name[0] != '\0' && state.name != name)
    {
        BeginEdit();
        state.name = UniqueStateName(name);
    }
    if (IsBlendSpace(state))
        DrawBlendSpaceSection(ctx, state);
    else
    {
        DrawClipChoice(ctx, state.clipAssetPath);
        if (!state.clipAssetPath.empty() && !StateClipFound(ctx, state.id))
            ImGui::TextColored(theme::kDanger, "%s", Translate("controller.clip_missing"));
    }
    float speed = state.speed;
    if (value_ui::DragFloat(TranslateLabel("animation.speed", "Speed##state_speed").c_str(), &speed, 0.01f, -10.f, 10.f, "%.2f") &&
        speed != state.speed)
    {
        BeginEdit();
        state.speed = speed;
    }
    // Sync group: none, one already used in this graph, or a new name.
    value_ui::RowLabel(Translate("controller.sync_group"));
    if (ImGui::BeginCombo("##state_sync_group", state.syncGroup.empty() ? Translate("controller.sync_group_none")
                                                                        : state.syncGroup.c_str()))
    {
        std::string chosen = state.syncGroup;
        if (ImGui::Selectable(Translate("controller.sync_group_none"), state.syncGroup.empty()))
            chosen.clear();
        std::vector<std::string> groups;
        for (const auto& other : Graph().states)
            if (!other.syncGroup.empty() && std::find(groups.begin(), groups.end(), other.syncGroup) == groups.end())
                groups.push_back(other.syncGroup);
        for (const auto& group : groups)
            if (ImGui::Selectable(group.c_str(), group == state.syncGroup))
                chosen = group;
        ImGui::Separator();
        static char newGroup[64] = "";
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##state_sync_group_new", Translate("controller.sync_group_new"), newGroup, sizeof(newGroup),
                                     ImGuiInputTextFlags_EnterReturnsTrue) &&
            newGroup[0] != '\0')
        {
            chosen = newGroup;
            newGroup[0] = '\0';
            ImGui::CloseCurrentPopup();
        }
        if (chosen != state.syncGroup)
        {
            BeginEdit();
            state.syncGroup = chosen;
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.sync_group_tip"));
    if (Graph().entryState != state.id)
    {
        if (ImGui::Button(TranslateLabel("controller.set_entry", "Set as Start State").c_str(), ImVec2(-FLT_MIN, 0.f)))
            ControllerGraphSetEntry(ctx, state.id);
    }
    else
        ImGui::TextColored(theme::kSuccess, "%s", Translate("controller.is_entry"));

    // Outgoing transitions in the order they are checked (Any State ones also apply).
    std::vector<const anim::AnimationTransitionDesc*> outgoing;
    for (size_t i = 0; i < Graph().transitions.size(); ++i)
        if (Graph().transitions[i].from == state.id || Graph().transitions[i].from == anim::kAnyStateId)
            outgoing.push_back(&Graph().transitions[i]);
    std::stable_sort(outgoing.begin(), outgoing.end(), [](const auto* a, const auto* b) { return a->priority > b->priority; });
    ImGui::Spacing();
    value_ui::TextDisabled("%s", Translate("controller.outgoing"));
    std::string select;
    for (const auto* t : outgoing)
    {
        const auto* to = Graph().FindState(t->to);
        std::string row = std::string(t->from == anim::kAnyStateId ? "(Any) " : "") + "-> " + (to ? to->name : "?") +
                          "   P" + std::to_string(t->priority);
        const std::string condition = ConditionText(*t);
        if (!condition.empty())
            row += "   " + condition;
        ImGui::PushID(t->id.c_str());
        if (!TransitionValid(*t))
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
        if (ImGui::Selectable(row.c_str(), false))
            select = t->id;
        if (!TransitionValid(*t))
            ImGui::PopStyleColor();
        ImGui::PopID();
    }
    if (outgoing.empty())
        value_ui::TextDisabled("%s", Translate("controller.none"));
    if (!select.empty())
        g.selection = select;
}

void DrawTransitionCard(EditorFrameContext&, anim::AnimationTransitionDesc& t)
{
    GraphState& g = G();
    const auto stateName = [&](const std::string& id) -> std::string {
        if (id == anim::kAnyStateId)
            return Translate("controller.any_state");
        const auto* s = Graph().FindState(id);
        return s ? s->name : std::string("?");
    };
    // From and To
    value_ui::RowLabel(Translate("controller.from"));
    if (ImGui::BeginCombo("##t_from", stateName(t.from).c_str()))
    {
        if (ImGui::Selectable(Translate("controller.any_state"), t.from == anim::kAnyStateId) && t.from != anim::kAnyStateId)
        {
            BeginEdit();
            t.from = anim::kAnyStateId;
        }
        for (const auto& s : Graph().states)
            if (ImGui::Selectable((s.name + "##" + s.id).c_str(), t.from == s.id) && t.from != s.id)
            {
                BeginEdit();
                t.from = s.id;
            }
        ImGui::EndCombo();
    }
    value_ui::RowLabel(Translate("controller.to"));
    if (ImGui::BeginCombo("##t_to", stateName(t.to).c_str()))
    {
        for (const auto& s : Graph().states)
            if (ImGui::Selectable((s.name + "##" + s.id).c_str(), t.to == s.id) && t.to != s.id)
            {
                BeginEdit();
                t.to = s.id;
            }
        ImGui::EndCombo();
    }
    int priority = t.priority;
    if (value_ui::DragInt(TranslateLabel("controller.priority", "Priority##t_priority").c_str(), &priority, 0.1f) &&
        priority != t.priority)
    {
        BeginEdit();
        t.priority = priority;
    }
    float blend = t.blendDuration;
    if (value_ui::DragFloat(TranslateLabel("controller.blend", "Blend (s)##t_blend").c_str(), &blend, 0.01f, 0.f, 10.f, "%.2f",
                            ImGuiSliderFlags_AlwaysClamp) && blend != t.blendDuration)
    {
        BeginEdit();
        t.blendDuration = blend;
    }
    bool hasExit = t.hasExitTime;
    if (value_ui::Checkbox(TranslateLabel("controller.exit_time", "Exit Time##t_has_exit").c_str(), &hasExit))
    {
        BeginEdit();
        t.hasExitTime = hasExit;
    }
    if (t.hasExitTime)
    {
        float exit = t.exitTime;
        if (value_ui::DragFloat(TranslateLabel("controller.exit_at", "  at (normalized)##t_exit").c_str(), &exit, 0.01f, 0.f, 100.f,
                                "%.2f", ImGuiSliderFlags_AlwaysClamp) && exit != t.exitTime)
        {
            BeginEdit();
            t.exitTime = exit;
        }
    }
    bool interruptible = t.interruptible;
    if (value_ui::Checkbox(TranslateLabel("controller.interruptible", "Interruptible##t_interrupt").c_str(), &interruptible))
    {
        BeginEdit();
        t.interruptible = interruptible;
    }

    // Conditions: parameter - operator - value.
    ImGui::Spacing();
    value_ui::TextDisabled("%s", Translate("controller.conditions"));
    int remove = -1;
    for (size_t i = 0; i < t.conditions.size(); ++i)
    {
        auto& c = t.conditions[i];
        ImGui::PushID(static_cast<int>(i));
        const auto* p = FindParameter(c.parameterId);
        const float rowWidth = ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetNextItemWidth(rowWidth * 0.42f);
        if (!p)
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
        if (ImGui::BeginCombo("##c_param", p ? p->name.c_str() : Translate("controller.deleted")))
        {
            for (const auto& candidate : g.asset.parameters)
                if (ImGui::Selectable((candidate.name + "##" + candidate.id).c_str(), candidate.id == c.parameterId) &&
                    candidate.id != c.parameterId)
                {
                    BeginEdit();
                    c.parameterId = candidate.id;
                    const auto ops = OpsFor(candidate.type);
                    if (std::find(ops.begin(), ops.end(), c.op) == ops.end())
                        c.op = ops.front();
                }
            ImGui::EndCombo();
        }
        if (!p)
            ImGui::PopStyleColor();
        if (p)
        {
            const auto ops = OpsFor(p->type);
            if (ops.size() > 1u)
            {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(rowWidth * 0.24f);
                if (ImGui::BeginCombo("##c_op", OpSymbol(c.op)))
                {
                    for (const auto op : ops)
                        if (ImGui::Selectable(OpSymbol(op), op == c.op) && op != c.op)
                        {
                            BeginEdit();
                            c.op = op;
                        }
                    ImGui::EndCombo();
                }
            }
            if (p->type == AnimationParameterType::Float || p->type == AnimationParameterType::Int)
            {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(rowWidth * 0.30f);
                if (p->type == AnimationParameterType::Int)
                {
                    int value = static_cast<int>(std::lround(c.value));
                    if (ImGui::DragInt("##c_value", &value, 0.1f) && value != static_cast<int>(std::lround(c.value)))
                    {
                        BeginEdit();
                        c.value = static_cast<float>(value);
                    }
                }
                else
                {
                    float value = c.value;
                    if (ImGui::DragFloat("##c_value", &value, 0.05f, 0.f, 0.f, "%.2f") && value != c.value)
                    {
                        BeginEdit();
                        c.value = value;
                    }
                }
            }
        }
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight());
        if (ImGui::Button("x##c_remove", ImVec2(ImGui::GetFrameHeight(), 0.f)))
            remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0)
    {
        BeginEdit();
        t.conditions.erase(t.conditions.begin() + remove);
    }
    ImGui::BeginDisabled(g.asset.parameters.empty());
    if (ImGui::Button(TranslateLabel("controller.add_condition", "+ Condition").c_str(), ImVec2(-FLT_MIN, 0.f)))
    {
        BeginEdit();
        anim::AnimationConditionDesc condition;
        condition.parameterId = g.asset.parameters.front().id;
        condition.op = OpsFor(g.asset.parameters.front().type).front();
        t.conditions.push_back(condition);
    }
    ImGui::EndDisabled();
    if (g.asset.parameters.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("controller.add_parameter_first"));
}

// The skeleton of the figure the controller plays on: the running preview or
// game, else the selected animator; nullptr when none is known.
const ::engine::assets::SkeletonAsset* ShownSkeleton(EditorFrameContext& ctx)
{
    const auto skeletonOf = [&](EntityID id) -> const ::engine::assets::SkeletonAsset* {
        const auto* skin = id.IsValid() && ctx.world.IsAlive(id) ? std::as_const(ctx.world).Get<SkinComponent>(id) : nullptr;
        return skin ? ctx.registry.skeletons.Get(skin->skeleton) : nullptr;
    };
    if (const AnimationPlayerComponent* player = ControllerLivePlayer(ctx, G().path))
        if (const auto* skeleton = skeletonOf(player->controllerState.skinEntity))
            return skeleton;
    const EntityID candidate = ControllerPreviewCandidate(ctx, G().path);
    if (const auto* skeleton = skeletonOf(candidate))
        return skeleton;
    // The animator sits on the model root: its first skinned child.
    const ::engine::assets::SkeletonAsset* found = nullptr;
    if (candidate.IsValid())
        ctx.world.View<SkinComponent>([&](EntityID id, const SkinComponent& skin) {
            if (found)
                return;
            for (EntityID up = id; up.IsValid();)
            {
                if (up == candidate)
                {
                    found = ctx.registry.skeletons.Get(skin.skeleton);
                    return;
                }
                const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(up);
                up = parent ? parent->parent : NULL_ENTITY;
            }
        });
    return found;
}

// Bone mask as a tree: a ticked bone takes everything below it along (shown
// ticked and greyed); nothing ticked = the whole skeleton.
void DrawBoneMask(EditorFrameContext& ctx, anim::AnimationLayerDesc& layer)
{
    ImGui::Spacing();
    value_ui::TextDisabled("%s", Translate("controller.bone_mask"));
    const ::engine::assets::SkeletonAsset* skeleton = ShownSkeleton(ctx);
    const auto inMask = [&](const std::string& name) {
        return std::find(layer.maskBones.begin(), layer.maskBones.end(), name) != layer.maskBones.end();
    };
    if (layer.maskBones.empty())
        ImGui::TextWrapped("%s", Translate("controller.mask_whole"));
    else if (ImGui::SmallButton(Translate("controller.mask_clear")))
    {
        BeginEdit();
        layer.maskBones.clear();
    }
    if (!skeleton)
    {
        for (const std::string& bone : layer.maskBones)
            ImGui::BulletText("%s", bone.c_str());
        value_ui::TextDisabled("%s", Translate("controller.mask_no_skeleton"));
        return;
    }
    const auto& bones = skeleton->bones;
    const size_t count = bones.size();
    // Children per bone, roots first, in file order.
    std::vector<std::vector<int32_t>> children(count);
    std::vector<int32_t> roots;
    for (size_t b = 0; b < count; ++b)
    {
        const int32_t parent = bones[b].parentIndex;
        if (parent >= 0 && static_cast<size_t>(parent) < count && static_cast<size_t>(parent) != b)
            children[static_cast<size_t>(parent)].push_back(static_cast<int32_t>(b));
        else
            roots.push_back(static_cast<int32_t>(b));
    }
    std::string toggle;
    const float height = std::min(320.f, ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(count) + 8.f);
    if (ImGui::BeginChild("##bone_mask", ImVec2(0.f, height), ImGuiChildFlags_Borders))
    {
        const auto draw = [&](auto& self, int32_t bone, bool inherited, int depth) -> void {
            if (depth > 256)
                return;
            const auto& name = bones[static_cast<size_t>(bone)].name;
            const bool own = inMask(name);
            ImGui::PushID(bone);
            const auto& kids = children[static_cast<size_t>(bone)];
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth |
                                       ImGuiTreeNodeFlags_AllowOverlap;
            if (kids.empty())
                flags |= ImGuiTreeNodeFlags_Leaf;
            const bool open = ImGui::TreeNodeEx("##bone", flags);
            ImGui::SameLine();
            bool ticked = own || inherited;
            ImGui::BeginDisabled(inherited);
            if (ImGui::Checkbox(name.c_str(), &ticked))
                toggle = name;
            ImGui::EndDisabled();
            if (open)
            {
                for (const int32_t child : kids)
                    self(self, child, inherited || own, depth + 1);
                ImGui::TreePop();
            }
            ImGui::PopID();
        };
        for (const int32_t root : roots)
            draw(draw, root, false, 0);
    }
    ImGui::EndChild();
    if (!toggle.empty())
    {
        BeginEdit();
        if (inMask(toggle))
            layer.maskBones.erase(std::remove(layer.maskBones.begin(), layer.maskBones.end(), toggle), layer.maskBones.end());
        else
        {
            // Bones below the new one are covered by it now: drop them.
            const auto below = [&](const std::string& name) {
                for (size_t b = 0; b < count; ++b)
                    if (bones[b].name == name)
                    {
                        int32_t guard = 0;
                        for (int32_t up = bones[b].parentIndex; up >= 0 && static_cast<size_t>(up) < count && guard++ < 1024;
                             up = bones[static_cast<size_t>(up)].parentIndex)
                            if (bones[static_cast<size_t>(up)].name == toggle)
                                return true;
                    }
                return false;
            };
            layer.maskBones.erase(std::remove_if(layer.maskBones.begin(), layer.maskBones.end(), below), layer.maskBones.end());
            layer.maskBones.push_back(toggle);
        }
    }
}

void DrawLayerCard(EditorFrameContext& ctx, anim::AnimationLayerDesc& layer)
{
    value_ui::RowLabel(Translate("common.name"));
    char name[64];
    std::snprintf(name, sizeof(name), "%s", layer.name.c_str());
    ImGui::InputText("##layer_name", name, sizeof(name));
    if (ImGui::IsItemDeactivatedAfterEdit() && name[0] != '\0' && layer.name != name)
    {
        BeginEdit();
        layer.name = name;
    }
    float weight = layer.weight;
    if (value_ui::SliderFloat(TranslateLabel("controller.layer_weight", "Weight##layer_weight").c_str(), &weight, 0.f, 1.f, "%.2f",
                              ImGuiSliderFlags_AlwaysClamp) && weight != layer.weight)
    {
        BeginEdit();
        layer.weight = weight;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.layer_weight_tip"));
    // Replace: the layer's pose takes the place of the one below. Add: only what
    // its clips change against their first frame is laid on top.
    value_ui::RowLabel(Translate("controller.layer_blend"));
    const auto blendLabel = [](anim::AnimationLayerBlend blend) {
        return Translate(blend == anim::AnimationLayerBlend::Additive ? "controller.layer_blend_additive"
                                                                      : "controller.layer_blend_replace");
    };
    if (ImGui::BeginCombo("##layer_blend", blendLabel(layer.blend)))
    {
        for (const anim::AnimationLayerBlend blend : {anim::AnimationLayerBlend::Replace, anim::AnimationLayerBlend::Additive})
            if (ImGui::Selectable(blendLabel(blend), blend == layer.blend) && blend != layer.blend)
            {
                BeginEdit();
                layer.blend = blend;
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.layer_blend_tip"));
    DrawBoneMask(ctx, layer);
}

} // namespace

namespace {

// Opens the animation window, which then plays the controller on the selected
// animator. Disabled without such an object; marked while the preview runs.
void DrawPreviewButton(EditorFrameContext& ctx)
{
    const GraphState& g = G();
    if (ctx.playActive)
    {
        if (ControllerLivePlayer(ctx, g.path))
            ImGui::TextColored(theme::kAccentHover, "%s", Translate("controller.live_play"));
        return;
    }
    // One button: starts the preview (opens the animation window), then pauses
    // and resumes it. Restart sits beside it while the preview runs.
    const bool running = ControllerPreviewRunning(g.path) && ctx.state.animationWindowOpen;
    const bool available = ControllerPreviewCandidate(ctx, g.path).IsValid();
    const bool paused = running && ControllerPreviewPaused();
    ImGui::BeginDisabled(!available && !running);
    if (running && !paused)
        ImGui::PushStyleColor(ImGuiCol_Button, theme::kSelected);
    const char* icon = running && !paused ? ICON_LC_PAUSE " " : ICON_LC_PLAY " ";
    if (ImGui::Button((std::string(icon) + Translate("controller.preview") + "##ctrl_preview").c_str()))
    {
        if (running)
            SetControllerPreviewPaused(!paused);
        else
            StartControllerPreview(ctx);
    }
    if (running && !paused)
        ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate(running ? (paused ? "controller.preview_resume" : "controller.preview_pause")
                                                  : available ? "controller.preview_tip" : "controller.preview_select_tip"));
    if (!running)
        return;
    // Stop sits right beside play/pause (it ends the preview), restart after it.
    ImGui::SameLine();
    if (ImGui::Button(ICON_LC_SQUARE "##ctrl_preview_stop"))
        StopControllerPreview(ctx);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.preview_stop_tip"));
    ImGui::SameLine();
    if (ImGui::Button(ICON_LC_REFRESH_CW "##ctrl_preview_restart"))
        RestartControllerPreview(ctx);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("controller.preview_restart_tip"));
}

} // namespace

const ::engine::assets::SkeletonAsset* ControllerGraphSkeleton(EditorFrameContext& ctx)
{
    return G().path.empty() ? nullptr : ShownSkeleton(ctx);
}

bool DrawControllerGraphCard(EditorFrameContext& ctx)
{
    GraphState& g = G();
    if (!ctx.state.controllerWindowOpen || g.path.empty() || g.selection.empty())
        return false;
    auto* layer = FindLayer(g.selection);
    auto* state = layer ? nullptr : FindState(g.selection);
    auto* transition = layer || state ? nullptr : FindTransition(g.selection);
    if (!layer && !state && !transition)
        return false;
    value_ui::GridScope grid;   // same grid as the inspector
    card::Card c;
    const char* title = layer   ? Translate("controller.layer")
                        : !state ? "Transition"
                        : IsBlendSpace2D(*state) ? Translate("controller.blend_space_2d")
                        : IsBlendSpace(*state) ? Translate("controller.blend_space") : "State";
    if (card::Begin(c, "##controller_card", title, layer ? ICON_LC_LAYERS : ICON_LC_LIST_TREE, IM_COL32(110, 190, 235, 255)))
    {
        ImGui::PushID(g.selection.c_str());
        if (layer)
            DrawLayerCard(ctx, *layer);
        else if (state)
            DrawStateCard(ctx, *state);
        else
            DrawTransitionCard(ctx, *transition);
        ImGui::PopID();
    }
    card::End(c);
    return true;
}

void DrawControllerGraphWindow(EditorFrameContext& ctx)
{
    GraphState& g = G();
    const std::string title = TranslateLabel("controller.title", "Controller##editor");
    if (!ctx.state.controllerWindowOpen)
    {
        if (g.dirty && !GetEditorPreferences().autoSaveEditors)
        {
            ctx.state.controllerWindowOpen = true; // closing waits for the answer
            g.askUnsaved = true;
        }
        else
        {
            if (g.dirty)
                SaveGraph(ctx);
            return;
        }
    }
    CommitEdit(ctx);

    // First use: a tab beside the viewport, where the graph has room.
    if (const auto* viewport = ImGui::FindWindowSettingsByID(ImHashStr("Viewport##editor"));
        viewport && viewport->DockId && ImGui::DockBuilderGetNode(viewport->DockId))
        ImGui::SetNextWindowDockID(viewport->DockId, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(900.f, 560.f), ImGuiCond_FirstUseEver);
    auto& placement = ctx.state.controllerWindowPlacement;
    const auto flags = detail::PrepareEditorWindowPlacement(placement);
    if (ImGui::Begin(title.c_str(), &ctx.state.controllerWindowOpen, flags))
    {
        detail::DrawEditorWindowSizeButton(placement);
        if (g.path.empty())
        {
            ImGui::TextWrapped("%s", Translate("controller.empty_hint"));
        }
        else
        {
            // Save line as in the material and animation editors.
            if (card::SaveButton(TranslateLabel("common.save", "Save##controller")))
                SaveGraph(ctx);
            ImGui::SameLine();
            if (g.dirty)
                ImGui::TextColored(ImVec4(0.96f, 0.82f, 0.30f, 1.f), "%s", Translate("common.unsaved_changes"));
            else
                value_ui::TextDisabled("%s", Translate(GetEditorPreferences().autoSaveEditors ? "material.autosaved" : "material.saved"));
            ImGui::SameLine();
            // A selected state of the base layer plays alone in the preview.
            {
                const anim::AnimationStateDesc* selectedState = g.layer.empty() ? FindState(g.selection) : nullptr;
                const std::string solo = selectedState && ControllerPreviewRunning(g.path) ? selectedState->name : std::string{};
                if (solo != ControllerPreviewSolo())
                    SoloControllerPreviewState(solo);
            }
            DrawPreviewButton(ctx);
            if (!ControllerPreviewSolo().empty())
            {
                ImGui::SameLine();
                ImGui::TextColored(theme::kAccentHover, "%s %s", Translate("controller.solo"), ControllerPreviewSolo().c_str());
                ImGui::SetItemTooltip("%s", Translate("controller.solo_tip"));
            }
            ImGui::SameLine();
            value_ui::TextDisabled("   %s", g.path.c_str());
            for (const std::string& problem : CompiledAll(ctx).problems)
                if (problem.find("no way out") == std::string::npos && problem.find("is missing") == std::string::npos)
                    ImGui::TextColored(theme::kWarning, "%s", problem.c_str());
            ImGui::Separator();

            const float panelWidth = std::min(240.f, ImGui::GetContentRegionAvail().x * 0.35f);
            if (ImGui::BeginChild("##ctrl_params", ImVec2(panelWidth, 0.f), ImGuiChildFlags_Borders))
                DrawParameterPanel(ctx);
            ImGui::EndChild();
            ImGui::SameLine();
            if (ImGui::BeginChild("##ctrl_graph", ImVec2(0.f, 0.f), ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                DrawCanvas(ctx);
            ImGui::EndChild();
            // Delete removes the selected state, transition or parameter while this
            // window has the focus (scene objects only from hierarchy or viewport).
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
                ImGui::IsKeyPressed(ImGuiKey_Delete, false))
                ControllerGraphDeleteSelection(ctx);
        }

        if (g.askUnsaved)
        {
            g.askUnsaved = false;
            ImGui::OpenPopup("##ctrl_unsaved");
        }
        if (ImGui::BeginPopupModal("##ctrl_unsaved", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        {
            ImGui::TextUnformatted(Translate("controller.unsaved"));
            const auto close = [&] {
                ImGui::CloseCurrentPopup();
                ctx.state.controllerWindowOpen = false;
            };
            if (ImGui::Button(TranslateLabel("common.save", "Save##ctrl_unsaved_save").c_str()) && SaveGraph(ctx))
                close();
            ImGui::SameLine();
            if (ImGui::Button(TranslateLabel("animation.discard", "Discard").c_str()))
            {
                const std::string path = g.path;
                g.dirty = false;
                g.path.clear();
                OpenControllerGraph(ctx, path); // back to the file on disk
                close();
            }
            ImGui::SameLine();
            if (ImGui::Button(TranslateLabel("common.cancel", "Cancel").c_str()))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    ImGui::End();
}

} // namespace engine::renderer::addons::editor

#else

namespace engine::renderer::addons::editor {
void DrawControllerGraphWindow(EditorFrameContext&) {}
bool OpenControllerGraph(EditorFrameContext&, const std::string&) { return false; }
bool DrawControllerGraphCard(EditorFrameContext&) { return false; }
bool SaveOpenControllerIfChanged(EditorFrameContext&) { return false; }
const std::string& ControllerGraphPath() { static const std::string empty; return empty; }
const engine::assets::SkeletonAsset* ControllerGraphSkeleton(EditorFrameContext&) { return nullptr; }
std::string ControllerGraphAddLayer(EditorFrameContext&) { return {}; }
void ControllerGraphShowLayer(const std::string&) {}
const std::string& ControllerGraphShownLayer() { static const std::string empty; return empty; }
const engine::addons::animation::AnimationControllerAsset* ControllerGraphAsset() { return nullptr; }
bool ControllerGraphDirty() { return false; }
uint64_t ControllerGraphVersion() { return 0; }
std::string ControllerGraphAddState(EditorFrameContext&, const std::string&, float, float) { return {}; }
std::string ControllerGraphAddTransition(EditorFrameContext&, const std::string&, const std::string&) { return {}; }
std::string ControllerGraphAddParameter(EditorFrameContext&, engine::addons::animation::AnimationParameterType) { return {}; }
bool ControllerGraphSetEntry(EditorFrameContext&, const std::string&) { return false; }
bool ControllerGraphEdit(EditorFrameContext&, const std::function<void(engine::addons::animation::AnimationControllerAsset&)>&) { return false; }
void ControllerGraphSelect(const std::string&) {}
const std::string& ControllerGraphSelection() { static const std::string empty; return empty; }
bool ControllerGraphDeleteSelection(EditorFrameContext&) { return false; }
bool ControllerGraphScreenPosition(const std::string&, float&, float&) { return false; }
} // namespace engine::renderer::addons::editor

#endif
