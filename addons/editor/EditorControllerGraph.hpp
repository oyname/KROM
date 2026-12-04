#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorControllerGraph.hpp
// Graph editor for animation controllers (*.animctrl), a dockable window like
// the material editor. States are nodes, transitions arrows; the details of
// the selected state or transition are a card in the inspector. Layers (each
// its own graph, weight and bone mask) are listed above the parameters; the
// graph shows one of them at a time. Every edit is one step in the editor's
// undo history.
//
// The edit functions below are what the window itself calls; tests use them too.
// =============================================================================
#include "addons/animation/AnimationController.hpp"
#include "addons/editor/EditorFeature.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace engine::assets { struct SkeletonAsset; }

namespace engine::renderer::addons::editor {

void DrawControllerGraphWindow(EditorFrameContext& ctx);
// Opens the controller (path relative to Assets) in the window; a previous one
// with unsaved changes is saved first.
bool OpenControllerGraph(EditorFrameContext& ctx, const std::string& assetPath);
// Inspector card for the selected state, transition or layer; false when nothing is selected.
bool DrawControllerGraphCard(EditorFrameContext& ctx);
bool SaveOpenControllerIfChanged(EditorFrameContext& ctx);

// --- State of the open controller (tests, inspector) --------------------------
[[nodiscard]] const std::string& ControllerGraphPath();
[[nodiscard]] const engine::addons::animation::AnimationControllerAsset* ControllerGraphAsset();
[[nodiscard]] bool ControllerGraphDirty();
// Bumped by every change of the working copy (the preview rebinds on it).
[[nodiscard]] uint64_t ControllerGraphVersion();

// --- Edits (one undo step each) ---------------------------------------------
std::string ControllerGraphAddState(EditorFrameContext& ctx, const std::string& clipAssetPath, float x, float y);
// A blend space driven by the first float/int parameter (`planar`: 2D, by the first two), without clips yet.
std::string ControllerGraphAddBlendSpace(EditorFrameContext& ctx, float x, float y, bool planar = false);
// Adds a clip to a blend space, one unit after the last one (0 for the first).
bool ControllerGraphAddBlendSample(EditorFrameContext& ctx, const std::string& stateId, const std::string& clipAssetPath);
// Turns a clip state into a blend space; its clip becomes the sample at 0.
bool ControllerGraphConvertToBlendSpace(EditorFrameContext& ctx, const std::string& stateId);
std::string ControllerGraphAddTransition(EditorFrameContext& ctx, const std::string& fromId, const std::string& toId);
std::string ControllerGraphAddParameter(EditorFrameContext& ctx, engine::addons::animation::AnimationParameterType type);
bool ControllerGraphSetEntry(EditorFrameContext& ctx, const std::string& stateId);
// A layer above the others (whole skeleton, weight 1) with an empty start state;
// the graph then shows it. Returns its id.
std::string ControllerGraphAddLayer(EditorFrameContext& ctx);
// Which graph the window shows and the state/transition edits above change:
// a layer id, or "" for the base layer.
void ControllerGraphShowLayer(const std::string& layerId);
[[nodiscard]] const std::string& ControllerGraphShownLayer();
// Skeleton of the figure the open controller plays on (running preview or game,
// else the selected animator); nullptr when none is known. Layer bone masks name its bones.
[[nodiscard]] const engine::assets::SkeletonAsset* ControllerGraphSkeleton(EditorFrameContext& ctx);
// Any other change of the working copy as one undo step (tests).
bool ControllerGraphEdit(EditorFrameContext& ctx, const std::function<void(engine::addons::animation::AnimationControllerAsset&)>& edit);
// Selects a state, transition or parameter by id ("" clears).
void ControllerGraphSelect(const std::string& id);
[[nodiscard]] const std::string& ControllerGraphSelection();
bool ControllerGraphDeleteSelection(EditorFrameContext& ctx);
// Where a state (centre) or transition (arrow middle) was drawn last frame, in
// screen pixels; false if it was not drawn (tests drive the mouse with it).
// "#canvasMin" / "#canvasMax" give the visible graph area.
bool ControllerGraphScreenPosition(const std::string& id, float& x, float& y);

} // namespace engine::renderer::addons::editor
