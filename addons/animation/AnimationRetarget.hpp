#pragma once
// =============================================================================
// KROM Engine - addons/animation/AnimationRetarget.hpp
// Retargeting: clips made for one skeleton play on a figure with another one.
//
// A retarget map (*.retarget) names the model the clips were made for and pairs
// its bones with the bones of the figure. The animator (AnimationPlayerComponent
// ::retargetMap) converts every clip that fits the map's source skeleton and not
// its own into a normal AnimationClip for its skeleton, once when it binds;
// everything after that (blend spaces, layers, root motion, events, IK) sees a
// clip like any other.
//
// File format ("kromretarget": 1):
//   source   model whose skeleton the clips use, relative to Assets
//   bones    [{ source: <bone of the source model>, target: <bone of the figure> }]
//   hips     bone of the figure whose movement is scaled to its proportions
//
// Method (Unreal: IK Retargeter, FK pass). Both skeletons are looked at in the
// space of their model file (SkeletonAsset::modelSpace), so rigs that are turned
// or scaled differently inside their files still compare.
//   - Per mapped bone the turn against the rest pose is taken over in model
//     space: target = (source now * source rest^-1) * target rest. Bone lengths
//     stay those of the figure (local positions keep their rest values).
//   - Rest poses that differ (T-pose against arms down) are aligned first
//     (Unreal: "Auto Align"): going down the hierarchy, a mapped bone with one
//     mapped bone below it is turned so that it points where the source bone
//     points in its rest pose.
//   - The hips, and mapped bones above them (a root bone), also take over the
//     movement: the offset from the rest place in model space, scaled by the
//     ratio of the hip heights (figure / source).
//   - Bones without a pair stay in their rest pose. Scale is not taken over.
//   - Root motion settings and events are copied; the root motion bone becomes
//     the figure's bone paired with it.
// =============================================================================
#include "assets/AnimationClip.hpp"
#include "assets/SkeletonAsset.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine::addons::animation {

inline constexpr const char* kRetargetMapExtension = ".retarget";

struct RetargetBonePair
{
    std::string source;   // bone of the map's source model
    std::string target;   // bone of the figure

    bool operator==(const RetargetBonePair&) const = default;
};

struct RetargetMapAsset
{
    std::string                   source;   // model path, relative to Assets
    std::vector<RetargetBonePair> bones;    // every target bone at most once
    std::string                   hips;     // target bone

    // Source bone paired with a target bone; empty without one.
    [[nodiscard]] const std::string& SourceOf(const std::string& targetBone) const noexcept;
    // Pairs `targetBone` with `sourceBone`; an empty source removes the pair.
    void SetPair(const std::string& targetBone, const std::string& sourceBone);

    bool operator==(const RetargetMapAsset&) const = default;
};

[[nodiscard]] std::string SerializeRetargetMap(const RetargetMapAsset& asset);
bool ParseRetargetMap(const std::string& json, RetargetMapAsset& out, std::string* error = nullptr);
bool LoadRetargetMap(const std::filesystem::path& file, RetargetMapAsset& out, std::string* error = nullptr);
bool SaveRetargetMap(const std::filesystem::path& file, const RetargetMapAsset& asset);

// Registry key of the skeleton a map's source model brings ("<model>#skeleton/0").
[[nodiscard]] std::string RetargetSourceSkeletonPath(const RetargetMapAsset& asset);

// Pairs the bones of both skeletons by name: prefixes ("mixamorig:"), case and
// separators are ignored, left/right is recognised in its usual spellings and
// common names of the same bone count alike (pelvis = hips, thigh = upper leg).
// Replaces `map.bones`; sets `map.hips` when it is empty or names no paired bone.
void AutoMapRetargetBones(const assets::SkeletonAsset& source, const assets::SkeletonAsset& target, RetargetMapAsset& map);

// The first bone whose name means `role` on `side` ('L', 'R' or 0 for the
// middle), with the name recognition of the auto map; role in its common
// spelling ("hips", "foot", "upleg", "leg", "hand"). -1 without one.
[[nodiscard]] int32_t FindBoneByRole(const assets::SkeletonAsset& skeleton, std::string_view role, char side);

// What is wrong with a map for these skeletons, in words (empty: nothing).
[[nodiscard]] std::vector<std::string> RetargetMapProblems(const RetargetMapAsset& map, const assets::SkeletonAsset* source,
                                                           const assets::SkeletonAsset& target);

// True when the clip's bone names fit `source` better than `target`: such a clip
// is converted, one that fits the figure plays as it is.
[[nodiscard]] bool ClipNeedsRetarget(const assets::AnimationClip& clip, const assets::SkeletonAsset& source,
                                     const assets::SkeletonAsset& target);

// The clip for `target`: channels carry the target's bone names and indices.
[[nodiscard]] assets::AnimationClip RetargetClip(const assets::AnimationClip& clip, const assets::SkeletonAsset& source,
                                                 const assets::SkeletonAsset& target, const RetargetMapAsset& map);

// Maps by asset path, read again when the file changed (checked at most twice a
// second); users notice through the changed pointer, as with controllers.
class RetargetMapLibrary
{
public:
    void SetAssetRoot(const std::filesystem::path& assetRoot);
    // nullptr when the file is missing or invalid (reported once).
    [[nodiscard]] std::shared_ptr<const RetargetMapAsset> Get(const std::string& assetPath);
    // Replaces the in-memory version (editor edits before saving).
    void Set(const std::string& assetPath, const RetargetMapAsset& asset);
    void Clear();

private:
    struct Entry
    {
        std::shared_ptr<const RetargetMapAsset> map;
        std::filesystem::file_time_type stamp{};
        std::chrono::steady_clock::time_point checked{};
        bool loaded = false;
        bool failed = false;
        bool fromMemory = false;
    };
    std::filesystem::path                  m_assetRoot;
    std::unordered_map<std::string, Entry> m_entries;
};

} // namespace engine::addons::animation
