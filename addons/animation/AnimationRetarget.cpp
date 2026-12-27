// =============================================================================
// KROM Engine - addons/animation/AnimationRetarget.cpp
// =============================================================================
#include "platform/AssetFile.hpp"
#include "addons/animation/AnimationRetarget.hpp"

#include "animation/AnimationEvaluator.hpp"
#include "animation/AnimationSampler.hpp"
#include "animation/SkeletonPoseEvaluator.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string_view>

namespace engine::addons::animation {

using engine::animation::BonePose;

// =============================================================================
// Asset
// =============================================================================

const std::string& RetargetMapAsset::SourceOf(const std::string& targetBone) const noexcept
{
    static const std::string none;
    for (const RetargetBonePair& pair : bones)
        if (pair.target == targetBone)
            return pair.source;
    return none;
}

void RetargetMapAsset::SetPair(const std::string& targetBone, const std::string& sourceBone)
{
    if (targetBone.empty())
        return;
    const auto it = std::find_if(bones.begin(), bones.end(), [&](const RetargetBonePair& pair) { return pair.target == targetBone; });
    if (sourceBone.empty())
    {
        if (it != bones.end())
            bones.erase(it);
        return;
    }
    if (it != bones.end())
        it->source = sourceBone;
    else
        bones.push_back({sourceBone, targetBone});
}

std::string SerializeRetargetMap(const RetargetMapAsset& asset)
{
    serialization::JsonWriter w;
    w.BeginObject();
    w.WriteInt("kromretarget", 1);
    w.WriteString("source", asset.source);
    w.WriteString("hips", asset.hips);
    w.BeginArray("bones");
    for (const RetargetBonePair& pair : asset.bones)
    {
        w.BeginObject();
        w.WriteString("source", pair.source);
        w.WriteString("target", pair.target);
        w.EndObject();
    }
    w.EndArray();
    w.EndObject();
    return w.GetString();
}

bool ParseRetargetMap(const std::string& json, RetargetMapAsset& out, std::string* error)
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
    const auto* version = root.Get("kromretarget");
    if (!version || !version->IsNumber())
        return fail("missing \"kromretarget\"");
    if (version->AsInt() != 1)
        return fail("unsupported version " + std::to_string(version->AsInt()));

    const auto text = [](const serialization::JsonValue& object, const char* key) {
        const auto* value = object.Get(key);
        return value && value->IsString() ? value->AsString() : std::string{};
    };
    RetargetMapAsset asset;
    asset.source = text(root, "source");
    asset.hips = text(root, "hips");
    if (const auto* bones = root.Get("bones"); bones && bones->IsArray())
        for (const auto& item : bones->arrayVal)
        {
            if (!item.IsObject())
                continue;
            // A target bone can follow one source bone only: the first pair counts.
            const std::string target = text(item, "target");
            if (!target.empty() && asset.SourceOf(target).empty())
                asset.SetPair(target, text(item, "source"));
        }
    out = std::move(asset);
    return true;
}

bool LoadRetargetMap(const std::filesystem::path& file, RetargetMapAsset& out, std::string* error)
{
    engine::platform::AssetInput in(file, std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (source.empty())
    {
        if (error)
            *error = "file missing or empty";
        return false;
    }
    return ParseRetargetMap(source, out, error);
}

bool SaveRetargetMap(const std::filesystem::path& file, const RetargetMapAsset& asset)
{
    return WriteTextFileAtomically(file, SerializeRetargetMap(asset));
}

std::string RetargetSourceSkeletonPath(const RetargetMapAsset& asset)
{
    return asset.source.empty() ? std::string{} : asset.source + "#skeleton/0";
}

// =============================================================================
// Skeleton helpers
// =============================================================================

namespace {

int32_t FindBone(const assets::SkeletonAsset& skeleton, std::string_view name) noexcept
{
    if (name.empty())
        return -1;
    for (size_t i = 0; i < skeleton.bones.size(); ++i)
        if (skeleton.bones[i].name == name)
            return static_cast<int32_t>(i);
    return -1;
}

int32_t ParentOf(const assets::SkeletonAsset& skeleton, int32_t bone) noexcept
{
    const int32_t parent = skeleton.bones[static_cast<size_t>(bone)].parentIndex;
    // Parents come first (SkeletonPoseEvaluator relies on it); anything else counts as a root.
    return parent >= 0 && parent < bone ? parent : -1;
}

bool IsBelow(const assets::SkeletonAsset& skeleton, int32_t bone, int32_t ancestor) noexcept
{
    for (int32_t b = ParentOf(skeleton, bone); b >= 0; b = ParentOf(skeleton, b))
        if (b == ancestor)
            return true;
    return false;
}

// Target bone index -> source bone index (-1 without a pair both skeletons know).
std::vector<int32_t> ResolvePairs(const RetargetMapAsset& map, const assets::SkeletonAsset& source,
                                  const assets::SkeletonAsset& target)
{
    std::vector<int32_t> sourceOf(target.bones.size(), -1);
    for (const RetargetBonePair& pair : map.bones)
    {
        const int32_t t = FindBone(target, pair.target);
        const int32_t s = FindBone(source, pair.source);
        if (t >= 0 && s >= 0 && sourceOf[static_cast<size_t>(t)] < 0)
            sourceOf[static_cast<size_t>(t)] = s;
    }
    return sourceOf;
}

// The paired bones right below `bone`: the first one on every way down.
void MappedBelow(const assets::SkeletonAsset& skeleton, const std::vector<int32_t>& sourceOf, int32_t bone,
                 std::vector<int32_t>& out)
{
    for (size_t c = static_cast<size_t>(bone) + 1u; c < skeleton.bones.size(); ++c)
    {
        if (sourceOf[c] < 0)
            continue;
        // Paired, below `bone`, and no paired bone between them.
        bool direct = false;
        for (int32_t b = ParentOf(skeleton, static_cast<int32_t>(c)); b >= 0; b = ParentOf(skeleton, b))
        {
            if (b == bone)
            {
                direct = true;
                break;
            }
            if (sourceOf[static_cast<size_t>(b)] >= 0)
                break;
        }
        if (direct)
            out.push_back(static_cast<int32_t>(c));
    }
}

// --- Bone names ---------------------------------------------------------------

struct BoneKey
{
    char        side = 0;   // 'L', 'R' or 0
    std::string base;

    bool operator==(const BoneKey&) const = default;
};

BoneKey KeyOf(std::string_view name)
{
    if (const size_t prefix = name.find_last_of(":|"); prefix != std::string_view::npos)
        name.remove_prefix(prefix + 1u);
    // Words: split at separators, at aB and between letters and digits.
    std::vector<std::string> words;
    std::string word;
    const auto flush = [&]() {
        if (!word.empty())
            words.push_back(std::move(word));
        word.clear();
    };
    char previous = 0;
    for (const char raw : name)
    {
        const unsigned char ch = static_cast<unsigned char>(raw);
        if (!std::isalnum(ch))
        {
            flush();
            previous = 0;
            continue;
        }
        const unsigned char before = static_cast<unsigned char>(previous);
        if (previous != 0 && ((std::islower(before) && std::isupper(ch)) || (std::isdigit(before) != 0) != (std::isdigit(ch) != 0)))
            flush();
        word.push_back(static_cast<char>(std::tolower(ch)));
        previous = raw;
    }
    flush();

    BoneKey key;
    static const char* const kNoise[] = {"mixamorig", "bip", "bip01", "bip001", "armature", "skeleton", "joint", "jnt", "bone", "def"};
    for (std::string& w : words)
    {
        if (w == "left" || w == "l")
        {
            key.side = 'L';
            continue;
        }
        if (w == "right" || w == "r")
        {
            key.side = 'R';
            continue;
        }
        if (std::any_of(std::begin(kNoise), std::end(kNoise), [&](const char* noise) { return w == noise; }))
            continue;
        if (std::isdigit(static_cast<unsigned char>(w.front())))
            w.erase(0, std::min(w.find_first_not_of('0'), w.size() - 1u));   // 01 = 1
        key.base += w;
    }
    static const struct { const char* name; const char* same; } kSame[] = {
        {"pelvis", "hips"},   {"hip", "hips"},          {"thigh", "upleg"},    {"upperleg", "upleg"},
        {"calf", "leg"},      {"shin", "leg"},          {"lowerleg", "leg"},   {"clavicle", "shoulder"},
        {"upperarm", "arm"},  {"lowerarm", "forearm"},  {"ball", "toebase"},   {"toe", "toebase"},
        {"toes", "toebase"},
    };
    for (const auto& entry : kSame)
        if (key.base == entry.name)
        {
            key.base = entry.same;
            break;
        }
    return key;
}

// --- Poses in model space -------------------------------------------------------

math::Vec3 OriginOf(const math::Mat4& m) noexcept
{
    return m.TransformPoint(math::Vec3::Zero());
}

// Rotation of a transform, scale left out.
math::Quat RotationOf(const math::Mat4& m) noexcept
{
    math::Vec3 x = m.TransformDirection({1.f, 0.f, 0.f}).Normalized();
    math::Vec3 y = m.TransformDirection({0.f, 1.f, 0.f}).Normalized();
    math::Vec3 z = math::Vec3::Cross(x, y).Normalized();
    if (x.LengthSq() < 0.5f || z.LengthSq() < 0.5f)
        return math::Quat::Identity();
    y = math::Vec3::Cross(z, x);
    const float trace = x.x + y.y + z.z;
    math::Quat q;
    if (trace > 0.f)
    {
        const float s = std::sqrt(trace + 1.f) * 2.f;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s};
    }
    else if (x.x > y.y && x.x > z.z)
    {
        const float s = std::sqrt(1.f + x.x - y.y - z.z) * 2.f;
        q = {0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    }
    else if (y.y > z.z)
    {
        const float s = std::sqrt(1.f + y.y - x.x - z.z) * 2.f;
        q = {(y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s};
    }
    else
    {
        const float s = std::sqrt(1.f + z.z - x.x - y.y) * 2.f;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s};
    }
    return q.Normalized();
}

// The shortest turn that brings direction `from` onto `to` (both unit).
math::Quat TurnBetween(const math::Vec3& from, const math::Vec3& to) noexcept
{
    const float d = math::Vec3::Dot(from, to);
    if (d > 0.999999f)
        return math::Quat::Identity();
    if (d < -0.999999f)
    {
        math::Vec3 axis = math::Vec3::Cross(from, {1.f, 0.f, 0.f});
        if (axis.LengthSq() < 1e-6f)
            axis = math::Vec3::Cross(from, {0.f, 1.f, 0.f});
        axis = axis.Normalized();
        return {axis.x, axis.y, axis.z, 0.f};
    }
    const math::Vec3 axis = math::Vec3::Cross(from, to);
    return math::Quat{axis.x, axis.y, axis.z, 1.f + d}.Normalized();
}

struct ModelPose
{
    std::vector<math::Mat4> matrix;     // bone -> model space
    std::vector<math::Quat> rotation;   // the same without scale
};

void ToModelSpace(const assets::SkeletonAsset& skeleton, const math::Quat& rootRotation, const std::vector<BonePose>& local,
                  ModelPose& out)
{
    const size_t count = skeleton.bones.size();
    out.matrix.resize(count);
    out.rotation.resize(count);
    for (size_t i = 0; i < count; ++i)
    {
        const int32_t parent = ParentOf(skeleton, static_cast<int32_t>(i));
        const BonePose& pose = local[i];
        out.matrix[i] = (parent >= 0 ? out.matrix[static_cast<size_t>(parent)] : skeleton.modelSpace) *
                        math::Mat4::TRS(pose.position, pose.rotation, pose.scale);
        out.rotation[i] = ((parent >= 0 ? out.rotation[static_cast<size_t>(parent)] : rootRotation) * pose.rotation).Normalized();
    }
}

// The channels of a clip per bone of `skeleton`: by the channel's bone name, a
// channel without a name by its index.
std::vector<std::vector<const assets::AnimationChannel*>> ChannelsPerBone(const assets::AnimationClip& clip,
                                                                         const assets::SkeletonAsset& skeleton)
{
    std::vector<std::vector<const assets::AnimationChannel*>> perBone(skeleton.bones.size());
    for (const assets::AnimationChannel& ch : clip.channels)
    {
        if (ch.times.empty() || (ch.vec3Values.empty() && ch.quatValues.empty()))
            continue;
        int32_t bone = ch.targetName.empty() ? ch.targetIndex : FindBone(skeleton, ch.targetName);
        if (bone >= 0 && static_cast<size_t>(bone) < perBone.size())
            perBone[static_cast<size_t>(bone)].push_back(&ch);
    }
    return perBone;
}

// Key times of the converted clip: every key of the source, and no gap longer
// than a thirtieth of a second (a turn mixes differently in model space than in
// the bone's own, so long gaps are filled).
std::vector<float> ConversionTimes(const assets::AnimationClip& clip)
{
    std::vector<float> times;
    for (const assets::AnimationChannel& ch : clip.channels)
        times.insert(times.end(), ch.times.begin(), ch.times.end());
    times.push_back(0.f);
    if (clip.duration > 0.f)
        times.push_back(clip.duration);
    const float end = std::max(clip.duration, 0.f);
    for (float& t : times)
        t = std::isfinite(t) ? std::clamp(t, 0.f, end) : 0.f;
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end(), [](float a, float b) { return b - a < 1e-5f; }), times.end());

    constexpr float kStep = 1.f / 30.f;
    std::vector<float> filled;
    filled.reserve(times.size());
    for (size_t i = 0; i < times.size(); ++i)
    {
        if (i > 0)
        {
            const float gap = times[i] - times[i - 1u];
            const int parts = static_cast<int>(std::ceil(gap / kStep - 1e-3f));
            for (int p = 1; p < parts; ++p)
                filled.push_back(times[i - 1u] + gap * static_cast<float>(p) / static_cast<float>(parts));
        }
        filled.push_back(times[i]);
    }
    return filled;
}

} // namespace

// =============================================================================
// Auto map, problems
// =============================================================================

void AutoMapRetargetBones(const assets::SkeletonAsset& source, const assets::SkeletonAsset& target, RetargetMapAsset& map)
{
    std::vector<BoneKey> sourceKeys(source.bones.size());
    for (size_t s = 0; s < source.bones.size(); ++s)
        sourceKeys[s] = KeyOf(source.bones[s].name);
    std::vector<uint8_t> used(source.bones.size(), 0u);

    map.bones.clear();
    std::string hips;
    for (const assets::Bone& bone : target.bones)
    {
        const BoneKey key = KeyOf(bone.name);
        if (key.base.empty())
            continue;
        for (size_t s = 0; s < sourceKeys.size(); ++s)
            if (!used[s] && sourceKeys[s] == key)
            {
                used[s] = 1u;
                map.bones.push_back({source.bones[s].name, bone.name});
                if (hips.empty() && key.side == 0 && key.base == "hips")
                    hips = bone.name;
                break;
            }
    }
    if (!map.hips.empty() && !map.SourceOf(map.hips).empty())
        return;
    map.hips = hips;
    if (!map.hips.empty())
        return;
    // No bone called hips: the highest paired bone the body branches from.
    const std::vector<int32_t> sourceOf = ResolvePairs(map, source, target);
    std::vector<int32_t> below;
    for (size_t t = 0; t < target.bones.size() && map.hips.empty(); ++t)
    {
        if (sourceOf[t] < 0)
            continue;
        below.clear();
        MappedBelow(target, sourceOf, static_cast<int32_t>(t), below);
        if (below.size() >= 2u)
            map.hips = target.bones[t].name;
    }
}

int32_t FindBoneByRole(const assets::SkeletonAsset& skeleton, std::string_view role, char side)
{
    for (size_t b = 0; b < skeleton.bones.size(); ++b)
        if (const BoneKey key = KeyOf(skeleton.bones[b].name); key.side == side && key.base == role)
            return static_cast<int32_t>(b);
    return -1;
}

std::vector<std::string> RetargetMapProblems(const RetargetMapAsset& map, const assets::SkeletonAsset* source,
                                             const assets::SkeletonAsset& target)
{
    std::vector<std::string> problems;
    if (map.source.empty())
        problems.push_back("no source model set");
    else if (!source)
        problems.push_back("source model '" + map.source + "' has no skeleton or could not be read");
    size_t paired = 0;
    for (const RetargetBonePair& pair : map.bones)
    {
        const bool knownTarget = FindBone(target, pair.target) >= 0;
        const bool knownSource = !source || FindBone(*source, pair.source) >= 0;
        if (!knownTarget)
            problems.push_back("the figure has no bone '" + pair.target + "'");
        if (!knownSource)
            problems.push_back("the source model has no bone '" + pair.source + "'");
        if (knownTarget && knownSource)
            ++paired;
    }
    if (paired == 0u)
        problems.push_back("no bones are paired");
    if (map.hips.empty())
        problems.push_back("no hips bone set: the figure does not take over the movement of the hips");
    else if (map.SourceOf(map.hips).empty())
        problems.push_back("the hips bone '" + map.hips + "' is not paired with a source bone");
    return problems;
}

// =============================================================================
// Conversion
// =============================================================================

bool ClipNeedsRetarget(const assets::AnimationClip& clip, const assets::SkeletonAsset& source, const assets::SkeletonAsset& target)
{
    size_t inSource = 0, inTarget = 0;
    for (const assets::AnimationChannel& ch : clip.channels)
    {
        if (ch.targetName.empty())
            continue;
        inSource += FindBone(source, ch.targetName) >= 0 ? 1u : 0u;
        inTarget += FindBone(target, ch.targetName) >= 0 ? 1u : 0u;
    }
    return inSource > inTarget;
}

assets::AnimationClip RetargetClip(const assets::AnimationClip& clip, const assets::SkeletonAsset& source,
                                   const assets::SkeletonAsset& target, const RetargetMapAsset& map)
{
    using engine::animation::SkeletonPoseEvaluator;

    assets::AnimationClip out;
    static_cast<assets::AssetBase&>(out) = clip;
    out.name = clip.name;
    out.duration = clip.duration;
    out.looping = clip.looping;
    out.events = clip.events;
    out.rootMotion = clip.rootMotion;

    const size_t targetCount = target.bones.size();
    const std::vector<int32_t> sourceOf = ResolvePairs(map, source, target);
    const std::vector<BonePose> sourceRest = SkeletonPoseEvaluator::RestPose(source);
    const std::vector<BonePose> targetRest = SkeletonPoseEvaluator::RestPose(target);
    const math::Quat sourceRoot = RotationOf(source.modelSpace);
    const math::Quat targetRoot = RotationOf(target.modelSpace);

    ModelPose sourceStart;
    ToModelSpace(source, sourceRoot, sourceRest, sourceStart);

    // --- The figure's start pose: its rest pose, bones aligned with the source's ---
    std::vector<BonePose> startLocal = targetRest;
    ModelPose targetStart;
    std::vector<int32_t> below;
    for (size_t t = 0; t < targetCount; ++t)
    {
        const int32_t s = sourceOf[t];
        if (s < 0)
            continue;
        below.clear();
        MappedBelow(target, sourceOf, static_cast<int32_t>(t), below);
        // One bone to point at, and the source has it below the paired bone too.
        if (below.size() != 1u || !IsBelow(source, sourceOf[static_cast<size_t>(below.front())], s))
            continue;
        ToModelSpace(target, targetRoot, startLocal, targetStart);
        const math::Vec3 targetDirection =
            (OriginOf(targetStart.matrix[static_cast<size_t>(below.front())]) - OriginOf(targetStart.matrix[t])).Normalized();
        const math::Vec3 sourceDirection =
            (OriginOf(sourceStart.matrix[static_cast<size_t>(sourceOf[static_cast<size_t>(below.front())])]) -
             OriginOf(sourceStart.matrix[static_cast<size_t>(s)])).Normalized();
        if (targetDirection.LengthSq() < 0.5f || sourceDirection.LengthSq() < 0.5f)
            continue;
        const int32_t parent = ParentOf(target, static_cast<int32_t>(t));
        const math::Quat parentRotation = parent >= 0 ? targetStart.rotation[static_cast<size_t>(parent)] : targetRoot;
        startLocal[t].rotation =
            (parentRotation.Conjugate() * TurnBetween(targetDirection, sourceDirection) * targetStart.rotation[t]).Normalized();
    }
    ToModelSpace(target, targetRoot, startLocal, targetStart);

    // --- Which bones take over movement -------------------------------------------
    const std::vector<std::vector<const assets::AnimationChannel*>> sourceChannels = ChannelsPerBone(clip, source);
    const int32_t hips = [&]() {
        const int32_t bone = FindBone(target, map.hips);
        return bone >= 0 && sourceOf[static_cast<size_t>(bone)] >= 0 ? bone : -1;
    }();
    // The root motion bone of the clip on its own skeleton, and the figure's bone paired with it.
    int32_t rootMotionBone = -1;
    if (clip.rootMotion.enabled)
    {
        int32_t sourceBone = FindBone(source, clip.rootMotion.bone);
        if (clip.rootMotion.bone.empty())
        {
            const auto movesBone = [&](size_t b) {
                return std::any_of(sourceChannels[b].begin(), sourceChannels[b].end(), [](const assets::AnimationChannel* ch) {
                    return ch->property == assets::AnimationTargetProperty::Translation;
                });
            };
            for (size_t b = 0; b < source.bones.size() && sourceBone < 0; ++b)
                if (ParentOf(source, static_cast<int32_t>(b)) < 0 && movesBone(b))
                    sourceBone = static_cast<int32_t>(b);
            for (size_t b = 0; b < source.bones.size() && sourceBone < 0; ++b)
                if (ParentOf(source, static_cast<int32_t>(b)) < 0)
                    sourceBone = static_cast<int32_t>(b);
        }
        for (size_t t = 0; t < targetCount && rootMotionBone < 0 && sourceBone >= 0; ++t)
            if (sourceOf[t] == sourceBone)
                rootMotionBone = static_cast<int32_t>(t);
        if (rootMotionBone >= 0)
            out.rootMotion.bone = target.bones[static_cast<size_t>(rootMotionBone)].name;
        else
            out.rootMotion.enabled = false;   // nothing on the figure follows that bone
    }
    std::vector<uint8_t> moves(targetCount, 0u);
    for (size_t t = 0; t < targetCount; ++t)
        moves[t] = sourceOf[t] >= 0 && (static_cast<int32_t>(t) == hips || static_cast<int32_t>(t) == rootMotionBone ||
                                        (hips >= 0 && IsBelow(target, hips, static_cast<int32_t>(t))))
                       ? 1u : 0u;

    // Movement scales with the height of the hips over the ground (model space, Y up).
    float scale = 1.f;
    if (hips >= 0)
    {
        const float targetHeight = OriginOf(targetStart.matrix[static_cast<size_t>(hips)]).y;
        const float sourceHeight = OriginOf(sourceStart.matrix[static_cast<size_t>(sourceOf[static_cast<size_t>(hips)])]).y;
        if (targetHeight > 1e-4f && sourceHeight > 1e-4f)
            scale = targetHeight / sourceHeight;
    }

    // --- Channels of the figure ----------------------------------------------------
    const std::vector<float> times = ConversionTimes(clip);
    std::vector<int32_t> rotationChannel(targetCount, -1), positionChannel(targetCount, -1);
    const auto addChannel = [&](size_t bone, assets::AnimationTargetProperty property, size_t keys) {
        assets::AnimationChannel ch;
        ch.targetName = target.bones[bone].name;
        ch.targetIndex = static_cast<int32_t>(bone);
        ch.property = property;
        ch.interpolation = assets::AnimationInterpolation::Linear;
        ch.times.reserve(keys);
        if (property == assets::AnimationTargetProperty::Rotation)
            ch.quatValues.reserve(keys);
        else
            ch.vec3Values.reserve(keys);
        out.channels.push_back(std::move(ch));
        return static_cast<int32_t>(out.channels.size() - 1u);
    };
    for (size_t t = 0; t < targetCount; ++t)
    {
        if (sourceOf[t] < 0)
            continue;
        rotationChannel[t] = addChannel(t, assets::AnimationTargetProperty::Rotation, times.size());
        if (moves[t])
            positionChannel[t] = addChannel(t, assets::AnimationTargetProperty::Translation, times.size());
    }

    std::vector<BonePose> sourceLocal;
    ModelPose sourceNow;
    std::vector<math::Mat4> targetMatrix(targetCount);
    std::vector<math::Quat> targetRotation(targetCount);
    for (const float time : times)
    {
        sourceLocal = sourceRest;
        for (size_t b = 0; b < sourceChannels.size(); ++b)
            for (const assets::AnimationChannel* ch : sourceChannels[b])
                (void)engine::animation::EvaluateChannel(*ch, time, sourceLocal[b].position, sourceLocal[b].rotation,
                                                         sourceLocal[b].scale);
        ToModelSpace(source, sourceRoot, sourceLocal, sourceNow);

        for (size_t t = 0; t < targetCount; ++t)
        {
            const int32_t parent = ParentOf(target, static_cast<int32_t>(t));
            const math::Mat4& parentMatrix = parent >= 0 ? targetMatrix[static_cast<size_t>(parent)] : target.modelSpace;
            const math::Quat parentRotation = parent >= 0 ? targetRotation[static_cast<size_t>(parent)] : targetRoot;
            BonePose local = targetRest[t];
            if (const int32_t s = sourceOf[t]; s >= 0)
            {
                const size_t si = static_cast<size_t>(s);
                const math::Quat turn = sourceNow.rotation[si] * sourceStart.rotation[si].Conjugate();
                local.rotation = (parentRotation.Conjugate() * turn * targetStart.rotation[t]).Normalized();
                assets::AnimationChannel& rotation = out.channels[static_cast<size_t>(rotationChannel[t])];
                // Neighbouring keys on the same side of the quaternion sphere.
                if (!rotation.quatValues.empty())
                {
                    const math::Quat& last = rotation.quatValues.back();
                    if (last.x * local.rotation.x + last.y * local.rotation.y + last.z * local.rotation.z +
                            last.w * local.rotation.w < 0.f)
                        local.rotation = {-local.rotation.x, -local.rotation.y, -local.rotation.z, -local.rotation.w};
                }
                rotation.times.push_back(time);
                rotation.quatValues.push_back(local.rotation);
                if (moves[t])
                {
                    const math::Vec3 place = OriginOf(targetStart.matrix[t]) +
                                             (OriginOf(sourceNow.matrix[si]) - OriginOf(sourceStart.matrix[si])) * scale;
                    local.position = parentMatrix.Inverse().TransformPoint(place);
                    assets::AnimationChannel& position = out.channels[static_cast<size_t>(positionChannel[t])];
                    position.times.push_back(time);
                    position.vec3Values.push_back(local.position);
                }
            }
            targetMatrix[t] = parentMatrix * math::Mat4::TRS(local.position, local.rotation, local.scale);
            targetRotation[t] = (parentRotation * local.rotation).Normalized();
        }
    }

    // Root motion reads the bones above its bone from the clip (a bone without a
    // channel counts as untransformed there): give them their rest values.
    if (rootMotionBone >= 0)
    {
        const auto constant = [&](size_t bone, assets::AnimationTargetProperty property) {
            assets::AnimationChannel& ch = out.channels[static_cast<size_t>(addChannel(bone, property, 1u))];
            ch.times.push_back(0.f);
            if (property == assets::AnimationTargetProperty::Rotation)
                ch.quatValues.push_back(targetRest[bone].rotation);
            else
                ch.vec3Values.push_back(property == assets::AnimationTargetProperty::Translation ? targetRest[bone].position
                                                                                                 : targetRest[bone].scale);
        };
        for (int32_t b = ParentOf(target, rootMotionBone); b >= 0; b = ParentOf(target, b))
        {
            const size_t bone = static_cast<size_t>(b);
            if (rotationChannel[bone] < 0)
                constant(bone, assets::AnimationTargetProperty::Rotation);
            if (positionChannel[bone] < 0)
                constant(bone, assets::AnimationTargetProperty::Translation);
            constant(bone, assets::AnimationTargetProperty::Scale);
        }
    }
    return out;
}

// =============================================================================
// Library
// =============================================================================

void RetargetMapLibrary::SetAssetRoot(const std::filesystem::path& assetRoot)
{
    if (assetRoot != m_assetRoot)
        m_entries.clear();
    m_assetRoot = assetRoot;
}

void RetargetMapLibrary::Clear()
{
    m_entries.clear();
}

std::shared_ptr<const RetargetMapAsset> RetargetMapLibrary::Get(const std::string& assetPath)
{
    if (assetPath.empty())
        return nullptr;
    Entry& entry = m_entries[assetPath];
    const auto now = std::chrono::steady_clock::now();
    if (entry.fromMemory || (entry.loaded && now - entry.checked < std::chrono::milliseconds(500)))
        return entry.map;
    entry.checked = now;
    const std::filesystem::path path = m_assetRoot / PathFromUtf8(assetPath);
    std::error_code ec;
    const auto stamp = engine::platform::AssetTime(path, ec);
    if (entry.loaded && stamp == entry.stamp)
        return entry.map;
    entry.stamp = ec ? std::filesystem::file_time_type{} : stamp;
    entry.loaded = true;

    RetargetMapAsset asset;
    std::string error;
    if (!LoadRetargetMap(path, asset, &error))
    {
        if (!entry.failed)
            Debug::LogWarning("RetargetMap: could not read '%s': %s", assetPath.c_str(), error.c_str());
        entry.failed = true;
        entry.map = nullptr;
        return nullptr;
    }
    entry.failed = false;
    // Unchanged content keeps the pointer: figures convert their clips again only for a real change.
    if (!entry.map || !(*entry.map == asset))
        entry.map = std::make_shared<const RetargetMapAsset>(std::move(asset));
    return entry.map;
}

void RetargetMapLibrary::Set(const std::string& assetPath, const RetargetMapAsset& asset)
{
    Entry& entry = m_entries[assetPath];
    if (!entry.map || !(*entry.map == asset))
        entry.map = std::make_shared<const RetargetMapAsset>(asset);
    entry.failed = false;
    entry.fromMemory = true;
}

} // namespace engine::addons::animation
