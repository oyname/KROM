#pragma once
// =============================================================================
// KROM Engine - addons/animation/AnimationController.hpp
// Animation controller (*.animctrl): a state machine that decides which clip
// plays when. Three layers:
//
//   AnimationControllerAsset     the file as edited (JSON). States, parameters
//                                and transitions have stable ids; renaming
//                                breaks nothing. Clips are asset paths.
//   CompiledAnimationController  built once per load: indices instead of ids,
//                                transitions sorted by priority, clip handles.
//                                Immutable and shared by every figure.
//   AnimationControllerInstance  per figure: parameter values, current state,
//                                running cross-fade. Sized once when bound;
//                                StepAnimationController allocates nothing.
//
// File format ("kromanimctrl": 1, or the highest version a feature in it needs):
//   entry        state id entered on start (missing: first state)
//   parameters   { id, name, type: float|int|bool|trigger, default }
//   states       { id, name, kind: "clip", clip, speed, pos: [x, y] }
//                { id, name, kind: "blend1d", param, speed, pos,
//                  samples: [{ clip, at }] }   (version 2, sorted by "at")
//   transitions  { id, from: state id | "any", to, priority, conditions,
//                  blend (s), exitTime (normalized, absent = none),
//                  interruptible }
//   conditions   { param, op: greater|less|equals|notEquals|isTrue|isFalse,
//                  value }  (a trigger needs no op: it holds while set)
//   editor       { entryPos, anyPos }
//                { id, name, kind: "blend2d", paramX, paramY, speed, pos,
//                  samples: [{ clip, at: [x, y] }] }   (version 5)
//   layers       (version 3) { id, name, weight, mask: [bone names], entry,
//                  states, transitions, editor }  laid over the graph above
//                (version 4) blend: "additive" on a layer; absent = replace
//   syncGroup    (version 6) on a state: a name; absent = none
//
// Rules: of all valid transitions the highest priority wins, ties go to the
// order in the file. Any State never enters the current state. A transition
// with exit time fires once the normalized time reaches it (also across loops
// and large steps). While a cross-fade runs, new transitions are checked only
// if it is interruptible; an interruption freezes the blended pose. Triggers
// stay set until a firing transition consumes them.
//
// Blend space (1D): the clips sit on one axis driven by a float or int
// parameter; the two neighbours of the value mix by their distance (outside
// the ends only the end clip plays). The state time is the normalized phase
// (1 = one cycle) and the cycle lasts the weighted mix of the neighbours'
// durations, so clips of different length stay in step (foot cycles). Every
// clip samples at phase * its own duration. The phase loops when all clips
// loop. Clip events fire from the clip with the highest weight only; root
// motion mixes the neighbours' deltas by weight.
//
// Blend space (2D, Unreal: Blend Space): the clips are points on a plane
// driven by two float or int parameters. The points are triangulated when the
// controller is compiled (Delaunay, both axes scaled to the points' extent so
// axes of different units count alike). Inside a triangle its three clips mix
// by barycentric weight; outside the triangulated area the value is pulled to
// the nearest point of its border (two clips, or one at a corner). One point
// plays alone; two points, or all on one line, mix along that line. Time,
// events and root motion work as in the 1D case with up to three clips.
//
// Layers (Unity: animator layers with an avatar mask, Unreal: layered blend per
// bone): the graph at the top of the file is the base layer. Every further
// layer is a state machine of its own over the same parameters; its pose is
// laid over the layers below on the masked bones (a mask bone counts with all
// bones below it; no mask: the whole skeleton), mixed by the layer's weight.
// A clip state without a clip shows the layers below, so a layer resting in
// such a state has no influence and fades in and out with its transitions.
// Root motion comes from the base layer only; clip events from all layers. A
// trigger consumed by any layer is cleared for all. Layers pose skeletons only.
//
// Additive layers (Unity: additive animator layer): the layer adds only what
// its clips change against their own first frame, so the same motion (a
// recoil, a flinch) lies on whatever the layers below show. Per bone: the
// position is added, the turn applied on top of the pose below (in the parent
// bone's space, as Unreal's local-space additive), the scale multiplied, each
// by weight x mask. An empty state adds nothing; cross-fades
// inside the layer mix the changes.
//
// Sync groups (Unreal: sync groups, by length): looping states of one graph
// that carry the same group name keep their cycles in step while they
// cross-fade. The state entered starts at the phase (normalized time, 0..1) of
// the state left instead of at 0, and during the fade both move by one shared
// phase step: the cycle lasts the mix of both states' cycle lengths (state
// speed applied) by the fade weight, as inside a blend space. A walk fading
// into a run therefore keeps the feet in step. A clip state and a blend space
// sync alike (a blend space's time already is its phase). A fade that
// interrupts another takes the phase of the state left and then runs alone
// (the frozen pose has no time). States that do not loop ignore the group.
// Exit times of a state entered in step count from the phase taken over.
// =============================================================================
#include "core/Types.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::addons::animation {

inline constexpr const char* kAnimationControllerExtension = ".animctrl";
inline constexpr const char* kAnyStateId = "any";

// ---------------------------------------------------------------------------
// Asset (as stored)
// ---------------------------------------------------------------------------

enum class AnimationParameterType : uint8_t { Float, Int, Bool, Trigger };

enum class AnimationConditionOp : uint8_t
{
    Greater,
    Less,
    Equals,     // int
    NotEquals,  // int
    IsTrue,     // bool
    IsFalse,    // bool
    Triggered,  // trigger is set
};

struct AnimationParameterDesc
{
    std::string            id;
    std::string            name;
    AnimationParameterType type = AnimationParameterType::Float;
    float                  defaultValue = 0.f;   // bool/trigger: 0 or 1

    bool operator==(const AnimationParameterDesc&) const = default;
};

struct AnimationConditionDesc
{
    std::string          parameterId;
    AnimationConditionOp op    = AnimationConditionOp::Greater;
    float                value = 0.f;

    bool operator==(const AnimationConditionDesc&) const = default;
};

enum class AnimationStateKind : uint8_t { Clip, BlendSpace1D, BlendSpace2D };
[[nodiscard]] constexpr bool IsBlendSpaceKind(AnimationStateKind kind) noexcept { return kind != AnimationStateKind::Clip; }

// How a layer meets the pose below it.
enum class AnimationLayerBlend : uint8_t { Replace, Additive };

struct AnimationBlendSampleDesc
{
    std::string clipAssetPath;   // relative to Assets
    float       position = 0.f;  // on the parameter axis ("at"); 2D: x
    float       positionY = 0.f; // 2D: y

    bool operator==(const AnimationBlendSampleDesc&) const = default;
};

struct AnimationStateDesc
{
    std::string        id;
    std::string        name;
    AnimationStateKind kind = AnimationStateKind::Clip;
    std::string        clipAssetPath;   // relative to Assets (kind Clip)
    float              speed = 1.f;
    float              posX = 0.f;      // editor graph
    float              posY = 0.f;
    std::string        blendParameterId;                  // blend space: parameter id (2D: x axis)
    std::string        blendParameterIdY;                 // kind BlendSpace2D: parameter id of the y axis
    std::vector<AnimationBlendSampleDesc> samples;        // blend space: its clips, in the editor's row order
    std::string        syncGroup;                         // states of one group cross-fade in step; empty: none

    bool operator==(const AnimationStateDesc&) const = default;
};

struct AnimationTransitionDesc
{
    std::string                         id;
    std::string                         from = kAnyStateId;   // state id or "any"
    std::string                         to;
    int32_t                             priority = 0;
    std::vector<AnimationConditionDesc> conditions;
    float                               blendDuration = 0.25f;
    bool                                hasExitTime = false;
    float                               exitTime = 1.f;
    bool                                interruptible = true;

    bool operator==(const AnimationTransitionDesc&) const = default;
};

// The state machine of an extra layer: like the controller's own (base) graph.
struct AnimationGraphDesc
{
    std::string                          entryState;
    std::vector<AnimationStateDesc>      states;
    std::vector<AnimationTransitionDesc> transitions;
    float entryPosX = 0.f, entryPosY = 0.f;
    float anyPosX = 0.f, anyPosY = 120.f;

    bool operator==(const AnimationGraphDesc&) const = default;
};

struct AnimationLayerDesc
{
    std::string              id;
    std::string              name;
    float                    weight = 1.f;
    AnimationLayerBlend      blend = AnimationLayerBlend::Replace;
    std::vector<std::string> maskBones;   // these bones and all below them; empty: the whole skeleton
    AnimationGraphDesc       graph;

    bool operator==(const AnimationLayerDesc&) const = default;
};

struct AnimationControllerAsset
{
    std::string                          entryState;
    std::vector<AnimationParameterDesc>  parameters;
    std::vector<AnimationStateDesc>      states;
    std::vector<AnimationTransitionDesc> transitions;
    float entryPosX = 0.f, entryPosY = 0.f;
    float anyPosX = 0.f, anyPosY = 120.f;
    std::vector<AnimationLayerDesc>      layers;   // above the base graph, lowest first

    bool operator==(const AnimationControllerAsset&) const = default;

    [[nodiscard]] const AnimationStateDesc*     FindState(const std::string& id) const noexcept;
    [[nodiscard]] const AnimationParameterDesc* FindParameter(const std::string& id) const noexcept;
    // A new id not used by any state, parameter or transition.
    [[nodiscard]] std::string NewId(char prefix) const;
};

// Sorts the samples of a blend space by position (stable: equal positions keep their order).
void SortBlendSamples(AnimationStateDesc& state);

[[nodiscard]] std::string SerializeAnimationController(const AnimationControllerAsset& asset);
bool ParseAnimationController(const std::string& json, AnimationControllerAsset& out, std::string* error = nullptr);

// ---------------------------------------------------------------------------
// Compiled (indices, shared)
// ---------------------------------------------------------------------------

// What the compiler needs to know about a clip.
struct AnimationClipInfo
{
    AnimationHandle handle;
    float           duration = 0.f;
    bool            looping = false;
    bool            found = false;
};
using AnimationClipResolver = std::function<AnimationClipInfo(const std::string& clipAssetPath)>;

struct CompiledAnimationController
{
    struct Parameter
    {
        std::string            name;
        AnimationParameterType type = AnimationParameterType::Float;
        float                  defaultValue = 0.f;
    };
    struct Condition
    {
        int32_t              parameter = -1;   // -1: deleted parameter, never holds
        AnimationConditionOp op = AnimationConditionOp::Greater;
        float                value = 0.f;
    };
    struct Transition
    {
        int32_t  from = -1;                    // -1: Any State
        int32_t  to = -1;
        int32_t  priority = 0;
        uint32_t order = 0;                    // position in the file (tie breaker)
        uint32_t firstCondition = 0;
        uint32_t conditionCount = 0;
        float    blendDuration = 0.f;
        bool     hasExitTime = false;
        float    exitTime = 1.f;
        bool     interruptible = true;
        bool     valid = true;                 // false: refers to a deleted parameter
    };
    struct BlendSample
    {
        std::string     clipAssetPath;
        AnimationHandle clip;
        float           duration = 0.f;
        bool            looping = false;
        bool            found = false;
        float           position = 0.f;
        float           positionY = 0.f;       // 2D
    };
    struct State
    {
        std::string     name;
        AnimationStateKind kind = AnimationStateKind::Clip;
        std::string     clipAssetPath;
        AnimationHandle clip;
        float           duration = 0.f;
        bool            looping = false;
        bool            clipFound = false;
        float           speed = 1.f;
        // Blend space: its samples in blendSamples (sorted by position) and the
        // parameter driving it (-1: none, the first sample plays). duration is the
        // longest found clip (0: nothing to play), looping = every found clip loops.
        bool            empty = false;     // clip state without clip: shows the layers below
        int32_t         syncGroup = -1;    // into syncGroups; -1: none (also when the state does not loop)
        int32_t         blendParameter = -1;
        // 2D: samples in file order, the second parameter, the triangles
        // (blendTriangles, three sample indices each) and the border segments
        // (blendEdges, two each; with no triangle: the line through the points).
        int32_t         blendParameterY = -1;
        uint32_t        firstTriangle = 0;
        uint32_t        triangleCount = 0;
        uint32_t        firstEdge = 0;
        uint32_t        edgeCount = 0;
        float           blendOriginX = 0.f, blendOriginY = 0.f;   // axes scaled to the points' extent:
        float           blendScaleX = 1.f, blendScaleY = 1.f;     // (value - origin) * scale
        uint32_t        firstSample = 0;
        uint32_t        sampleCount = 0;
        uint32_t        firstTransition = 0;   // into stateTransitions, sorted
        uint32_t        transitionCount = 0;
    };

    std::vector<Parameter>  parameters;
    std::vector<State>      states;
    std::vector<Condition>  conditions;
    std::vector<Transition> transitions;       // file order
    std::vector<BlendSample> blendSamples;     // of all blend spaces
    std::vector<int32_t>    blendTriangles;    // 2D blend spaces: 3 indices into blendSamples per triangle
    std::vector<int32_t>    blendEdges;        // 2D blend spaces: 2 indices into blendSamples per border segment
    std::vector<uint32_t>   stateTransitions;  // per state, sorted by priority
    std::vector<uint32_t>   anyTransitions;    // Any State, sorted by priority
    std::vector<std::string> syncGroups;       // names of the sync groups in use
    int32_t                 entry = -1;
    std::vector<std::string> problems;         // shown in the editor and logged

    // Layers above this (base) state machine, lowest first. Each machine has the
    // same parameters; its own layers list is empty.
    struct Layer
    {
        std::string              name;
        float                    weight = 1.f;   // start value; figures change theirs at runtime
        AnimationLayerBlend      blend = AnimationLayerBlend::Replace;
        std::vector<std::string> maskBones;
        std::shared_ptr<const CompiledAnimationController> machine;
    };
    std::vector<Layer>      layers;

    [[nodiscard]] int32_t FindParameter(const std::string& name) const noexcept;
    [[nodiscard]] int32_t FindState(const std::string& name) const noexcept;
};

[[nodiscard]] CompiledAnimationController CompileAnimationController(const AnimationControllerAsset& asset,
                                                                     const AnimationClipResolver& resolveClip);

// ---------------------------------------------------------------------------
// Per-figure runtime
// ---------------------------------------------------------------------------

struct AnimationControllerInstance
{
    std::vector<float> parameters;   // one value per compiled parameter
    int32_t current = -1;
    float   currentTime = 0.f;       // seconds since entering (speed applied, unwrapped)
    int32_t previous = -1;           // state fading out, -1 when none
    float   previousTime = 0.f;
    bool    previousFrozen = false;  // fading out from a frozen pose (interrupted fade)
    float   blendElapsed = 0.f;
    float   blendDuration = 0.f;
    bool    blendInterruptible = true;
    int32_t lastTransition = -1;     // fired in the last step, -1 when none
    int32_t blendTransition = -1;    // transition of the running cross-fade, -1 for CrossFadeToState
    bool    synced = false;          // the running cross-fade keeps both states on one phase (sync group)
    // How far the state that was current / fading out at the start of the last
    // step moved in it (state time; events and root motion cover that span).
    float   steppedCurrent = 0.f;
    float   steppedPrevious = 0.f;

    [[nodiscard]] bool Blending() const noexcept { return previous >= 0 || previousFrozen; }
    // Weight of the current state in [0, 1]; the rest belongs to the previous pose.
    [[nodiscard]] float CurrentWeight() const noexcept;
};

// Parameters to their defaults, the entry state at time 0.
void ResetAnimationController(const CompiledAnimationController& controller, AnimationControllerInstance& instance);

// Normalized time of a state (1 = one pass through its clip; a blend space's
// time already is its phase).
[[nodiscard]] float NormalizedStateTime(const CompiledAnimationController& controller, int32_t state, float time) noexcept;
// Clip time to sample: wrapped for looping clips, held at the end otherwise.
// Clip states only (a blend space samples each clip, see BlendSampleTime).
[[nodiscard]] float StateSampleTime(const CompiledAnimationController& controller, int32_t state, float time) noexcept;

// The samples of a blend space that play: `weightB` of b, `weightC` of c (2D
// only), the rest of a (indices into blendSamples; b = a when one clip plays,
// c = -1 when at most two play, a = -1 when none).
struct BlendSpaceWeights
{
    int32_t a = -1;
    int32_t b = -1;
    float   weightB = 0.f;
    int32_t c = -1;
    float   weightC = 0.f;

    [[nodiscard]] float WeightA() const noexcept { return a < 0 ? 0.f : 1.f - weightB - weightC; }
    // Weight of a sample (0 when it does not play).
    [[nodiscard]] float WeightOf(int32_t sample) const noexcept
    {
        if (sample < 0 || a < 0)
            return 0.f;
        if (sample == a && a == b)
            return 1.f;
        return (sample == a ? WeightA() : 0.f) + (sample == b ? weightB : 0.f) + (sample == c ? weightC : 0.f);
    }
    // The sample with the highest weight (the earlier one on a tie); -1 when none.
    [[nodiscard]] int32_t Dominant() const noexcept
    {
        const float wa = WeightA();
        if (c >= 0 && weightC > wa && weightC > weightB)
            return c;
        return weightB > wa ? b : a;
    }
};
[[nodiscard]] BlendSpaceWeights EvaluateBlendSpace1D(const CompiledAnimationController& controller, int32_t state,
                                                     float parameterValue) noexcept;
[[nodiscard]] BlendSpaceWeights EvaluateBlendSpace2D(const CompiledAnimationController& controller, int32_t state,
                                                     float x, float y) noexcept;
// Weights at the instance's current parameter value(s), for either kind.
[[nodiscard]] BlendSpaceWeights BlendSpaceWeightsOf(const CompiledAnimationController& controller, int32_t state,
                                                    const AnimationControllerInstance& instance) noexcept;
// Length of one cycle of a blend space for these weights (seconds, speed not applied).
[[nodiscard]] float BlendSpaceCycleDuration(const CompiledAnimationController& controller, const BlendSpaceWeights& weights) noexcept;
// Clip time of a sample at a blend-space phase (unwrapped when `unwrapped`, for
// events and root motion; else wrapped or held like StateSampleTime).
[[nodiscard]] float BlendSampleTime(const CompiledAnimationController& controller, int32_t state, int32_t sample,
                                    float phase, bool unwrapped = false) noexcept;
// How far a state's time moves in dt (state speed applied; a blend space moves
// its phase by the cycle length at the current parameter value).
[[nodiscard]] float StateTimeStep(const CompiledAnimationController& controller, const AnimationControllerInstance& instance,
                                  int32_t state, float dt) noexcept;

// Phase a state moves per second (1 = one cycle; state speed applied; 0 when
// it has nothing to play).
[[nodiscard]] float StatePhaseRate(const CompiledAnimationController& controller, const AnimationControllerInstance& instance,
                                   int32_t state) noexcept;
// True when both states loop and carry the same sync group.
[[nodiscard]] bool StatesSync(const CompiledAnimationController& controller, int32_t a, int32_t b) noexcept;

// Advances times and the cross-fade, then fires at most one transition.
// Returns true when a transition fired (instance.lastTransition).
bool StepAnimationController(const CompiledAnimationController& controller, AnimationControllerInstance& instance, float dt);

// Starts a cross-fade into a state directly (scripts, editor preview).
void CrossFadeToState(const CompiledAnimationController& controller, AnimationControllerInstance& instance,
                      int32_t state, float blendDuration);

// ---------------------------------------------------------------------------
// Library: loaded and compiled controllers by asset path
// ---------------------------------------------------------------------------

class AnimationControllerLibrary
{
public:
    void SetAssetRoot(const std::filesystem::path& assetRoot);
    [[nodiscard]] const std::filesystem::path& AssetRoot() const noexcept { return m_assetRoot; }
    void SetClipResolver(AnimationClipResolver resolver) { m_resolver = std::move(resolver); }

    // Compiled controller for "<path>.animctrl" (relative to Assets); nullptr if the
    // file is missing or invalid (reported once). The file is read again when it
    // changed on disk (checked at most twice a second); figures notice through the
    // changed pointer. A path seen before costs a lookup and no allocation.
    [[nodiscard]] std::shared_ptr<const CompiledAnimationController> Get(const std::string& assetPath);
    // Replaces the in-memory version (editor edits before saving).
    void Set(const std::string& assetPath, const AnimationControllerAsset& asset);
    void Clear();

private:
    struct Entry
    {
        std::shared_ptr<const CompiledAnimationController> compiled;
        std::filesystem::file_time_type stamp{};
        std::chrono::steady_clock::time_point checked{};
        bool loaded = false;
        bool failed = false;
        bool fromMemory = false;
    };
    std::filesystem::path                  m_assetRoot;
    AnimationClipResolver                  m_resolver;
    std::unordered_map<std::string, Entry> m_entries;
};

} // namespace engine::addons::animation
