// =============================================================================
// KROM Engine - app/KromEditorAppMcpAnimation.cpp
//
// Editor MCP tools for animation controllers (doc/MCP.md): controller_get reads
// the controller open in the graph window (working copy, problems, selection,
// shown layer, the figure's bones), controller_preview starts/stops the
// controller preview, sets its parameters and reports what plays (per layer),
// controller_edit changes the window's working copy like the user does (one
// undo step each; needs "Allow Scene Changes"; saves only on action 'save').
// model_clips lists the clips of a model file and changes their settings
// ("<model>.clips": name, loop, frame range, root motion), like the animation window.
// retarget_get / retarget_edit read and change retarget maps (*.retarget), like the
// "Retargeting" section of the animator in the inspector.
// =============================================================================
#include "app/KromEditorApp.hpp"
#include <utility>

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/animation/AnimationComponents.hpp"
#include "addons/animation/AnimationController.hpp"
#include "addons/animation/AnimationRetarget.hpp"
#include "addons/animation/AnimationSystem.hpp"
#include "addons/editor/EditorAnimationControllers.hpp"
#include "addons/editor/EditorAnimationWindow.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorControllerGraph.hpp"
#include "addons/editor/EditorModelClips.hpp"
#include "assets/AnimationClip.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "assets/SkeletonAsset.hpp"
#include "core/PathUtf8.hpp"
#include "addons/mcp/McpServer.hpp"
#include "ecs/Components.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace engine::app {

namespace {

namespace anim = engine::addons::animation;
namespace ed = engine::renderer::addons::editor;
using engine::mcp::JsonQuote;
using engine::mcp::McpCall;
using engine::mcp::McpToolResult;

std::string Num(double value)
{
    if (!std::isfinite(value)) return "null";
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.6g", value);
    return buf;
}

const char* ParameterTypeName(anim::AnimationParameterType type)
{
    switch (type)
    {
        case anim::AnimationParameterType::Float:   return "float";
        case anim::AnimationParameterType::Int:     return "int";
        case anim::AnimationParameterType::Bool:    return "bool";
        case anim::AnimationParameterType::Trigger: return "trigger";
    }
    return "float";
}

std::string StateName(const anim::CompiledAnimationController& c, int32_t state)
{
    return state >= 0 && static_cast<size_t>(state) < c.states.size() ? c.states[static_cast<size_t>(state)].name : std::string{};
}

// What a controller instance plays right now: state, times, cross-fade,
// parameters and the clip shares of a blend space.
std::string LiveJson(const anim::CompiledAnimationController& c, const anim::AnimationControllerInstance& in)
{
    std::string json = "{\"state\":" + JsonQuote(StateName(c, in.current));
    if (in.current >= 0 && static_cast<size_t>(in.current) < c.states.size())
    {
        const auto& state = c.states[static_cast<size_t>(in.current)];
        const bool blend = anim::IsBlendSpaceKind(state.kind);
        const bool planar = state.kind == anim::AnimationStateKind::BlendSpace2D;
        json += ",\"kind\":" + JsonQuote(planar ? "blend2d" : blend ? "blend1d" : "clip");
        json += ",\"timeSeconds\":" + Num(in.currentTime);
        json += ",\"normalizedTime\":" + Num(anim::NormalizedStateTime(c, in.current, in.currentTime));
        if (state.syncGroup >= 0)
            json += ",\"syncGroup\":" + JsonQuote(c.syncGroups[static_cast<size_t>(state.syncGroup)]);
        if (blend)
        {
            const auto weights = anim::BlendSpaceWeightsOf(c, in.current, in);
            json += ",\"cycleSeconds\":" + Num(anim::BlendSpaceCycleDuration(c, weights));
            if (planar)
            {
                // The point on the plane (an axis without parameter stays at 0) and the triangle count.
                const auto value = [&](int32_t parameter) {
                    return parameter >= 0 && static_cast<size_t>(parameter) < in.parameters.size()
                               ? in.parameters[static_cast<size_t>(parameter)]
                               : 0.f;
                };
                json += ",\"at\":[" + Num(value(state.blendParameter)) + "," + Num(value(state.blendParameterY)) + "]";
                json += ",\"triangles\":" + std::to_string(state.triangleCount);
            }
            std::string clips;
            for (uint32_t i = 0; i < state.sampleCount; ++i)
            {
                const int32_t index = static_cast<int32_t>(state.firstSample + i);
                const auto& sample = c.blendSamples[static_cast<size_t>(index)];
                const float weight = weights.WeightOf(index);
                if (!clips.empty()) clips += ',';
                clips += "{\"clip\":" + JsonQuote(sample.clipAssetPath) + ",\"at\":" +
                         (planar ? "[" + Num(sample.position) + "," + Num(sample.positionY) + "]" : Num(sample.position)) +
                         ",\"share\":" + Num(weight) + ",\"durationSeconds\":" + Num(sample.duration) +
                         ",\"clipTime\":" + Num(anim::BlendSampleTime(c, in.current, index, in.currentTime)) +
                         ",\"found\":" + (sample.found ? "true" : "false") + "}";
            }
            json += ",\"clips\":[" + clips + "]";
        }
        else
        {
            json += ",\"clip\":" + JsonQuote(state.clipAssetPath) + ",\"clipTime\":" +
                    Num(anim::StateSampleTime(c, in.current, in.currentTime));
        }
    }
    if (in.Blending())
        json += ",\"fadingOut\":" + JsonQuote(in.previousFrozen ? std::string("(frozen pose)") : StateName(c, in.previous)) +
                ",\"fadeProgress\":" + Num(in.blendDuration > 0.f ? in.blendElapsed / in.blendDuration : 1.f);
    // The state fading out: its time, and whether a sync group keeps both on one phase.
    if (in.Blending() && in.previous >= 0)
        json += ",\"fadingOutNormalizedTime\":" + Num(anim::NormalizedStateTime(c, in.previous, in.previousTime)) +
                ",\"synced\":" + (in.synced ? "true" : "false");
    std::string params;
    for (size_t i = 0; i < c.parameters.size(); ++i)
    {
        if (!params.empty()) params += ',';
        const float value = i < in.parameters.size() ? in.parameters[i] : c.parameters[i].defaultValue;
        params += JsonQuote(c.parameters[i].name) + ":" + Num(value);
    }
    json += ",\"parameters\":{" + params + "}}";
    return json;
}

// Layer of the open controller by id or name; "" or "base" = the base layer.
// False when there is no such layer.
bool ResolveLayer(const std::string& key, std::string& id)
{
    id.clear();
    if (key.empty() || key == "base")
        return true;
    const auto* asset = ed::ControllerGraphAsset();
    if (!asset)
        return false;
    for (const auto& layer : asset->layers)
        if (layer.id == key || layer.name == key)
        {
            id = layer.id;
            return true;
        }
    return false;
}

// A state of the shown graph by id or name.
std::string ResolveState(const std::string& key)
{
    const auto* asset = ed::ControllerGraphAsset();
    if (!asset || key.empty())
        return {};
    if (key == anim::kAnyStateId)
        return key;
    const std::vector<anim::AnimationStateDesc>* states = &asset->states;
    for (const auto& layer : asset->layers)
        if (layer.id == ed::ControllerGraphShownLayer())
            states = &layer.graph.states;
    for (const auto& state : *states)
        if (state.id == key)
            return state.id;
    for (const auto& state : *states)
        if (state.name == key)
            return state.id;
    return {};
}

} // namespace

void KromEditorApp::RegisterMcpAnimationTools(engine::mcp::McpServer& server)
{
    // ---------------------------------------------------------- controller_get
    server.AddTool({"controller_get",
        "The animation controller (*.animctrl) open in the Controller window: the editor's working "
        "copy as the file would be written (states, blend space clips with their axis positions, "
        "transitions, parameters), whether it has unsaved changes, the selected state/transition/"
        "parameter/layer, the layer whose graph the window shows (shownLayer, \"\" = base), the "
        "bones of the figure it plays on (skeletonBones, for layer masks) and the problems the "
        "editor shows. With path, a controller file as saved "
        "(not the window's working copy) when it is not the open one.",
        R"j({"type":"object","properties":{)j"
        R"j("path":{"type":"string","description":"Controller path relative to Assets; default the open one"}}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            const std::string open = ed::ControllerGraphPath();
            const std::string path = call.ArgString("path", open);
            if (path.empty())
            {
                call.Fail("no controller is open in the Controller window; pass path");
                return true;
            }
            const bool isOpen = path == open && ed::ControllerGraphAsset() != nullptr;
            std::string json = "{\"path\":" + JsonQuote(path) + ",\"openInWindow\":" + (isOpen ? "true" : "false");
            const anim::AnimationControllerAsset* asset = nullptr;
            const auto& saved = ed::GetEditorAnimationController(ctx, path);
            anim::CompiledAnimationController compiled;
            if (isOpen)
            {
                asset = ed::ControllerGraphAsset();
                compiled = anim::CompileAnimationController(*asset, ed::MakeEditorClipResolver(ctx));
                json += ",\"unsavedChanges\":" + std::string(ed::ControllerGraphDirty() ? "true" : "false") +
                        ",\"selection\":" + JsonQuote(ed::ControllerGraphSelection()) +
                        ",\"shownLayer\":" + JsonQuote(ed::ControllerGraphShownLayer());
                // Bone names for layer masks: the figure the controller plays on.
                if (const auto* skeleton = ed::ControllerGraphSkeleton(ctx))
                {
                    std::string bones;
                    for (const auto& bone : skeleton->bones)
                    {
                        if (!bones.empty()) bones += ',';
                        bones += "{\"name\":" + JsonQuote(bone.name) + ",\"parent\":" +
                                 (bone.parentIndex >= 0 && static_cast<size_t>(bone.parentIndex) < skeleton->bones.size()
                                      ? JsonQuote(skeleton->bones[static_cast<size_t>(bone.parentIndex)].name)
                                      : std::string("null")) + "}";
                    }
                    json += ",\"skeletonBones\":[" + bones + "]";
                }
            }
            else
            {
                if (!saved.fileFound || !saved.error.empty())
                {
                    call.Fail("controller '" + path + "' could not be read" + (saved.error.empty() ? "" : ": " + saved.error));
                    return true;
                }
                asset = &saved.asset;
                compiled = saved.compiled;
            }
            std::string problems;
            for (const auto& problem : compiled.problems)
                problems += (problems.empty() ? "" : ",") + JsonQuote(problem);
            json += ",\"problems\":[" + problems + "]";
            json += ",\"controller\":" + anim::SerializeAnimationController(*asset) + "}";
            call.Finish({false, std::move(json), {}});
            return true;
        }});

    // ------------------------------------------------------ controller_preview
    server.AddTool({"controller_preview",
        "Controller preview of the animation window and live controller values. action 'start' "
        "opens the selected animated object's controller in the Controller window (like its Open "
        "button) and previews it on that object (outside Play), 'stop' ends it, 'restart' resets parameters and the start "
        "state, 'pause' holds the preview's time (values set while paused still show, so two poses "
        "can be compared at the same instant), 'resume' lets it run again, 'status' (default) only reports. set changes parameters of the playing controller "
        "(preview copy, or in Play the object), e.g. {\"speed\":0.5}; the file and the defaults stay "
        "untouched. layerWeights sets the weight of layers of the playing figure the same way, e.g. "
        "{\"Recoil\":0.5} (what a script does with SetAnimationLayerWeight). With entity (id or name) "
        "the values of that object in Play. Reports the "
        "playing state, its time, a running cross-fade, all parameter values, the clip shares of a "
        "blend space, per layer what it plays (layers; blend replace/additive, weight = the figure's "
        "current one, fileWeight = the controller's; showsOwnPose false while its empty state "
        "lets the layers below through) and the last fired event. Use screenshot view 'animation' "
        "with frames to see it.",
        R"j({"type":"object","properties":{)j"
        R"j("action":{"type":"string","enum":["status","start","stop","restart","pause","resume"],"description":"Default status"},)j"
        R"j("set":{"type":"object","description":"Parameter name -> value (bool/trigger: 1 or 0)"},)j"
        R"j("layerWeights":{"type":"object","description":"Layer name -> weight 0..1 of the playing figure"},)j"
        R"j("entity":{"type":"integer","description":"Stable editor id of an animated object (Play)"},)j"
        R"j("name":{"type":"string","description":"Name of an animated object, used when entity is missing"}}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            std::string path = ed::ControllerGraphPath();
            const std::string action = call.ArgString("action", "status");
            if (action != "status" && action != "start" && action != "stop" && action != "restart" && action != "pause" &&
                action != "resume")
            {
                call.Fail("unknown action '" + action + "' (status, start, stop, restart, pause, resume)");
                return true;
            }
            // Starting takes a frame: the window binds the copy while it draws.
            if (!call.state)
            {
                // Start shows the selected animator's controller in the window, like
                // its Open button (not over unsaved changes: switching saves them).
                if (action == "start" && !m_playActive && ctx.state.selectedEntity.IsValid())
                    if (const auto* selected = std::as_const(ctx.world).Get<AnimationPlayerComponent>(ctx.state.selectedEntity);
                        selected && !selected->controllerAssetPath.empty() && selected->controllerAssetPath != path)
                    {
                        if (ed::ControllerGraphDirty())
                        {
                            call.Fail("the Controller window has unsaved changes in '" + path + "'; save them first");
                            return true;
                        }
                        if (!ed::OpenControllerGraph(ctx, selected->controllerAssetPath))
                        {
                            call.Fail("controller '" + selected->controllerAssetPath + "' could not be opened");
                            return true;
                        }
                        path = ed::ControllerGraphPath();
                    }
                if (action == "start" || action == "restart")
                {
                    if (path.empty())
                    {
                        call.Fail("no controller is open in the Controller window");
                        return true;
                    }
                    if (!m_playActive && !ed::ControllerPreviewCandidate(ctx, path).IsValid())
                    {
                        call.Fail("select an object whose animator uses '" + path + "' to preview it");
                        return true;
                    }
                    if (action == "start")
                        ed::StartControllerPreview(ctx);
                    else
                        ed::RestartControllerPreview(ctx);
                }
                else if (action == "stop")
                    ed::StopControllerPreview(ctx);
                else if (action == "pause" || action == "resume")
                {
                    if (!ed::ControllerPreviewRunning(path))
                    {
                        call.Fail("the controller preview is not running (action 'start')");
                        return true;
                    }
                    ed::SetControllerPreviewPaused(action == "pause");
                }
                call.state = std::make_shared<int>(0);
                if (action != "status")
                    return false;
            }
            else if (call.FramesWaited() < 3u && action == "start" && !ed::ControllerPreviewRunning(path))
                return false;

            // The animator to read: an object of the scene in Play, else the live one.
            AnimationPlayerComponent* player = nullptr;
            EntityID target = NULL_ENTITY;
            const auto& args = call.Args();
            if (const double id = call.ArgNumber("entity", -1.0); id >= 0.0)
                target = ed::ResolveEditorEntity(ctx, static_cast<ed::EditorEntityId>(id));
            else if (const std::string name = call.ArgString("name"); !name.empty())
                ctx.world.ForEachAlive([&](EntityID e) {
                    if (target.IsValid() || ed::IsEditorRuntimeEntity(ctx, e)) return;
                    const auto* n = std::as_const(ctx.world).Get<NameComponent>(e);
                    if (n && n->name == name) target = e;
                });
            if ((args.Get("entity") || !call.ArgString("name").empty()) && !target.IsValid())
            {
                call.Fail("no such object");
                return true;
            }
            if (target.IsValid())
            {
                player = ctx.world.Get<AnimationPlayerComponent>(target);
                if (!player)
                {
                    call.Fail("the object has no animator");
                    return true;
                }
            }
            else if (!path.empty())
                player = ed::ControllerLivePlayer(ctx, path);

            const bool running = !path.empty() && ed::ControllerPreviewRunning(path);
            std::string json = "{\"controller\":" + JsonQuote(target.IsValid() && player ? player->controllerAssetPath : path) +
                               ",\"previewRunning\":" + (running ? "true" : "false") +
                               ",\"paused\":" + (ed::ControllerPreviewPaused() ? "true" : "false") +
                               ",\"playing\":" + (m_playActive ? "true" : "false");
            const auto* controller = player ? player->controllerState.controller.get() : nullptr;
            if (!controller)
            {
                if (action == "start")
                {
                    call.Fail("the preview did not start (is the animation window blocked by an open clip?)");
                    return true;
                }
                json += ",\"live\":null}";
                call.Finish({false, std::move(json), {}});
                return true;
            }
            std::string notTaken;
            if (const auto* set = args.Get("set"); set && set->IsObject())
                for (const auto& [name, value] : set->objectVal)
                {
                    const int32_t index = controller->FindParameter(name);
                    const float v = value.IsBool() ? (value.boolVal ? 1.f : 0.f) : value.IsNumber() ? static_cast<float>(value.numVal) : 0.f;
                    if (index < 0 || (!value.IsNumber() && !value.IsBool()) || !player->SetParameter(index, v))
                        notTaken += (notTaken.empty() ? "" : ",") + JsonQuote(name);
                }
            if (const auto* weights = args.Get("layerWeights"); weights && weights->IsObject())
                for (const auto& [name, value] : weights->objectVal)
                {
                    auto& layers = player->controllerState.layers;
                    size_t k = 0;
                    while (k < controller->layers.size() && controller->layers[k].name != name)
                        ++k;
                    if (k < controller->layers.size() && k < layers.size() && value.IsNumber())
                        layers[k].weight = std::clamp(static_cast<float>(value.numVal), 0.f, 1.f);
                    else
                        notTaken += (notTaken.empty() ? "" : ",") + JsonQuote(name);
                }
            json += ",\"live\":" + LiveJson(*controller, player->controllerState.instance);
            {
                const auto& rt = player->controllerState;
                std::string layers;
                for (size_t k = 0; k < controller->layers.size(); ++k)
                {
                    const auto& layer = controller->layers[k];
                    if (!layers.empty()) layers += ',';
                    layers += "{\"name\":" + JsonQuote(layer.name) +
                              ",\"blend\":" + (layer.blend == anim::AnimationLayerBlend::Additive ? "\"additive\"" : "\"replace\"") +
                              ",\"weight\":" + Num(k < rt.layers.size() ? rt.layers[k].weight : layer.weight) +
                              ",\"fileWeight\":" + Num(layer.weight);
                    std::string mask;
                    for (const auto& bone : layer.maskBones)
                        mask += (mask.empty() ? "" : ",") + JsonQuote(bone);
                    layers += ",\"mask\":[" + mask + "]";
                    if (k < rt.layers.size() && layer.machine)
                    {
                        const auto& in = rt.layers[k].instance;
                        const bool empty = in.current < 0 || layer.machine->states[static_cast<size_t>(in.current)].empty;
                        layers += ",\"showsOwnPose\":" + std::string(empty && !in.Blending() ? "false" : "true");
                        layers += ",\"live\":" + LiveJson(*layer.machine, in);
                    }
                    else
                        layers += ",\"live\":null";
                    layers += "}";
                }
                if (!layers.empty())
                    json += ",\"layers\":[" + layers + "]";
            }
            std::string eventName;
            float eventAge = 0.f;
            if (!target.IsValid() && ed::ControllerPreviewLastEvent(eventName, eventAge))
                json += ",\"lastEvent\":{\"name\":" + JsonQuote(eventName) + ",\"secondsAgo\":" + Num(eventAge) + "}";
            if (!notTaken.empty())
                json += ",\"notTaken\":[" + notTaken + "]";
            json += "}";
            call.Finish({false, std::move(json), {}});
            return true;
        }});
    // --------------------------------------------------------- controller_edit
    server.AddTool({"controller_edit",
        "Changes the controller open in the Controller window like the user does there: one undo "
        "step each, unsaved until action 'save' (or the editor's auto save). Needs 'Allow Scene "
        "Changes', not in Play. Actions: 'open' path (saves the open one first); 'show_layer' layer "
        "(id or name, \"\"/\"base\" = base layer) - the graph then shows it and state/transition "
        "actions work on it; 'add_layer' name? (above the others, whole skeleton, weight 1, an empty "
        "start state; shown afterwards); 'set_layer' layer, name?, weight? (0..1), blend? (\"replace\" "
        "or \"additive\": the layer then adds only what its clips change against their first frame), "
        "mask? (bone names: each with all bones below; [] = whole skeleton; see controller_get "
        "skeletonBones); "
        "'add_state' clip? (Assets path, none = empty state: lets the layers below through), "
        "blendSpace? (true or \"1d\": on one axis, \"2d\": on a plane), name?, x?, y?, syncGroup?; "
        "'set_state' state (id/name of a state of the shown graph), syncGroup? (looping states of "
        "one group cross-fade in step, \"\" = none), speed?; "
        "'set_blend_space' state (id/name of a blend space of the shown graph), axes? (1 or 2: "
        "switches between 1D and 2D), param? (1D) or paramX?/paramY? (2D; parameter names), "
        "samples? [{clip (Assets path), at (1D: number, 2D: [x, y])}] (replaces all its clips); "
        "'add_transition' from (state id/name or \"any\"), to, "
        "conditions? [{param (name), op (greater, less, equals, notEquals, isTrue, isFalse, "
        "triggered), value?}], blend? (s), exitTime? (normalized; sets 'has exit time'), priority?; "
        "'add_parameter' type (float, int, bool, trigger), name?, default?; 'set_entry' state; "
        "'select' id; 'delete' id (state, transition, parameter or layer); 'replace' controller "
        "(the whole working copy as .animctrl JSON text, e.g. from controller_get); 'save'. "
        "Returns the ids created, the shown layer, the selection and the problems.",
        R"j({"type":"object","properties":{)j"
        R"j("action":{"type":"string","enum":["open","show_layer","add_layer","set_layer","add_state","set_state","set_blend_space","add_transition","add_parameter","set_entry","select","delete","replace","save"]},)j"
        R"j("path":{"type":"string"},"layer":{"type":"string"},"name":{"type":"string"},)j"
        R"j("weight":{"type":"number"},"mask":{"type":"array","items":{"type":"string"}},)j"
        R"j("clip":{"type":"string"},"blendSpace":{"type":["boolean","string"],"description":"true/\"1d\" or \"2d\""},)j"
        R"j("axes":{"type":"integer"},"param":{"type":"string"},"paramX":{"type":"string"},"paramY":{"type":"string"},)j"
        R"j("samples":{"type":"array","items":{"type":"object"}},"x":{"type":"number"},"y":{"type":"number"},)j"
        R"j("from":{"type":"string"},"to":{"type":"string"},"conditions":{"type":"array","items":{"type":"object"}},)j"
        R"j("blend":{"type":["number","string"],"description":"add_transition: cross-fade seconds; set_layer: replace or additive"},)j"
        R"j("exitTime":{"type":"number"},"priority":{"type":"integer"},)j"
        R"j("syncGroup":{"type":"string"},"speed":{"type":"number"},)j"
        R"j("type":{"type":"string"},"default":{"type":"number"},"state":{"type":"string"},"id":{"type":"string"},)j"
        R"j("controller":{"type":"string"}},"required":["action"]})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            if (!ed::GetEditorPreferences().mcpAllowSceneEdits)
            {
                call.Fail("Changes are switched off. The user can allow them in Editor Settings > External Tools > "
                          "MCP Server > Allow Scene Changes.");
                return true;
            }
            if (m_playActive)
            {
                call.Fail("The editor is in play mode; ask the user to stop play.");
                return true;
            }
            const std::string action = call.ArgString("action");
            if (action == "open")
            {
                const std::string path = call.ArgString("path");
                if (path.empty() || !ed::OpenControllerGraph(ctx, path))
                {
                    call.Fail("controller '" + path + "' could not be opened");
                    return true;
                }
            }
            else if (!ed::ControllerGraphAsset())
            {
                call.Fail("no controller is open in the Controller window (action 'open')");
                return true;
            }
            std::string created;
            const auto fail = [&](const std::string& message) { call.Fail(message); return true; };
            if (action == "open")
            {
            }
            else if (action == "show_layer")
            {
                std::string id;
                if (!ResolveLayer(call.ArgString("layer"), id))
                    return fail("no layer '" + call.ArgString("layer") + "'");
                ed::ControllerGraphShowLayer(id);
                ed::ControllerGraphSelect(id);
            }
            else if (action == "add_layer")
            {
                created = ed::ControllerGraphAddLayer(ctx);
                if (const std::string name = call.ArgString("name"); !name.empty())
                    ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                        for (auto& layer : a.layers)
                            if (layer.id == created)
                                layer.name = name;
                    });
            }
            else if (action == "set_layer")
            {
                std::string id;
                if (!ResolveLayer(call.ArgString("layer"), id) || id.empty())
                    return fail("no layer '" + call.ArgString("layer") + "' (the base layer has no settings)");
                const auto& args = call.Args();
                std::vector<std::string> mask;
                const auto* maskArg = args.Get("mask");
                if (maskArg && maskArg->IsArray())
                    for (const auto& bone : maskArg->arrayVal)
                        if (bone.IsString() && !bone.AsString().empty())
                            mask.push_back(bone.AsString());
                std::string unknown;
                if (maskArg && maskArg->IsArray())
                    if (const auto* skeleton = ed::ControllerGraphSkeleton(ctx))
                        for (const auto& bone : mask)
                            if (std::none_of(skeleton->bones.begin(), skeleton->bones.end(), [&](const auto& b) { return b.name == bone; }))
                                unknown += (unknown.empty() ? "" : ", ") + bone;
                if (!unknown.empty())
                    return fail("the figure has no bones " + unknown + " (see controller_get skeletonBones)");
                const auto* blendArg = args.Get("blend");
                const std::string blend = blendArg && blendArg->IsString() ? blendArg->AsString() : std::string{};
                if (blendArg && blend != "replace" && blend != "additive")
                    return fail("blend of a layer is \"replace\" or \"additive\"");
                ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                    for (auto& layer : a.layers)
                        if (layer.id == id)
                        {
                            if (const std::string name = call.ArgString("name"); !name.empty())
                                layer.name = name;
                            if (args.Get("weight"))
                                layer.weight = std::clamp(static_cast<float>(call.ArgNumber("weight", 1.0)), 0.f, 1.f);
                            if (blendArg)
                                layer.blend = blend == "additive" ? anim::AnimationLayerBlend::Additive
                                                                  : anim::AnimationLayerBlend::Replace;
                            if (maskArg && maskArg->IsArray())
                                layer.maskBones = mask;
                        }
                });
            }
            else if (action == "add_state")
            {
                const float x = static_cast<float>(call.ArgNumber("x", 200.0));
                const float y = static_cast<float>(call.ArgNumber("y", 100.0));
                // blendSpace: true or "1d" (one axis), "2d" (a plane).
                const auto* kindArg = call.Args().Get("blendSpace");
                const std::string kindName = kindArg && kindArg->IsString() ? kindArg->AsString() : std::string{};
                if (!kindName.empty() && kindName != "1d" && kindName != "2d")
                    return fail("blendSpace is true, \"1d\" or \"2d\"");
                const bool blendSpace = !kindName.empty() || call.ArgBool("blendSpace", false);
                created = blendSpace ? ed::ControllerGraphAddBlendSpace(ctx, x, y, kindName == "2d")
                                     : ed::ControllerGraphAddState(ctx, call.ArgString("clip"), x, y);
                if (created.empty())
                    return fail("the state could not be added");
                if (blendSpace && !call.ArgString("clip").empty())
                    ed::ControllerGraphAddBlendSample(ctx, created, call.ArgString("clip"));
                if (const std::string name = call.ArgString("name"); !name.empty())
                    ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                        const auto rename = [&](std::vector<anim::AnimationStateDesc>& states) {
                            for (auto& state : states)
                                if (state.id == created)
                                    state.name = name;
                        };
                        rename(a.states);
                        for (auto& layer : a.layers)
                            rename(layer.graph.states);
                    });
                if (const std::string group = call.ArgString("syncGroup"); !group.empty())
                    ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                        const auto set = [&](std::vector<anim::AnimationStateDesc>& states) {
                            for (auto& state : states)
                                if (state.id == created)
                                    state.syncGroup = group;
                        };
                        set(a.states);
                        for (auto& layer : a.layers)
                            set(layer.graph.states);
                    });
            }
            else if (action == "set_state")
            {
                const std::string id = ResolveState(call.ArgString("state"));
                if (id.empty() || id == anim::kAnyStateId)
                    return fail("state must name a state of the shown graph");
                const auto& args = call.Args();
                const auto* groupArg = args.Get("syncGroup");
                if (groupArg && !groupArg->IsString())
                    return fail("syncGroup is a name (\"\" = none)");
                ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                    const auto set = [&](std::vector<anim::AnimationStateDesc>& states) {
                        for (auto& state : states)
                            if (state.id == id)
                            {
                                if (groupArg)
                                    state.syncGroup = groupArg->AsString();
                                if (args.Get("speed"))
                                    state.speed = std::clamp(static_cast<float>(call.ArgNumber("speed", 1.0)), -10.f, 10.f);
                            }
                    };
                    set(a.states);
                    for (auto& layer : a.layers)
                        set(layer.graph.states);
                });
            }
            else if (action == "set_blend_space")
            {
                const std::string id = ResolveState(call.ArgString("state"));
                const auto* asset = ed::ControllerGraphAsset();
                const anim::AnimationStateDesc* target = nullptr;
                const auto find = [&](const std::vector<anim::AnimationStateDesc>& states) {
                    for (const auto& state : states)
                        if (state.id == id)
                            target = &state;
                };
                find(asset->states);
                for (const auto& layer : asset->layers)
                    find(layer.graph.states);
                if (id.empty() || !target || !anim::IsBlendSpaceKind(target->kind))
                    return fail("state must name a blend space of the shown graph");
                const auto& args = call.Args();
                bool planar = target->kind == anim::AnimationStateKind::BlendSpace2D;
                if (args.Get("axes"))
                {
                    const int axes = static_cast<int>(call.ArgNumber("axes", 1.0));
                    if (axes != 1 && axes != 2)
                        return fail("axes is 1 or 2");
                    planar = axes == 2;
                }
                // Parameter names (or ids) to ids; only float and int parameters drive an axis.
                std::string problem;
                const auto parameterId = [&](const char* key, std::string& out) {
                    if (!args.Get(key))
                        return false;
                    const std::string name = call.ArgString(key);
                    out.clear();
                    for (const auto& p : asset->parameters)
                        if ((p.name == name || p.id == name) &&
                            (p.type == anim::AnimationParameterType::Float || p.type == anim::AnimationParameterType::Int))
                            out = p.id;
                    if (out.empty() && !name.empty())
                        problem = "no float or int parameter '" + name + "'";
                    return true;
                };
                std::string paramX, paramY;
                const bool setX = parameterId(planar ? "paramX" : "param", paramX);
                const bool setY = planar && parameterId("paramY", paramY);
                if (!problem.empty())
                    return fail(problem);
                std::vector<anim::AnimationBlendSampleDesc> samples;
                const auto* list = args.Get("samples");
                if (list && list->IsArray())
                    for (const auto& item : list->arrayVal)
                    {
                        if (!item.IsObject())
                            continue;
                        anim::AnimationBlendSampleDesc sample;
                        if (const auto* clip = item.Get("clip"); clip && clip->IsString())
                            sample.clipAssetPath = clip->AsString();
                        const auto* at = item.Get("at");
                        if (at && at->IsNumber())
                            sample.position = static_cast<float>(at->numVal);
                        else if (at && at->IsArray() && at->arrayVal.size() == 2u && at->arrayVal[0].IsNumber() && at->arrayVal[1].IsNumber())
                        {
                            sample.position = static_cast<float>(at->arrayVal[0].numVal);
                            sample.positionY = static_cast<float>(at->arrayVal[1].numVal);
                        }
                        else
                            return fail("every sample needs 'at': a number (1D) or [x, y] (2D)");
                        if (at->IsArray() != planar)
                            return fail(planar ? "a 2D blend space takes 'at' as [x, y]" : "a 1D blend space takes 'at' as a number");
                        samples.push_back(std::move(sample));
                    }
                ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                    const auto set = [&](std::vector<anim::AnimationStateDesc>& states) {
                        for (auto& state : states)
                            if (state.id == id)
                            {
                                state.kind = planar ? anim::AnimationStateKind::BlendSpace2D : anim::AnimationStateKind::BlendSpace1D;
                                if (setX)
                                    state.blendParameterId = paramX;
                                if (setY)
                                    state.blendParameterIdY = paramY;
                                if (list && list->IsArray())
                                    state.samples = samples;
                                if (!planar)
                                {
                                    state.blendParameterIdY.clear();
                                    for (auto& sample : state.samples)
                                        sample.positionY = 0.f;
                                }
                            }
                    };
                    set(a.states);
                    for (auto& layer : a.layers)
                        set(layer.graph.states);
                });
            }
            else if (action == "add_transition")
            {
                const std::string from = ResolveState(call.ArgString("from"));
                const std::string to = ResolveState(call.ArgString("to"));
                if (from.empty() || to.empty() || to == anim::kAnyStateId)
                    return fail("from/to must name states of the shown graph (from may be \"any\")");
                const auto* asset = ed::ControllerGraphAsset();
                std::vector<anim::AnimationConditionDesc> conditions;
                if (const auto* list = call.Args().Get("conditions"); list && list->IsArray())
                    for (const auto& item : list->arrayVal)
                    {
                        if (!item.IsObject())
                            continue;
                        const auto* param = item.Get("param");
                        const auto* op = item.Get("op");
                        const auto* value = item.Get("value");
                        anim::AnimationConditionDesc condition;
                        const std::string paramName = param && param->IsString() ? param->AsString() : std::string{};
                        for (const auto& p : asset->parameters)
                            if (p.name == paramName || p.id == paramName)
                                condition.parameterId = p.id;
                        if (condition.parameterId.empty())
                            return fail("no parameter '" + paramName + "'");
                        static const std::pair<const char*, anim::AnimationConditionOp> ops[] = {
                            {"greater", anim::AnimationConditionOp::Greater}, {"less", anim::AnimationConditionOp::Less},
                            {"equals", anim::AnimationConditionOp::Equals}, {"notEquals", anim::AnimationConditionOp::NotEquals},
                            {"isTrue", anim::AnimationConditionOp::IsTrue}, {"isFalse", anim::AnimationConditionOp::IsFalse},
                            {"triggered", anim::AnimationConditionOp::Triggered}};
                        const std::string opName = op && op->IsString() ? op->AsString() : std::string{};
                        bool known = false;
                        for (const auto& [n, o] : ops)
                            if (opName == n)
                            {
                                condition.op = o;
                                known = true;
                            }
                        if (!known)
                            return fail("unknown op '" + opName + "'");
                        condition.value = value && value->IsNumber() ? static_cast<float>(value->numVal) : 0.f;
                        conditions.push_back(condition);
                    }
                created = ed::ControllerGraphAddTransition(ctx, from, to);
                if (created.empty())
                    return fail("the transition could not be added");
                const auto& args = call.Args();
                ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                    const auto set = [&](std::vector<anim::AnimationTransitionDesc>& transitions) {
                        for (auto& t : transitions)
                            if (t.id == created)
                            {
                                t.conditions = conditions;
                                if (args.Get("blend"))
                                    t.blendDuration = std::max(0.f, static_cast<float>(call.ArgNumber("blend", 0.25)));
                                if (args.Get("exitTime"))
                                {
                                    t.hasExitTime = true;
                                    t.exitTime = std::max(0.f, static_cast<float>(call.ArgNumber("exitTime", 1.0)));
                                }
                                if (args.Get("priority"))
                                    t.priority = static_cast<int32_t>(call.ArgNumber("priority", 0.0));
                            }
                    };
                    set(a.transitions);
                    for (auto& layer : a.layers)
                        set(layer.graph.transitions);
                });
            }
            else if (action == "add_parameter")
            {
                const std::string typeName = call.ArgString("type", "float");
                const anim::AnimationParameterType type = typeName == "int"     ? anim::AnimationParameterType::Int
                                                        : typeName == "bool"    ? anim::AnimationParameterType::Bool
                                                        : typeName == "trigger" ? anim::AnimationParameterType::Trigger
                                                                                : anim::AnimationParameterType::Float;
                created = ed::ControllerGraphAddParameter(ctx, type);
                const std::string name = call.ArgString("name");
                const bool hasDefault = call.Args().Get("default") != nullptr;
                if (!created.empty() && (!name.empty() || hasDefault))
                    ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) {
                        for (auto& p : a.parameters)
                            if (p.id == created)
                            {
                                if (!name.empty() && std::none_of(a.parameters.begin(), a.parameters.end(),
                                                                  [&](const auto& o) { return o.name == name; }))
                                    p.name = name;
                                if (hasDefault && type != anim::AnimationParameterType::Trigger)
                                    p.defaultValue = static_cast<float>(call.ArgNumber("default", 0.0));
                            }
                    });
            }
            else if (action == "set_entry")
            {
                const std::string state = ResolveState(call.ArgString("state"));
                if (state.empty() || state == anim::kAnyStateId)
                    return fail("no state '" + call.ArgString("state") + "' in the shown graph");
                ed::ControllerGraphSetEntry(ctx, state);
            }
            else if (action == "select")
                ed::ControllerGraphSelect(call.ArgString("id"));
            else if (action == "delete")
            {
                const std::string id = call.ArgString("id");
                std::string layerId;
                const std::string state = ResolveState(id);
                ed::ControllerGraphSelect(!state.empty() ? state : ResolveLayer(id, layerId) && !layerId.empty() ? layerId : id);
                if (!ed::ControllerGraphDeleteSelection(ctx))
                    return fail("nothing with id '" + id + "' in the shown graph, the parameters or the layers");
            }
            else if (action == "replace")
            {
                anim::AnimationControllerAsset parsed;
                std::string error;
                if (!anim::ParseAnimationController(call.ArgString("controller"), parsed, &error))
                    return fail("controller JSON could not be read" + (error.empty() ? std::string{} : ": " + error));
                ed::ControllerGraphEdit(ctx, [&](anim::AnimationControllerAsset& a) { a = std::move(parsed); });
            }
            else if (action == "save")
            {
                if (ed::ControllerGraphDirty() && !ed::SaveOpenControllerIfChanged(ctx))
                    return fail("saving failed");
            }
            else
                return fail("unknown action '" + action + "'");

            const auto compiled = anim::CompileAnimationController(*ed::ControllerGraphAsset(), ed::MakeEditorClipResolver(ctx));
            std::string problems;
            for (const auto& problem : compiled.problems)
                problems += (problems.empty() ? "" : ",") + JsonQuote(problem);
            std::string json = "{\"path\":" + JsonQuote(ed::ControllerGraphPath());
            if (!created.empty())
                json += ",\"created\":" + JsonQuote(created);
            json += ",\"shownLayer\":" + JsonQuote(ed::ControllerGraphShownLayer()) +
                    ",\"selection\":" + JsonQuote(ed::ControllerGraphSelection()) +
                    ",\"unsavedChanges\":" + (ed::ControllerGraphDirty() ? "true" : "false") +
                    ",\"problems\":[" + problems + "]}";
            call.Finish({false, std::move(json), {}});
            return true;
        }});

    // ------------------------------------------------------------- model_clips
    server.AddTool({"model_clips",
        "Clips of a model file (*.glb/*.gltf) and their settings in \"<model>.clips\", as the asset "
        "browser and animation window show them: id, name, source animation, loop, frame range, root "
        "motion, events, length in seconds and the path to use in controllers and animators "
        "(\"<model>#clip/<id>\"). action 'get' (default) only reads; 'set' changes one clip (clip = id "
        "or name; name?, loop?, startFrame?/endFrame? (both, at the file's fps; endFrame < 0 = whole "
        "animation), rootMotion? (bool)) and writes the .clips file at once (not an undo step); "
        "'replace' writes the whole settings (settings = .clips JSON text, as 'get' returns it). "
        "Writing needs 'Allow Scene Changes', not in Play.",
        R"j({"type":"object","required":["model"],"properties":{)j"
        R"j("model":{"type":"string","description":"Model path relative to Assets, e.g. Models/hero.glb"},)j"
        R"j("action":{"type":"string","enum":["get","set","replace"]},"clip":{"type":"string"},)j"
        R"j("name":{"type":"string"},"loop":{"type":"boolean"},"startFrame":{"type":"integer"},"endFrame":{"type":"integer"},)j"
        R"j("rootMotion":{"type":"boolean"},"settings":{"type":"string"}}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            if (!ctx.assetPipeline)
            {
                call.Fail("no project is open");
                return true;
            }
            const std::filesystem::path root = ctx.assetPipeline->GetAssetRoot();
            const std::string model = call.ArgString("model");
            const std::string action = call.ArgString("action", "get");
            if (!animation::IsModelFilePath(model) || !std::filesystem::exists(root / PathFromUtf8(model)))
            {
                call.Fail("no model file '" + model + "' (path relative to Assets, *.glb or *.gltf)");
                return true;
            }
            if (action != "get")
            {
                if (!ed::GetEditorPreferences().mcpAllowSceneEdits)
                {
                    call.Fail("Changes are switched off. The user can allow them in Editor Settings > External Tools > "
                              "MCP Server > Allow Scene Changes.");
                    return true;
                }
                if (m_playActive)
                {
                    call.Fail("The editor is in play mode; ask the user to stop play.");
                    return true;
                }
                animation::ModelClipSettings settings = ed::GetModelClips(root, model).settings;
                if (action == "replace")
                {
                    std::string error;
                    animation::ModelClipSettings parsed;
                    if (!animation::ParseModelClipSettings(call.ArgString("settings"), parsed, &error))
                    {
                        call.Fail("settings could not be read" + (error.empty() ? std::string{} : ": " + error));
                        return true;
                    }
                    settings = std::move(parsed);
                }
                else if (action == "set")
                {
                    const std::string key = call.ArgString("clip");
                    animation::ModelClipEntry* entry = settings.Find(key);
                    if (!entry)
                        for (auto& candidate : settings.clips)
                            if (candidate.name == key)
                                entry = &candidate;
                    if (!entry)
                    {
                        call.Fail("no clip '" + key + "' in " + model + " (see action 'get')");
                        return true;
                    }
                    const auto& args = call.Args();
                    if (const std::string name = call.ArgString("name"); !name.empty() && name != entry->name)
                        entry->name = settings.HasName(name) ? settings.UniqueName(name) : name;
                    if (args.Get("loop"))
                        entry->looping = call.ArgBool("loop", entry->looping);
                    if (args.Get("rootMotion"))
                        entry->rootMotion.enabled = call.ArgBool("rootMotion", entry->rootMotion.enabled);
                    if (args.Get("startFrame") || args.Get("endFrame"))
                    {
                        const int start = static_cast<int>(call.ArgNumber("startFrame", 0.0));
                        const int end = static_cast<int>(call.ArgNumber("endFrame", -1.0));
                        entry->hasRange = end >= 0;
                        entry->startFrame = entry->hasRange ? std::max(0, start) : 0;
                        entry->endFrame = entry->hasRange ? std::max(entry->startFrame + 1, end) : 0;
                    }
                }
                else
                {
                    call.Fail("unknown action '" + action + "' (get, set, replace)");
                    return true;
                }
                if (!ed::SaveModelClipSettings(root, model, settings))
                {
                    call.Fail("the .clips file could not be written");
                    return true;
                }
                ed::RefreshModelClipAssets(*ctx.assetPipeline, ctx.registry, model, settings);
            }

            const ed::ModelClipList& list = ed::GetModelClips(root, model);
            std::string clips;
            for (const auto& entry : list.settings.clips)
            {
                const std::string assetPath = animation::ModelClipAssetPath(model, entry.id);
                float duration = -1.f;
                if (const auto* clip = ctx.registry.animations.Get(ctx.registry.FindAnimationByPath(assetPath)))
                    duration = clip->duration;
                if (!clips.empty()) clips += ',';
                clips += "{\"id\":" + JsonQuote(entry.id) + ",\"name\":" + JsonQuote(entry.name) +
                         ",\"source\":" + JsonQuote(entry.source) + ",\"sourceFound\":" + (list.SourceExists(entry.source) ? "true" : "false") +
                         ",\"loop\":" + (entry.looping ? "true" : "false") +
                         ",\"rootMotion\":" + (entry.rootMotion.enabled ? "true" : "false") +
                         ",\"assetPath\":" + JsonQuote(assetPath) +
                         (entry.hasRange ? ",\"startFrame\":" + std::to_string(entry.startFrame) + ",\"endFrame\":" + std::to_string(entry.endFrame) : std::string{}) +
                         ",\"events\":" + std::to_string(entry.events.size()) +
                         ",\"durationSeconds\":" + (duration >= 0.f ? Num(duration) : std::string("null")) + "}";
            }
            std::string sources;
            for (const auto& source : list.sources)
                sources += (sources.empty() ? "" : ",") + JsonQuote(source);
            std::string json = "{\"model\":" + JsonQuote(model) + ",\"fps\":" + Num(list.settings.fps) +
                               ",\"settingsFile\":" + (list.unsaved ? "false" : "true") +
                               ",\"sources\":[" + sources + "],\"clips\":[" + clips + "]" +
                               ",\"settings\":" + JsonQuote(animation::SerializeModelClipSettings(list.settings));
            if (!list.error.empty())
                json += ",\"error\":" + JsonQuote(list.error);
            json += "}";
            call.Finish({false, std::move(json), {}});
            return true;
        }});

    // ---------------------------------------------------------- animation_pose
    server.AddTool({"animation_pose",
        "Read only: where the bones of an animated figure are right now. Pass an object of the "
        "figure (entity = id from scene_tree, or name; default the selected object): the animator "
        "with a controller on it or above it is used. preview true reads the figure of the running "
        "controller preview instead (the animation window's copy, see controller_preview; outside "
        "Play the scene object itself is not posed). bones lists bone names (default: none); each "
        "comes back with the world position and rotation (quaternion x,y,z,w) of its bone object. "
        "aimConstraints lists every Aim Constraint of the figure: object, target, weight, whether "
        "it was solved in the last frame (only in Play) and residualDegrees, the angle left between "
        "the object's axis and the target after limits and turn speed (near 0 = it points at the target). "
        "twoBoneIk lists every Two-Bone IK of the figure: object, target, pole, weight, whether it was "
        "solved in the last frame (only in Play), reached (the object is at the target) and distanceLeft, "
        "the world distance between the object and the target after the solve (large when the target is "
        "out of the chain's reach or the weight is below 1). "
        "footPlacement lists the Foot Placement of the figure: object, pelvisBone, weight, appliedWeight "
        "(weight times its parameter times the fade in the air), groundedBlend (1 on the ground, 0 in the "
        "air), solved (the last frame changed the pose, only in Play), pelvisOffset (how far the pelvis "
        "was moved, negative = lowered) and per foot: bone, traced, hit (the ray found ground), "
        "groundOffset (ground under the foot against the ground under the figure), offset (the smoothed "
        "value in use), reached, hitPoint, animatedWorld (the foot as animated), targetWorld and "
        "footWorld (where the foot bone is after the solve).",
        R"j({"type":"object","properties":{)j"
        R"j("entity":{"type":"integer","description":"Stable id from scene_tree of the animator or an object below it"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when entity is missing"},)j"
        R"j("preview":{"type":"boolean","description":"Read the controller preview's figure instead of a scene object"},)j"
        R"j("bones":{"type":"array","items":{"type":"string"},"description":"Bone names to report"}}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            const auto& args = call.Args();
            EntityID target = NULL_ENTITY;
            const auto* previewArg = args.Get("preview");
            if (previewArg && previewArg->IsBool() && previewArg->AsBool())
            {
                target = ed::ControllerPreviewRunning(ed::ControllerGraphPath()) ? ed::GetAnimationPreviewRoot() : NULL_ENTITY;
                if (!target.IsValid() || !ctx.world.IsAlive(target))
                {
                    call.Fail("the controller preview is not running (controller_preview action 'start')");
                    return true;
                }
            }
            else if (const double id = call.ArgNumber("entity", -1.0); id >= 0.0)
                target = ed::ResolveEditorEntity(ctx, static_cast<ed::EditorEntityId>(id));
            else if (const std::string name = call.ArgString("name"); !name.empty())
                ctx.world.ForEachAlive([&](EntityID e) {
                    if (target.IsValid() || ed::IsEditorRuntimeEntity(ctx, e)) return;
                    const auto* n = std::as_const(ctx.world).Get<NameComponent>(e);
                    if (n && n->name == name) target = e;
                });
            else
                target = ctx.state.selectedEntity;
            if (!target.IsValid() || !ctx.world.IsAlive(target))
            {
                call.Fail("no such object (pass entity or name, or select an object of the figure)");
                return true;
            }
            const EntityID animator = anim::FindAimAnimator(ctx.world, target);
            if (!animator.IsValid())
            {
                call.Fail("no animator with a controller on this object or above it");
                return true;
            }
            const auto isBelowAnimator = [&](EntityID e) {
                for (uint32_t depth = 0u; e.IsValid() && depth < 1024u; ++depth)
                {
                    if (e == animator) return true;
                    const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(e);
                    e = parent ? parent->parent : NULL_ENTITY;
                }
                return false;
            };
            const auto vec = [](const math::Vec3& v) { return "[" + Num(v.x) + "," + Num(v.y) + "," + Num(v.z) + "]"; };
            const auto entityRef = [&](EntityID e) {
                const auto* n = std::as_const(ctx.world).Get<NameComponent>(e);
                return "{\"id\":" + std::to_string(ed::GetStableEditorEntityId(ctx, e)) + ",\"name\":" +
                       JsonQuote(n ? n->name : std::string{}) + "}";
            };

            // Bone objects by name below the animator, as the runtime binds them.
            std::string bones;
            if (const auto* list = args.Get("bones"); list && list->IsArray())
                for (const auto& item : list->arrayVal)
                {
                    if (!item.IsString()) continue;
                    EntityID bone = NULL_ENTITY;
                    ctx.world.View<NameComponent>([&](EntityID e, const NameComponent& n) {
                        if (n.name != item.AsString() || !isBelowAnimator(e)) return;
                        if (!bone.IsValid() || bone == animator) bone = e;
                    });
                    if (!bones.empty()) bones += ',';
                    bones += "{\"name\":" + JsonQuote(item.AsString());
                    const auto* world = bone.IsValid() ? std::as_const(ctx.world).Get<WorldTransformComponent>(bone) : nullptr;
                    if (world)
                        bones += ",\"found\":true,\"position\":" + vec(world->position) + ",\"rotation\":[" +
                                 Num(world->rotation.x) + "," + Num(world->rotation.y) + "," + Num(world->rotation.z) + "," +
                                 Num(world->rotation.w) + "]";
                    else
                        bones += ",\"found\":false";
                    bones += "}";
                }

            // Outside play the constraint has not looked its target up yet: find it by GUID.
            const auto findByGuid = [&](const std::string& guid) {
                EntityID found = NULL_ENTITY;
                ctx.world.View<GuidComponent>([&](EntityID candidate, const GuidComponent& id) {
                    if (!found.IsValid() && id.guid == guid) found = candidate;
                });
                return found;
            };
            std::vector<EntityID> constrained;
            ctx.world.View<AimConstraintComponent>([&](EntityID e, const AimConstraintComponent&) {
                if (isBelowAnimator(e)) constrained.push_back(e);
            });
            std::string aims;
            for (const EntityID e : constrained)
            {
                const AimConstraintComponent& aim = *ctx.world.Get<AimConstraintComponent>(e);
                if (!aims.empty()) aims += ',';
                aims += "{\"object\":" + entityRef(e) + ",\"axis\":" + JsonQuote(AimAxisName(aim.axis)) +
                        ",\"weight\":" + Num(aim.weight) + ",\"target\":";
                if (aim.hasTargetPoint)
                    aims += "{\"point\":" + vec(aim.targetPoint) + "}";
                else if (ctx.world.IsAlive(aim.targetEntity))
                    aims += entityRef(aim.targetEntity);
                else if (const EntityID byGuid = aim.targetGuid.empty() ? NULL_ENTITY : findByGuid(aim.targetGuid);
                         byGuid.IsValid())
                    aims += entityRef(byGuid);
                else
                    aims += aim.targetGuid.empty() ? std::string("null") : "{\"guid\":" + JsonQuote(aim.targetGuid) + "}";
                aims += std::string(",\"solved\":") + (aim.solved ? "true" : "false");
                if (aim.solved)
                    aims += ",\"residualDegrees\":" + Num(aim.residualDegrees) + ",\"targetWorld\":" + vec(aim.targetWorld);
                if (const auto* world = std::as_const(ctx.world).Get<WorldTransformComponent>(e))
                    aims += ",\"position\":" + vec(world->position) + ",\"axisWorld\":" +
                            vec(world->matrix.TransformDirection(AimAxisVector(aim.axis)).Normalized());
                aims += "}";
            }

            // Two-bone IK of the figure, with the result of the last solve.
            const auto objectOrGuid = [&](EntityID cached, const std::string& guid) -> std::string {
                if (ctx.world.IsAlive(cached))
                    return entityRef(cached);
                if (const EntityID byGuid = guid.empty() ? NULL_ENTITY : findByGuid(guid); byGuid.IsValid())
                    return entityRef(byGuid);
                return guid.empty() ? std::string("null") : "{\"guid\":" + JsonQuote(guid) + "}";
            };
            constrained.clear();
            ctx.world.View<TwoBoneIkComponent>([&](EntityID e, const TwoBoneIkComponent&) {
                if (isBelowAnimator(e)) constrained.push_back(e);
            });
            std::string iks;
            for (const EntityID e : constrained)
            {
                const TwoBoneIkComponent& ik = *ctx.world.Get<TwoBoneIkComponent>(e);
                if (!iks.empty()) iks += ',';
                iks += "{\"object\":" + entityRef(e) + ",\"weight\":" + Num(ik.weight) + ",\"matchRotation\":" +
                       (ik.matchRotation ? "true" : "false") + ",\"target\":" +
                       (ik.hasTargetPoint ? "{\"point\":" + vec(ik.targetPoint) + "}" : objectOrGuid(ik.targetEntity, ik.targetGuid)) +
                       ",\"pole\":" + objectOrGuid(ik.poleEntity, ik.poleGuid) +
                       ",\"solved\":" + (ik.solved ? "true" : "false");
                if (ik.solved)
                    iks += std::string(",\"reached\":") + (ik.reached ? "true" : "false") +
                           ",\"distanceLeft\":" + Num(ik.distanceLeft) + ",\"targetWorld\":" + vec(ik.targetWorld) +
                           ",\"tipWorld\":" + vec(ik.tipWorld) + ",\"midWorld\":" + vec(ik.midWorld) +
                           ",\"rootWorld\":" + vec(ik.rootWorld);
                if (const auto* world = std::as_const(ctx.world).Get<WorldTransformComponent>(e))
                    iks += ",\"position\":" + vec(world->position);
                iks += "}";
            }

            // Foot placement of the figure, with the result of the last solve.
            constrained.clear();
            ctx.world.View<FootPlacementComponent>([&](EntityID e, const FootPlacementComponent&) {
                if (isBelowAnimator(e)) constrained.push_back(e);
            });
            std::string placements;
            for (const EntityID e : constrained)
            {
                const FootPlacementComponent& placement = *ctx.world.Get<FootPlacementComponent>(e);
                if (!placements.empty()) placements += ',';
                placements += "{\"object\":" + entityRef(e) + ",\"pelvisBone\":" + JsonQuote(placement.pelvisBone) +
                              ",\"weight\":" + Num(placement.weight) + ",\"appliedWeight\":" + Num(placement.appliedWeight) +
                              ",\"groundedBlend\":" + Num(placement.groundedBlend) +
                              ",\"solved\":" + (placement.solved ? "true" : "false") +
                              ",\"pelvisOffset\":" + Num(placement.pelvisOffset * placement.appliedWeight) + ",\"feet\":[";
                for (size_t i = 0; i < placement.feet.size(); ++i)
                {
                    const FootPlacementComponent::Foot& foot = placement.feet[i];
                    if (i > 0) placements += ',';
                    placements += "{\"bone\":" + JsonQuote(foot.bone) + ",\"traced\":" + (foot.traced ? "true" : "false");
                    if (foot.traced)
                    {
                        placements += std::string(",\"hit\":") + (foot.hit ? "true" : "false") +
                                      ",\"groundOffset\":" + Num(foot.groundOffset) + ",\"offset\":" + Num(foot.offset) +
                                      ",\"reached\":" + (foot.reached ? "true" : "false");
                        if (foot.hit)
                            placements += ",\"hitPoint\":" + vec(foot.hitPoint);
                        placements += ",\"animatedWorld\":" + vec(foot.animatedWorld) + ",\"targetWorld\":" +
                                      vec(foot.targetWorld) + ",\"footWorld\":" + vec(foot.footWorld);
                    }
                    placements += "}";
                }
                placements += "]}";
            }

            std::string json = "{\"animator\":" + entityRef(animator) + ",\"playing\":" +
                               (m_playActive ? "true" : "false") +
                               ",\"bones\":[" + bones + "],\"aimConstraints\":[" + aims + "],\"twoBoneIk\":[" + iks +
                               "],\"footPlacement\":[" + placements + "]}";
            call.Finish({false, std::move(json), {}});
            return true;
        }});

    // ------------------------------------------------------------ retargeting
    // The figure a retarget tool call means: the animator on the object or above it.
    const auto retargetFigure = [this](McpCall& call, bool required, EntityID& animator) {
        auto& ctx = *m_editorFrameCtx;
        EntityID target = NULL_ENTITY;
        bool named = true;
        if (const double id = call.ArgNumber("entity", -1.0); id >= 0.0)
            target = ed::ResolveEditorEntity(ctx, static_cast<ed::EditorEntityId>(id));
        else if (const std::string name = call.ArgString("name"); !name.empty())
            ctx.world.ForEachAlive([&](EntityID e) {
                if (target.IsValid() || ed::IsEditorRuntimeEntity(ctx, e)) return;
                const auto* n = std::as_const(ctx.world).Get<NameComponent>(e);
                if (n && n->name == name) target = e;
            });
        else
        {
            named = false;
            target = ctx.state.selectedEntity;
        }
        animator = NULL_ENTITY;
        for (uint32_t depth = 0u; target.IsValid() && ctx.world.IsAlive(target) && depth < 1024u; ++depth)
        {
            if (ctx.world.Has<AnimationPlayerComponent>(target))
            {
                animator = target;
                break;
            }
            const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(target);
            target = parent ? parent->parent : NULL_ENTITY;
        }
        if (animator.IsValid() || (!required && !named))
            return true;
        call.Fail("no animator on this object or above it (pass entity or name, or select an object of the figure)");
        return false;
    };
    // A map and both skeletons as JSON: pairs, bone names, what is left without a pair, problems.
    const auto retargetJson = [this](const std::string& path, const anim::RetargetMapAsset& map, EntityID animator) {
        auto& ctx = *m_editorFrameCtx;
        const assets::SkeletonAsset* target = animator.IsValid() ? anim::FindAnimatorSkeleton(ctx.world, ctx.registry, animator) : nullptr;
        const assets::SkeletonAsset* source = ed::EditorRetargetSourceSkeleton(ctx, map);
        const auto names = [](const assets::SkeletonAsset* skeleton, const auto& keep) {
            std::string list;
            if (skeleton)
                for (const assets::Bone& bone : skeleton->bones)
                    if (keep(bone.name))
                    {
                        if (!list.empty()) list += ',';
                        list += JsonQuote(bone.name);
                    }
            return "[" + list + "]";
        };
        const auto all = [](const std::string&) { return true; };
        std::string pairs;
        for (const anim::RetargetBonePair& pair : map.bones)
        {
            if (!pairs.empty()) pairs += ',';
            pairs += "{\"source\":" + JsonQuote(pair.source) + ",\"target\":" + JsonQuote(pair.target) + "}";
        }
        std::string json = "{\"map\":" + JsonQuote(path) + ",\"source\":" + JsonQuote(map.source) + ",\"hips\":" + JsonQuote(map.hips) +
                           ",\"bones\":[" + pairs + "],\"sourceBones\":" + names(source, all);
        json += ",\"unpairedSourceBones\":" + names(source, [&](const std::string& name) {
            return std::none_of(map.bones.begin(), map.bones.end(), [&](const anim::RetargetBonePair& pair) { return pair.source == name; });
        });
        if (animator.IsValid())
        {
            const auto* n = std::as_const(ctx.world).Get<NameComponent>(animator);
            const auto* player = std::as_const(ctx.world).Get<AnimationPlayerComponent>(animator);
            json += ",\"figure\":{\"id\":" + std::to_string(ed::GetStableEditorEntityId(ctx, animator)) + ",\"name\":" +
                    JsonQuote(n ? n->name : std::string{}) + ",\"retargetMap\":" + JsonQuote(player ? player->retargetMap : std::string{}) + "}";
            json += ",\"targetBones\":" + names(target, all);
            json += ",\"unpairedTargetBones\":" + names(target, [&](const std::string& name) { return map.SourceOf(name).empty(); });
            // What the figure's controller plays converted (bound in Play or in the controller preview).
            if (player && player->controllerState.bound)
            {
                size_t converted = 0;
                for (const auto& clip : player->controllerState.retargetClips)
                    converted += clip ? 1u : 0u;
                for (const auto& layer : player->controllerState.layers)
                    for (const auto& clip : layer.retargetClips)
                        converted += clip ? 1u : 0u;
                json += ",\"convertedClips\":" + std::to_string(converted);
            }
            std::string problems;
            if (target)
                for (const std::string& problem : anim::RetargetMapProblems(map, source, *target))
                {
                    if (!problems.empty()) problems += ',';
                    problems += JsonQuote(problem);
                }
            else
                problems = JsonQuote("the figure has no skinned mesh");
            json += ",\"problems\":[" + problems + "]";
        }
        return json + "}";
    };

    server.AddTool({"retarget_get",
        "Read only: a retarget map (*.retarget), which lets a figure play clips made for another "
        "skeleton. Pass map (path relative to Assets) and/or a figure (entity = id from scene_tree, or "
        "name; default the selected object; the animator on it or above it is used, and its map when "
        "map is missing). Returns the source model, the hips bone, the bone pairs {source, target}, the "
        "bone names of the source model and which of them have no pair; with a figure also its bones, "
        "its bones without a pair (they stay in rest pose), problems in words and, once its controller "
        "is bound (Play or controller preview), how many of its clips play converted.",
        R"j({"type":"object","properties":{)j"
        R"j("map":{"type":"string","description":"Map path relative to Assets, e.g. Animations/Hero.retarget"},)j"
        R"j("entity":{"type":"integer","description":"Stable id from scene_tree of the figure or an object below it"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when entity is missing"}}})j",
        [this, retargetFigure, retargetJson](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            if (!ctx.assetPipeline)
            {
                call.Fail("no project is open");
                return true;
            }
            std::string path = call.ArgString("map");
            EntityID animator = NULL_ENTITY;
            if (!retargetFigure(call, path.empty(), animator))
                return true;
            if (path.empty())
                if (const auto* player = std::as_const(ctx.world).Get<AnimationPlayerComponent>(animator))
                    path = player->retargetMap;
            if (path.empty())
            {
                call.Fail("the figure's animator has no retarget map (set its retargetMap with entity_set, or pass map)");
                return true;
            }
            const ed::EditorRetargetMap& loaded = ed::GetEditorRetargetMap(ctx, path);
            if (!loaded.fileFound || !loaded.error.empty())
            {
                call.Fail("retarget map '" + path + "' could not be read" + (loaded.error.empty() ? std::string{} : ": " + loaded.error));
                return true;
            }
            call.Finish({false, retargetJson(path, loaded.asset, animator), {}});
            return true;
        }});

    server.AddTool({"retarget_edit",
        "Changes a retarget map (*.retarget) and writes the file at once (not an undo step; figures "
        "using the map convert their clips again). Needs 'Allow Scene Changes'. map = path relative to "
        "Assets. Actions: 'create' writes a new map (source? = model the clips were made for; fails if "
        "the file exists); 'set_source' (source = model path); 'auto_map' pairs the bones of the source "
        "model and of a figure by name and picks the hips (needs a figure: entity or name, default the "
        "selected object); 'set_bones' (bones = [{source, target}], target = bone of the figure; an "
        "empty source removes the pair; replace true drops all other pairs); 'set_hips' (hips = bone "
        "of the figure whose movement is scaled to its proportions); 'save' writes the map as it is. "
        "Returns the map like retarget_get. To use the map, set the animator's retargetMap with "
        "entity_set.",
        R"j({"type":"object","required":["action","map"],"properties":{)j"
        R"j("action":{"type":"string","enum":["create","set_source","auto_map","set_bones","set_hips","save"]},)j"
        R"j("map":{"type":"string","description":"Map path relative to Assets, e.g. Animations/Hero.retarget"},)j"
        R"j("source":{"type":"string","description":"Model path relative to Assets"},)j"
        R"j("hips":{"type":"string"},"replace":{"type":"boolean"},)j"
        R"j("bones":{"type":"array","items":{"type":"object","properties":{"source":{"type":"string"},"target":{"type":"string"}}}},)j"
        R"j("entity":{"type":"integer","description":"Stable id from scene_tree of the figure or an object below it"},)j"
        R"j("name":{"type":"string","description":"Entity name, used when entity is missing"}}})j",
        [this, retargetFigure, retargetJson](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            if (!ctx.assetPipeline)
            {
                call.Fail("no project is open");
                return true;
            }
            if (!ed::GetEditorPreferences().mcpAllowSceneEdits)
            {
                call.Fail("Changes are switched off. The user can allow them in Editor Settings > External Tools > "
                          "MCP Server > Allow Scene Changes.");
                return true;
            }
            const std::filesystem::path root = ctx.assetPipeline->GetAssetRoot();
            const std::string path = call.ArgString("map");
            const std::string action = call.ArgString("action");
            const std::filesystem::path relative = PathFromUtf8(path);
            if (path.empty() || relative.is_absolute() || relative.extension() != anim::kRetargetMapExtension ||
                path.find("..") != std::string::npos)
            {
                call.Fail("map must be a path relative to Assets ending in .retarget");
                return true;
            }
            const auto checkModel = [&](const std::string& model) {
                if (animation::IsModelFilePath(model) && std::filesystem::exists(root / PathFromUtf8(model)))
                    return true;
                call.Fail("no model file '" + model + "' (path relative to Assets, *.glb or *.gltf)");
                return false;
            };
            const bool exists = std::filesystem::exists(root / relative);
            EntityID animator = NULL_ENTITY;
            if (!retargetFigure(call, action == "auto_map", animator))
                return true;

            anim::RetargetMapAsset map;
            if (action == "create")
            {
                if (exists)
                {
                    call.Fail("'" + path + "' exists already");
                    return true;
                }
                map.source = call.ArgString("source");
                if (!map.source.empty() && !checkModel(map.source))
                    return true;
            }
            else
            {
                std::string error;
                if (!exists || !anim::LoadRetargetMap(root / relative, map, &error))
                {
                    call.Fail("retarget map '" + path + "' could not be read" + (error.empty() ? std::string{} : ": " + error) +
                              " (action 'create' makes one)");
                    return true;
                }
                if (action == "set_source")
                {
                    const std::string source = call.ArgString("source");
                    if (!checkModel(source))
                        return true;
                    map.source = source;
                }
                else if (action == "auto_map")
                {
                    const assets::SkeletonAsset* target = anim::FindAnimatorSkeleton(ctx.world, ctx.registry, animator);
                    const assets::SkeletonAsset* source = ed::EditorRetargetSourceSkeleton(ctx, map);
                    if (!target || !source)
                    {
                        call.Fail(!target ? "the figure has no skinned mesh"
                                          : "the map has no source model with a skeleton (action 'set_source')");
                        return true;
                    }
                    anim::AutoMapRetargetBones(*source, *target, map);
                }
                else if (action == "set_bones")
                {
                    const auto* list = call.Args().Get("bones");
                    if (!list || !list->IsArray())
                    {
                        call.Fail("bones must be a list of {source, target}");
                        return true;
                    }
                    if (call.ArgBool("replace", false))
                        map.bones.clear();
                    for (const auto& item : list->arrayVal)
                    {
                        const auto* target = item.IsObject() ? item.Get("target") : nullptr;
                        const auto* source = item.IsObject() ? item.Get("source") : nullptr;
                        if (!target || !target->IsString() || target->AsString().empty())
                        {
                            call.Fail("every entry of bones needs a target bone name");
                            return true;
                        }
                        map.SetPair(target->AsString(), source && source->IsString() ? source->AsString() : std::string{});
                    }
                }
                else if (action == "set_hips")
                    map.hips = call.ArgString("hips");
                else if (action != "save")
                {
                    call.Fail("unknown action '" + action + "'");
                    return true;
                }
            }
            if (!ed::SaveEditorRetargetMap(ctx, path, map))
            {
                call.Fail("'" + path + "' could not be written");
                return true;
            }
            call.Finish({false, retargetJson(path, map, animator), {}});
            return true;
        }});
}

} // namespace engine::app

#endif // KROM_EDITOR_HAS_IMGUI
