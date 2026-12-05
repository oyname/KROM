// =============================================================================
// KROM Engine - tests/test_animation.cpp
// Tests für AnimationEvaluator, AnimationSampler und SkeletonPoseEvaluator.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/animation/AnimationComponents.hpp"
#include "addons/animation/AnimationSystem.hpp"
#include "addons/animation/AnimationScriptService.hpp"
#include "addons/mesh_renderer/MeshRendererSerialization.hpp"
#include "addons/script/IScriptContext.hpp"
#include "animation/AnimationClipEditing.hpp"
#include "animation/AnimationClipFile.hpp"
#include "animation/AnimationEvaluator.hpp"
#include "animation/AnimationSampler.hpp"
#include "animation/ModelClipSettings.hpp"
#include "animation/RootMotion.hpp"
#include "animation/SkeletonPoseEvaluator.hpp"
#include "assets/AssetRegistry.hpp"
#include "assets/AnimationClip.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "scene/TransformSystem.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>

using namespace engine;
using namespace engine::assets;
using namespace engine::animation;

namespace {

[[nodiscard]] bool Near(float a, float b, float eps = 1e-5f) noexcept
{
    return std::fabs(a - b) <= eps;
}

[[nodiscard]] bool NearVec3(const math::Vec3& a, const math::Vec3& b, float eps = 1e-5f) noexcept
{
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
}

// ─── Clip-Fabrik-Funktionen ──────────────────────────────────────────────────

// Zwei Bones (Indizes 5 und 9), je separate T/R/S-Channels, LINEAR.
[[nodiscard]] AnimationClip MakeLinearClip()
{
    AnimationClip clip;
    clip.name     = "Linear";
    clip.duration = 2.f;
    clip.looping  = true;

    // Bone 5 – Translation
    {
        AnimationChannel ch;
        ch.targetIndex   = 5;
        ch.targetName    = "bone5";
        ch.property      = AnimationTargetProperty::Translation;
        ch.interpolation = AnimationInterpolation::Linear;
        ch.times         = { 0.f, 2.f };
        ch.vec3Values    = { {0.f,0.f,0.f}, {2.f,4.f,6.f} };
        clip.channels.push_back(ch);
    }
    // Bone 5 – Rotation
    {
        AnimationChannel ch;
        ch.targetIndex   = 5;
        ch.targetName    = "bone5";
        ch.property      = AnimationTargetProperty::Rotation;
        ch.interpolation = AnimationInterpolation::Linear;
        ch.times         = { 0.f, 2.f };
        ch.quatValues    = { math::Quat::Identity(),
                             math::Quat::FromAxisAngleDeg(math::Vec3::Up(), 90.f) };
        clip.channels.push_back(ch);
    }
    // Bone 5 – Scale
    {
        AnimationChannel ch;
        ch.targetIndex   = 5;
        ch.targetName    = "bone5";
        ch.property      = AnimationTargetProperty::Scale;
        ch.interpolation = AnimationInterpolation::Linear;
        ch.times         = { 0.f, 2.f };
        ch.vec3Values    = { {1.f,1.f,1.f}, {3.f,3.f,3.f} };
        clip.channels.push_back(ch);
    }
    // Bone 9 – Translation (nur ein Keyframe)
    {
        AnimationChannel ch;
        ch.targetIndex   = 9;
        ch.targetName    = "bone9";
        ch.property      = AnimationTargetProperty::Translation;
        ch.interpolation = AnimationInterpolation::Linear;
        ch.times         = { 1.f };
        ch.vec3Values    = { {7.f,8.f,9.f} };
        clip.channels.push_back(ch);
    }
    return clip;
}

} // namespace

// =============================================================================
// LINEAR-Interpolation
// =============================================================================

static void TestLinearInterpolation(test::TestContext& ctx)
{
    const AnimationClip clip   = MakeLinearClip();
    const auto          poses  = AnimationSampler::SampleForSkeleton(clip, 1.f, 10u);

    CHECK_EQ(ctx, poses.size(), 10u);

    // Bone 5 bei t=1 → Mitte zwischen Keyframe 0 und 2
    CHECK(ctx, Near(poses[5].position.x, 1.f));
    CHECK(ctx, Near(poses[5].position.y, 2.f));
    CHECK(ctx, Near(poses[5].position.z, 3.f));
    CHECK(ctx, Near(poses[5].scale.x,    2.f));
    CHECK(ctx, Near(poses[5].scale.y,    2.f));
    CHECK(ctx, Near(poses[5].scale.z,    2.f));
    CHECK(ctx, Near(poses[5].rotation.LengthSq(), 1.f));  // normalisiert

    // Bone 9 – einziger Keyframe, immer dieser Wert
    CHECK(ctx, Near(poses[9].position.x, 7.f));
    CHECK(ctx, Near(poses[9].position.y, 8.f));
    CHECK(ctx, Near(poses[9].position.z, 9.f));
}

// =============================================================================
// Looping und Clamping
// =============================================================================

static void TestLoopingAndClamping(test::TestContext& ctx)
{
    AnimationClip clip = MakeLinearClip();  // duration=2

    // Looping: t=3 ≡ t=1
    clip.looping = true;
    {
        const auto poses = AnimationSampler::SampleForSkeleton(clip, 3.f, 10u);
        CHECK(ctx, Near(poses[5].position.x, 1.f));
        CHECK(ctx, Near(poses[5].position.y, 2.f));
    }

    // Non-looping: t=9 → geklammert auf 2 (letzter Keyframe)
    clip.looping = false;
    {
        const auto poses = AnimationSampler::SampleForSkeleton(clip, 9.f, 10u);
        CHECK(ctx, Near(poses[5].position.x, 2.f));
        CHECK(ctx, Near(poses[5].position.y, 4.f));
        CHECK(ctx, Near(poses[5].position.z, 6.f));
    }

    // Non-looping: t<0 → erster Keyframe
    {
        const auto poses = AnimationSampler::SampleForSkeleton(clip, -1.f, 10u);
        CHECK(ctx, Near(poses[5].position.x, 0.f));
    }
}

// =============================================================================
// Randfall: leerer Channel → Rest-Pose
// =============================================================================

static void TestEmptyChannelReturnsRestPose(test::TestContext& ctx)
{
    AnimationClip clip;
    clip.duration = 1.f;
    clip.looping  = false;

    AnimationChannel ch;
    ch.targetIndex   = 0;
    ch.property      = AnimationTargetProperty::Translation;
    ch.interpolation = AnimationInterpolation::Linear;
    // times und vec3Values leer → Channel wird ignoriert
    clip.channels.push_back(ch);

    const auto poses = AnimationSampler::SampleForSkeleton(clip, 0.5f, 1u);
    CHECK(ctx, Near(poses[0].position.x, 0.f));
    CHECK(ctx, Near(poses[0].position.y, 0.f));
    CHECK(ctx, Near(poses[0].rotation.w, 1.f));
    CHECK(ctx, Near(poses[0].scale.x,    1.f));
}

// =============================================================================
// Rest pose of an imported rig whose root transform sits in the inverse bind
// matrices (Blender/Mixamo: armature scaled 0.01 and rotated): without a clip the
// palette must cancel it exactly like a clip holding the rest pose, and bones a
// clip does not animate keep their rest pose.
// =============================================================================

static void TestRestPoseOfScaledRig(test::TestContext& ctx)
{
    using engine::assets::SkeletonAsset;
    using engine::math::Mat4;
    using engine::math::Quat;
    using engine::math::Vec3;
    // Armature node (not a joint): scale 0.01, 90 degrees about X.
    const Mat4 armature = Mat4::TRS(Vec3::Zero(), Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, 90.f), {0.01f, 0.01f, 0.01f});
    SkeletonAsset skeleton;
    skeleton.bones.resize(2);
    skeleton.bones[0].name = "Hips";
    skeleton.bones[0].restPosition = {0.f, 0.f, 99.f};   // centimetres
    skeleton.bones[0].restRotation = Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, -90.f);
    skeleton.bones[1].name = "Spine";
    skeleton.bones[1].parentIndex = 0;
    skeleton.bones[1].restPosition = {0.f, 10.f, 0.f};
    // Inverse bind = inverse of the joint's world matrix including the armature.
    const Mat4 hipsLocal = Mat4::TRS(skeleton.bones[0].restPosition, skeleton.bones[0].restRotation, Vec3::One());
    const Mat4 spineLocal = Mat4::TRS(skeleton.bones[1].restPosition, Quat::Identity(), Vec3::One());
    skeleton.bones[0].inverseBindMatrix = (armature * hipsLocal).Inverse();
    skeleton.bones[1].inverseBindMatrix = (armature * hipsLocal * spineLocal).Inverse();

    const auto rest = SkeletonPoseEvaluator::RestPose(skeleton);
    CHECK(ctx, rest.size() == 2u && Near(rest[0].position.z, 99.f) && Near(rest[1].position.y, 10.f));
    const auto palette = SkeletonPoseEvaluator::Evaluate(skeleton, rest);
    // Each matrix is the inverse armature: with the mesh's world (armature) it
    // gives the mesh as modelled, 1:1.
    const Mat4 expected = armature.Inverse();
    bool cancels = palette.size() == 2u;
    for (const Mat4& m : palette)
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                cancels = cancels && std::fabs(m.m[c][r] - expected.m[c][r]) < 1e-2f;
    CHECK(ctx, cancels);
    const Mat4 drawn = armature * palette[1];
    CHECK(ctx, Near(drawn.m[0][0], 1.f, 1e-3f) && Near(drawn.m[1][1], 1.f, 1e-3f) && Near(drawn.m[2][2], 1.f, 1e-3f) &&
                   Near(drawn.m[3][1], 0.f, 1e-3f));

    // A clip that only moves the hips keeps the spine at rest.
    AnimationClip clip;
    clip.duration = 1.f;
    AnimationChannel ch;
    ch.targetIndex = 0;
    ch.property = AnimationTargetProperty::Translation;
    ch.interpolation = AnimationInterpolation::Linear;
    ch.times = {0.f, 1.f};
    ch.vec3Values = {{0.f, 0.f, 99.f}, {0.f, 0.f, 99.f}};
    clip.channels.push_back(ch);
    const auto sampled = AnimationSampler::SampleForSkeleton(clip, 0.5f, 2u, &rest);
    CHECK(ctx, Near(sampled[1].position.y, 10.f));
    CHECK(ctx, Near(sampled[0].rotation.x, rest[0].rotation.x) && Near(sampled[0].rotation.w, rest[0].rotation.w));
}

// =============================================================================
// STEP-Interpolation
// =============================================================================

static void TestStepInterpolation(test::TestContext& ctx)
{
    AnimationChannel ch;
    ch.targetIndex   = 0;
    ch.property      = AnimationTargetProperty::Translation;
    ch.interpolation = AnimationInterpolation::Step;
    ch.times         = { 0.f, 1.f, 2.f };
    ch.vec3Values    = { {0.f,0.f,0.f}, {10.f,10.f,10.f}, {20.f,20.f,20.f} };

    // Kurz vor 1.0 → noch Keyframe 0
    {
        const math::Vec3 v = SampleVec3(ch.times, ch.vec3Values, ch.interpolation, 0.99f);
        CHECK(ctx, Near(v.x, 0.f));
    }
    // Genau bei 1.0 → Keyframe 1
    {
        const math::Vec3 v = SampleVec3(ch.times, ch.vec3Values, ch.interpolation, 1.0f);
        CHECK(ctx, Near(v.x, 10.f));
    }
    // Zwischen 1 und 2 → immer noch Keyframe 1 (kein Blend)
    {
        const math::Vec3 v = SampleVec3(ch.times, ch.vec3Values, ch.interpolation, 1.5f);
        CHECK(ctx, Near(v.x, 10.f));
    }
}

// =============================================================================
// CUBICSPLINE-Interpolation — Hermite-Spline Mittelwert-Check
// =============================================================================

static void TestCubicSplineInterpolation(test::TestContext& ctx)
{
    // Zwei Keyframes bei t=0 und t=2, Werte 0 und 8.
    // In/Out-Tangenten = 0 → Hermite degeneriert zu sanfter Kurve.
    // Am Mittelpunkt (t=1, alpha=0.5): h00(0.5)=0.5, h01(0.5)=0.5 → Wert ≈ 4
    AnimationChannel ch;
    ch.targetIndex   = 0;
    ch.property      = AnimationTargetProperty::Translation;
    ch.interpolation = AnimationInterpolation::CubicSpline;
    ch.times         = { 0.f, 2.f };
    // Layout: [inTangent_0, value_0, outTangent_0, inTangent_1, value_1, outTangent_1]
    ch.vec3Values = {
        {0.f,0.f,0.f},  // in-tangent  key 0
        {0.f,0.f,0.f},  // value       key 0
        {0.f,0.f,0.f},  // out-tangent key 0
        {0.f,0.f,0.f},  // in-tangent  key 1
        {8.f,0.f,0.f},  // value       key 1
        {0.f,0.f,0.f},  // out-tangent key 1
    };

    const math::Vec3 v = SampleVec3(ch.times, ch.vec3Values, ch.interpolation, 1.f);
    // Hermite mit Null-Tangenten: 2t³-3t²+1 + (-2t³+3t²) = 0.5 + 0.5 = 1.0 am Mittelpunkt?
    // h00(0.5) = 2(0.125)-3(0.25)+1 = 0.25-0.75+1 = 0.5
    // h01(0.5) = -2(0.125)+3(0.25) = -0.25+0.75 = 0.5
    // Ergebnis = 0*0.5 + 8*0.5 = 4.0
    CHECK(ctx, Near(v.x, 4.f, 1e-4f));
}

// =============================================================================
// Quaternion SLERP — normalisierte Ausgabe
// =============================================================================

static void TestQuatSlerpNormalized(test::TestContext& ctx)
{
    AnimationChannel ch;
    ch.targetIndex   = 0;
    ch.property      = AnimationTargetProperty::Rotation;
    ch.interpolation = AnimationInterpolation::Linear;
    ch.times         = { 0.f, 1.f };
    ch.quatValues    = {
        math::Quat::Identity(),
        math::Quat::FromAxisAngleDeg(math::Vec3::Up(), 90.f),
    };

    for (float t : { 0.f, 0.25f, 0.5f, 0.75f, 1.f })
    {
        const math::Quat q = SampleQuat(ch.times, ch.quatValues, ch.interpolation, t);
        CHECK(ctx, Near(q.LengthSq(), 1.f, 1e-5f));
    }
}

// =============================================================================
// FindKeyframeIndex — Binärsuche Randwerte
// =============================================================================

static void TestFindKeyframeIndex(test::TestContext& ctx)
{
    const std::vector<float> times = { 0.f, 1.f, 2.f, 3.f };

    CHECK_EQ(ctx, FindKeyframeIndex(times, -1.f), size_t{0});
    CHECK_EQ(ctx, FindKeyframeIndex(times,  0.f), size_t{0});
    CHECK_EQ(ctx, FindKeyframeIndex(times,  0.5f), size_t{0});
    CHECK_EQ(ctx, FindKeyframeIndex(times,  1.0f), size_t{1});
    CHECK_EQ(ctx, FindKeyframeIndex(times,  2.5f), size_t{2});
    CHECK_EQ(ctx, FindKeyframeIndex(times,  3.f),  size_t{2});  // letzter gültiger Span
    CHECK_EQ(ctx, FindKeyframeIndex(times, 99.f),  size_t{2});
}

// =============================================================================
// NormalizeTime
// =============================================================================

static void TestNormalizeTime(test::TestContext& ctx)
{
    CHECK(ctx, Near(NormalizeTime( 0.5f, 2.f, false), 0.5f));
    CHECK(ctx, Near(NormalizeTime(-1.f,  2.f, false), 0.f));
    CHECK(ctx, Near(NormalizeTime( 3.f,  2.f, false), 2.f));

    CHECK(ctx, Near(NormalizeTime(2.5f, 2.f, true),  0.5f));
    CHECK(ctx, Near(NormalizeTime(4.f,  2.f, true),  0.f));
    CHECK(ctx, Near(NormalizeTime(0.f,  2.f, true),  0.f));
}

// =============================================================================
// SkeletonPoseEvaluator — Skelett-Hierarchie + Inverse-Bind-Matrizen
// =============================================================================

static void TestSkeletonPoseEvaluatorBuildsBonePalette(test::TestContext& ctx)
{
    SkeletonAsset skeleton;
    skeleton.bones.push_back({ "root",  -1, math::Mat4::Translation({ -1.f, 0.f, 0.f }) });
    skeleton.bones.push_back({ "child",  0, math::Mat4::Translation({  0.f,-2.f, 0.f }) });

    std::vector<BonePose> localPoses;
    localPoses.push_back({ {1.f,0.f,0.f}, math::Quat::Identity(), {1.f,1.f,1.f} });
    localPoses.push_back({ {0.f,2.f,0.f}, math::Quat::Identity(), {1.f,1.f,1.f} });

    const auto palette = SkeletonPoseEvaluator::Evaluate(skeleton, localPoses);

    CHECK_EQ(ctx, palette.size(), skeleton.bones.size());

    // Root: T=(1,0,0) * inverseBindMatrix T=(-1,0,0) → Ursprung bei (0,0,0)
    const math::Vec3 rootOrigin = palette[0].TransformPoint({0.f,0.f,0.f});
    CHECK(ctx, Near(rootOrigin.x, 0.f));
    CHECK(ctx, Near(rootOrigin.y, 0.f));
    CHECK(ctx, Near(rootOrigin.z, 0.f));

    // Child: World = Root_World * Child_Local = T(1,0,0) * T(0,2,0) = T(1,2,0)
    // Skin = World * inverseBindMatrix T(0,-2,0) = T(1,0,0)
    const math::Vec3 childOrigin = palette[1].TransformPoint({0.f,0.f,0.f});
    CHECK(ctx, Near(childOrigin.x, 1.f));
    CHECK(ctx, Near(childOrigin.y, 0.f));
    CHECK(ctx, Near(childOrigin.z, 0.f));
}

// =============================================================================
// AnimationPlayerComponent — Steuerung
// =============================================================================

static void TestAnimationPlayerComponentControl(test::TestContext& ctx)
{
    AnimationPlayerComponent player;
    player.currentTime = 1.f;

    player.Play();
    CHECK(ctx, player.playing);

    player.Pause();
    CHECK(ctx, !player.playing);
    CHECK(ctx, Near(player.currentTime, 1.f));  // Zeit bleibt stehen

    player.Stop();
    CHECK(ctx, !player.playing);
    CHECK(ctx, Near(player.currentTime, 0.f));  // auf Null zurück
    CHECK(ctx, player.bindingsDirty);            // Binding-Cache invalidiert

    player.Play();
    player.Rewind();
    CHECK(ctx, Near(player.currentTime, 0.f));
    CHECK(ctx, player.playing);
}

// =============================================================================
// AnimationSystem — non-looping rueckwaerts stoppt bei Zeit 0
// =============================================================================

static void TestAnimationSystemStopsReverseNonLoopingAtStart(test::TestContext& ctx)
{
    assets::AssetRegistry assets;
    auto clip = std::make_unique<AnimationClip>();
    clip->name = "ReverseNonLooping";
    clip->duration = 2.f;
    clip->looping = false;
    const AnimationHandle clipHandle =
        assets.animations.Add(std::move(clip));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);

    const EntityID entity = world.CreateEntity();
    AnimationPlayerComponent player;
    player.SetClip(clipHandle);
    player.currentTime = 0.25f;
    player.speed = -1.f;
    player.looping = false;
    player.Play();
    world.Add<AnimationPlayerComponent>(entity, player);

    engine::addons::animation::AnimationSystem system(assets);
    system.Update(world, 0.5f);

    const auto* updated = world.Get<AnimationPlayerComponent>(entity);
    CHECK(ctx, updated != nullptr);
    CHECK(ctx, updated && Near(updated->currentTime, 0.f));
    CHECK(ctx, updated && !updated->playing);
}


// =============================================================================
// Root motion
// =============================================================================

namespace {

// One root bone walking +2 m/s along `axis` in its own space, optionally turning
// `turnDeg` per second about `turnAxis`; one second, looping.
[[nodiscard]] AnimationClip MakeRootMotionClip(const math::Vec3& axis, float turnDeg = 0.f,
                                               const math::Vec3& turnAxis = {0.f, 1.f, 0.f})
{
    AnimationClip clip;
    clip.name = "Walk";
    clip.duration = 1.f;
    clip.looping = true;
    clip.rootMotion.enabled = true;
    AnimationChannel translation;
    translation.targetIndex = 0;
    translation.targetName = "Root";
    translation.property = AnimationTargetProperty::Translation;
    SetKey(translation, 0.f, math::Vec3{0.f, 0.f, 0.f}, {});
    SetKey(translation, 1.f, axis * 2.f, {});
    clip.channels.push_back(translation);
    if (turnDeg != 0.f)
    {
        AnimationChannel rotation;
        rotation.targetIndex = 0;
        rotation.targetName = "Root";
        rotation.property = AnimationTargetProperty::Rotation;
        for (int i = 0; i <= 4; ++i)
            SetKey(rotation, i * 0.25f, {}, math::Quat::FromAxisAngleDeg(turnAxis, turnDeg * i * 0.25f));
        clip.channels.push_back(rotation);
    }
    return clip;
}

[[nodiscard]] SkeletonAsset MakeOneBoneSkeleton()
{
    SkeletonAsset skeleton;
    skeleton.bones.push_back({"Root", -1, math::Mat4::Identity()});
    return skeleton;
}

} // namespace

static void TestRootMotionAcrossLoop(test::TestContext& ctx)
{
    const AnimationClip clip = MakeRootMotionClip({0.f, 0.f, 1.f});
    const SkeletonAsset skeleton = MakeOneBoneSkeleton();
    const int32_t bone = FindRootMotionBone(clip, skeleton);
    CHECK_EQ(ctx, bone, 0);
    const RootMotionSpace space = MakeRootMotionSpace(clip, skeleton, bone, math::Mat4::Identity(), math::Quat::Identity());

    // Inside one pass, across the loop point (no jump back), over several passes, backwards.
    CHECK(ctx, NearVec3(ComputeRootMotion(clip, bone, space, 1.f, true, 0.2f, 0.4f).position, {0.f, 0.f, 0.4f}, 1e-4f));
    CHECK(ctx, NearVec3(ComputeRootMotion(clip, bone, space, 1.f, true, 0.9f, 1.1f).position, {0.f, 0.f, 0.4f}, 1e-4f));
    CHECK(ctx, NearVec3(ComputeRootMotion(clip, bone, space, 1.f, true, 0.f, 2.5f).position, {0.f, 0.f, 5.f}, 1e-4f));
    CHECK(ctx, NearVec3(ComputeRootMotion(clip, bone, space, 1.f, true, 1.1f, 0.9f).position, {0.f, 0.f, -0.4f}, 1e-4f));
    // Not looping: holds at the end.
    CHECK(ctx, NearVec3(ComputeRootMotion(clip, bone, space, 1.f, false, 0.9f, 1.5f).position, {0.f, 0.f, 0.2f}, 1e-4f));

    // Frame by frame over 3 s sums up to the whole way.
    math::Vec3 sum{};
    for (int i = 0; i < 180; ++i)
        sum += ComputeRootMotion(clip, bone, space, 1.f, true, i / 60.f, (i + 1) / 60.f).position;
    CHECK(ctx, NearVec3(sum, {0.f, 0.f, 6.f}, 1e-3f));

    // The pose stays at the clip start.
    BonePose pose = SampleBonePose(clip, bone, 0.5f);
    CHECK(ctx, NearVec3(pose.position, {0.f, 0.f, 1.f}));
    RemoveRootMotion(clip, bone, space, pose);
    CHECK(ctx, NearVec3(pose.position, {0.f, 0.f, 0.f}));
}

static void TestRootMotionAxesAndSpace(test::TestContext& ctx)
{
    // A Z-up rig (glTF from Blender): the skin sits under a node turned -90 deg about X.
    // Bone +Y is forward (animator -Z), bone +Z is up (animator +Y).
    AnimationClip clip = MakeRootMotionClip(math::Vec3{0.f, 1.f, 1.f});
    const SkeletonAsset skeleton = MakeOneBoneSkeleton();
    const math::Quat zUp = math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, -90.f);
    const RootMotionSpace space = MakeRootMotionSpace(clip, skeleton, 0, math::Mat4::Rotation(zUp), zUp);
    RootMotionDelta d = ComputeRootMotion(clip, 0, space, 1.f, true, 0.f, 0.5f);
    CHECK(ctx, NearVec3(d.position, {0.f, 0.f, -1.f}, 1e-4f)); // vertical not extracted
    clip.rootMotion.vertical = true;
    d = ComputeRootMotion(clip, 0, space, 1.f, true, 0.f, 0.5f);
    CHECK(ctx, NearVec3(d.position, {0.f, 1.f, -1.f}, 1e-4f));
    clip.rootMotion.horizontal = false;
    d = ComputeRootMotion(clip, 0, space, 1.f, true, 0.f, 0.5f);
    CHECK(ctx, NearVec3(d.position, {0.f, 1.f, 0.f}, 1e-4f));
    // Vertical extracted, horizontal stays in the pose.
    BonePose pose = SampleBonePose(clip, 0, 0.5f);
    RemoveRootMotion(clip, 0, space, pose);
    CHECK(ctx, NearVec3(pose.position, {0.f, 1.f, 0.f}, 1e-4f));

    // Turning 90 deg per second while walking forward: yaw is extracted, the move
    // follows the heading at the start of each step.
    AnimationClip turning = MakeRootMotionClip({0.f, 0.f, 0.f}, 90.f);
    const RootMotionSpace flat = MakeRootMotionSpace(turning, skeleton, 0, math::Mat4::Identity(), math::Quat::Identity());
    d = ComputeRootMotion(turning, 0, flat, 1.f, true, 0.f, 1.f);
    const math::Vec3 forward = d.rotation.Rotate({0.f, 0.f, 1.f});
    CHECK(ctx, NearVec3(forward, {1.f, 0.f, 0.f}, 1e-3f));
    // Across the loop the turn keeps going: two passes = 180 deg.
    d = ComputeRootMotion(turning, 0, flat, 1.f, true, 0.5f, 2.5f);
    CHECK(ctx, NearVec3(d.rotation.Rotate({0.f, 0.f, 1.f}), {0.f, 0.f, -1.f}, 1e-3f));
    BonePose turned = SampleBonePose(turning, 0, 0.5f);
    RemoveRootMotion(turning, 0, flat, turned);
    CHECK(ctx, NearVec3(turned.rotation.Rotate({0.f, 0.f, 1.f}), {0.f, 0.f, 1.f}, 1e-3f));

    // Blend: halfway between two moves.
    const RootMotionDelta a{{0.f, 0.f, 1.f}, math::Quat::Identity()};
    const RootMotionDelta b{{1.f, 0.f, 0.f}, math::Quat::Identity()};
    CHECK(ctx, NearVec3(BlendRootMotion(a, b, 0.5f).position, {0.5f, 0.f, 0.5f}));
}

static void TestAnimationSystemRootMotion(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_root_motion_system";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/walker.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeOneBoneSkeleton()));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/fwd", std::make_unique<AnimationClip>(MakeRootMotionClip({0.f, 0.f, 1.f})));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/side", std::make_unique<AnimationClip>(MakeRootMotionClip({1.f, 0.f, 0.f})));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);

    // Single clip: motion is reported, the pose stays in place while applied.
    const EntityID walker = world.CreateEntity();
    world.Add<TransformComponent>(walker);
    SkinComponent skin;
    skin.skeleton = skeletonHandle;
    world.Add<SkinComponent>(walker, skin);
    AnimationPlayerComponent player;
    player.SetClip(assets.FindAnimationByPath("Models/walker.glb#clip/fwd"));
    player.looping = true;
    player.applyRootMotion = true;
    player.Play();
    world.Add<AnimationPlayerComponent>(walker, player);
    math::Vec3 sum{};
    for (int i = 0; i < 9; ++i) // 0.15 s steps, crosses the loop point
    {
        system.Update(world, 0.15f);
        const auto* live = world.Get<AnimationPlayerComponent>(walker);
        CHECK(ctx, live->hasRootMotion);
        sum += live->rootMotionPosition;
        CHECK(ctx, NearVec3(world.Get<SkinComponent>(walker)->bonePalette[0].TransformPoint({0.f, 0.f, 0.f}), {0.f, 0.f, 0.f}, 1e-4f));
    }
    CHECK(ctx, NearVec3(sum, {0.f, 0.f, 2.7f}, 1e-3f));
    // Not applied: the clip plays as authored, the motion is still reported.
    world.Get<AnimationPlayerComponent>(walker)->applyRootMotion = false;
    system.Update(world, 0.1f);
    CHECK(ctx, world.Get<AnimationPlayerComponent>(walker)->hasRootMotion);
    CHECK(ctx, world.Get<SkinComponent>(walker)->bonePalette[0].TransformPoint({0.f, 0.f, 0.f}).z > 0.1f);

    // Controller: a cross-fade blends the motion of both states by weight.
    ac::AnimationControllerAsset asset;
    asset.parameters = {{"p1", "side", ac::AnimationParameterType::Bool, 0.f}};
    asset.states = {{"s1", "Fwd", ac::AnimationStateKind::Clip, "Models/walker.glb#clip/fwd"},
                    {"s2", "Side", ac::AnimationStateKind::Clip, "Models/walker.glb#clip/side"}};
    asset.entryState = "s1";
    ac::AnimationTransitionDesc t;
    t.id = "t1";
    t.from = "s1";
    t.to = "s2";
    t.conditions = {{"p1", ac::AnimationConditionOp::IsTrue, 0.f}};
    t.blendDuration = 1.f;
    asset.transitions = {t};
    std::ofstream(root / "Walker.animctrl") << ac::SerializeAnimationController(asset);

    const EntityID figure = world.CreateEntity();
    world.Add<TransformComponent>(figure);
    world.Add<SkinComponent>(figure, skin);
    AnimationPlayerComponent animator;
    animator.controllerAssetPath = "Walker.animctrl";
    animator.applyRootMotion = true;
    animator.Play();
    world.Add<AnimationPlayerComponent>(figure, animator);
    system.Update(world, 0.1f);
    auto* live = world.Get<AnimationPlayerComponent>(figure);
    CHECK(ctx, live->hasRootMotion && NearVec3(live->rootMotionPosition, {0.f, 0.f, 0.2f}, 1e-4f));
    CHECK(ctx, live->SetParameter(0, 1.f));
    system.Update(world, 0.f);   // transition fires
    system.Update(world, 0.5f);  // weight 0 -> 0.5: mixed at the weight after the step
    CHECK(ctx, NearVec3(live->rootMotionPosition, {0.5f, 0.f, 0.5f}, 1e-3f));
    system.Update(world, 0.6f);  // fade done
    CHECK(ctx, NearVec3(live->rootMotionPosition, {1.2f, 0.f, 0.f}, 1e-3f));
    CHECK(ctx, NearVec3(world.Get<SkinComponent>(figure)->bonePalette[0].TransformPoint({0.f, 0.f, 0.f}), {0.f, 0.f, 0.f}, 1e-4f));
    fs::remove_all(root);
}

// One animator on a model's root poses every skinned mesh of its skeleton below
// it (a body and its separate joints), so they cannot run apart. A mesh with an
// animator of its own (older scenes) keeps following that one.
static void TestRootAnimatorPosesAllSkinsOfItsSkeleton(test::TestContext& ctx)
{
    assets::AssetRegistry assets;
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/bot.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeOneBoneSkeleton()));
    AnimationClip walk = MakeRootMotionClip({0.f, 0.f, 1.f});
    walk.rootMotion.enabled = false;
    const AnimationHandle walkHandle =
        assets.GetOrAddAnimation("Models/bot.glb#animation/0", std::make_unique<AnimationClip>(walk));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    engine::addons::animation::AnimationSystem system(assets);

    const EntityID model = world.CreateEntity();
    world.Add<TransformComponent>(model);
    auto addSkin = [&]() {
        const EntityID mesh = world.CreateEntity();
        world.Add<TransformComponent>(mesh);
        world.Add<ParentComponent>(mesh, ParentComponent{model});
        SkinComponent skin;
        skin.skeleton = skeletonHandle;
        world.Add<SkinComponent>(mesh, skin);
        return mesh;
    };
    const EntityID body = addSkin();
    const EntityID joints = addSkin();
    const EntityID ownAnimator = addSkin();
    AnimationPlayerComponent stopped;
    stopped.SetClip(walkHandle);
    world.Add<AnimationPlayerComponent>(ownAnimator, stopped);   // not playing

    AnimationPlayerComponent player;
    player.SetClip(walkHandle);
    player.looping = true;
    player.Play();
    world.Add<AnimationPlayerComponent>(model, player);
    system.Update(world, 0.25f);

    const auto& bodyPalette = world.Get<SkinComponent>(body)->bonePalette;
    const auto& jointPalette = world.Get<SkinComponent>(joints)->bonePalette;
    CHECK(ctx, bodyPalette.size() == 1u && jointPalette.size() == 1u);
    if (bodyPalette.size() == 1u && jointPalette.size() == 1u)
    {
        CHECK(ctx, bodyPalette[0].TransformPoint({0.f, 0.f, 0.f}).z > 0.1f);
        CHECK(ctx, NearVec3(jointPalette[0].TransformPoint({0.f, 0.f, 0.f}),
                            bodyPalette[0].TransformPoint({0.f, 0.f, 0.f}), 1e-6f));
    }
    CHECK(ctx, world.Get<SkinComponent>(ownAnimator)->bonePalette.empty());
}

// =============================================================================
// Test-Suite
// =============================================================================

namespace {

void TestAnimFileRoundTrip(test::TestContext& ctx)
{
    AnimationClip clip;
    clip.name = "Wave Hand";
    clip.duration = 1.5f;
    clip.looping = true;
    AnimationChannel translation;
    translation.targetName = "Arm left";
    translation.targetIndex = 3;
    translation.property = AnimationTargetProperty::Translation;
    translation.interpolation = AnimationInterpolation::Step;
    SetKey(translation, 0.25f, math::Vec3{1.f, 2.f, 3.f}, {});
    AnimationChannel rotation;
    rotation.targetName = "Arm left";
    rotation.targetIndex = 3;
    rotation.property = AnimationTargetProperty::Rotation;
    SetKey(rotation, 0.f, {}, math::Quat{0.f, 0.7071068f, 0.f, 0.7071068f});
    clip.channels = {translation, rotation};

    AnimationClip second;
    second.name = "Idle";
    second.duration = 3.f;
    std::vector<AnimationClip> clips;
    CHECK(ctx, ParseAnimationSet(SerializeAnimationSet({clip, second}), clips));
    CHECK_EQ(ctx, clips.size(), size_t{2});
    CHECK(ctx, clips[1].name == "Idle");
    CHECK(ctx, Near(clips[1].duration, 3.f));
    const AnimationClip& parsed = clips[0];
    CHECK(ctx, parsed.name == "Wave Hand");
    CHECK(ctx, parsed.looping);
    CHECK(ctx, Near(parsed.duration, 1.5f));
    CHECK_EQ(ctx, parsed.channels.size(), size_t{2});
    CHECK(ctx, parsed.channels[0].targetName == "Arm left");
    CHECK_EQ(ctx, parsed.channels[0].targetIndex, 3);
    CHECK(ctx, parsed.channels[0].interpolation == AnimationInterpolation::Step);
    CHECK(ctx, NearVec3(parsed.channels[0].vec3Values[0], math::Vec3{1.f, 2.f, 3.f}));
    CHECK(ctx, Near(parsed.channels[1].quatValues[0].y, 0.7071068f));

    // Files from before clips existed are one animation with one clip.
    std::vector<AnimationClip> legacy;
    CHECK(ctx, ParseAnimationSet("kromanim 1\nname Old\nduration 2\nlooping 0\n", legacy));
    CHECK_EQ(ctx, legacy.size(), size_t{1});
    CHECK(ctx, legacy[0].name == "Old");

    std::vector<AnimationClip> untouched;
    CHECK(ctx, !ParseAnimationSet("something else\n", untouched));
    CHECK(ctx, !ParseAnimationSet("kromanim 2\nduration 1\n", untouched));
    CHECK(ctx, !ParseAnimationSet("kromanim 1\nk 0 1 2 3\n", untouched));
}

void TestAnimKeyEditing(test::TestContext& ctx)
{
    AnimationClip clip;
    AnimationChannel channel;
    channel.targetName = "a";
    SetKey(channel, 1.f, math::Vec3{1.f, 0.f, 0.f}, {});
    SetKey(channel, 0.f, math::Vec3{0.f, 0.f, 0.f}, {});
    SetKey(channel, 2.f, math::Vec3{2.f, 0.f, 0.f}, {});
    CHECK(ctx, Near(channel.times[1], 1.f));
    SetKey(channel, 1.f, math::Vec3{5.f, 0.f, 0.f}, {});
    CHECK_EQ(ctx, channel.times.size(), size_t{3});
    CHECK(ctx, Near(channel.vec3Values[1].x, 5.f));
    clip.channels.push_back(channel);

    // Moving onto another key replaces it; the reference follows the key.
    auto moved = MoveKeys(clip, {{0, 1}}, 1.f);
    CHECK_EQ(ctx, clip.channels[0].times.size(), size_t{2});
    CHECK_EQ(ctx, moved[0].key, 1);
    CHECK(ctx, Near(clip.channels[0].vec3Values[1].x, 5.f));

    // Keys never move below zero.
    moved = MoveKeys(clip, {{0, 1}}, -10.f);
    CHECK_EQ(ctx, clip.channels[0].times.size(), size_t{1});
    CHECK(ctx, Near(clip.channels[0].times[0], 0.f));

    DeleteKeys(clip, {{0, 0}});
    CHECK(ctx, clip.channels.empty());

    // Behind the last key the value holds instead of extrapolating.
    AnimationChannel held;
    SetKey(held, 0.f, math::Vec3{0.f, 0.f, 0.f}, {});
    SetKey(held, 1.f, math::Vec3{2.f, 0.f, 0.f}, {});
    CHECK(ctx, NearVec3(SampleVec3(held.times, held.vec3Values, held.interpolation, 3.f), math::Vec3{2.f, 0.f, 0.f}));
}

void TestModelClipSettingsRoundTrip(test::TestContext& ctx)
{
    ModelClipSettings settings;
    settings.fps = 30.f;
    SyncModelClipSettings(settings, {"Walk", "Gallop"});
    CHECK_EQ(ctx, settings.clips.size(), size_t{2});
    CHECK(ctx, settings.clips[0].name == "Walk" && settings.clips[0].source == "Walk");
    CHECK(ctx, !settings.clips[0].hasRange && settings.clips[0].looping);
    CHECK(ctx, settings.clips[0].id.size() == 8u && settings.clips[0].id != settings.clips[1].id);

    // A second sync adds nothing; a cut clip of the same source does not count as the whole clip.
    CHECK(ctx, !SyncModelClipSettings(settings, {"Walk", "Gallop"}));
    ModelClipEntry cut;
    cut.id = settings.NewId();
    cut.name = settings.UniqueName("Walk");
    cut.source = "Walk";
    cut.hasRange = true;
    cut.startFrame = 3;
    cut.endFrame = 12;
    cut.looping = false;
    cut.rootMotion.enabled = true;
    cut.rootMotion.bone = "Hips";
    cut.rootMotion.vertical = true;
    settings.clips.push_back(cut);
    CHECK(ctx, cut.name == "Walk 2");

    ModelClipSettings parsed;
    std::string error;
    CHECK(ctx, ParseModelClipSettings(SerializeModelClipSettings(settings), parsed, &error));
    CHECK(ctx, parsed == settings);
    CHECK(ctx, parsed.Find(cut.id) && parsed.Find(cut.id)->rootMotion.enabled &&
               parsed.Find(cut.id)->rootMotion.bone == "Hips" && parsed.Find(cut.id)->rootMotion.vertical);
    // Clips without root motion keep the old form "rootMotion": false.
    CHECK(ctx, SerializeModelClipSettings(settings).find("\"rootMotion\": false") != std::string::npos ||
               SerializeModelClipSettings(settings).find("\"rootMotion\":false") != std::string::npos);
    // The old form "rootMotion": true reads as X/Z + yaw from the skeleton root.
    CHECK(ctx, ParseModelClipSettings(R"({"kromclips":1,"clips":[{"id":"a","source":"Run","rootMotion":true}]})", parsed));
    CHECK(ctx, parsed.clips[0].rootMotion.enabled && parsed.clips[0].rootMotion.bone.empty() &&
               parsed.clips[0].rootMotion.horizontal && !parsed.clips[0].rootMotion.vertical && parsed.clips[0].rootMotion.yaw);
    CHECK(ctx, ParseModelClipSettings(
        R"({"kromclips":1,"clips":[{"id":"a","source":"Run","rootMotion":{"enabled":false,"bone":"Root","yaw":false}}]})", parsed));
    CHECK(ctx, !parsed.clips[0].rootMotion.enabled && parsed.clips[0].rootMotion.bone == "Root" && !parsed.clips[0].rootMotion.yaw);

    // Missing fields get defaults; entries without id/source are dropped; duplicate ids are renewed.
    CHECK(ctx, ParseModelClipSettings(
        R"({"kromclips":1,"clips":[{"id":"a","source":"Run"},{"source":"NoId"},{"id":"a","source":"Jump","start":5,"end":2}]})",
        parsed));
    CHECK(ctx, Near(parsed.fps, kDefaultModelClipFps));
    CHECK_EQ(ctx, parsed.clips.size(), size_t{2});
    CHECK(ctx, parsed.clips[0].name == "Run" && parsed.clips[0].looping && !parsed.clips[0].rootMotion.enabled);
    CHECK(ctx, parsed.clips[1].id != "a" && parsed.clips[1].hasRange && parsed.clips[1].endFrame == 5);

    CHECK(ctx, !ParseModelClipSettings(R"({"kromclips":2,"clips":[]})", parsed, &error));
    CHECK(ctx, !ParseModelClipSettings("not json", parsed));

    std::string model, id;
    CHECK(ctx, SplitModelClipAssetPath(ModelClipAssetPath("Models/Horse.glb", "3f9a01c2"), model, id));
    CHECK(ctx, model == "Models/Horse.glb" && id == "3f9a01c2");
    CHECK(ctx, !SplitModelClipAssetPath("Models/Horse.glb#animation/0", model, id));
    CHECK(ctx, IsModelFilePath("Models/Horse.GLB") && IsModelFilePath("a.gltf") && !IsModelFilePath("a.anim"));
}

void TestSliceAnimationClip(test::TestContext& ctx)
{
    AnimationClip source = MakeLinearClip(); // bone5: 0..2 s, translation (0,0,0)->(2,4,6)
    source.name = "Source";
    const AnimationClip slice = SliceAnimationClip(source, 0.5f, 1.5f);
    CHECK(ctx, Near(slice.duration, 1.f));
    CHECK_EQ(ctx, slice.channels.size(), source.channels.size());
    const AnimationChannel& translation = slice.channels[0];
    CHECK(ctx, Near(translation.times.front(), 0.f) && Near(translation.times.back(), 1.f));
    CHECK(ctx, NearVec3(translation.vec3Values.front(), math::Vec3{0.5f, 1.f, 1.5f}));
    CHECK(ctx, NearVec3(translation.vec3Values.back(), math::Vec3{1.5f, 3.f, 4.5f}));
    // A key inside the range stays at its shifted time (bone9 has one key at 1 s).
    const AnimationChannel& single = slice.channels[3];
    CHECK(ctx, std::any_of(single.times.begin(), single.times.end(), [](float t) { return Near(t, 0.5f); }));

    // Cubic spline becomes linear through the sampled values.
    AnimationClip cubic;
    cubic.duration = 1.f;
    AnimationChannel channel;
    channel.targetName = "a";
    channel.property = AnimationTargetProperty::Translation;
    channel.interpolation = AnimationInterpolation::CubicSpline;
    channel.times = {0.f, 1.f};
    channel.vec3Values = {{}, {0.f, 0.f, 0.f}, {}, {}, {4.f, 0.f, 0.f}, {}};
    cubic.channels.push_back(channel);
    const AnimationClip cubicSlice = SliceAnimationClip(cubic, 0.f, 0.5f);
    CHECK(ctx, cubicSlice.channels[0].interpolation == AnimationInterpolation::Linear);
    CHECK_EQ(ctx, cubicSlice.channels[0].vec3Values.size(), cubicSlice.channels[0].times.size());

    // Building an entry: range in frames, settings override name/loop/root motion.
    ModelClipEntry entry;
    entry.name = "Middle";
    entry.source = "Source";
    entry.hasRange = true;
    entry.startFrame = 12;
    entry.endFrame = 36;
    entry.looping = false;
    entry.rootMotion.enabled = true;
    std::string error;
    const auto built = BuildModelClip(entry, 24.f, {&source}, &error);
    CHECK(ctx, built.has_value());
    CHECK(ctx, built && built->name == "Middle" && !built->looping && built->rootMotion.enabled && Near(built->duration, 1.f));
    entry.source = "Gone";
    CHECK(ctx, !BuildModelClip(entry, 24.f, {&source}, &error).has_value());
    CHECK(ctx, error.find("Gone") != std::string::npos);
}

void TestSkeletonMismatch(test::TestContext& ctx)
{
    assets::SkeletonAsset skeleton;
    skeleton.bones.resize(10u);
    skeleton.bones[5].name = "bone5";
    skeleton.bones[9].name = "bone9";
    const AnimationClip clip = MakeLinearClip();
    CHECK(ctx, FindSkeletonMismatch(clip, skeleton).empty());
    skeleton.bones[9].name = "other";
    CHECK(ctx, FindSkeletonMismatch(clip, skeleton) == "bone9");
    skeleton.bones.resize(6u);
    CHECK(ctx, FindSkeletonMismatch(clip, skeleton) == "bone9");
}

} // namespace

static void TestClipIsReusableOnOtherObjects(test::TestContext& ctx)
{
    assets::AssetRegistry assets;
    auto clip = std::make_unique<AnimationClip>();
    clip->duration = 2.f;
    AnimationChannel channel;
    channel.targetName = "FirstCube";
    channel.targetIndex = 0;
    channel.property = AnimationTargetProperty::Translation;
    SetKey(channel, 0.f, math::Vec3{0.f, 0.f, 0.f}, {});
    SetKey(channel, 2.f, math::Vec3{2.f, 0.f, 0.f}, {});
    clip->channels.push_back(channel);
    const AnimationHandle clipHandle = assets.animations.Add(std::move(clip));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);

    const EntityID first = world.CreateEntity();
    world.Add<NameComponent>(first, NameComponent{"FirstCube"});
    world.Add<TransformComponent>(first);
    const EntityID second = world.CreateEntity();
    world.Add<NameComponent>(second, NameComponent{"SecondCube"});
    world.Add<TransformComponent>(second);
    AnimationPlayerComponent player;
    player.SetClip(clipHandle);
    player.Play();
    world.Add<AnimationPlayerComponent>(second, player);

    engine::addons::animation::AnimationSystem system(assets);
    system.Update(world, 1.f);

    CHECK(ctx, Near(world.Get<TransformComponent>(second)->localPosition.x, 1.f));
    CHECK(ctx, Near(world.Get<TransformComponent>(first)->localPosition.x, 0.f));
}

// =============================================================================
// Animation controller (*.animctrl)
// =============================================================================

namespace {

namespace ac = engine::addons::animation;

// Three states (Idle, Walk, Run), parameters speed (float), attack (trigger),
// grounded (bool), phase (int). Clips are fake paths resolved by the tests.
ac::AnimationControllerAsset MakeControllerAsset()
{
    ac::AnimationControllerAsset a;
    a.parameters = {{"p1", "speed", ac::AnimationParameterType::Float, 0.f},
                    {"p2", "attack", ac::AnimationParameterType::Trigger, 0.f},
                    {"p3", "grounded", ac::AnimationParameterType::Bool, 1.f},
                    {"p4", "phase", ac::AnimationParameterType::Int, 0.f}};
    a.states = {{"s1", "Idle", ac::AnimationStateKind::Clip, "idle", 1.f, 0.f, 0.f},
                {"s2", "Walk", ac::AnimationStateKind::Clip, "walk", 1.f, 10.f, 0.f},
                {"s3", "Attack", ac::AnimationStateKind::Clip, "attack", 1.f, 20.f, 0.f}};
    a.entryState = "s1";
    ac::AnimationTransitionDesc toWalk;
    toWalk.id = "t1";
    toWalk.from = "s1";
    toWalk.to = "s2";
    toWalk.priority = 0;
    toWalk.conditions = {{"p1", ac::AnimationConditionOp::Greater, 1.f}};
    toWalk.blendDuration = 0.5f;
    ac::AnimationTransitionDesc attack;
    attack.id = "t2";
    attack.from = ac::kAnyStateId;
    attack.to = "s3";
    attack.priority = 10;
    attack.conditions = {{"p2", ac::AnimationConditionOp::Triggered, 0.f}};
    attack.blendDuration = 0.f;
    ac::AnimationTransitionDesc back;
    back.id = "t3";
    back.from = "s3";
    back.to = "s1";
    back.hasExitTime = true;
    back.exitTime = 1.f;
    back.blendDuration = 0.2f;
    a.transitions = {toWalk, attack, back};
    return a;
}

ac::AnimationClipResolver FakeClips()
{
    return [](const std::string& path) {
        ac::AnimationClipInfo info;
        info.found = path == "idle" || path == "walk" || path == "attack";
        info.duration = path == "attack" ? 0.5f : 1.f;
        info.looping = path != "attack";
        return info;
    };
}

} // namespace

static void TestControllerFileRoundTrip(test::TestContext& ctx)
{
    const ac::AnimationControllerAsset asset = MakeControllerAsset();
    ac::AnimationControllerAsset parsed;
    std::string error;
    CHECK(ctx, ac::ParseAnimationController(ac::SerializeAnimationController(asset), parsed, &error));
    CHECK(ctx, parsed == asset);

    // Renaming a state keeps every reference: they use ids.
    ac::AnimationControllerAsset renamed = asset;
    renamed.states[1].name = "Trot";
    const auto compiled = ac::CompileAnimationController(renamed, FakeClips());
    CHECK(ctx, compiled.FindState("Trot") == 1 && compiled.transitions[0].to == 1);

    CHECK(ctx, !ac::ParseAnimationController(R"({"kromanimctrl":7})", parsed, &error));
    CHECK(ctx, ac::ParseAnimationController(R"({"kromanimctrl":1,"states":[{"id":"a","clip":"x"},{"id":"a"}],)"
                                            R"("transitions":[{"id":"t","from":"any","to":"a","conditions":[{"param":"p","op":"bogus"}]}]})",
                                            parsed));
    CHECK_EQ(ctx, parsed.states.size(), size_t{1});
    CHECK(ctx, parsed.transitions.size() == 1u && parsed.transitions[0].conditions.empty());
    const std::string id = asset.NewId('s');
    CHECK(ctx, id.size() == 5u && id[0] == 's' && !asset.FindState(id));
}

static void TestControllerCompileProblems(test::TestContext& ctx)
{
    ac::AnimationControllerAsset asset = MakeControllerAsset();
    asset.parameters.erase(asset.parameters.begin());   // "speed" deleted
    asset.entryState = "gone";
    asset.states[1].clipAssetPath = "missing";
    const auto c = ac::CompileAnimationController(asset, FakeClips());
    CHECK(ctx, c.entry == 0);
    CHECK(ctx, !c.transitions[0].valid);
    const auto has = [&](const char* text) {
        return std::any_of(c.problems.begin(), c.problems.end(), [&](const std::string& p) { return p.find(text) != std::string::npos; });
    };
    CHECK(ctx, has("deleted parameter"));
    CHECK(ctx, has("entry state is missing"));
    CHECK(ctx, has("clip 'missing' is missing"));

    ac::AnimationControllerInstance in;
    ac::ResetAnimationController(c, in);
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.1f)); // the invalid transition never fires
}

static void TestControllerAllowsEmptyStates(test::TestContext& ctx)
{
    auto asset = MakeControllerAsset();
    asset.states[0].clipAssetPath.clear();
    asset.states.push_back({"s4", "Empty", ac::AnimationStateKind::Clip, {}, 1.f, 0.f, 0.f});
    asset.transitions.erase(asset.transitions.begin() + 1); // Remove the Any State transition.

    const auto compiled = ac::CompileAnimationController(asset, FakeClips());
    CHECK(ctx, compiled.problems.empty());
    CHECK(ctx, !compiled.states[0].clip.IsValid());
    CHECK(ctx, !compiled.states.back().clip.IsValid());
    ac::AnimationControllerInstance instance;
    ac::ResetAnimationController(compiled, instance);
    CHECK_EQ(ctx, instance.current, 0);
    instance.parameters[0] = 2.f;
    CHECK(ctx, ac::StepAnimationController(compiled, instance, 0.1f));
    CHECK_EQ(ctx, instance.current, 1);
}

static void TestControllerTransitions(test::TestContext& ctx)
{
    const auto c = ac::CompileAnimationController(MakeControllerAsset(), FakeClips());
    const int32_t speed = c.FindParameter("speed"), attack = c.FindParameter("attack");
    ac::AnimationControllerInstance in;
    ac::ResetAnimationController(c, in);
    CHECK(ctx, in.current == 0 && in.parameters.size() == 4u && in.parameters[2] == 1.f);

    // Condition false: stays; true: cross-fades with weights over the blend time.
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.1f));
    in.parameters[static_cast<size_t>(speed)] = 2.f;
    CHECK(ctx, ac::StepAnimationController(c, in, 0.1f) && in.current == 1 && in.previous == 0);
    CHECK(ctx, Near(in.CurrentWeight(), 0.f));
    ac::StepAnimationController(c, in, 0.25f);
    CHECK(ctx, Near(in.CurrentWeight(), 0.5f));
    ac::StepAnimationController(c, in, 0.25f);
    CHECK(ctx, !in.Blending() && Near(in.CurrentWeight(), 1.f));

    // Any State with the higher priority wins; blend 0 switches at once; the trigger is consumed.
    in.parameters[static_cast<size_t>(attack)] = 1.f;
    CHECK(ctx, ac::StepAnimationController(c, in, 0.01f) && in.current == 2 && !in.Blending());
    CHECK(ctx, in.parameters[static_cast<size_t>(attack)] == 0.f);
    // Any State never re-enters the current state.
    in.parameters[static_cast<size_t>(attack)] = 1.f;
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.01f) && in.current == 2);
    CHECK(ctx, in.parameters[static_cast<size_t>(attack)] == 1.f); // unconsumed trigger stays set
    in.parameters[static_cast<size_t>(attack)] = 0.f;

    // Exit time is reached even by one large step (0.5 s clip, step of 3 s).
    CHECK(ctx, ac::StepAnimationController(c, in, 3.f) && in.current == 0);
}

static void TestControllerPriorityAndInterrupt(test::TestContext& ctx)
{
    ac::AnimationControllerAsset asset = MakeControllerAsset();
    // Two transitions Idle -> X with the same condition: the higher priority wins,
    // equal priority goes to the earlier one.
    ac::AnimationTransitionDesc low = asset.transitions[0];
    low.id = "t4";
    low.to = "s3";
    low.priority = -1;
    asset.transitions.insert(asset.transitions.begin(), low);
    auto c = ac::CompileAnimationController(asset, FakeClips());
    ac::AnimationControllerInstance in;
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 2.f;
    ac::StepAnimationController(c, in, 0.f);
    CHECK(ctx, in.current == 1);

    asset.transitions[0].priority = 0;   // same priority, earlier in the file
    c = ac::CompileAnimationController(asset, FakeClips());
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 2.f;
    ac::StepAnimationController(c, in, 0.f);
    CHECK(ctx, in.current == 2);

    // Not interruptible: the trigger waits until the fade is over.
    asset = MakeControllerAsset();
    asset.transitions[0].interruptible = false;
    c = ac::CompileAnimationController(asset, FakeClips());
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 2.f;
    ac::StepAnimationController(c, in, 0.f);
    in.parameters[1] = 1.f;
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.1f) && in.current == 1);
    CHECK(ctx, ac::StepAnimationController(c, in, 0.5f) && in.current == 2);

    // Interruptible fade interrupted by a fading transition: fades out from a frozen pose.
    asset = MakeControllerAsset();
    asset.transitions[1].blendDuration = 0.3f;
    c = ac::CompileAnimationController(asset, FakeClips());
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 2.f;
    ac::StepAnimationController(c, in, 0.f);
    in.parameters[1] = 1.f;
    CHECK(ctx, ac::StepAnimationController(c, in, 0.1f) && in.current == 2 && in.previousFrozen && in.previous < 0);
    // The running fade remembers its transition (editor graph shows its progress).
    CHECK(ctx, in.blendTransition == in.lastTransition && in.blendTransition >= 0);

    // A direct cross-fade (scripts) works from any state; it belongs to no transition.
    ac::CrossFadeToState(c, in, 0, 0.f);
    CHECK(ctx, in.current == 0 && !in.Blending() && in.blendTransition == -1);
}

// Clip events in both file formats; model clips count in source frames.
static void TestClipEventFiles(test::TestContext& ctx)
{
    using namespace engine::animation;
    AnimationClip clip;
    clip.name = "Walk";
    clip.duration = 1.f;
    clip.events = {{0.25f, "Foot step", 1.5f, "left foot"}, {0.75f, "Step", 0.f, {}}};
    const std::string text = SerializeAnimationSet({clip});
    CHECK(ctx, text.find("event 0.25 1.5 Foot_step left foot\n") != std::string::npos);
    std::vector<AnimationClip> loaded;
    CHECK(ctx, ParseAnimationSet(text, loaded) && loaded.size() == 1u && loaded[0].events.size() == 2u);
    CHECK(ctx, loaded[0].events[0].name == "Foot_step" && loaded[0].events[0].text == "left foot" &&
               loaded[0].events[0].value == 1.5f && loaded[0].events[1].text.empty());
    // Out of order in the file: sorted on load.
    std::vector<AnimationClip> unordered;
    CHECK(ctx, ParseAnimationSet("kromanim 2\nclip A\nduration 1\nevent 0.9 0 Late\nevent 0.1 0 Early\n", unordered) &&
               unordered[0].events.size() == 2u && unordered[0].events[0].name == "Early");

    ModelClipSettings settings;
    ModelClipEntry entry;
    entry.id = "a1";
    entry.name = "Cut";
    entry.source = "Run";
    entry.hasRange = true;
    entry.startFrame = 12;
    entry.endFrame = 24;
    entry.events = {{6, "Before", 0.f, {}}, {18, "Hit", 2.f, "sword"}};
    settings.clips.push_back(entry);
    ModelClipSettings reloaded;
    CHECK(ctx, ParseModelClipSettings(SerializeModelClipSettings(settings), reloaded) && reloaded == settings);
    CHECK(ctx, ParseModelClipSettings(R"({"kromclips":1,"clips":[{"id":"x","source":"Run"}]})", reloaded) &&
               reloaded.clips[0].events.empty()); // older files without events

    AnimationClip source;
    source.name = "Run";
    source.duration = 2.f;
    const auto built = BuildModelClip(entry, 24.f, {&source});
    CHECK(ctx, built && built->events.size() == 1u && built->events[0].name == "Hit" &&
               std::fabs(built->events[0].time - 0.25f) < 1e-5f && built->events[0].text == "sword");
}

// Events fire once when playback passes them: loops, big steps, controller states.
static void TestClipEventFiring(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_clip_events";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    const auto addClip = [&](const std::string& path, std::vector<assets::AnimationEvent> events, bool looping) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = 1.f;
        clip->looping = looping;
        clip->events = std::move(events);
        return assets.GetOrAddAnimation(path, std::move(clip));
    };
    const AnimationHandle walk = addClip("Clips/walk.anim#Walk", {{0.25f, "Left", 0.f, {}}, {0.75f, "Right", 0.f, {}}}, true);
    addClip("Clips/jump.anim#Jump", {{0.f, "Takeoff", 0.f, {}}, {1.f, "Land", 0.f, {}}}, false);

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    const EntityID walker = world.CreateEntity();
    world.Add<TransformComponent>(walker);
    AnimationPlayerComponent single;
    single.SetClip(walk);
    single.looping = true;
    single.Play();
    world.Add<AnimationPlayerComponent>(walker, single);

    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    const auto names = [&] {
        std::string joined;
        for (const auto& fired : system.FiredEvents())
            joined += fired.event->name + " ";
        return joined;
    };
    system.Update(world, 0.2f);
    CHECK(ctx, system.FiredEvents().empty());
    system.Update(world, 0.1f);   // 0.2 -> 0.3 passes 0.25
    CHECK(ctx, names() == "Left " && system.FiredEvents()[0].entity == walker);
    system.Update(world, 1.f);    // 0.3 -> 1.3: Right, then Left of the next pass
    CHECK(ctx, names() == "Right Left ");
    system.Update(world, 20.f);   // many passes at once: each event once
    CHECK(ctx, system.FiredEvents().size() == 2u);
    world.Get<AnimationPlayerComponent>(walker)->speed = -1.f;
    system.Update(world, 0.5f);   // backwards: nothing
    CHECK(ctx, system.FiredEvents().empty());
    world.DestroyEntity(walker);

    // Controller: entering a state fires its event at 0; the state fading out stays silent.
    ac::AnimationControllerAsset asset;
    asset.parameters = {{"p1", "jump", ac::AnimationParameterType::Trigger, 0.f}};
    asset.states = {{"s1", "Walk", ac::AnimationStateKind::Clip, "Clips/walk.anim#Walk"},
                    {"s2", "Jump", ac::AnimationStateKind::Clip, "Clips/jump.anim#Jump"}};
    asset.entryState = "s1";
    ac::AnimationTransitionDesc t;
    t.id = "t1";
    t.from = "s1";
    t.to = "s2";
    t.conditions = {{"p1", ac::AnimationConditionOp::Triggered, 0.f}};
    t.blendDuration = 0.5f;
    asset.transitions = {t};
    std::ofstream(root / "Hero.animctrl") << ac::SerializeAnimationController(asset);
    const EntityID hero = world.CreateEntity();
    world.Add<TransformComponent>(hero);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Hero.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(hero, player);

    system.Update(world, 0.2f);
    CHECK(ctx, system.FiredEvents().empty());
    world.Get<AnimationPlayerComponent>(hero)->SetParameter(0, 1.f);
    system.Update(world, 0.1f);   // Walk passes 0.25, then the trigger switches to Jump
    CHECK(ctx, names() == "Left ");
    system.Update(world, 0.6f);   // Jump 0 -> 0.6 fires Takeoff; Walk fades out silently (0.3 -> 0.9 passes Right)
    CHECK(ctx, names() == "Takeoff ");
    system.Update(world, 0.5f);   // non-looping: Land at the clip end, once
    CHECK(ctx, names() == "Land ");
    system.Update(world, 0.5f);
    CHECK(ctx, system.FiredEvents().empty());
    fs::remove_all(root);
}

static void TestControllerDrivesObjects(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_controller_system";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    const auto addClip = [&](const char* path, float x) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = 1.f;
        clip->looping = true;
        AnimationChannel channel;
        channel.targetName = "Box";
        channel.targetIndex = 0;
        channel.property = AnimationTargetProperty::Translation;
        SetKey(channel, 0.f, math::Vec3{x, 0.f, 0.f}, {});
        SetKey(channel, 1.f, math::Vec3{x, 0.f, 0.f}, {});
        clip->channels.push_back(channel);
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    addClip("Clips/a.anim#A", 0.f);
    addClip("Clips/b.anim#B", 10.f);

    ac::AnimationControllerAsset asset;
    asset.parameters = {{"p1", "go", ac::AnimationParameterType::Bool, 0.f}};
    asset.states = {{"s1", "A", ac::AnimationStateKind::Clip, "Clips/a.anim#A"},
                    {"s2", "B", ac::AnimationStateKind::Clip, "Clips/b.anim#B"}};
    asset.entryState = "s1";
    ac::AnimationTransitionDesc t;
    t.id = "t1";
    t.from = "s1";
    t.to = "s2";
    t.conditions = {{"p1", ac::AnimationConditionOp::IsTrue, 0.f}};
    t.blendDuration = 1.f;
    asset.transitions = {t};
    std::ofstream(root / "Box.animctrl") << ac::SerializeAnimationController(asset);

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    const EntityID box = world.CreateEntity();
    world.Add<NameComponent>(box, NameComponent{"Mover"}); // another name: the clip is for one object
    world.Add<TransformComponent>(box);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Box.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(box, player);

    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    system.Update(world, 0.1f);
    CHECK(ctx, Near(world.Get<TransformComponent>(box)->localPosition.x, 0.f));

    auto* live = world.Get<AnimationPlayerComponent>(box);
    const auto& rt = live->controllerState;
    CHECK(ctx, rt.bound && rt.controller && rt.controller->FindParameter("go") == 0);
    const void* outputData = rt.output.data();
    const size_t outputCapacity = rt.output.capacity();
    CHECK(ctx, live->SetParameter(0, 1.f) && !live->SetParameter(5, 1.f));
    system.Update(world, 0.f);   // transition fires: weight 0
    system.Update(world, 0.5f);  // half way through the 1 s fade
    CHECK(ctx, Near(world.Get<TransformComponent>(box)->localPosition.x, 5.f, 1e-3f));
    system.Update(world, 0.6f);
    CHECK(ctx, Near(world.Get<TransformComponent>(box)->localPosition.x, 10.f, 1e-3f));
    CHECK(ctx, rt.output.data() == outputData && rt.output.capacity() == outputCapacity); // no reallocation

    // UpdatePlayer (editor preview) runs the same evaluation for a player that does not play.
    live->Pause();
    ac::ResetAnimationController(*rt.controller, live->controllerState.instance);
    system.Update(world, 0.5f);
    CHECK(ctx, Near(world.Get<TransformComponent>(box)->localPosition.x, 10.f, 1e-3f)); // paused: Update skips it
    live->SetParameter(0, 1.f);
    system.UpdatePlayer(world, box, 0.f);
    system.UpdatePlayer(world, box, 0.5f);
    CHECK(ctx, Near(world.Get<TransformComponent>(box)->localPosition.x, 5.f, 1e-3f));
    live->Play();

    // Without a controller the single clip still plays.
    AnimationPlayerComponent single;
    single.SetClip(assets.FindAnimationByPath("Clips/b.anim#B"));
    single.Play();
    const EntityID other = world.CreateEntity();
    world.Add<NameComponent>(other, NameComponent{"Box"});
    world.Add<TransformComponent>(other);
    world.Add<AnimationPlayerComponent>(other, single);
    system.Update(world, 0.1f);
    CHECK(ctx, Near(world.Get<TransformComponent>(other)->localPosition.x, 10.f));
    fs::remove_all(root);
}

namespace {

// Smallest script context: the entity, the world and the animation service.
class AnimationTestScriptContext final : public engine::script::IScriptContext
{
public:
    AnimationTestScriptContext(ecs::World& world, EntityID entity, engine::script::IAnimationService* animation)
        : m_world(world), m_entity(entity), m_animation(animation) {}
    float DeltaTime() const noexcept override { return 0.f; }
    EntityID GetEntity() const noexcept override { return m_entity; }
    EntityID InstantiatePrefab(std::string_view, const math::Vec3&, const math::Quat&, const math::Vec3&) override { return NULL_ENTITY; }
    ecs::World* GetWorld() noexcept override { return &m_world; }
    engine::script::IAnimationService* GetAnimation() noexcept override { return m_animation; }
private:
    ecs::World& m_world;
    EntityID m_entity;
    engine::script::IAnimationService* m_animation;
};

} // namespace

static void TestControllerScriptApi(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_controller_script";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    for (const char* path : {"Clips/a.anim#A", "Clips/b.anim#B"})
    {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = 1.f;
        clip->looping = true;
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    }
    ac::AnimationControllerAsset asset;
    asset.parameters = {{"p1", "go", ac::AnimationParameterType::Bool, 0.f},
                        {"p2", "speed", ac::AnimationParameterType::Float, 0.f},
                        {"p3", "hit", ac::AnimationParameterType::Trigger, 0.f}};
    asset.states = {{"s1", "A", ac::AnimationStateKind::Clip, "Clips/a.anim#A"},
                    {"s2", "B", ac::AnimationStateKind::Clip, "Clips/b.anim#B"}};
    asset.entryState = "s1";
    ac::AnimationTransitionDesc t;
    t.id = "t1";
    t.from = "s1";
    t.to = "s2";
    t.conditions = {{"p1", ac::AnimationConditionOp::IsTrue, 0.f}};
    t.blendDuration = 0.5f;
    asset.transitions = {t};
    std::ofstream(root / "Figure.animctrl") << ac::SerializeAnimationController(asset);

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    const EntityID figure = world.CreateEntity();
    world.Add<TransformComponent>(figure);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Figure.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(figure, player);
    const EntityID plain = world.CreateEntity();

    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    ac::AnimationScriptService service(system, world);
    AnimationTestScriptContext script(world, figure, &service);

    // Usable before the first animation update (OnStart).
    CHECK(ctx, script.FindAnimationParameter("speed") == 1);
    CHECK(ctx, script.GetAnimationState() == "A");
    CHECK(ctx, script.SetAnimationFloat("speed", 3.5f) && Near(script.GetAnimationFloat("speed"), 3.5f));
    CHECK(ctx, script.SetAnimationParameter(1, 2.f) && Near(script.GetAnimationFloat("speed"), 2.f));
    // Wrong kind or unknown name: refused, value unchanged.
    CHECK(ctx, !script.SetAnimationFloat("go", 1.f) && !script.GetAnimationBool("go"));
    CHECK(ctx, !script.SetAnimationTrigger("missing"));
    CHECK(ctx, script.SetAnimationTrigger("hit") && script.GetAnimationBool("hit"));
    CHECK(ctx, script.ResetAnimationTrigger("hit") && !script.GetAnimationBool("hit"));

    CHECK(ctx, script.SetAnimationBool("go", true));
    system.Update(world, 0.f);
    CHECK(ctx, script.IsAnimationState("B") && script.IsAnimationInTransition());
    system.Update(world, 0.6f);
    CHECK(ctx, !script.IsAnimationInTransition() && Near(script.GetAnimationNormalizedTime(), 0.6f));

    CHECK(ctx, script.CrossFadeAnimation("A", 0.f) && script.GetAnimationState() == "A" && !script.IsAnimationInTransition());
    CHECK(ctx, !script.CrossFadeAnimation("Nope"));

    // Another entity without animator, and a context without service.
    CHECK(ctx, !script.SetAnimationBool("go", true, plain) && script.GetAnimationState(plain).empty());
    AnimationTestScriptContext none(world, figure, nullptr);
    CHECK(ctx, !none.SetAnimationBool("go", true) && none.FindAnimationParameter("go") == -1);
    fs::remove_all(root);
}

// =============================================================================
// Blend space (1D)
// =============================================================================

namespace {

// Idle 0 (2 s), Walk 1.5 (1 s), Run 7 (0.5 s) on "speed"; a Jump state left at
// the end of a cycle (exit time 1).
engine::addons::animation::AnimationControllerAsset MakeBlendSpaceAsset()
{
    namespace ac = engine::addons::animation;
    ac::AnimationControllerAsset a;
    a.parameters = {{"p1", "speed", ac::AnimationParameterType::Float, 0.f},
                    {"p2", "jump", ac::AnimationParameterType::Bool, 0.f}};
    ac::AnimationStateDesc move;
    move.id = "s1";
    move.name = "Move";
    move.kind = ac::AnimationStateKind::BlendSpace1D;
    move.blendParameterId = "p1";
    move.samples = {{"run", 7.f}, {"idle", 0.f}, {"walk", 1.5f}};   // unsorted on purpose
    a.states = {move, {"s2", "Jump", ac::AnimationStateKind::Clip, "jump", 1.f, 10.f, 0.f}};
    a.entryState = "s1";
    ac::AnimationTransitionDesc toJump;
    toJump.id = "t1";
    toJump.from = "s1";
    toJump.to = "s2";
    toJump.conditions = {{"p2", ac::AnimationConditionOp::IsTrue, 0.f}};
    toJump.hasExitTime = true;
    toJump.exitTime = 1.f;
    toJump.blendDuration = 0.f;
    ac::AnimationTransitionDesc back;
    back.id = "t2";
    back.from = "s2";
    back.to = "s1";
    back.hasExitTime = true;
    a.transitions = {toJump, back};
    return a;
}

engine::addons::animation::AnimationClipResolver FakeBlendClips()
{
    namespace ac = engine::addons::animation;
    return [](const std::string& path) {
        ac::AnimationClipInfo info;
        info.found = path == "idle" || path == "walk" || path == "run" || path == "jump";
        info.duration = path == "idle" ? 2.f : path == "run" ? 0.5f : 1.f;
        info.looping = path != "jump";
        return info;
    };
}

} // namespace

static void TestBlendSpaceFileRoundTrip(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const ac::AnimationControllerAsset asset = MakeBlendSpaceAsset();
    const std::string json = ac::SerializeAnimationController(asset);
    CHECK(ctx, json.find("\"kromanimctrl\": 2") != std::string::npos || json.find("\"kromanimctrl\":2") != std::string::npos);
    CHECK(ctx, json.find("blend1d") != std::string::npos);
    ac::AnimationControllerAsset parsed;
    std::string error;
    CHECK(ctx, ac::ParseAnimationController(json, parsed, &error));
    // The file keeps the user's row order (the editor rows must not jump); compiling sorts.
    CHECK(ctx, parsed == asset);
    CHECK(ctx, parsed.states[0].samples.size() == 3u && parsed.states[0].samples[0].clipAssetPath == "run" &&
                   parsed.states[0].samples[1].clipAssetPath == "idle");
    CHECK(ctx, ac::SerializeAnimationController(parsed) == json);

    // Without a blend space the file stays at version 1 (older builds read it).
    ac::AnimationControllerAsset plain = asset;
    plain.states.erase(plain.states.begin());
    const std::string plainJson = ac::SerializeAnimationController(plain);
    CHECK(ctx, plainJson.find("blend1d") == std::string::npos &&
                   (plainJson.find("\"kromanimctrl\": 1") != std::string::npos ||
                    plainJson.find("\"kromanimctrl\":1") != std::string::npos));

    // An old file (no kind) still loads as clip states.
    CHECK(ctx, ac::ParseAnimationController(
                   R"({"kromanimctrl":1,"entry":"a","states":[{"id":"a","name":"A","clip":"idle","speed":1,"pos":[0,0]}]})", parsed, &error));
    CHECK(ctx, parsed.states.size() == 1u && parsed.states[0].kind == ac::AnimationStateKind::Clip &&
                   parsed.states[0].clipAssetPath == "idle" && parsed.states[0].samples.empty());
}

static void TestBlendSpaceWeightsAndPhase(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const auto c = ac::CompileAnimationController(MakeBlendSpaceAsset(), FakeBlendClips());
    CHECK(ctx, c.problems.empty());
    CHECK(ctx, c.states[0].kind == ac::AnimationStateKind::BlendSpace1D && c.states[0].sampleCount == 3u &&
                   c.states[0].blendParameter == 0 && c.states[0].looping && Near(c.states[0].duration, 2.f));
    const auto check = [&](float value, int32_t a, int32_t b, float weightB) {
        const auto w = ac::EvaluateBlendSpace1D(c, 0, value);
        CHECK(ctx, w.a == a && w.b == b && Near(w.weightB, weightB, 1e-5f));
    };
    check(-3.f, 0, 0, 0.f);    // clamped below: Idle alone
    check(0.f, 0, 0, 0.f);
    check(0.75f, 0, 1, 0.5f);  // half way Idle -> Walk
    check(1.5f, 1, 2, 0.f);    // on Walk exactly
    check(4.25f, 1, 2, 0.5f);
    check(9.f, 2, 2, 0.f);     // clamped above: Run alone
    CHECK(ctx, ac::EvaluateBlendSpace1D(c, 0, 1.2f).Dominant() == 1 && ac::EvaluateBlendSpace1D(c, 0, 0.5f).Dominant() == 0);

    // Phase sync: the cycle lasts the weighted durations (2 s and 1 s at 0.5 -> 1.5 s),
    // every clip samples at the same normalized time.
    ac::AnimationControllerInstance in;
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 0.75f;
    CHECK(ctx, Near(ac::BlendSpaceCycleDuration(c, ac::BlendSpaceWeightsOf(c, 0, in)), 1.5f));
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.75f));
    CHECK(ctx, Near(ac::NormalizedStateTime(c, 0, in.currentTime), 0.5f));
    CHECK(ctx, Near(ac::BlendSampleTime(c, 0, 0, in.currentTime), 1.f) && Near(ac::BlendSampleTime(c, 0, 1, in.currentTime), 0.5f));
    // Looping: wrapped per clip, unwrapped on request.
    in.currentTime = 1.25f;
    CHECK(ctx, Near(ac::BlendSampleTime(c, 0, 2, in.currentTime), 0.125f) &&
                   Near(ac::BlendSampleTime(c, 0, 2, in.currentTime, true), 0.625f));

    // Exit time counts in cycles: Jump only once the phase reaches 1.
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 7.f;    // Run: 0.5 s cycle
    in.parameters[1] = 1.f;
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.3f) && in.current == 0);
    CHECK(ctx, ac::StepAnimationController(c, in, 0.3f) && in.current == 1);

    // Problems: no parameter, wrong type, missing clip.
    auto asset = MakeBlendSpaceAsset();
    asset.states[0].blendParameterId = "p2";
    asset.states[0].samples.push_back({"nope", 3.f});
    const auto bad = ac::CompileAnimationController(asset, FakeBlendClips());
    CHECK(ctx, bad.problems.size() == 2u && bad.states[0].blendParameter == -1);
    ac::ResetAnimationController(bad, in);
    CHECK(ctx, ac::BlendSpaceWeightsOf(bad, 0, in).a == 0);   // without parameter the first clip plays
    auto same = MakeBlendSpaceAsset();
    same.states[0].samples[1].position = 7.f;   // Idle onto Run
    const auto sameCompiled = ac::CompileAnimationController(same, FakeBlendClips());
    CHECK(ctx, sameCompiled.problems.size() == 1u && sameCompiled.problems[0].find("same position") != std::string::npos);
}

static void TestBlendSpaceInAnimationSystem(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_blend_space_system";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    // Node clips holding the object at x; one event in the middle of each.
    const auto addClip = [&](const char* path, float x, float duration, const char* event) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = duration;
        clip->looping = true;
        clip->events = {{duration * 0.5f, event, 0.f, {}}};
        AnimationChannel channel;
        channel.targetName = "Box";
        channel.targetIndex = 0;
        channel.property = AnimationTargetProperty::Translation;
        SetKey(channel, 0.f, math::Vec3{x, 0.f, 0.f}, {});
        SetKey(channel, duration, math::Vec3{x, 0.f, 0.f}, {});
        clip->channels.push_back(channel);
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    addClip("Clips/idle.anim#Idle", 0.f, 1.f, "IdleStep");
    addClip("Clips/run.anim#Run", 10.f, 2.f, "RunStep");
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/walker.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeOneBoneSkeleton()));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/fwd", std::make_unique<AnimationClip>(MakeRootMotionClip({0.f, 0.f, 1.f})));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/side", std::make_unique<AnimationClip>(MakeRootMotionClip({1.f, 0.f, 0.f})));

    const auto writeController = [&](const char* file, const char* a, const char* b, float atB) {
        ac::AnimationControllerAsset asset;
        asset.parameters = {{"p1", "speed", ac::AnimationParameterType::Float, 0.f}};
        ac::AnimationStateDesc move;
        move.id = "s1";
        move.name = "Move";
        move.kind = ac::AnimationStateKind::BlendSpace1D;
        move.blendParameterId = "p1";
        move.samples = {{a, 0.f}, {b, atB}};
        asset.states = {move};
        asset.entryState = "s1";
        std::ofstream(root / file) << ac::SerializeAnimationController(asset);
    };
    writeController("Box.animctrl", "Clips/idle.anim#Idle", "Clips/run.anim#Run", 10.f);
    writeController("Walker.animctrl", "Models/walker.glb#clip/fwd", "Models/walker.glb#clip/side", 1.f);

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    const EntityID box = world.CreateEntity();
    world.Add<TransformComponent>(box);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Box.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(box, player);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    const auto names = [&] {
        std::string joined;
        for (const auto& fired : system.FiredEvents())
            joined += fired.event->name + " ";
        return joined;
    };

    // Pose: the mix of both clips by weight.
    system.Update(world, 0.f);
    auto* live = world.Get<AnimationPlayerComponent>(box);
    CHECK(ctx, live->SetParameter(0, 2.5f));
    system.Update(world, 0.f);
    CHECK(ctx, Near(world.Get<TransformComponent>(box)->localPosition.x, 2.5f, 1e-4f));
    // Events from the clip with the highest weight only: Idle (0.75) at phase 0.5.
    system.Update(world, 0.75f);   // cycle 1.25 s -> phase 0.6
    CHECK(ctx, names() == "IdleStep ");
    // Run takes over (weight 0.75): its step in the next cycle, Idle stays silent.
    live->SetParameter(0, 7.5f);
    system.Update(world, 1.6f);    // cycle 1.75 s -> phase 0.6 -> 1.514
    CHECK(ctx, names() == "RunStep ");
    live->SetParameter(0, 20.f);   // clamped: Run alone
    system.Update(world, 0.f);
    CHECK(ctx, Near(world.Get<TransformComponent>(box)->localPosition.x, 10.f, 1e-4f));

    // Root motion: the deltas of both clips mixed by weight, removed from the pose.
    const EntityID walker = world.CreateEntity();
    world.Add<TransformComponent>(walker);
    SkinComponent skin;
    skin.skeleton = skeletonHandle;
    world.Add<SkinComponent>(walker, skin);
    AnimationPlayerComponent animator;
    animator.controllerAssetPath = "Walker.animctrl";
    animator.applyRootMotion = true;
    animator.Play();
    world.Add<AnimationPlayerComponent>(walker, animator);
    system.Update(world, 0.f);
    auto* walking = world.Get<AnimationPlayerComponent>(walker);
    CHECK(ctx, walking->SetParameter(0, 0.5f));
    system.Update(world, 0.1f);    // both 1 s clips: phase 0.1, 0.2 m each
    CHECK(ctx, walking->hasRootMotion && NearVec3(walking->rootMotionPosition, {0.1f, 0.f, 0.1f}, 1e-4f));
    CHECK(ctx, NearVec3(world.Get<SkinComponent>(walker)->bonePalette[0].TransformPoint({0.f, 0.f, 0.f}), {0.f, 0.f, 0.f}, 1e-4f));
    walking->SetParameter(0, 1.f);
    system.Update(world, 0.25f);
    CHECK(ctx, NearVec3(walking->rootMotionPosition, {0.5f, 0.f, 0.f}, 1e-4f));
    fs::remove_all(root);
}

namespace {

// Idle in the middle (2 s), Walk forward and back (1 s), Run right and left
// (0.5 s) on "strafe" (x) and "forward" (y).
engine::addons::animation::AnimationControllerAsset MakeBlendSpace2DAsset()
{
    namespace ac = engine::addons::animation;
    ac::AnimationControllerAsset a;
    a.parameters = {{"p1", "strafe", ac::AnimationParameterType::Float, 0.f},
                    {"p2", "forward", ac::AnimationParameterType::Float, 0.f}};
    ac::AnimationStateDesc move;
    move.id = "s1";
    move.name = "Move";
    move.kind = ac::AnimationStateKind::BlendSpace2D;
    move.blendParameterId = "p1";
    move.blendParameterIdY = "p2";
    move.samples = {{"idle", 0.f, 0.f}, {"walk", 0.f, 1.f}, {"walk", 0.f, -1.f}, {"run", 1.f, 0.f}, {"run", -1.f, 0.f}};
    a.states = {move};
    a.entryState = "s1";
    return a;
}

} // namespace

static void TestBlendSpace2DFileRoundTrip(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const ac::AnimationControllerAsset asset = MakeBlendSpace2DAsset();
    const std::string json = ac::SerializeAnimationController(asset);
    const auto hasVersion = [](const std::string& text, int version) {
        return text.find("\"kromanimctrl\": " + std::to_string(version)) != std::string::npos ||
               text.find("\"kromanimctrl\":" + std::to_string(version)) != std::string::npos;
    };
    CHECK(ctx, hasVersion(json, 5));
    CHECK(ctx, json.find("blend2d") != std::string::npos && json.find("paramX") != std::string::npos &&
                   json.find("paramY") != std::string::npos);
    ac::AnimationControllerAsset parsed;
    std::string error;
    CHECK(ctx, ac::ParseAnimationController(json, parsed, &error));
    CHECK(ctx, parsed == asset);
    CHECK(ctx, parsed.states[0].samples.size() == 5u && parsed.states[0].samples[2].positionY == -1.f &&
                   parsed.states[0].samples[4].position == -1.f);
    CHECK(ctx, ac::SerializeAnimationController(parsed) == json);

    // Files without a 2D blend space keep their version: 1D stays 2, plain stays 1.
    CHECK(ctx, hasVersion(ac::SerializeAnimationController(MakeBlendSpaceAsset()), 2));
    ac::AnimationControllerAsset plain = asset;
    plain.states = {{"s1", "Idle", ac::AnimationStateKind::Clip, "idle", 1.f, 0.f, 0.f}};
    CHECK(ctx, hasVersion(ac::SerializeAnimationController(plain), 1));
    // A 2D blend space in a layer counts as well.
    ac::AnimationLayerDesc layer;
    layer.id = "l1";
    layer.name = "Upper";
    layer.graph.states = asset.states;
    layer.graph.entryState = "s1";
    plain.layers = {layer};
    const std::string layered = ac::SerializeAnimationController(plain);
    CHECK(ctx, hasVersion(layered, 5));
    CHECK(ctx, ac::ParseAnimationController(layered, parsed, &error) && parsed == plain);
    // A file of a newer version is refused.
    CHECK(ctx, !ac::ParseAnimationController(R"({"kromanimctrl":7,"entry":"","states":[]})", parsed, &error));
}

static void TestBlendSpace2DWeights(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const auto c = ac::CompileAnimationController(MakeBlendSpace2DAsset(), FakeBlendClips());
    CHECK(ctx, c.problems.empty());
    CHECK(ctx, c.states[0].kind == ac::AnimationStateKind::BlendSpace2D && c.states[0].sampleCount == 5u &&
                   c.states[0].blendParameter == 0 && c.states[0].blendParameterY == 1 && c.states[0].looping &&
                   Near(c.states[0].duration, 2.f));
    // Four triangles around Idle, the square of the other four as border.
    CHECK(ctx, c.states[0].triangleCount == 4u && c.states[0].edgeCount == 4u);
    // Shares of the five samples (file order) at a point.
    const auto check = [&](const ac::CompiledAnimationController& compiled, float x, float y, std::initializer_list<float> shares) {
        const auto w = ac::EvaluateBlendSpace2D(compiled, 0, x, y);
        int32_t index = 0;
        float sum = 0.f;
        for (const float share : shares)
        {
            CHECK(ctx, Near(w.WeightOf(index), share, 1e-4f));
            sum += w.WeightOf(index);
            ++index;
        }
        CHECK(ctx, Near(sum, 1.f, 1e-4f));
        return w;
    };
    // On a sample: that clip alone.
    auto w = check(c, 0.f, 0.f, {1.f, 0.f, 0.f, 0.f, 0.f});
    CHECK(ctx, w.a == 0 && w.b == 0 && w.c == -1);
    check(c, 0.f, 1.f, {0.f, 1.f, 0.f, 0.f, 0.f});
    check(c, -1.f, 0.f, {0.f, 0.f, 0.f, 0.f, 1.f});
    // On an edge between two samples: those two.
    w = check(c, 0.5f, 0.f, {0.5f, 0.f, 0.f, 0.5f, 0.f});
    CHECK(ctx, w.c == -1);
    // Inside a triangle: barycentric.
    w = check(c, 0.25f, 0.25f, {0.5f, 0.25f, 0.f, 0.25f, 0.f});
    CHECK(ctx, w.c >= 0 && w.Dominant() == 0);
    check(c, -0.2f, -0.6f, {0.2f, 0.f, 0.6f, 0.f, 0.2f});
    CHECK(ctx, ac::EvaluateBlendSpace2D(c, 0, 0.1f, 0.7f).Dominant() == 1);
    // Outside: the nearest point of the border (an edge, or a corner).
    check(c, 2.f, 2.f, {0.f, 0.5f, 0.f, 0.5f, 0.f});
    check(c, 1.f, 0.5f, {0.f, 0.25f, 0.f, 0.75f, 0.f});
    check(c, 0.f, 5.f, {0.f, 1.f, 0.f, 0.f, 0.f});
    check(c, 9.f, 0.f, {0.f, 0.f, 0.f, 1.f, 0.f});
    check(c, std::numeric_limits<float>::quiet_NaN(), 0.f, {1.f, 0.f, 0.f, 0.f, 0.f});

    // Axes of different units count alike: x in degrees gives the same shares.
    auto wide = MakeBlendSpace2DAsset();
    for (auto& sample : wide.states[0].samples)
        sample.position *= 180.f;
    const auto wideCompiled = ac::CompileAnimationController(wide, FakeBlendClips());
    CHECK(ctx, wideCompiled.states[0].triangleCount == 4u);
    check(wideCompiled, 45.f, 0.25f, {0.5f, 0.25f, 0.f, 0.25f, 0.f});
    check(wideCompiled, 360.f, 2.f, {0.f, 0.5f, 0.f, 0.5f, 0.f});

    // Phase sync as in 1D: the cycle is the mix of the three durations
    // (0.5 * 2 s + 0.25 * 1 s + 0.25 * 0.5 s), every clip at the same phase.
    ac::AnimationControllerInstance in;
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 0.25f;
    in.parameters[1] = 0.25f;
    CHECK(ctx, Near(ac::BlendSpaceCycleDuration(c, ac::BlendSpaceWeightsOf(c, 0, in)), 1.375f));
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.6875f));
    CHECK(ctx, Near(ac::NormalizedStateTime(c, 0, in.currentTime), 0.5f));
    CHECK(ctx, Near(ac::BlendSampleTime(c, 0, 0, in.currentTime), 1.f) && Near(ac::BlendSampleTime(c, 0, 3, in.currentTime), 0.25f));

    // A 3 x 3 grid (four points on every circle): eight triangles, and inside the
    // shares give the point back.
    auto grid = MakeBlendSpace2DAsset();
    grid.states[0].samples.clear();
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
            grid.states[0].samples.push_back({"walk", static_cast<float>(x) * 2.f, static_cast<float>(y) * 3.f});
    const auto gridCompiled = ac::CompileAnimationController(grid, FakeBlendClips());
    CHECK(ctx, gridCompiled.problems.empty() && gridCompiled.states[0].triangleCount == 8u && gridCompiled.states[0].edgeCount == 8u);
    for (int step = 0; step <= 40; ++step)
    {
        const float x = 4.f * static_cast<float>((step * 7) % 41) / 40.f;
        const float y = 6.f * static_cast<float>((step * 13) % 41) / 40.f;
        const auto shares = ac::EvaluateBlendSpace2D(gridCompiled, 0, x, y);
        float sum = 0.f, backX = 0.f, backY = 0.f;
        for (int32_t sample = 0; sample < 9; ++sample)
        {
            const float share = shares.WeightOf(sample);
            CHECK(ctx, share >= 0.f);
            sum += share;
            backX += share * gridCompiled.blendSamples[static_cast<size_t>(sample)].position;
            backY += share * gridCompiled.blendSamples[static_cast<size_t>(sample)].positionY;
        }
        CHECK(ctx, Near(sum, 1.f, 1e-4f) && Near(backX, std::min(x, 4.f), 1e-3f) && Near(backY, std::min(y, 6.f), 1e-3f));
    }
    CHECK(ctx, Near(ac::EvaluateBlendSpace2D(gridCompiled, 0, 2.f, 3.f).WeightOf(4), 1.f, 1e-5f));

    // All on one line: like a 1D blend space along it.
    auto line = MakeBlendSpace2DAsset();
    line.states[0].samples = {{"walk", 1.f, 1.f}, {"idle", 0.f, 0.f}, {"run", 3.f, 3.f}};
    const auto lineCompiled = ac::CompileAnimationController(line, FakeBlendClips());
    CHECK(ctx, lineCompiled.problems.empty() && lineCompiled.states[0].triangleCount == 0u && lineCompiled.states[0].edgeCount == 2u);
    check(lineCompiled, 2.f, 2.f, {0.5f, 0.f, 0.5f});
    check(lineCompiled, 1.f, 0.f, {0.5f, 0.5f, 0.f});   // beside the line: its nearest point
    check(lineCompiled, -4.f, -1.f, {0.f, 1.f, 0.f});
    check(lineCompiled, 9.f, 9.f, {0.f, 0.f, 1.f});
    // Two clips, one clip, none.
    line.states[0].samples = {{"idle", 0.f, 0.f}, {"run", 0.f, 2.f}};
    const auto pairCompiled = ac::CompileAnimationController(line, FakeBlendClips());
    check(pairCompiled, 5.f, 0.5f, {0.75f, 0.25f});
    line.states[0].samples = {{"idle", 4.f, 4.f}};
    const auto oneCompiled = ac::CompileAnimationController(line, FakeBlendClips());
    CHECK(ctx, oneCompiled.problems.empty());
    check(oneCompiled, -3.f, 8.f, {1.f});
    line.states[0].samples.clear();
    const auto noneCompiled = ac::CompileAnimationController(line, FakeBlendClips());
    CHECK(ctx, noneCompiled.problems.size() == 1u && ac::EvaluateBlendSpace2D(noneCompiled, 0, 0.f, 0.f).a == -1);

    // Problems: clips at the same place, the same parameter twice, a missing one.
    auto bad = MakeBlendSpace2DAsset();
    bad.states[0].samples.push_back({"walk", 1.f, 0.f});   // onto Run
    const auto sameCompiled = ac::CompileAnimationController(bad, FakeBlendClips());
    CHECK(ctx, sameCompiled.problems.size() == 1u && sameCompiled.problems[0].find("same position") != std::string::npos);
    CHECK(ctx, sameCompiled.states[0].triangleCount == 4u);
    check(sameCompiled, 1.f, 0.f, {0.f, 0.f, 0.f, 1.f, 0.f, 0.f});   // the first of the two plays
    bad = MakeBlendSpace2DAsset();
    bad.states[0].blendParameterIdY = "p1";
    CHECK(ctx, ac::CompileAnimationController(bad, FakeBlendClips()).problems.size() == 1u);
    bad.states[0].blendParameterIdY.clear();
    const auto oneAxis = ac::CompileAnimationController(bad, FakeBlendClips());
    CHECK(ctx, oneAxis.problems.size() == 1u && oneAxis.states[0].blendParameterY == -1);
    // The axis without parameter stays at 0.
    ac::ResetAnimationController(oneAxis, in);
    in.parameters[0] = 0.5f;
    in.parameters[1] = 1.f;
    CHECK(ctx, Near(ac::BlendSpaceWeightsOf(oneAxis, 0, in).WeightOf(3), 0.5f, 1e-4f) &&
                   Near(ac::BlendSpaceWeightsOf(oneAxis, 0, in).WeightOf(0), 0.5f, 1e-4f));
}

static void TestBlendSpace2DInAnimationSystem(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_blend_space_2d_system";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    // Node clips holding the object at a place; one event in the middle of each.
    const auto addClip = [&](const char* path, math::Vec3 place, float duration, const char* event) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = duration;
        clip->looping = true;
        clip->events = {{duration * 0.5f, event, 0.f, {}}};
        AnimationChannel channel;
        channel.targetName = "Box";
        channel.targetIndex = 0;
        channel.property = AnimationTargetProperty::Translation;
        SetKey(channel, 0.f, place, {});
        SetKey(channel, duration, place, {});
        clip->channels.push_back(channel);
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    addClip("Clips/idle.anim#Idle", {0.f, 0.f, 0.f}, 1.f, "IdleStep");
    addClip("Clips/side.anim#Side", {10.f, 0.f, 0.f}, 1.f, "SideStep");
    addClip("Clips/fwd.anim#Fwd", {0.f, 10.f, 0.f}, 1.f, "FwdStep");
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/walker.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeOneBoneSkeleton()));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/stand", std::make_unique<AnimationClip>(MakeRootMotionClip({0.f, 0.f, 0.f})));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/fwd", std::make_unique<AnimationClip>(MakeRootMotionClip({0.f, 0.f, 1.f})));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/side", std::make_unique<AnimationClip>(MakeRootMotionClip({1.f, 0.f, 0.f})));

    // Middle (0, 0), side (1, 0), forward (0, 1).
    const auto writeController = [&](const char* file, const char* middle, const char* side, const char* forward) {
        ac::AnimationControllerAsset asset;
        asset.parameters = {{"p1", "strafe", ac::AnimationParameterType::Float, 0.f},
                            {"p2", "forward", ac::AnimationParameterType::Float, 0.f}};
        ac::AnimationStateDesc move;
        move.id = "s1";
        move.name = "Move";
        move.kind = ac::AnimationStateKind::BlendSpace2D;
        move.blendParameterId = "p1";
        move.blendParameterIdY = "p2";
        move.samples = {{middle, 0.f, 0.f}, {side, 1.f, 0.f}, {forward, 0.f, 1.f}};
        asset.states = {move};
        asset.entryState = "s1";
        std::ofstream(root / file) << ac::SerializeAnimationController(asset);
    };
    writeController("Box.animctrl", "Clips/idle.anim#Idle", "Clips/side.anim#Side", "Clips/fwd.anim#Fwd");
    writeController("Walker.animctrl", "Models/walker.glb#clip/stand", "Models/walker.glb#clip/side", "Models/walker.glb#clip/fwd");

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    const EntityID box = world.CreateEntity();
    world.Add<TransformComponent>(box);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Box.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(box, player);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    const auto names = [&] {
        std::string joined;
        for (const auto& fired : system.FiredEvents())
            joined += fired.event->name + " ";
        return joined;
    };

    // Pose: the mix of the three clips by weight (0.25 Idle, 0.25 Side, 0.5 Fwd).
    system.Update(world, 0.f);
    auto* live = world.Get<AnimationPlayerComponent>(box);
    CHECK(ctx, live->SetParameter(0, 0.25f) && live->SetParameter(1, 0.5f));
    system.Update(world, 0.f);
    CHECK(ctx, NearVec3(world.Get<TransformComponent>(box)->localPosition, {2.5f, 5.f, 0.f}, 1e-4f));
    // Events from the clip with the highest weight only.
    system.Update(world, 0.6f);
    CHECK(ctx, names() == "FwdStep ");
    live->SetParameter(0, 0.7f);
    live->SetParameter(1, 0.1f);
    system.Update(world, 1.f);     // phase 0.6 -> 1.6
    CHECK(ctx, names() == "SideStep ");
    // Outside the triangle: pulled onto the edge Side - Fwd.
    live->SetParameter(0, 3.f);
    live->SetParameter(1, 3.f);
    system.Update(world, 0.f);
    CHECK(ctx, NearVec3(world.Get<TransformComponent>(box)->localPosition, {5.f, 5.f, 0.f}, 1e-4f));
    live->SetParameter(0, -2.f);
    live->SetParameter(1, -2.f);
    system.Update(world, 0.f);
    CHECK(ctx, NearVec3(world.Get<TransformComponent>(box)->localPosition, {0.f, 0.f, 0.f}, 1e-4f));

    // Root motion: the deltas of the three clips mixed by weight, removed from the pose.
    const EntityID walker = world.CreateEntity();
    world.Add<TransformComponent>(walker);
    SkinComponent skin;
    skin.skeleton = skeletonHandle;
    world.Add<SkinComponent>(walker, skin);
    AnimationPlayerComponent animator;
    animator.controllerAssetPath = "Walker.animctrl";
    animator.applyRootMotion = true;
    animator.Play();
    world.Add<AnimationPlayerComponent>(walker, animator);
    system.Update(world, 0.f);
    auto* walking = world.Get<AnimationPlayerComponent>(walker);
    CHECK(ctx, walking->SetParameter(0, 0.5f) && walking->SetParameter(1, 0.25f));
    system.Update(world, 0.1f);    // 1 s clips: phase 0.1, 0.2 m each; 0.5 side + 0.25 forward
    CHECK(ctx, walking->hasRootMotion && NearVec3(walking->rootMotionPosition, {0.1f, 0.f, 0.05f}, 1e-4f));
    CHECK(ctx, NearVec3(world.Get<SkinComponent>(walker)->bonePalette[0].TransformPoint({0.f, 0.f, 0.f}), {0.f, 0.f, 0.f}, 1e-4f));
    walking->SetParameter(0, 0.f);
    walking->SetParameter(1, 1.f);
    system.Update(world, 0.25f);
    CHECK(ctx, NearVec3(walking->rootMotionPosition, {0.f, 0.f, 0.5f}, 1e-4f));
    fs::remove_all(root);
}

namespace {

// Walk (1 s) and Run (0.5 s) in sync group "Loco", switched by the bool "fast"
// with a 0.5 s cross-fade; Jump (does not loop) outside.
engine::addons::animation::AnimationControllerAsset MakeSyncGroupAsset(const char* group = "Loco")
{
    namespace ac = engine::addons::animation;
    ac::AnimationControllerAsset a;
    a.parameters = {{"p1", "fast", ac::AnimationParameterType::Bool, 0.f}};
    a.states = {{"s1", "Walk", ac::AnimationStateKind::Clip, "walk", 1.f, 0.f, 0.f},
                {"s2", "Run", ac::AnimationStateKind::Clip, "run", 1.f, 10.f, 0.f}};
    a.states[0].syncGroup = group;
    a.states[1].syncGroup = group;
    a.entryState = "s1";
    ac::AnimationTransitionDesc toRun;
    toRun.id = "t1";
    toRun.from = "s1";
    toRun.to = "s2";
    toRun.conditions = {{"p1", ac::AnimationConditionOp::IsTrue, 0.f}};
    toRun.blendDuration = 0.5f;
    ac::AnimationTransitionDesc toWalk = toRun;
    toWalk.id = "t2";
    toWalk.from = "s2";
    toWalk.to = "s1";
    toWalk.conditions = {{"p1", ac::AnimationConditionOp::IsFalse, 0.f}};
    a.transitions = {toRun, toWalk};
    return a;
}

} // namespace

static void TestSyncGroupFileRoundTrip(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const auto hasVersion = [](const std::string& text, int version) {
        return text.find("\"kromanimctrl\": " + std::to_string(version)) != std::string::npos ||
               text.find("\"kromanimctrl\":" + std::to_string(version)) != std::string::npos;
    };
    const ac::AnimationControllerAsset asset = MakeSyncGroupAsset();
    const std::string json = ac::SerializeAnimationController(asset);
    CHECK(ctx, hasVersion(json, 6) && json.find("\"syncGroup\"") != std::string::npos);
    ac::AnimationControllerAsset parsed;
    std::string error;
    CHECK(ctx, ac::ParseAnimationController(json, parsed, &error));
    CHECK(ctx, parsed == asset && parsed.states[1].syncGroup == "Loco");
    CHECK(ctx, ac::SerializeAnimationController(parsed) == json);

    // Without a group nothing changes: no key, and every file keeps its version.
    const std::string plain = ac::SerializeAnimationController(MakeSyncGroupAsset(""));
    CHECK(ctx, hasVersion(plain, 1) && plain.find("syncGroup") == std::string::npos);
    CHECK(ctx, hasVersion(ac::SerializeAnimationController(MakeBlendSpaceAsset()), 2));
    CHECK(ctx, hasVersion(ac::SerializeAnimationController(MakeBlendSpace2DAsset()), 5));
    // A group on a blend space, and one inside a layer, count as well.
    ac::AnimationControllerAsset blend = MakeBlendSpace2DAsset();
    blend.states[0].syncGroup = "Loco";
    const std::string blendJson = ac::SerializeAnimationController(blend);
    CHECK(ctx, hasVersion(blendJson, 6));
    CHECK(ctx, ac::ParseAnimationController(blendJson, parsed, &error) && parsed == blend);
    ac::AnimationControllerAsset layered = MakeSyncGroupAsset("");
    ac::AnimationLayerDesc layer;
    layer.id = "l1";
    layer.name = "Upper";
    layer.graph.states = asset.states;
    layer.graph.entryState = "s1";
    layered.layers = {layer};
    const std::string layeredJson = ac::SerializeAnimationController(layered);
    CHECK(ctx, hasVersion(layeredJson, 6));
    CHECK(ctx, ac::ParseAnimationController(layeredJson, parsed, &error) && parsed == layered);
}

static void TestSyncGroupCrossFade(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const auto c = ac::CompileAnimationController(MakeSyncGroupAsset(), FakeBlendClips());
    CHECK(ctx, c.problems.empty());
    CHECK(ctx, c.syncGroups.size() == 1u && c.states[0].syncGroup == 0 && c.states[1].syncGroup == 0 && ac::StatesSync(c, 0, 1));
    const auto phase = [&](const ac::CompiledAnimationController& m, int32_t state, float time) {
        const float n = ac::NormalizedStateTime(m, state, time);
        return n - std::floor(n);
    };

    ac::AnimationControllerInstance in;
    ac::ResetAnimationController(c, in);
    CHECK(ctx, !ac::StepAnimationController(c, in, 1.3f));   // Walk, second cycle: phase 0.3
    in.parameters[0] = 1.f;
    CHECK(ctx, ac::StepAnimationController(c, in, 0.f));
    // Run starts where Walk's cycle is, not at 0.
    CHECK(ctx, in.current == 1 && in.previous == 0 && in.synced);
    CHECK(ctx, Near(in.currentTime, 0.15f, 1e-5f) && Near(phase(c, 1, in.currentTime), 0.3f, 1e-5f));
    // Fade weight 0: the pace of Walk (1 s per cycle) for both.
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.1f));
    CHECK(ctx, Near(phase(c, 1, in.currentTime), 0.4f, 1e-5f) && Near(phase(c, 0, in.previousTime), 0.4f, 1e-5f));
    CHECK(ctx, Near(in.steppedCurrent, 0.05f, 1e-5f) && Near(in.steppedPrevious, 0.1f, 1e-5f));
    // Weight 0.2: one cycle lasts 1 + (0.5 - 1) * 0.2 = 0.9 s.
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.15f));
    CHECK(ctx, Near(phase(c, 1, in.currentTime), 0.4f + 0.15f / 0.9f, 1e-5f));
    CHECK(ctx, Near(phase(c, 0, in.previousTime), phase(c, 1, in.currentTime), 1e-5f));
    // Many small steps: both stay on one phase until the fade ends.
    for (int i = 0; i < 4; ++i)
    {
        (void)ac::StepAnimationController(c, in, 0.05f);
        if (in.Blending())
            CHECK(ctx, in.synced && Near(phase(c, 0, in.previousTime), phase(c, 1, in.currentTime), 1e-4f));
    }
    (void)ac::StepAnimationController(c, in, 0.1f);
    CHECK(ctx, !in.Blending() && !in.synced);
    // Alone again: Run at its own pace.
    const float before = in.currentTime;
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.1f));
    CHECK(ctx, Near(in.currentTime - before, 0.1f, 1e-5f) && Near(in.steppedCurrent, 0.1f, 1e-5f));

    // A fade that interrupts another takes the phase of the state left, then runs alone.
    ac::ResetAnimationController(c, in);
    (void)ac::StepAnimationController(c, in, 0.3f);
    in.parameters[0] = 1.f;
    (void)ac::StepAnimationController(c, in, 0.f);
    (void)ac::StepAnimationController(c, in, 0.1f);          // both at phase 0.4, still fading
    in.parameters[0] = 0.f;
    CHECK(ctx, ac::StepAnimationController(c, in, 0.f));
    CHECK(ctx, in.current == 0 && in.previousFrozen && in.previous < 0 && !in.synced);
    CHECK(ctx, Near(in.currentTime, 0.4f, 1e-5f));
    CHECK(ctx, !ac::StepAnimationController(c, in, 0.1f) && Near(in.currentTime, 0.5f, 1e-5f));

    // A cut (no blend time) and a direct cross-fade keep the phase too.
    ac::ResetAnimationController(c, in);
    (void)ac::StepAnimationController(c, in, 0.6f);
    ac::CrossFadeToState(c, in, 1, 0.f);
    CHECK(ctx, !in.Blending() && !in.synced && Near(in.currentTime, 0.3f, 1e-5f));
    ac::CrossFadeToState(c, in, 0, 0.25f);
    CHECK(ctx, in.synced && Near(in.currentTime, 0.6f, 1e-5f));
    // Entering the same state again starts it at 0.
    ac::CrossFadeToState(c, in, 0, 0.f);
    CHECK(ctx, Near(in.currentTime, 0.f));

    // State speed counts: Run at double speed has a 0.25 s cycle.
    ac::AnimationControllerAsset fast = MakeSyncGroupAsset();
    fast.states[1].speed = 2.f;
    const auto cf = ac::CompileAnimationController(fast, FakeBlendClips());
    ac::ResetAnimationController(cf, in);
    in.parameters[0] = 1.f;
    (void)ac::StepAnimationController(cf, in, 0.f);
    (void)ac::StepAnimationController(cf, in, 0.25f);         // weight 0: Walk's pace
    (void)ac::StepAnimationController(cf, in, 0.0625f);       // weight 0.5: cycle 0.625 s -> 0.1
    CHECK(ctx, Near(phase(cf, 1, in.currentTime), 0.35f, 1e-5f) && Near(phase(cf, 0, in.previousTime), 0.35f, 1e-5f));

    // Without groups (or with different ones) nothing changes: the state entered starts at 0.
    for (const bool different : {false, true})
    {
        ac::AnimationControllerAsset asset = MakeSyncGroupAsset(different ? "A" : "");
        if (different)
            asset.states[1].syncGroup = "B";
        const auto plain = ac::CompileAnimationController(asset, FakeBlendClips());
        ac::ResetAnimationController(plain, in);
        (void)ac::StepAnimationController(plain, in, 0.3f);
        in.parameters[0] = 1.f;
        CHECK(ctx, ac::StepAnimationController(plain, in, 0.f));
        CHECK(ctx, !in.synced && Near(in.currentTime, 0.f));
        (void)ac::StepAnimationController(plain, in, 0.1f);
        CHECK(ctx, Near(in.currentTime, 0.1f, 1e-5f) && Near(in.previousTime, 0.4f, 1e-5f));
    }
}

static void TestSyncGroupBlendSpaceAndProblems(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    // The blend space "Move" (Idle 2 s, Walk 1 s, Run 0.5 s on "speed") and the
    // clip state "Stride" (Walk) in one group.
    ac::AnimationControllerAsset asset = MakeBlendSpaceAsset();
    asset.states[0].syncGroup = "Loco";
    asset.states.push_back({"s3", "Stride", ac::AnimationStateKind::Clip, "walk", 1.f, 20.f, 0.f});
    asset.states[2].syncGroup = "Loco";
    const auto c = ac::CompileAnimationController(asset, FakeBlendClips());
    CHECK(ctx, ac::StatesSync(c, 0, 2) && !ac::StatesSync(c, 0, 1));
    ac::AnimationControllerInstance in;
    ac::ResetAnimationController(c, in);
    in.parameters[0] = 0.75f;                                   // Idle/Walk half each: cycle 1.5 s
    (void)ac::StepAnimationController(c, in, 0.6f);             // phase 0.4
    ac::CrossFadeToState(c, in, 2, 0.5f);
    CHECK(ctx, in.synced && Near(in.currentTime, 0.4f, 1e-5f)); // clip time of the 1 s clip
    (void)ac::StepAnimationController(c, in, 0.15f);            // weight 0: the blend space's pace
    CHECK(ctx, Near(in.previousTime, 0.5f, 1e-5f) && Near(in.currentTime, 0.5f, 1e-5f));
    (void)ac::StepAnimationController(c, in, 0.125f);           // weight 0.3: cycle 1.5 - 0.5 * 0.3 = 1.35 s
    CHECK(ctx, Near(in.previousTime, 0.5f + 0.125f / 1.35f, 1e-5f) && Near(in.currentTime, in.previousTime, 1e-5f));
    (void)ac::StepAnimationController(c, in, 1.f);
    CHECK(ctx, !in.Blending());
    // Back into the blend space: its phase is taken from the clip state.
    const float n = ac::NormalizedStateTime(c, 2, in.currentTime);
    ac::CrossFadeToState(c, in, 0, 0.5f);
    CHECK(ctx, in.synced && Near(in.currentTime, n - std::floor(n), 1e-5f));

    // A state that does not loop ignores its group; a group of one is reported.
    ac::AnimationControllerAsset odd = MakeSyncGroupAsset();
    odd.states[1].clipAssetPath = "jump";
    const auto co = ac::CompileAnimationController(odd, FakeBlendClips());
    CHECK(ctx, co.states[1].syncGroup < 0 && co.states[0].syncGroup == 0 && !ac::StatesSync(co, 0, 1));
    const auto reported = [&](const char* text) {
        return std::any_of(co.problems.begin(), co.problems.end(),
                           [&](const std::string& problem) { return problem.find(text) != std::string::npos; });
    };
    CHECK(ctx, reported("does not loop") && reported("only one looping state"));
    ac::ResetAnimationController(co, in);
    (void)ac::StepAnimationController(co, in, 0.3f);
    in.parameters[0] = 1.f;
    CHECK(ctx, ac::StepAnimationController(co, in, 0.f));
    CHECK(ctx, !in.synced && Near(in.currentTime, 0.f));
}

static void TestSyncGroupInAnimationSystem(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_sync_group_system";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    const auto addClip = [&](const char* path, float duration, const char* event) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = duration;
        clip->looping = true;
        clip->events = {{duration * 0.5f, event, 0.f, {}}};
        AnimationChannel channel;
        channel.targetName = "Box";
        channel.targetIndex = 0;
        channel.property = AnimationTargetProperty::Translation;
        SetKey(channel, 0.f, math::Vec3{0.f, 0.f, 0.f}, {});
        SetKey(channel, duration, math::Vec3{0.f, 0.f, 0.f}, {});
        clip->channels.push_back(channel);
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    addClip("Clips/walk.anim#Walk", 1.f, "WalkStep");
    addClip("Clips/run.anim#Run", 0.5f, "RunStep");
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/walker.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeOneBoneSkeleton()));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/fwd", std::make_unique<AnimationClip>(MakeRootMotionClip({0.f, 0.f, 1.f})));
    (void)assets.GetOrAddAnimation("Models/walker.glb#clip/side", std::make_unique<AnimationClip>(MakeRootMotionClip({1.f, 0.f, 0.f})));

    const auto writeController = [&](const char* file, const char* walk, const char* run, float runSpeed) {
        ac::AnimationControllerAsset asset = MakeSyncGroupAsset();
        asset.states[0].clipAssetPath = walk;
        asset.states[1].clipAssetPath = run;
        asset.states[1].speed = runSpeed;
        std::ofstream(root / file) << ac::SerializeAnimationController(asset);
    };
    writeController("Box.animctrl", "Clips/walk.anim#Walk", "Clips/run.anim#Run", 1.f);
    // Walk moves forward, "Run" sideways at double speed (both 1 s clips, 2 m per cycle).
    writeController("Walker.animctrl", "Models/walker.glb#clip/fwd", "Models/walker.glb#clip/side", 2.f);

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    const EntityID box = world.CreateEntity();
    world.Add<TransformComponent>(box);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Box.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(box, player);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    const auto names = [&] {
        std::string joined;
        for (const auto& fired : system.FiredEvents())
            joined += fired.event->name + " ";
        return joined;
    };

    // Events follow the time really played: Run enters at phase 0.4 and passes
    // its step (phase 0.5) in the next 0.2 s; from 0 it would not get there.
    system.Update(world, 0.f);
    system.Update(world, 0.4f);
    auto* live = world.Get<AnimationPlayerComponent>(box);
    CHECK(ctx, live->SetParameter(0, 1.f));
    system.Update(world, 0.f);
    CHECK(ctx, live->controllerState.instance.current == 1 && live->controllerState.instance.synced);
    CHECK(ctx, names().empty());
    system.Update(world, 0.2f);
    CHECK(ctx, names() == "RunStep ");

    // Root motion covers the shared phase step: 0.1 s at Walk's pace is a tenth
    // of a cycle for both (0.2 m each), mixed by the fade weight 0.2.
    const EntityID walker = world.CreateEntity();
    world.Add<TransformComponent>(walker);
    SkinComponent skin;
    skin.skeleton = skeletonHandle;
    world.Add<SkinComponent>(walker, skin);
    AnimationPlayerComponent animator;
    animator.controllerAssetPath = "Walker.animctrl";
    animator.applyRootMotion = true;
    animator.Play();
    world.Add<AnimationPlayerComponent>(walker, animator);
    system.Update(world, 0.f);
    auto* walking = world.Get<AnimationPlayerComponent>(walker);
    CHECK(ctx, walking->SetParameter(0, 1.f));
    system.Update(world, 0.f);
    CHECK(ctx, walking->controllerState.instance.synced);
    system.Update(world, 0.1f);
    CHECK(ctx, walking->hasRootMotion && NearVec3(walking->rootMotionPosition, {0.04f, 0.f, 0.16f}, 1e-4f));
    fs::remove_all(root);
}

namespace {

// Base: Walk (all bones x = 1). Layer "Upper Body" on Spine (and Arm below it):
// Empty until the trigger "fire", then Shoot (all bones y = 2, 0.5 s) and back.
engine::addons::animation::AnimationControllerAsset MakeLayeredAsset(float layerWeight)
{
    namespace ac = engine::addons::animation;
    ac::AnimationControllerAsset a;
    a.parameters = {{"p1", "speed", ac::AnimationParameterType::Float, 0.f},
                    {"p2", "fire", ac::AnimationParameterType::Trigger, 0.f}};
    a.states = {{"s1", "Walk", ac::AnimationStateKind::Clip, "Clips/walk.anim#Walk", 1.f, 0.f, 0.f}};
    a.entryState = "s1";
    ac::AnimationLayerDesc layer;
    layer.id = "l1";
    layer.name = "Upper Body";
    layer.weight = layerWeight;
    layer.maskBones = {"Spine"};
    layer.graph.states = {{"s2", "Empty", ac::AnimationStateKind::Clip, "", 1.f, 0.f, 0.f},
                          {"s3", "Shoot", ac::AnimationStateKind::Clip, "Clips/shoot.anim#Shoot", 1.f, 10.f, 0.f}};
    layer.graph.entryState = "s2";
    ac::AnimationTransitionDesc fire;
    fire.id = "t1";
    fire.from = ac::kAnyStateId;
    fire.to = "s3";
    fire.conditions = {{"p2", ac::AnimationConditionOp::Triggered, 0.f}};
    fire.blendDuration = 0.f;
    ac::AnimationTransitionDesc back;
    back.id = "t2";
    back.from = "s3";
    back.to = "s2";
    back.hasExitTime = true;
    back.exitTime = 1.f;
    back.blendDuration = 0.f;
    layer.graph.transitions = {fire, back};
    layer.graph.anyPosY = 300.f;
    a.layers = {layer};
    return a;
}

// Hips (0) -> Spine (1) -> Arm (2); Hips -> Leg (3).
[[nodiscard]] SkeletonAsset MakeLayerSkeleton()
{
    SkeletonAsset skeleton;
    skeleton.bones.push_back({"Hips", -1, math::Mat4::Identity()});
    skeleton.bones.push_back({"Spine", 0, math::Mat4::Identity()});
    skeleton.bones.push_back({"Arm", 1, math::Mat4::Identity()});
    skeleton.bones.push_back({"Leg", 0, math::Mat4::Identity()});
    return skeleton;
}

} // namespace

static void TestLayerFileRoundTrip(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const ac::AnimationControllerAsset asset = MakeLayeredAsset(0.75f);
    const std::string json = ac::SerializeAnimationController(asset);
    CHECK(ctx, json.find("\"kromanimctrl\": 3") != std::string::npos || json.find("\"kromanimctrl\":3") != std::string::npos);
    ac::AnimationControllerAsset parsed;
    std::string error;
    CHECK(ctx, ac::ParseAnimationController(json, parsed, &error));
    CHECK(ctx, parsed == asset);
    CHECK(ctx, ac::SerializeAnimationController(parsed) == json);

    // Without layers nothing changes: an old file writes back byte for byte.
    ac::AnimationControllerAsset plain = asset;
    plain.layers.clear();
    const std::string plainJson = ac::SerializeAnimationController(plain);
    CHECK(ctx, plainJson.find("layers") == std::string::npos && plainJson.find("\"kromanimctrl\": 3") == std::string::npos &&
                   plainJson.find("\"kromanimctrl\":3") == std::string::npos);
    ac::AnimationControllerAsset plainParsed;
    CHECK(ctx, ac::ParseAnimationController(plainJson, plainParsed, &error) && plainParsed == plain);

    // New ids are unique over the layers too.
    for (int i = 0; i < 50; ++i)
    {
        const std::string id = asset.NewId('s');
        CHECK(ctx, id != "s2" && id != "s3" && id != "l1");
    }

    // Compiling: the layer is its own machine over the same parameters; problems name it.
    const auto clips = [](const std::string& path) {
        ac::AnimationClipInfo info;
        info.found = path == "Clips/walk.anim#Walk";
        info.duration = 1.f;
        info.looping = true;
        return info;
    };
    const auto c = ac::CompileAnimationController(asset, clips);
    CHECK(ctx, c.layers.size() == 1u && c.layers[0].machine && c.layers[0].machine->parameters.size() == 2u &&
                   c.layers[0].machine->states.size() == 2u && c.layers[0].machine->states[0].empty &&
                   !c.layers[0].machine->states[1].empty && Near(c.layers[0].weight, 0.75f));
    CHECK(ctx, c.problems.size() == 1u && c.problems[0].find("layer 'Upper Body'") == 0u &&
                   c.problems[0].find("Shoot") != std::string::npos);

    // The same trigger in the base layer as well: only the base would react.
    ac::AnimationControllerAsset shared = asset;
    ac::AnimationTransitionDesc baseFire = shared.layers[0].graph.transitions[0];
    baseFire.id = "t9";
    baseFire.to = "s1";
    shared.transitions.push_back(baseFire);
    const auto sharedCompiled = ac::CompileAnimationController(shared, clips);
    CHECK(ctx, std::any_of(sharedCompiled.problems.begin(), sharedCompiled.problems.end(), [](const std::string& p) {
        return p.find("trigger 'fire' is used by the base layer and layer 'Upper Body'") == 0u;
    }));
}

static void TestLayerMasksBonesInAnimationSystem(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_layer_system";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    const auto addClip = [&](const char* path, const math::Vec3& offset, float duration, bool looping) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = duration;
        clip->looping = looping;
        for (uint32_t bone = 0; bone < 4u; ++bone)
        {
            AnimationChannel channel;
            channel.targetIndex = bone;
            channel.property = AnimationTargetProperty::Translation;
            SetKey(channel, 0.f, offset, {});
            SetKey(channel, duration, offset, {});
            clip->channels.push_back(channel);
        }
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    addClip("Clips/walk.anim#Walk", {1.f, 0.f, 0.f}, 1.f, true);
    addClip("Clips/shoot.anim#Shoot", {0.f, 2.f, 0.f}, 0.5f, false);
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/soldier.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeLayerSkeleton()));
    std::ofstream(root / "Full.animctrl") << ac::SerializeAnimationController(MakeLayeredAsset(1.f));
    std::ofstream(root / "Half.animctrl") << ac::SerializeAnimationController(MakeLayeredAsset(0.5f));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    const auto addSoldier = [&](const char* controller) {
        const EntityID e = world.CreateEntity();
        world.Add<TransformComponent>(e);
        SkinComponent skin;
        skin.skeleton = skeletonHandle;
        world.Add<SkinComponent>(e, skin);
        AnimationPlayerComponent player;
        player.controllerAssetPath = controller;
        player.Play();
        world.Add<AnimationPlayerComponent>(e, player);
        return e;
    };
    const EntityID soldier = addSoldier("Full.animctrl");
    const EntityID half = addSoldier("Half.animctrl");
    const auto pose = [&](EntityID e, size_t bone) {
        const auto& output = world.Get<AnimationPlayerComponent>(e)->controllerState.output;
        return bone < output.size() ? output[bone].position : math::Vec3{-99.f, -99.f, -99.f};
    };

    // Empty layer state: no influence, every bone walks.
    system.Update(world, 0.1f);
    for (size_t bone = 0; bone < 4u; ++bone)
        CHECK(ctx, NearVec3(pose(soldier, bone), {1.f, 0.f, 0.f}, 1e-5f));

    // Fire: Spine and Arm shoot, Hips and Leg keep walking; the trigger is used up.
    auto* live = world.Get<AnimationPlayerComponent>(soldier);
    CHECK(ctx, live->SetParameter(1, 1.f));
    world.Get<AnimationPlayerComponent>(half)->SetParameter(1, 1.f);
    system.Update(world, 0.1f);
    CHECK(ctx, NearVec3(pose(soldier, 0), {1.f, 0.f, 0.f}, 1e-5f) && NearVec3(pose(soldier, 3), {1.f, 0.f, 0.f}, 1e-5f));
    CHECK(ctx, NearVec3(pose(soldier, 1), {0.f, 2.f, 0.f}, 1e-5f) && NearVec3(pose(soldier, 2), {0.f, 2.f, 0.f}, 1e-5f));
    CHECK(ctx, live->controllerState.instance.parameters[1] == 0.f);
    CHECK(ctx, live->controllerState.instance.current == 0);   // the base never left Walk
    // Half weight: the masked bones halfway between walking and shooting.
    CHECK(ctx, NearVec3(pose(half, 1), {0.5f, 1.f, 0.f}, 1e-5f) && NearVec3(pose(half, 3), {1.f, 0.f, 0.f}, 1e-5f));

    // The shot ends (exit time): the layer is empty again, everything walks.
    system.Update(world, 0.6f);
    for (size_t bone = 0; bone < 4u; ++bone)
        CHECK(ctx, NearVec3(pose(soldier, bone), {1.f, 0.f, 0.f}, 1e-5f));
    CHECK(ctx, live->controllerState.layers.size() == 1u && live->controllerState.layers[0].instance.current == 0);
    fs::remove_all(root);
}

// Additive layers: the file says so only when a layer is additive.
static void TestAdditiveLayerFileRoundTrip(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const auto version = [](const std::string& json, int v) {
        return json.find("\"kromanimctrl\": " + std::to_string(v)) != std::string::npos ||
               json.find("\"kromanimctrl\":" + std::to_string(v)) != std::string::npos;
    };
    // A replacing layer writes what it wrote before: version 3, no "blend" key.
    const ac::AnimationControllerAsset replacing = MakeLayeredAsset(0.75f);
    const std::string replacingJson = ac::SerializeAnimationController(replacing);
    CHECK(ctx, version(replacingJson, 3) && replacingJson.find("\"blend\": \"") == std::string::npos &&
                   replacingJson.find("\"blend\":\"") == std::string::npos && replacingJson.find("additive") == std::string::npos);
    ac::AnimationControllerAsset parsed;
    std::string error;
    CHECK(ctx, ac::ParseAnimationController(replacingJson, parsed, &error) &&
                   parsed.layers[0].blend == ac::AnimationLayerBlend::Replace &&
                   ac::SerializeAnimationController(parsed) == replacingJson);

    // An additive layer: version 4, and it reads back as written.
    ac::AnimationControllerAsset additive = replacing;
    additive.layers[0].blend = ac::AnimationLayerBlend::Additive;
    const std::string additiveJson = ac::SerializeAnimationController(additive);
    CHECK(ctx, version(additiveJson, 4) && additiveJson.find("additive") != std::string::npos);
    CHECK(ctx, ac::ParseAnimationController(additiveJson, parsed, &error) && parsed == additive);
    CHECK(ctx, ac::SerializeAnimationController(parsed) == additiveJson);
    const auto compiled = ac::CompileAnimationController(additive, [](const std::string&) { return ac::AnimationClipInfo{}; });
    CHECK(ctx, compiled.layers.size() == 1u && compiled.layers[0].blend == ac::AnimationLayerBlend::Additive);

    // Switching back gives the old file again, byte for byte.
    additive.layers[0].blend = ac::AnimationLayerBlend::Replace;
    CHECK(ctx, ac::SerializeAnimationController(additive) == replacingJson);
}

// An additive layer adds what its clip changes against its first frame: the
// same on whatever the base shows, by weight and mask, nothing while empty.
static void TestAdditiveLayerInAnimationSystem(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_additive_layer";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    // Base poses: Stand (x = 1, unturned) and Lean (z = 3, turned 90 deg about Y).
    // Recoil (0.5 s): y from 1 to 3, turning from 10 to 100 deg about X. Its
    // first frame is not the rest pose: only the change against it may show.
    const auto addClip = [&](const char* path, const math::Vec3& from, const math::Vec3& to, const math::Quat& rotFrom,
                             const math::Quat& rotTo, float duration, bool looping) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = duration;
        clip->looping = looping;
        for (uint32_t bone = 0; bone < 4u; ++bone)
        {
            AnimationChannel translation;
            translation.targetIndex = bone;
            translation.property = AnimationTargetProperty::Translation;
            SetKey(translation, 0.f, from, {});
            SetKey(translation, duration, to, {});
            clip->channels.push_back(translation);
            AnimationChannel rotation;
            rotation.targetIndex = bone;
            rotation.property = AnimationTargetProperty::Rotation;
            SetKey(rotation, 0.f, {}, rotFrom);
            SetKey(rotation, duration, {}, rotTo);
            clip->channels.push_back(rotation);
        }
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    const math::Vec3 axisX{1.f, 0.f, 0.f}, axisY{0.f, 1.f, 0.f};
    const math::Quat leanTurn = math::Quat::FromAxisAngleDeg(axisY, 90.f);
    addClip("Clips/walk.anim#Walk", {1.f, 0.f, 0.f}, {1.f, 0.f, 0.f}, math::Quat::Identity(), math::Quat::Identity(), 1.f, true);
    addClip("Clips/lean.anim#Lean", {0.f, 0.f, 3.f}, {0.f, 0.f, 3.f}, leanTurn, leanTurn, 1.f, true);
    addClip("Clips/shoot.anim#Shoot", {0.f, 1.f, 0.f}, {0.f, 3.f, 0.f}, math::Quat::FromAxisAngleDeg(axisX, 10.f),
            math::Quat::FromAxisAngleDeg(axisX, 100.f), 0.5f, false);
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/soldier.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeLayerSkeleton()));

    // The layered controller of the tests above, its layer additive.
    const auto makeAsset = [](float weight, const char* baseClip, float fade) {
        ac::AnimationControllerAsset a = MakeLayeredAsset(weight);
        a.states[0].clipAssetPath = baseClip;
        a.layers[0].blend = ac::AnimationLayerBlend::Additive;
        a.layers[0].graph.transitions[0].blendDuration = fade;
        return a;
    };
    std::ofstream(root / "Stand.animctrl") << ac::SerializeAnimationController(makeAsset(1.f, "Clips/walk.anim#Walk", 0.f));
    std::ofstream(root / "Lean.animctrl") << ac::SerializeAnimationController(makeAsset(1.f, "Clips/lean.anim#Lean", 0.f));
    std::ofstream(root / "Half.animctrl") << ac::SerializeAnimationController(makeAsset(0.5f, "Clips/walk.anim#Walk", 0.f));
    std::ofstream(root / "Fade.animctrl") << ac::SerializeAnimationController(makeAsset(1.f, "Clips/walk.anim#Walk", 0.4f));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    const auto addSoldier = [&](const char* controller) {
        const EntityID e = world.CreateEntity();
        world.Add<TransformComponent>(e);
        SkinComponent skin;
        skin.skeleton = skeletonHandle;
        world.Add<SkinComponent>(e, skin);
        AnimationPlayerComponent player;
        player.controllerAssetPath = controller;
        player.Play();
        world.Add<AnimationPlayerComponent>(e, player);
        return e;
    };
    const EntityID stand = addSoldier("Stand.animctrl");
    const EntityID lean = addSoldier("Lean.animctrl");
    const EntityID half = addSoldier("Half.animctrl");
    const EntityID fade = addSoldier("Fade.animctrl");
    const auto player = [&](EntityID e) { return world.Get<AnimationPlayerComponent>(e); };
    const auto pose = [&](EntityID e, size_t bone) {
        const auto& output = player(e)->controllerState.output;
        return bone < output.size() ? output[bone] : engine::animation::BonePose{};
    };
    const auto sameTurn = [](const math::Quat& a, const math::Quat& b) {
        return std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) > 1.f - 1e-5f;
    };
    // The recoil's change at layer time t: y = 4 t, a turn of 180 t deg about X.
    const auto layerTime = [&](EntityID e) { return std::min(player(e)->controllerState.layers[0].instance.currentTime, 0.5f); };
    const auto turnAt = [&](float t, float weight) { return math::Quat::FromAxisAngleDeg(axisX, 180.f * t * weight); };

    // Empty layer state: the base pose, untouched.
    system.Update(world, 0.1f);
    for (size_t bone = 0; bone < 4u; ++bone)
    {
        CHECK(ctx, NearVec3(pose(stand, bone).position, {1.f, 0.f, 0.f}, 1e-5f) && sameTurn(pose(stand, bone).rotation, math::Quat::Identity()));
        CHECK(ctx, NearVec3(pose(lean, bone).position, {0.f, 0.f, 3.f}, 1e-5f) && sameTurn(pose(lean, bone).rotation, leanTurn));
    }

    // Fire, then let the recoil run a little.
    for (const EntityID e : {stand, lean, half, fade})
        CHECK(ctx, player(e)->SetParameter(1, 1.f));
    system.Update(world, 0.1f);
    system.Update(world, 0.15f);
    const float t = layerTime(stand);
    CHECK(ctx, t > 0.1f && t < 0.5f && Near(layerTime(lean), t) && Near(layerTime(half), t));
    // Standing: the change on top of the base (not the clip's own pose, y = 1 + 4 t).
    CHECK(ctx, NearVec3(pose(stand, 1).position, {1.f, 4.f * t, 0.f}, 1e-4f) && sameTurn(pose(stand, 1).rotation, turnAt(t, 1.f)));
    CHECK(ctx, NearVec3(pose(stand, 2).position, {1.f, 4.f * t, 0.f}, 1e-4f));
    // Leaning: the same change on a different base, the turn on top of the base's own.
    CHECK(ctx, NearVec3(pose(lean, 1).position, {0.f, 4.f * t, 3.f}, 1e-4f) && sameTurn(pose(lean, 1).rotation, turnAt(t, 1.f) * leanTurn));
    const math::Quat changeStand = pose(stand, 1).rotation;   // the base is unturned
    const math::Quat changeLean = pose(lean, 1).rotation * leanTurn.Conjugate();
    CHECK(ctx, sameTurn(changeStand, changeLean) && !sameTurn(changeStand, math::Quat::Identity()));
    // Mask: Hips and Leg keep the base pose.
    for (const size_t bone : {size_t{0}, size_t{3}})
    {
        CHECK(ctx, NearVec3(pose(stand, bone).position, {1.f, 0.f, 0.f}, 1e-5f) && sameTurn(pose(stand, bone).rotation, math::Quat::Identity()));
        CHECK(ctx, NearVec3(pose(lean, bone).position, {0.f, 0.f, 3.f}, 1e-5f) && sameTurn(pose(lean, bone).rotation, leanTurn));
    }
    // Weight 0.5: half the change.
    CHECK(ctx, NearVec3(pose(half, 1).position, {1.f, 2.f * t, 0.f}, 1e-4f) && sameTurn(pose(half, 1).rotation, turnAt(t, 0.5f)));
    // Fade inside the layer: from "no change" to the recoil's change by the fade's weight.
    {
        const auto& li = player(fade)->controllerState.layers[0].instance;
        const float w = li.CurrentWeight();
        const float ft = std::min(li.currentTime, 0.5f);
        CHECK(ctx, li.Blending() && w > 0.f && w < 1.f);
        CHECK(ctx, NearVec3(pose(fade, 1).position, {1.f, 4.f * ft * w, 0.f}, 1e-4f) && sameTurn(pose(fade, 1).rotation, turnAt(ft, w)));
    }

    // The layer weight of one figure at runtime (scripts): only that figure changes.
    ac::AnimationScriptService service(system, world);
    AnimationTestScriptContext script(world, stand, &service);
    CHECK(ctx, Near(script.GetAnimationLayerWeight("Upper Body"), 1.f));
    CHECK(ctx, script.SetAnimationLayerWeight("Upper Body", 0.25f) && Near(script.GetAnimationLayerWeight("Upper Body"), 0.25f));
    CHECK(ctx, !script.SetAnimationLayerWeight("Missing", 1.f) && Near(script.GetAnimationLayerWeight("Missing"), 0.f));
    CHECK(ctx, script.SetAnimationLayerWeight("Upper Body", 7.f, lean) && Near(script.GetAnimationLayerWeight("Upper Body", lean), 1.f));
    system.Update(world, 0.f);
    CHECK(ctx, NearVec3(pose(stand, 1).position, {1.f, 4.f * t * 0.25f, 0.f}, 1e-4f) && sameTurn(pose(stand, 1).rotation, turnAt(t, 0.25f)));
    CHECK(ctx, NearVec3(pose(lean, 1).position, {0.f, 4.f * t, 3.f}, 1e-4f));
    CHECK(ctx, script.SetAnimationLayerWeight("Upper Body", 0.f));
    system.Update(world, 0.f);
    CHECK(ctx, NearVec3(pose(stand, 1).position, {1.f, 0.f, 0.f}, 1e-5f) && sameTurn(pose(stand, 1).rotation, math::Quat::Identity()));

    // The recoil ends (exit time): the layer is empty again, the base pose shows.
    system.Update(world, 0.6f);
    for (size_t bone = 0; bone < 4u; ++bone)
        CHECK(ctx, NearVec3(pose(lean, bone).position, {0.f, 0.f, 3.f}, 1e-5f) && sameTurn(pose(lean, bone).rotation, leanTurn));
    CHECK(ctx, player(lean)->controllerState.layers[0].instance.current == 0);
    fs::remove_all(root);
}

// A clip from another file of the same rig lists the bones in its own order: the
// controller puts each channel on the bone of its name, in the base and in layers.
static void TestControllerBindsClipsByBoneName(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_clip_bone_names";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    // Each entry: the bone index in the clip's own file, the bone's name, its offset.
    struct Entry { uint32_t index; const char* name; math::Vec3 offset; };
    const auto addClip = [&](const char* path, std::initializer_list<Entry> entries, float duration, bool looping) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = duration;
        clip->looping = looping;
        for (const Entry& entry : entries)
        {
            AnimationChannel channel;
            channel.targetIndex = static_cast<int32_t>(entry.index);
            channel.targetName = entry.name;
            channel.property = AnimationTargetProperty::Translation;
            SetKey(channel, 0.f, entry.offset, {});
            SetKey(channel, duration, entry.offset, {});
            clip->channels.push_back(channel);
        }
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    // The skeleton is Hips, Spine, Arm, Leg; both files list them differently. A
    // bone the skeleton does not know ("Tail") keeps the clip's index: slot 2 = Arm.
    addClip("Clips/walk.anim#Walk", {{0, "Leg", {4.f, 0.f, 0.f}}, {1, "Spine", {5.f, 0.f, 0.f}}, {2, "Tail", {8.f, 0.f, 0.f}},
                                    {3, "Hips", {6.f, 0.f, 0.f}}}, 1.f, true);
    addClip("Clips/shoot.anim#Shoot", {{2, "Spine", {0.f, 2.f, 0.f}}, {1, "Arm", {0.f, 3.f, 0.f}}}, 0.5f, false);
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/soldier.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeLayerSkeleton()));
    std::ofstream(root / "Full.animctrl") << ac::SerializeAnimationController(MakeLayeredAsset(1.f));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    const EntityID soldier = world.CreateEntity();
    world.Add<TransformComponent>(soldier);
    SkinComponent skin;
    skin.skeleton = skeletonHandle;
    world.Add<SkinComponent>(soldier, skin);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Full.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(soldier, player);
    const auto pose = [&](size_t bone) {
        const auto& output = world.Get<AnimationPlayerComponent>(soldier)->controllerState.output;
        return bone < output.size() ? output[bone].position : math::Vec3{-99.f, -99.f, -99.f};
    };

    // Base: every channel on the bone it names.
    system.Update(world, 0.1f);
    CHECK(ctx, NearVec3(pose(0), {6.f, 0.f, 0.f}, 1e-5f) && NearVec3(pose(1), {5.f, 0.f, 0.f}, 1e-5f));
    CHECK(ctx, NearVec3(pose(2), {8.f, 0.f, 0.f}, 1e-5f) && NearVec3(pose(3), {4.f, 0.f, 0.f}, 1e-5f));

    // Layer (Spine and Arm): the same for its clip.
    CHECK(ctx, world.Get<AnimationPlayerComponent>(soldier)->SetParameter(1, 1.f));
    system.Update(world, 0.1f);
    CHECK(ctx, NearVec3(pose(1), {0.f, 2.f, 0.f}, 1e-5f) && NearVec3(pose(2), {0.f, 3.f, 0.f}, 1e-5f));
    CHECK(ctx, NearVec3(pose(0), {6.f, 0.f, 0.f}, 1e-5f) && NearVec3(pose(3), {4.f, 0.f, 0.f}, 1e-5f));
    fs::remove_all(root);
}

// Sockets: the bone objects of a model follow the controller's pose, so an object
// hung below one is carried by the bone, exactly where the skinned mesh draws it.
static void TestControllerPosesBoneObjects(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_bone_objects";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    const auto addClip = [&](const char* path, const math::Vec3& offset, float duration, bool looping) {
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = duration;
        clip->looping = looping;
        for (uint32_t bone = 0; bone < 4u; ++bone)
        {
            AnimationChannel channel;
            channel.targetIndex = bone;
            channel.property = AnimationTargetProperty::Translation;
            SetKey(channel, 0.f, offset, {});
            SetKey(channel, duration, offset, {});
            clip->channels.push_back(channel);
        }
        (void)assets.GetOrAddAnimation(path, std::move(clip));
    };
    addClip("Clips/walk.anim#Walk", {1.f, 0.f, 0.f}, 1.f, true);
    addClip("Clips/shoot.anim#Shoot", {0.f, 2.f, 0.f}, 0.5f, false);
    const SkeletonHandle skeletonHandle =
        assets.GetOrAddSkeleton("Models/soldier.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeLayerSkeleton()));
    std::ofstream(root / "Full.animctrl") << ac::SerializeAnimationController(MakeLayeredAsset(1.f));

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    const auto addObject = [&](const char* name, EntityID parent, const math::Vec3& position = {}) {
        const EntityID e = world.CreateEntity();
        world.Add<NameComponent>(e, NameComponent{name});
        world.Add<TransformComponent>(e).localPosition = position;
        world.Add<WorldTransformComponent>(e);
        if (parent.IsValid())
        {
            world.Add<ParentComponent>(e, ParentComponent{parent});
            if (!world.Has<ChildrenComponent>(parent))
                world.Add<ChildrenComponent>(parent);
            world.Get<ChildrenComponent>(parent)->Add(e);
        }
        return e;
    };
    // The model: animator and skin on the root, one object per bone below it, a
    // weapon in the hand. An object of the same name elsewhere is not a bone.
    const EntityID soldier = addObject("Soldier", NULL_ENTITY, {10.f, 0.f, 0.f});
    const EntityID hips = addObject("Hips", soldier);
    const EntityID spine = addObject("Spine", hips);
    const EntityID arm = addObject("Arm", spine);
    const EntityID leg = addObject("Leg", hips);
    const EntityID weapon = addObject("Weapon", arm, {0.f, 0.f, 1.f});
    const EntityID stranger = addObject("Arm", NULL_ENTITY, {7.f, 7.f, 7.f});
    SkinComponent skin;
    skin.skeleton = skeletonHandle;
    world.Add<SkinComponent>(soldier, skin);
    AnimationPlayerComponent player;
    player.controllerAssetPath = "Full.animctrl";
    player.Play();
    world.Add<AnimationPlayerComponent>(soldier, player);

    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);
    TransformSystem transforms;
    const auto local = [&](EntityID e) { return world.Get<TransformComponent>(e)->localPosition; };
    const auto worldOf = [&](EntityID e) { return world.Get<WorldTransformComponent>(e)->position; };
    // Where the skinned mesh draws a point of the arm bone (inverse bind = identity).
    const auto skinned = [&](const math::Vec3& point) {
        return math::Vec3{10.f, 0.f, 0.f} + world.Get<SkinComponent>(soldier)->bonePalette[2].TransformPoint(point);
    };

    // Walk: every bone at x = 1 below its parent; the weapon rides on the arm.
    system.Update(world, 0.1f);
    transforms.Update(world);
    const auto& bound = world.Get<AnimationPlayerComponent>(soldier)->controllerState.boneNodes;
    CHECK(ctx, bound.size() == 4u && bound[0] == hips && bound[1] == spine && bound[2] == arm && bound[3] == leg);
    for (const EntityID bone : {hips, spine, arm, leg})
        CHECK(ctx, NearVec3(local(bone), {1.f, 0.f, 0.f}));
    CHECK(ctx, NearVec3(worldOf(weapon), {13.f, 0.f, 1.f}));
    CHECK(ctx, NearVec3(worldOf(weapon), skinned({0.f, 0.f, 1.f})));
    CHECK(ctx, NearVec3(local(weapon), {0.f, 0.f, 1.f}));        // the attached object keeps its offset
    CHECK(ctx, NearVec3(local(stranger), {7.f, 7.f, 7.f}));      // outside the model: untouched

    // A pose that stands still writes nothing (no dirty transforms every frame).
    const auto versionBefore = world.Get<TransformComponent>(leg)->localVersion;
    system.Update(world, 0.1f);
    CHECK(ctx, world.Get<TransformComponent>(leg)->localVersion == versionBefore);

    // The upper body layer shoots: spine and arm move, the weapon goes with them.
    CHECK(ctx, world.Get<AnimationPlayerComponent>(soldier)->SetParameter(1, 1.f));
    system.Update(world, 0.1f);
    transforms.Update(world);
    CHECK(ctx, NearVec3(local(hips), {1.f, 0.f, 0.f}) && NearVec3(local(leg), {1.f, 0.f, 0.f}));
    CHECK(ctx, NearVec3(local(spine), {0.f, 2.f, 0.f}) && NearVec3(local(arm), {0.f, 2.f, 0.f}));
    CHECK(ctx, NearVec3(worldOf(weapon), {11.f, 4.f, 1.f}));
    CHECK(ctx, NearVec3(worldOf(weapon), skinned({0.f, 0.f, 1.f})));

    // A bone object deleted while playing is skipped.
    world.DestroyEntity(leg);
    system.Update(world, 0.1f);
    CHECK(ctx, NearVec3(local(arm), {0.f, 2.f, 0.f}));
    fs::remove_all(root);
}

// =============================================================================
// Aim constraint
// =============================================================================
namespace {

// A figure for the aim tests: Soldier (animator, skin) at x = 10, below it the
// rig object and one object per bone. The clip puts Hips, Spine and Arm one unit
// above each other (skeleton space y) and the Leg one unit beside the Hips.
struct AimFixture
{
    std::filesystem::path                                root;
    assets::AssetRegistry                                assets;
    ecs::ComponentMetaRegistry                           components;
    std::unique_ptr<ecs::World>                          world;
    std::unique_ptr<engine::addons::animation::AnimationSystem> system;
    TransformSystem                                      transforms;
    EntityID soldier, rig, hips, spine, arm, leg;

    explicit AimFixture(const char* directory, const math::Vec3& rigScale = math::Vec3::One(),
                        const math::Quat& rigRotation = math::Quat::Identity())
    {
        namespace ac = engine::addons::animation;
        root = std::filesystem::temp_directory_path() / directory;
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);

        auto clip = std::make_unique<AnimationClip>();
        clip->duration = 1.f;
        clip->looping = true;
        for (uint32_t bone = 0; bone < 4u; ++bone)
        {
            AnimationChannel channel;
            channel.targetIndex = bone;
            channel.property = AnimationTargetProperty::Translation;
            const math::Vec3 offset = bone == 3u ? math::Vec3{1.f, 0.f, 0.f} : math::Vec3{0.f, 1.f, 0.f};
            SetKey(channel, 0.f, offset, {});
            SetKey(channel, 1.f, offset, {});
            clip->channels.push_back(channel);
        }
        (void)assets.GetOrAddAnimation("Clips/stand.anim#Stand", std::move(clip));
        const SkeletonHandle skeleton =
            assets.GetOrAddSkeleton("Models/soldier.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeLayerSkeleton()));
        ac::AnimationControllerAsset asset;
        asset.parameters = {{"p1", "aim", ac::AnimationParameterType::Float, 1.f}};
        asset.states = {{"s1", "Stand", ac::AnimationStateKind::Clip, "Clips/stand.anim#Stand", 1.f, 0.f, 0.f}};
        asset.entryState = "s1";
        std::ofstream(root / "Stand.animctrl") << ac::SerializeAnimationController(asset);

        RegisterCoreComponents(components);
        RegisterAnimationComponents(components);
        world = std::make_unique<ecs::World>(components);
        soldier = Add("Soldier", NULL_ENTITY, {10.f, 0.f, 0.f});
        rig = Add("Rig", soldier);
        auto* rigTransform = world->Get<TransformComponent>(rig);
        rigTransform->localScale = rigScale;
        rigTransform->localRotation = rigRotation;
        hips = Add("Hips", rig);
        spine = Add("Spine", hips);
        arm = Add("Arm", spine);
        leg = Add("Leg", hips);
        SkinComponent skin;
        skin.skeleton = skeleton;
        world->Add<SkinComponent>(soldier, skin);
        AnimationPlayerComponent player;
        player.controllerAssetPath = "Stand.animctrl";
        player.Play();
        world->Add<AnimationPlayerComponent>(soldier, player);
        system = std::make_unique<ac::AnimationSystem>(assets);
        system->SetAssetSources(root, nullptr);
    }
    ~AimFixture() { std::filesystem::remove_all(root); }

    EntityID Add(const char* name, EntityID parent, const math::Vec3& position = {})
    {
        const EntityID e = world->CreateEntity();
        world->Add<NameComponent>(e, NameComponent{name});
        world->Add<TransformComponent>(e).localPosition = position;
        world->Add<WorldTransformComponent>(e);
        if (parent.IsValid())
        {
            world->Add<ParentComponent>(e, ParentComponent{parent});
            if (!world->Has<ChildrenComponent>(parent))
                world->Add<ChildrenComponent>(parent);
            world->Get<ChildrenComponent>(parent)->Add(e);
        }
        return e;
    }

    // An aim constraint on `entity` with open limits, turning at once.
    AimConstraintComponent& Aim(EntityID entity, std::vector<AimConstraintComponent::Bone> bones)
    {
        AimConstraintComponent aim;
        aim.bones = std::move(bones);
        aim.maxYaw = 180.f;
        aim.maxPitch = 90.f;
        aim.turnSpeed = 0.f;
        return world->Add<AimConstraintComponent>(entity, aim);
    }

    // One frame in the order of GameSimulation::RunFrame.
    void Step(float dt)
    {
        system->Update(*world, dt);
        system->ApplyPoseCorrections(*world, dt);
        transforms.Update(*world);
    }

    [[nodiscard]] math::Vec3 Position(EntityID e) const { return world->Get<WorldTransformComponent>(e)->position; }
    [[nodiscard]] math::Vec3 Axis(EntityID e, const math::Vec3& axis = {0.f, 0.f, 1.f}) const
    {
        return world->Get<WorldTransformComponent>(e)->matrix.TransformDirection(axis).Normalized();
    }
    // Degrees between the axis of `e` and the direction from `e` to the point.
    [[nodiscard]] float Error(EntityID e, const math::Vec3& point, const math::Vec3& axis = {0.f, 0.f, 1.f}) const
    {
        const float dot = math::Vec3::Dot(Axis(e, axis), (point - Position(e)).Normalized());
        return std::acos(std::clamp(dot, -1.f, 1.f)) * math::RAD_TO_DEG;
    }
    [[nodiscard]] static float AngleDeg(const math::Quat& q)
    {
        return 2.f * std::acos(std::clamp(std::fabs(q.Normalized().w), 0.f, 1.f)) * math::RAD_TO_DEG;
    }
    [[nodiscard]] float LocalAngle(EntityID e) const { return AngleDeg(world->Get<TransformComponent>(e)->localRotation); }
};

} // namespace

static void TestAimReachesTarget(test::TestContext& ctx)
{
    AimFixture f("krom_aim_reach");
    auto& aim = f.Aim(f.arm, {{"Hips", 0.2f}, {"Spine", 0.3f}, {"Arm", 0.5f}});
    const math::Vec3 target{13.f, 4.5f, 2.f};
    aim.hasTargetPoint = true;
    aim.targetPoint = target;
    f.Step(0.1f);
    const auto* solved = f.world->Get<AimConstraintComponent>(f.arm);
    CHECK(ctx, solved->solved && solved->residualDegrees < 0.05f);
    CHECK(ctx, f.Error(f.arm, target) < 0.05f);
    CHECK(ctx, NearVec3(solved->animatedDirectionWorld, {0.f, 0.f, 1.f}, 1e-4f));
    // The skinned mesh shows the same pose as the bone objects (inverse bind = identity).
    const math::Mat4& palette = f.world->Get<SkinComponent>(f.soldier)->bonePalette[2];
    CHECK(ctx, NearVec3(palette.TransformPoint({0.f, 0.f, 0.f}) + math::Vec3{10.f, 0.f, 0.f}, f.Position(f.arm), 1e-4f));
    CHECK(ctx, NearVec3(palette.TransformDirection({0.f, 0.f, 1.f}).Normalized(), f.Axis(f.arm), 1e-4f));
    // The controller's own pose stays the animated one.
    const auto& rt = f.world->Get<AnimationPlayerComponent>(f.soldier)->controllerState;
    CHECK(ctx, rt.correctionShown && AimFixture::AngleDeg(rt.output[2].rotation) < 1e-3f);
    // A bone that is not above the object is ignored; the leg stays as animated.
    CHECK(ctx, f.LocalAngle(f.leg) < 1e-3f);

    // A paused figure keeps the corrected pose without adding to it.
    f.world->Get<AnimationPlayerComponent>(f.soldier)->Pause();
    const math::Quat held = f.world->Get<TransformComponent>(f.arm)->localRotation;
    for (int i = 0; i < 3; ++i)
        f.Step(0.1f);
    const math::Quat now = f.world->Get<TransformComponent>(f.arm)->localRotation;
    CHECK(ctx, Near(held.x, now.x) && Near(held.y, now.y) && Near(held.z, now.z) && Near(held.w, now.w));
    CHECK(ctx, f.Error(f.arm, target) < 0.05f);
    // Without the constraint the figure shows the animated pose again, paused or not.
    f.world->Remove<AimConstraintComponent>(f.arm);
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.arm) < 1e-3f && f.LocalAngle(f.spine) < 1e-3f && f.LocalAngle(f.hips) < 1e-3f);
    CHECK(ctx, !f.world->Get<AnimationPlayerComponent>(f.soldier)->controllerState.correctionShown);
}

static void TestAimSharesAndLimits(test::TestContext& ctx)
{
    // Shares: a far target 40 degrees to the side, Spine a quarter, Arm the rest.
    {
        AimFixture f("krom_aim_shares");
        auto& aim = f.Aim(f.arm, {{"Arm", 0.75f}, {"Spine", 0.25f}});
        const float angle = 40.f * math::DEG_TO_RAD;
        aim.hasTargetPoint = true;
        aim.targetPoint = {10.f + 5000.f * std::sin(angle), 3.f, 5000.f * std::cos(angle)};
        f.Step(0.1f);
        CHECK(ctx, f.Error(f.arm, aim.targetPoint) < 0.05f);
        CHECK(ctx, Near(f.LocalAngle(f.spine), 10.f, 0.2f));
        CHECK(ctx, Near(f.LocalAngle(f.arm), 30.f, 0.2f));
        CHECK(ctx, f.LocalAngle(f.hips) < 1e-3f);
    }
    // Limits: the axis stops at the limit, the rest is reported.
    {
        AimFixture f("krom_aim_limits");
        auto& aim = f.Aim(f.arm, {{"Arm", 1.f}});
        aim.maxYaw = 30.f;
        aim.maxPitch = 40.f;
        aim.hasTargetPoint = true;
        aim.targetPoint = {110.f, 3.f, 0.f};   // 90 degrees to the side
        f.Step(0.1f);
        math::Vec3 axis = f.Axis(f.arm);
        CHECK(ctx, Near(axis.x, std::sin(30.f * math::DEG_TO_RAD), 1e-3f) && Near(axis.y, 0.f, 1e-3f) &&
                       Near(axis.z, std::cos(30.f * math::DEG_TO_RAD), 1e-3f));
        CHECK(ctx, Near(f.world->Get<AimConstraintComponent>(f.arm)->residualDegrees, 60.f, 0.1f));

        auto* live = f.world->Get<AimConstraintComponent>(f.arm);
        live->targetPoint = {10.f, 103.f, 0.01f};   // straight up
        f.Step(0.1f);
        axis = f.Axis(f.arm);
        CHECK(ctx, Near(axis.y, std::sin(40.f * math::DEG_TO_RAD), 1e-3f) && Near(axis.x, 0.f, 1e-3f));

        // Inside the limits nothing is held back.
        live = f.world->Get<AimConstraintComponent>(f.arm);
        live->targetPoint = {10.f + 3.f, 3.f + 2.f, 10.f};
        f.Step(0.1f);
        CHECK(ctx, f.Error(f.arm, live->targetPoint) < 0.05f);
    }
}

static void TestAimWeightAndTurnSpeed(test::TestContext& ctx)
{
    AimFixture f("krom_aim_weight");
    auto& added = f.Aim(f.arm, {{"Arm", 1.f}});
    added.hasTargetPoint = true;
    added.targetPoint = {110.f, 3.f, 0.f};   // 90 degrees to the side
    added.weight = 0.f;
    const auto aim = [&] { return f.world->Get<AimConstraintComponent>(f.arm); };
    const auto& rt = f.world->Get<AnimationPlayerComponent>(f.soldier)->controllerState;

    // Weight 0: the animated pose, untouched.
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.arm) < 1e-4f && !aim()->solved && !rt.correctionShown);
    // Half weight: half the way.
    aim()->weight = 0.5f;
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.arm), 45.f, 0.05f));
    // The controller parameter multiplies the weight.
    aim()->weight = 1.f;
    aim()->weightParameter = "aim";
    auto* player = f.world->Get<AnimationPlayerComponent>(f.soldier);
    CHECK(ctx, player->SetParameter(0, 0.f));
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.arm) < 1e-4f && !rt.correctionShown);
    player->SetParameter(0, 0.5f);
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.arm), 45.f, 0.05f));
    player->SetParameter(0, 1.f);
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.arm), 90.f, 0.05f));

    // Turn speed: 90 degrees per second, 0.1 s per frame. Starts at the animated pose.
    aim()->weight = 0.f;
    f.Step(0.1f);
    aim()->weight = 1.f;
    aim()->turnSpeed = 90.f;
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.arm), 9.f, 0.05f));
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.arm), 18.f, 0.05f));
    // The target goes away: back at the same speed, then the constraint rests.
    aim()->hasTargetPoint = false;
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.arm), 9.f, 0.05f) && !aim()->solved);
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.arm) < 0.05f);
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.arm) < 1e-4f && !aim()->hasSmoothed && !rt.correctionShown);
}

static void TestAimScaledRigAndAttachedObjects(test::TestContext& ctx)
{
    // A rig scaled to 0.01 and turned, as imported figures are; the constraint
    // sits on an object below the bone (a muzzle) with its own offset and turn.
    {
        AimFixture f("krom_aim_scaled", {0.01f, 0.01f, 0.01f}, math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f));
        const EntityID muzzle = f.Add("Muzzle", f.arm, {20.f, 5.f, 0.f});
        f.world->Get<TransformComponent>(muzzle)->localRotation = math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, 25.f);
        auto& aim = f.Aim(muzzle, {{"Arm", 0.6f}, {"Spine", 0.4f}});
        aim.axis = AimAxis::MinusX;
        aim.hasTargetPoint = true;
        aim.targetPoint = {10.4f, 0.2f, 0.3f};
        f.Step(0.1f);
        CHECK(ctx, f.world->Get<AimConstraintComponent>(muzzle)->solved);
        CHECK(ctx, f.Error(muzzle, aim.targetPoint, {-1.f, 0.f, 0.f}) < 0.05f);
        CHECK(ctx, f.world->Get<AimConstraintComponent>(muzzle)->residualDegrees < 0.05f);
        // The muzzle keeps its place on the bone.
        CHECK(ctx, NearVec3(f.world->Get<TransformComponent>(muzzle)->localPosition, {20.f, 5.f, 0.f}));
    }
    // The target hangs on a bone object: its place this frame counts, although
    // the world matrices are still last frame's while the constraint is solved.
    {
        AimFixture f("krom_aim_bone_target");
        const EntityID target = f.Add("Target", f.leg, {0.f, 2.f, 5.f});
        f.world->Add<GuidComponent>(target, GuidComponent{"target-guid"});
        auto& aim = f.Aim(f.arm, {{"Arm", 1.f}});
        aim.targetGuid = "target-guid";
        f.Step(0.1f);   // first frame: the bone objects get their pose in this step
        const auto* solved = f.world->Get<AimConstraintComponent>(f.arm);
        CHECK(ctx, solved->solved && solved->targetEntity == target);
        CHECK(ctx, NearVec3(f.Position(target), {11.f, 3.f, 5.f}, 1e-4f));
        CHECK(ctx, NearVec3(solved->targetWorld, {11.f, 3.f, 5.f}, 1e-4f));
        CHECK(ctx, f.Error(f.arm, f.Position(target)) < 0.05f);
        // The target moves with its own transform.
        f.world->Get<TransformComponent>(target)->localPosition = {0.f, 4.f, 5.f};
        f.Step(0.1f);
        CHECK(ctx, f.Error(f.arm, {11.f, 5.f, 5.f}) < 0.05f);
        // Deleted target: no correction any more.
        f.world->DestroyEntity(target);
        f.Step(0.1f);
        CHECK(ctx, f.LocalAngle(f.arm) < 1e-4f && !f.world->Get<AimConstraintComponent>(f.arm)->solved);
    }
    // The chain list for the editor: the object's bone and the bones above it, nearest first.
    {
        AimFixture f("krom_aim_chain");
        const EntityID muzzle = f.Add("Muzzle", f.arm);
        const auto names = engine::addons::animation::ListAimChainBones(*f.world, f.assets, muzzle);
        CHECK(ctx, names.size() == 3u && names[0] == "Arm" && names[1] == "Spine" && names[2] == "Hips");
        CHECK(ctx, engine::addons::animation::FindAimAnimator(*f.world, muzzle) == f.soldier);
        const EntityID loose = f.Add("Loose", NULL_ENTITY);
        CHECK(ctx, engine::addons::animation::ListAimChainBones(*f.world, f.assets, loose).empty());
    }
}

static void TestAimSceneRoundTrip(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterAnimationComponents(components);
    ecs::World world(components);
    const EntityID head = world.CreateEntity();
    world.Add<NameComponent>(head, NameComponent{"Head"});
    world.Add<TransformComponent>(head);
    AimConstraintComponent aim;
    aim.targetGuid = "entity-812-3";
    aim.axis = AimAxis::MinusY;
    aim.bones = {{"Head", 0.6f}, {"Neck", 0.4f}};
    aim.maxYaw = 65.f;
    aim.maxPitch = 35.f;
    aim.turnSpeed = 240.f;
    aim.weight = 0.8f;
    aim.weightParameter = "look";
    aim.hasTargetPoint = true;            // runtime state: never saved
    aim.targetPoint = {1.f, 2.f, 3.f};
    world.Add<AimConstraintComponent>(head, aim);
    const EntityID plain = world.CreateEntity();
    world.Add<NameComponent>(plain, NameComponent{"Plain"});
    world.Add<TransformComponent>(plain);

    serialization::SceneSerializer serializer(world);
    serializer.RegisterDefaultHandlers();
    engine::addons::mesh_renderer::RegisterMeshRendererSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("aim");
    CHECK(ctx, json.find("AimConstraintComponent") != std::string::npos);
    CHECK(ctx, json.find("targetPoint") == std::string::npos && json.find("\"-Y\"") != std::string::npos);
    // Objects without the component write nothing new.
    {
        ecs::World other(components);
        const EntityID e = other.CreateEntity();
        other.Add<NameComponent>(e, NameComponent{"Plain"});
        other.Add<TransformComponent>(e);
        serialization::SceneSerializer otherSerializer(other);
        otherSerializer.RegisterDefaultHandlers();
        engine::addons::mesh_renderer::RegisterMeshRendererSerializationHandlers(otherSerializer);
        CHECK(ctx, otherSerializer.SerializeToJson("plain").find("Aim") == std::string::npos);
    }

    ecs::World loaded(components);
    serialization::SceneDeserializer deserializer(loaded);
    deserializer.RegisterDefaultHandlers();
    engine::addons::mesh_renderer::RegisterMeshRendererDeserializationHandlers(deserializer);
    const auto result = deserializer.DeserializeFromJson(json);
    CHECK(ctx, result.error.empty() && result.entitiesRead == 2u);
    const AimConstraintComponent* read = nullptr;
    loaded.View<AimConstraintComponent>([&](EntityID, const AimConstraintComponent& c) { read = &c; });
    CHECK(ctx, read != nullptr);
    if (read)
    {
        CHECK(ctx, read->targetGuid == "entity-812-3" && read->axis == AimAxis::MinusY && read->bones == aim.bones);
        CHECK(ctx, Near(read->maxYaw, 65.f) && Near(read->maxPitch, 35.f) && Near(read->turnSpeed, 240.f));
        CHECK(ctx, Near(read->weight, 0.8f) && read->weightParameter == "look");
        CHECK(ctx, !read->hasTargetPoint && !read->targetEntity.IsValid());
    }

    // Values out of range are clamped on load; missing fields keep the defaults.
    std::string error;
    const auto clamped = ReadAimConstraintFields(serialization::JsonParser::Parse(
        R"({"axis":"?","maxYaw":400,"maxPitch":-5,"turnSpeed":-1,"weight":3,"bones":[{"name":"","weight":1},{"name":"Neck","weight":7}]})", error));
    CHECK(ctx, error.empty() && clamped.axis == AimAxis::PlusZ && Near(clamped.maxYaw, 180.f) && Near(clamped.maxPitch, 0.f));
    CHECK(ctx, Near(clamped.turnSpeed, 0.f) && Near(clamped.weight, 1.f) && clamped.targetGuid.empty());
    CHECK(ctx, clamped.bones.size() == 1u && clamped.bones[0].name == "Neck" && Near(clamped.bones[0].weight, 1.f));
}

// =============================================================================
// Two-bone IK
// =============================================================================
namespace {

// The aim figure for the IK tests: in the world Hips (10,1,0), Spine (10,2,0)
// and Arm (10,3,0), a straight chain of two bones of length 1.
struct IkFixture : AimFixture
{
    using AimFixture::AimFixture;

    // An object of the scene with a GUID (target, pole).
    EntityID Object(const char* name, const char* guid, const math::Vec3& position)
    {
        const EntityID e = Add(name, NULL_ENTITY, position);
        world->Add<GuidComponent>(e, GuidComponent{guid});
        return e;
    }
    TwoBoneIkComponent& Ik(EntityID entity) { return world->Add<TwoBoneIkComponent>(entity, TwoBoneIkComponent{}); }
    [[nodiscard]] TwoBoneIkComponent* Live(EntityID entity) const { return world->Get<TwoBoneIkComponent>(entity); }
    [[nodiscard]] float Distance(EntityID a, EntityID b) const { return (Position(a) - Position(b)).Length(); }
};

} // namespace

static void TestIkReachesTarget(test::TestContext& ctx)
{
    IkFixture f("krom_ik_reach");
    const math::Vec3 place{11.f, 2.f, 0.5f};
    const EntityID target = f.Object("Grip", "grip-guid", place);
    const EntityID pole = f.Object("Pole", "pole-guid", {10.f, 2.f, 5.f});
    auto& added = f.Ik(f.arm);
    added.targetGuid = "grip-guid";
    added.poleGuid = "pole-guid";
    f.Step(0.1f);

    const auto* ik = f.Live(f.arm);
    CHECK(ctx, ik->solved && ik->reached && ik->distanceLeft < 1e-3f);
    CHECK(ctx, ik->targetEntity == target && ik->poleEntity == pole);
    CHECK(ctx, NearVec3(f.Position(f.arm), place, 1e-3f) && NearVec3(ik->targetWorld, place, 1e-4f));
    CHECK(ctx, NearVec3(ik->tipWorld, f.Position(f.arm), 1e-3f) && NearVec3(ik->midWorld, f.Position(f.spine), 1e-3f));
    // The root joint stays where it is and the bones keep their length.
    CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 1.f, 0.f}, 1e-4f) && NearVec3(ik->rootWorld, {10.f, 1.f, 0.f}, 1e-4f));
    CHECK(ctx, Near(f.Distance(f.hips, f.spine), 1.f, 1e-3f) && Near(f.Distance(f.spine, f.arm), 1.f, 1e-3f));
    // The mid joint bends towards the pole.
    CHECK(ctx, f.Position(f.spine).z > 0.5f);
    // The skinned mesh shows the same pose as the bone objects (inverse bind = identity).
    const math::Mat4& palette = f.world->Get<SkinComponent>(f.soldier)->bonePalette[2];
    CHECK(ctx, NearVec3(palette.TransformPoint({0.f, 0.f, 0.f}) + math::Vec3{10.f, 0.f, 0.f}, f.Position(f.arm), 1e-3f));
    // The controller's own pose stays the animated one; bones beside the chain too.
    const auto& rt = f.world->Get<AnimationPlayerComponent>(f.soldier)->controllerState;
    CHECK(ctx, rt.correctionShown && AimFixture::AngleDeg(rt.output[0].rotation) < 1e-3f);
    CHECK(ctx, f.LocalAngle(f.leg) < 1e-3f && f.LocalAngle(f.arm) < 1e-3f);

    // The pole on the other side: the joint bends the other way, the hand stays on the target.
    f.world->Get<TransformComponent>(pole)->localPosition = {10.f, 2.f, -5.f};
    f.Step(0.1f);
    CHECK(ctx, f.Position(f.spine).z < -0.2f && NearVec3(f.Position(f.arm), place, 1e-3f));
    // The target moves with its own transform.
    f.world->Get<TransformComponent>(target)->localPosition = {10.5f, 2.5f, -0.5f};
    f.Step(0.1f);
    CHECK(ctx, NearVec3(f.Position(f.arm), {10.5f, 2.5f, -0.5f}, 1e-3f) && f.Live(f.arm)->reached);
    // Deleted target: the animated pose again.
    f.world->DestroyEntity(target);
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.hips) < 1e-4f && f.LocalAngle(f.spine) < 1e-4f && !f.Live(f.arm)->solved);
    CHECK(ctx, !rt.correctionShown);
}

static void TestIkOutOfReachAndWeight(test::TestContext& ctx)
{
    IkFixture f("krom_ik_far");
    auto& added = f.Ik(f.arm);
    added.hasTargetPoint = true;
    added.targetPoint = {20.f, 1.f, 0.f};   // 10 away, the chain is 2 long
    const auto ik = [&] { return f.Live(f.arm); };
    const auto& rt = f.world->Get<AnimationPlayerComponent>(f.soldier)->controllerState;

    // Out of reach: stretched towards the target, the rest is reported.
    f.Step(0.1f);
    CHECK(ctx, ik()->solved && !ik()->reached && Near(ik()->distanceLeft, 8.f, 1e-3f));
    CHECK(ctx, NearVec3(f.Position(f.spine), {11.f, 1.f, 0.f}, 1e-3f) && NearVec3(f.Position(f.arm), {12.f, 1.f, 0.f}, 1e-3f));

    // In reach at full weight.
    ik()->targetPoint = {11.f, 2.f, 0.5f};
    f.Step(0.1f);
    CHECK(ctx, ik()->reached && ik()->distanceLeft < 1e-3f);
    const float fullRoot = f.LocalAngle(f.hips);
    const float fullMid = f.LocalAngle(f.spine);
    CHECK(ctx, fullRoot > 5.f && fullMid > 5.f);
    // Half weight: the joints turn half the way, the hand is not there yet.
    ik()->weight = 0.5f;
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.hips), fullRoot * 0.5f, 0.05f) && Near(f.LocalAngle(f.spine), fullMid * 0.5f, 0.05f));
    CHECK(ctx, ik()->solved && !ik()->reached && ik()->distanceLeft > 0.05f);
    // Weight 0: the animated pose, untouched.
    ik()->weight = 0.f;
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.hips) < 1e-4f && !ik()->solved && !rt.correctionShown);
    // The controller parameter multiplies the weight.
    ik()->weight = 1.f;
    ik()->weightParameter = "aim";
    auto* player = f.world->Get<AnimationPlayerComponent>(f.soldier);
    CHECK(ctx, player->SetParameter(0, 0.f));
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.hips) < 1e-4f && !ik()->solved);
    player->SetParameter(0, 0.5f);
    f.Step(0.1f);
    CHECK(ctx, Near(f.LocalAngle(f.hips), fullRoot * 0.5f, 0.05f));
    player->SetParameter(0, 1.f);
    f.Step(0.1f);
    CHECK(ctx, ik()->reached);
    // No target: nothing to do.
    ik()->hasTargetPoint = false;
    f.Step(0.1f);
    CHECK(ctx, f.LocalAngle(f.hips) < 1e-4f && !ik()->solved && !rt.correctionShown);
}

static void TestIkBendOfAnimationAndAttachedObject(test::TestContext& ctx)
{
    // The IK sits on an object below the bone (a grip point beside the hand). That
    // makes the animated chain Hips - Spine - Grip a bent one, and without a pole
    // the bend of the animation stays.
    IkFixture f("krom_ik_grip");
    const EntityID grip = f.Add("Grip", f.arm, {1.f, 0.f, 0.f});
    auto& added = f.Ik(grip);
    added.hasTargetPoint = true;
    added.targetPoint = {10.8f, 2.6f, 0.f};   // on the animated line Hips -> Grip, nearer
    const auto side = [&](const math::Vec3& target) {
        return math::Vec3::Cross(f.Position(f.spine) - f.Position(f.hips), target - f.Position(f.hips));
    };
    f.Step(0.1f);
    CHECK(ctx, f.Live(grip)->reached && NearVec3(f.Position(grip), {10.8f, 2.6f, 0.f}, 1e-3f));
    CHECK(ctx, Near(f.Distance(f.hips, f.spine), 1.f, 1e-3f) && Near(f.Distance(f.spine, grip), std::sqrt(2.f), 1e-3f));
    // Animated: the spine lies on the -x side of the line (cross product points to -z).
    CHECK(ctx, side({10.8f, 2.6f, 0.f}).z < -0.1f);
    // The grip keeps its place on the bone, the bone keeps its animated local rotation.
    CHECK(ctx, NearVec3(f.world->Get<TransformComponent>(grip)->localPosition, {1.f, 0.f, 0.f}) && f.LocalAngle(f.arm) < 1e-3f);

    // A target off that line: the bend turns with the direction to the target.
    f.Live(grip)->targetPoint = {10.2f, 2.f, 1.f};
    f.Step(0.1f);
    CHECK(ctx, f.Live(grip)->reached && NearVec3(f.Position(grip), {10.2f, 2.f, 1.f}, 1e-3f));

    // The rotation of a target object: the grip takes it and still sits on the target.
    const math::Quat turned = math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f);
    const EntityID target = f.Object("Handle", "handle-guid", {10.5f, 2.5f, 0.f});
    f.world->Get<TransformComponent>(target)->localRotation = turned;
    auto* ik = f.Live(grip);
    ik->hasTargetPoint = false;
    ik->targetGuid = "handle-guid";
    ik->matchRotation = true;
    f.Step(0.1f);
    CHECK(ctx, f.Live(grip)->reached && NearVec3(f.Position(grip), {10.5f, 2.5f, 0.f}, 1e-3f));
    CHECK(ctx, NearVec3(f.Axis(grip, {1.f, 0.f, 0.f}), turned.Rotate({1.f, 0.f, 0.f}), 1e-3f));
    CHECK(ctx, NearVec3(f.Axis(grip, {0.f, 1.f, 0.f}), {0.f, 1.f, 0.f}, 1e-3f));
    CHECK(ctx, Near(f.Distance(f.hips, f.spine), 1.f, 1e-3f) && Near(f.Distance(f.spine, f.arm), 1.f, 1e-3f));
}

static void TestIkScaledRigs(test::TestContext& ctx)
{
    // A rig scaled to 0.01 and turned, as imported figures are.
    {
        IkFixture f("krom_ik_scaled", {0.01f, 0.01f, 0.01f}, math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f));
        auto& added = f.Ik(f.arm);
        added.hasTargetPoint = true;
        added.targetPoint = {10.008f, 0.018f, 0.005f};
        f.Step(0.1f);
        CHECK(ctx, f.Live(f.arm)->reached && f.Live(f.arm)->distanceLeft < 3e-5f);
        CHECK(ctx, NearVec3(f.Position(f.arm), {10.008f, 0.018f, 0.005f}, 3e-5f));
        CHECK(ctx, Near(f.Distance(f.hips, f.spine), 0.01f, 3e-5f) && Near(f.Distance(f.spine, f.arm), 0.01f, 3e-5f));
    }
    // A rig with a different scale per axis: the solve reaches the target in the
    // rig's space. (Bone objects are not compared here: the transform system keeps
    // position, rotation and scale apart and has no shear, so under such a rig
    // turned bone objects stand a little beside the matrix result.)
    {
        IkFixture f("krom_ik_stretched", {2.f, 1.f, 0.5f}, math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 30.f));
        auto& added = f.Ik(f.arm);
        added.hasTargetPoint = true;
        added.targetPoint = {10.6f, 2.2f, 0.3f};
        f.Step(0.1f);
        CHECK(ctx, f.Live(f.arm)->reached && NearVec3(f.Live(f.arm)->tipWorld, {10.6f, 2.2f, 0.3f}, 1e-3f));    }
    // Scale in the pose itself and a bone between the joints (a twist bone): the
    // lengths are measured in the posed skeleton, the bone in between stays rigid.
    {
        namespace ac = engine::addons::animation;
        SkeletonAsset skeleton;
        skeleton.bones.push_back({"Upper", -1, math::Mat4::Identity()});
        skeleton.bones.push_back({"Twist", 0, math::Mat4::Identity()});
        skeleton.bones.push_back({"Lower", 1, math::Mat4::Identity()});
        skeleton.bones.push_back({"Hand", 2, math::Mat4::Identity()});
        std::vector<BonePose> pose(4);
        pose[0].scale = {2.f, 2.f, 2.f};
        pose[1].position = {0.f, 1.f, 0.f};
        pose[2].position = {0.f, 1.f, 0.f};   // at (0,4,0): the upper part is 4 long
        pose[3].position = {1.f, 0.f, 0.f};   // at (2,4,0): the lower part is 2 long
        ac::TwoBoneIkSettings settings;
        settings.tipBone = 3;
        CHECK(ctx, ac::ResolveTwoBoneIkChain(skeleton, 3, "", "Upper", settings.midBone, settings.rootBone));
        CHECK(ctx, settings.midBone == 2 && settings.rootBone == 0);
        settings.target = {3.f, 2.f, 1.f};
        ac::TwoBoneIkScratch scratch;
        const ac::TwoBoneIkResult result = ac::SolveTwoBoneIk(skeleton, pose, settings, scratch);
        CHECK(ctx, result.solved && result.inReach && NearVec3(result.tip, {3.f, 2.f, 1.f}, 1e-4f));
        CHECK(ctx, Near((result.mid - result.root).Length(), 4.f, 1e-4f) && Near((result.tip - result.mid).Length(), 2.f, 1e-4f));
        CHECK(ctx, AimFixture::AngleDeg(pose[1].rotation) < 1e-4f && AimFixture::AngleDeg(pose[3].rotation) < 1e-4f);
        // Nearer than the two parts allow: as near as the chain folds.
        settings.target = {0.f, 0.5f, 0.f};
        const ac::TwoBoneIkResult folded = ac::SolveTwoBoneIk(skeleton, pose, settings, scratch);
        CHECK(ctx, folded.solved && !folded.inReach && Near(folded.tip.Length(), 2.f, 1e-3f));
    }
}

static void TestIkChainOrderAndScripts(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    // The joints of a chain: automatic or by name, always above the tip.
    {
        const SkeletonAsset skeleton = MakeLayerSkeleton();
        int32_t mid = -1, root = -1;
        CHECK(ctx, ac::ResolveTwoBoneIkChain(skeleton, 2, "", "", mid, root) && mid == 1 && root == 0);
        CHECK(ctx, ac::ResolveTwoBoneIkChain(skeleton, 2, "Spine", "Hips", mid, root) && mid == 1 && root == 0);
        CHECK(ctx, !ac::ResolveTwoBoneIkChain(skeleton, 2, "Hips", "", mid, root));   // no bone left for the root
        CHECK(ctx, !ac::ResolveTwoBoneIkChain(skeleton, 2, "Leg", "", mid, root));    // not above the arm
        CHECK(ctx, !ac::ResolveTwoBoneIkChain(skeleton, 3, "", "", mid, root));       // the leg has one bone above it
    }
    // A chain that is too short does nothing.
    {
        IkFixture f("krom_ik_short");
        auto& added = f.Ik(f.leg);
        added.hasTargetPoint = true;
        added.targetPoint = {12.f, 1.f, 0.f};
        f.Step(0.1f);
        CHECK(ctx, !f.Live(f.leg)->solved && f.LocalAngle(f.hips) < 1e-4f);
    }
    // Aim constraints first, then IK: the hand reaches the target although the
    // spine was turned by an aim constraint on the same object.
    {
        IkFixture f("krom_ik_after_aim");
        auto& aim = f.Aim(f.arm, {{"Spine", 1.f}});
        aim.hasTargetPoint = true;
        aim.targetPoint = {110.f, 3.f, 0.f};
        auto& added = f.Ik(f.arm);
        added.hasTargetPoint = true;
        added.targetPoint = {11.f, 2.f, 0.5f};
        f.Step(0.1f);
        CHECK(ctx, f.world->Get<AimConstraintComponent>(f.arm)->solved);
        CHECK(ctx, f.Live(f.arm)->reached && NearVec3(f.Position(f.arm), {11.f, 2.f, 0.5f}, 1e-3f));
    }
    // Scripts: target object, point and weight, addressed by the object or one above it.
    {
        IkFixture f("krom_ik_script");
        const EntityID target = f.Object("Grip", "grip-guid", {11.f, 2.f, 0.5f});
        f.Ik(f.arm);
        ac::AnimationScriptService service(*f.system, *f.world);
        CHECK(ctx, service.SetIkPoint(f.soldier, {10.5f, 2.5f, 0.f}));
        f.Step(0.1f);
        CHECK(ctx, f.Live(f.arm)->reached && NearVec3(f.Position(f.arm), {10.5f, 2.5f, 0.f}, 1e-3f));
        CHECK(ctx, service.SetIkTarget(f.arm, target));
        CHECK(ctx, !f.Live(f.arm)->hasTargetPoint && f.Live(f.arm)->targetGuid == "grip-guid");
        f.Step(0.1f);
        CHECK(ctx, f.Live(f.arm)->reached && NearVec3(f.Position(f.arm), {11.f, 2.f, 0.5f}, 1e-3f));
        float weight = -1.f;
        CHECK(ctx, service.SetIkWeight(f.arm, 0.25f) && service.GetIkWeight(f.soldier, weight) && Near(weight, 0.25f));
        CHECK(ctx, service.SetIkTarget(f.arm, NULL_ENTITY) && f.Live(f.arm)->targetGuid.empty());
        f.Step(0.1f);
        CHECK(ctx, !f.Live(f.arm)->solved && f.LocalAngle(f.hips) < 1e-4f);
        CHECK(ctx, !service.SetIkPoint(f.leg, {0.f, 0.f, 0.f}) && !service.GetIkWeight(f.leg, weight));
    }
}

static void TestIkSceneRoundTrip(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterAnimationComponents(components);
    ecs::World world(components);
    const EntityID hand = world.CreateEntity();
    world.Add<NameComponent>(hand, NameComponent{"Hand"});
    world.Add<TransformComponent>(hand);
    TwoBoneIkComponent ik;
    ik.targetGuid = "entity-812-3";
    ik.poleGuid = "entity-812-4";
    ik.midBone = "ForeArm";
    ik.rootBone = "Arm";
    ik.matchRotation = true;
    ik.weight = 0.8f;
    ik.weightParameter = "grab";
    ik.hasTargetPoint = true;            // runtime state: never saved
    ik.targetPoint = {1.f, 2.f, 3.f};
    ik.distanceLeft = 4.f;
    world.Add<TwoBoneIkComponent>(hand, ik);

    serialization::SceneSerializer serializer(world);
    serializer.RegisterDefaultHandlers();
    engine::addons::mesh_renderer::RegisterMeshRendererSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("ik");
    CHECK(ctx, json.find("TwoBoneIkComponent") != std::string::npos);
    CHECK(ctx, json.find("targetPoint") == std::string::npos && json.find("distanceLeft") == std::string::npos);

    ecs::World loaded(components);
    serialization::SceneDeserializer deserializer(loaded);
    deserializer.RegisterDefaultHandlers();
    engine::addons::mesh_renderer::RegisterMeshRendererDeserializationHandlers(deserializer);
    const auto result = deserializer.DeserializeFromJson(json);
    CHECK(ctx, result.error.empty() && result.entitiesRead == 1u);
    const TwoBoneIkComponent* read = nullptr;
    loaded.View<TwoBoneIkComponent>([&](EntityID, const TwoBoneIkComponent& c) { read = &c; });
    CHECK(ctx, read != nullptr);
    if (read)
    {
        CHECK(ctx, read->targetGuid == "entity-812-3" && read->poleGuid == "entity-812-4");
        CHECK(ctx, read->midBone == "ForeArm" && read->rootBone == "Arm" && read->matchRotation);
        CHECK(ctx, Near(read->weight, 0.8f) && read->weightParameter == "grab");
        CHECK(ctx, !read->hasTargetPoint && !read->targetEntity.IsValid() && !read->poleEntity.IsValid() && !read->solved);
    }

    // Values out of range are clamped on load; missing fields keep the defaults.
    std::string error;
    const auto clamped = ReadTwoBoneIkFields(serialization::JsonParser::Parse(R"({"weight":3,"matchRotation":"yes"})", error));
    CHECK(ctx, error.empty() && Near(clamped.weight, 1.f) && !clamped.matchRotation);
    CHECK(ctx, clamped.targetGuid.empty() && clamped.poleGuid.empty() && clamped.midBone.empty() && clamped.rootBone.empty());
}

// =============================================================================
// Foot placement
// =============================================================================
namespace {

// Hips (0) with two legs (UpLeg, Leg, Foot: 1-3 left, 4-6 right) and an arm
// (Spine 7, Arm 8, Hand 9). Knees and elbow are bent a little.
[[nodiscard]] SkeletonAsset MakeWalkerSkeleton()
{
    const math::Mat4 id = math::Mat4::Identity();
    SkeletonAsset skeleton;
    skeleton.bones.push_back({"Hips", -1, id, {0.f, 1.f, 0.f}});
    skeleton.bones.push_back({"LeftUpLeg", 0, id, {0.1f, 0.f, 0.f}});
    skeleton.bones.push_back({"LeftLeg", 1, id, {0.f, -0.5f, 0.1f}});
    skeleton.bones.push_back({"LeftFoot", 2, id, {0.f, -0.45f, -0.1f}});
    skeleton.bones.push_back({"RightUpLeg", 0, id, {-0.1f, 0.f, 0.f}});
    skeleton.bones.push_back({"RightLeg", 4, id, {0.f, -0.5f, 0.1f}});
    skeleton.bones.push_back({"RightFoot", 5, id, {0.f, -0.45f, -0.1f}});
    skeleton.bones.push_back({"Spine", 0, id, {0.f, 0.3f, 0.f}});
    skeleton.bones.push_back({"Arm", 7, id, {0.3f, 0.f, 0.05f}});
    skeleton.bones.push_back({"Hand", 8, id, {0.3f, 0.f, -0.05f}});
    return skeleton;
}

// An artificial ground: a height and a normal per place, and whether the figure is in the air.
struct TestGround final : engine::addons::animation::IFootGroundQuery
{
    std::function<bool(float x, float z, float& height, math::Vec3& normal)> surface;
    bool airborne = false;
    mutable int rays = 0;

    bool Raycast(EntityID, const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                 engine::addons::animation::FootGroundHit& out) const override
    {
        ++rays;
        float height = 0.f;
        math::Vec3 normal{0.f, 1.f, 0.f};
        if (direction.y > -0.99f || !surface || !surface(origin.x, origin.z, height, normal))
            return false;
        if (height > origin.y || origin.y - height > maxDistance)
            return false;
        out.position = {origin.x, height, origin.z};
        out.normal = normal;
        return true;
    }
    bool IsAirborne(EntityID) const override { return airborne; }
};

// The walker stands at x = 10 on y = 0: hips at height 1, the feet 0.05 above the
// ground at x = 10.1 (left) and 9.9 (right).
struct FootFixture
{
    std::filesystem::path                                root;
    assets::AssetRegistry                                assets;
    ecs::ComponentMetaRegistry                           components;
    std::unique_ptr<ecs::World>                          world;
    std::unique_ptr<engine::addons::animation::AnimationSystem> system;
    TransformSystem                                      transforms;
    TestGround                                           ground;
    EntityID walker, rig, hips, leftUpLeg, leftLeg, leftFoot, rightUpLeg, rightLeg, rightFoot, spine, arm, hand;

    explicit FootFixture(const char* directory)
    {
        root = std::filesystem::temp_directory_path() / directory;
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);

        SkeletonAsset skeletonAsset = MakeWalkerSkeleton();
        auto clip = std::make_unique<AnimationClip>();
        clip->duration = 1.f;
        clip->looping = true;
        for (uint32_t bone = 0; bone < skeletonAsset.bones.size(); ++bone)
        {
            AnimationChannel channel;
            channel.targetIndex = bone;
            channel.property = AnimationTargetProperty::Translation;
            SetKey(channel, 0.f, skeletonAsset.bones[bone].restPosition, {});
            SetKey(channel, 1.f, skeletonAsset.bones[bone].restPosition, {});
            clip->channels.push_back(channel);
        }
        (void)assets.GetOrAddAnimation("Clips/stand.anim#Stand", std::move(clip));
        const SkeletonHandle skeleton =
            assets.GetOrAddSkeleton("Models/walker.glb#skeleton/0", std::make_unique<SkeletonAsset>(std::move(skeletonAsset)));
        ac::AnimationControllerAsset asset;
        asset.parameters = {{"p1", "feet", ac::AnimationParameterType::Float, 1.f}};
        asset.states = {{"s1", "Stand", ac::AnimationStateKind::Clip, "Clips/stand.anim#Stand", 1.f, 0.f, 0.f}};
        asset.entryState = "s1";
        std::ofstream(root / "Stand.animctrl") << ac::SerializeAnimationController(asset);

        RegisterCoreComponents(components);
        RegisterAnimationComponents(components);
        world = std::make_unique<ecs::World>(components);
        walker = Add("Walker", NULL_ENTITY, {10.f, 0.f, 0.f});
        rig = Add("Rig", walker);
        hips = Add("Hips", rig);
        leftUpLeg = Add("LeftUpLeg", hips);
        leftLeg = Add("LeftLeg", leftUpLeg);
        leftFoot = Add("LeftFoot", leftLeg);
        rightUpLeg = Add("RightUpLeg", hips);
        rightLeg = Add("RightLeg", rightUpLeg);
        rightFoot = Add("RightFoot", rightLeg);
        spine = Add("Spine", hips);
        arm = Add("Arm", spine);
        hand = Add("Hand", arm);
        SkinComponent skin;
        skin.skeleton = skeleton;
        world->Add<SkinComponent>(walker, skin);
        AnimationPlayerComponent player;
        player.controllerAssetPath = "Stand.animctrl";
        player.Play();
        world->Add<AnimationPlayerComponent>(walker, player);
        system = std::make_unique<ac::AnimationSystem>(assets);
        system->SetAssetSources(root, nullptr);

        FootPlacementComponent placement;
        placement.pelvisBone = "Hips";
        placement.feet.resize(2);
        placement.feet[0].bone = "LeftFoot";
        placement.feet[1].bone = "RightFoot";
        placement.footSpeed = 0.f;     // follow at once unless a test asks for smoothing
        placement.pelvisSpeed = 0.f;
        world->Add<FootPlacementComponent>(walker, placement);
        Flat(0.f);
    }
    ~FootFixture() { std::filesystem::remove_all(root); }

    EntityID Add(const char* name, EntityID parent, const math::Vec3& position = {})
    {
        const EntityID e = world->CreateEntity();
        world->Add<NameComponent>(e, NameComponent{name});
        world->Add<TransformComponent>(e).localPosition = position;
        world->Add<WorldTransformComponent>(e);
        if (parent.IsValid())
        {
            world->Add<ParentComponent>(e, ParentComponent{parent});
            if (!world->Has<ChildrenComponent>(parent))
                world->Add<ChildrenComponent>(parent);
            world->Get<ChildrenComponent>(parent)->Add(e);
        }
        return e;
    }

    void Flat(float height)
    {
        ground.surface = [height](float, float, float& out, math::Vec3&) { out = height; return true; };
    }
    // The ground on the left foot's side (x > 10) lies at `height`, the rest at 0.
    void StepUnderLeftFoot(float height)
    {
        ground.surface = [height](float x, float, float& out, math::Vec3&) { out = x > 10.f ? height : 0.f; return true; };
    }

    // One frame in the order of GameSimulation::RunFrame.
    void Step(float dt, bool withGround = true)
    {
        system->Update(*world, dt);
        system->ApplyPoseCorrections(*world, dt, withGround ? &ground : nullptr);
        transforms.Update(*world);
    }

    [[nodiscard]] FootPlacementComponent& Placement() const { return *world->Get<FootPlacementComponent>(walker); }
    [[nodiscard]] math::Vec3 Position(EntityID e) const { return world->Get<WorldTransformComponent>(e)->position; }
    [[nodiscard]] math::Vec3 Up(EntityID e) const
    {
        return world->Get<WorldTransformComponent>(e)->matrix.TransformDirection({0.f, 1.f, 0.f}).Normalized();
    }
    [[nodiscard]] float Distance(EntityID a, EntityID b) const { return (Position(a) - Position(b)).Length(); }
    // The legs keep the length of their bones.
    [[nodiscard]] bool LegsKeepLength() const
    {
        const float upper = std::sqrt(0.26f), lower = std::sqrt(0.2125f);
        return Near(Distance(leftUpLeg, leftLeg), upper, 1e-3f) && Near(Distance(leftLeg, leftFoot), lower, 1e-3f) &&
               Near(Distance(rightUpLeg, rightLeg), upper, 1e-3f) && Near(Distance(rightLeg, rightFoot), lower, 1e-3f);
    }
};

const math::Vec3 kLeftFootAnimated{10.1f, 0.05f, 0.f};
const math::Vec3 kRightFootAnimated{9.9f, 0.05f, 0.f};

} // namespace

static void TestFootPlacementFlatGroundAndNoGround(test::TestContext& ctx)
{
    FootFixture f("krom_foot_flat");
    f.Step(0.1f);
    // Flat ground at the figure's level changes nothing.
    const auto& placement = f.Placement();
    CHECK(ctx, f.ground.rays == 2 && !placement.solved);
    CHECK(ctx, placement.feet[0].traced && placement.feet[0].hit && Near(placement.feet[0].groundOffset, 0.f));
    CHECK(ctx, placement.feet[0].reached && NearVec3(placement.feet[0].footWorld, kLeftFootAnimated, 1e-4f));
    CHECK(ctx, !f.world->Get<AnimationPlayerComponent>(f.walker)->controllerState.correctionShown);
    CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 1.f, 0.f}, 1e-4f));
    CHECK(ctx, NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f) && NearVec3(f.Position(f.rightFoot), kRightFootAnimated, 1e-4f));

    // No ground within the ray: the feet stay at the animated pose.
    f.ground.surface = [](float, float, float&, math::Vec3&) { return false; };
    f.Step(0.1f);
    CHECK(ctx, !f.Placement().solved && !f.Placement().feet[0].hit && !f.Placement().feet[1].hit);
    CHECK(ctx, NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f) && NearVec3(f.Position(f.hips), {10.f, 1.f, 0.f}, 1e-4f));
    // Ground below the reach of the ray counts as no ground.
    f.Flat(-0.6f);
    f.Step(0.1f);
    CHECK(ctx, !f.Placement().solved && !f.Placement().feet[0].hit);

    // Without a ground query (editor outside Play) nothing is traced.
    f.StepUnderLeftFoot(0.2f);
    const int raysBefore = f.ground.rays;
    f.Step(0.1f, false);
    CHECK(ctx, f.ground.rays == raysBefore && !f.Placement().feet[0].traced && !f.Placement().solved);
    CHECK(ctx, NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f));
}

static void TestFootPlacementStepAndPelvis(test::TestContext& ctx)
{
    // A step up under the left foot: that leg bends, the pelvis stays.
    {
        FootFixture f("krom_foot_step_up");
        f.StepUnderLeftFoot(0.2f);
        f.Step(0.1f);
        const auto& placement = f.Placement();
        CHECK(ctx, placement.solved && Near(placement.feet[0].groundOffset, 0.2f) && Near(placement.feet[1].groundOffset, 0.f));
        CHECK(ctx, Near(placement.pelvisOffset, 0.f) && NearVec3(f.Position(f.hips), {10.f, 1.f, 0.f}, 1e-4f));
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, 0.25f, 0.f}, 1e-3f) && placement.feet[0].reached);
        CHECK(ctx, NearVec3(placement.feet[0].footWorld, f.Position(f.leftFoot), 1e-3f));
        CHECK(ctx, NearVec3(f.Position(f.rightFoot), kRightFootAnimated, 1e-4f));
        CHECK(ctx, f.LegsKeepLength());
        // The knee bends the way the animation bends it (forward), the foot keeps its direction.
        CHECK(ctx, f.Position(f.leftLeg).z > 0.1f && NearVec3(f.Up(f.leftFoot), {0.f, 1.f, 0.f}, 1e-3f));
        // The skinned mesh shows the same pose as the bone objects (inverse bind = identity).
        const math::Mat4& palette = f.world->Get<SkinComponent>(f.walker)->bonePalette[3];
        CHECK(ctx, NearVec3(palette.TransformPoint({0.f, 0.f, 0.f}) + math::Vec3{10.f, 0.f, 0.f}, f.Position(f.leftFoot), 1e-3f));
        // The controller's own pose stays the animated one.
        const auto& rt = f.world->Get<AnimationPlayerComponent>(f.walker)->controllerState;
        CHECK(ctx, rt.correctionShown && NearVec3(rt.output[0].position, {0.f, 1.f, 0.f}));

        // Back on flat ground the figure shows the animated pose again.
        f.Flat(0.f);
        f.Step(0.1f);
        CHECK(ctx, !f.Placement().solved && !rt.correctionShown);
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f) && NearVec3(f.Position(f.leftLeg), {10.1f, 0.5f, 0.1f}, 1e-4f));
    }
    // A step down under the left foot: the pelvis is lowered so that foot reaches,
    // the right leg bends and its foot stays on its ground.
    {
        FootFixture f("krom_foot_step_down");
        f.StepUnderLeftFoot(-0.2f);
        f.Step(0.1f);
        const auto& placement = f.Placement();
        CHECK(ctx, placement.solved && Near(placement.pelvisOffset, -0.2f));
        CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 0.8f, 0.f}, 1e-4f));
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, -0.15f, 0.f}, 1e-3f) && placement.feet[0].reached);
        CHECK(ctx, NearVec3(f.Position(f.rightFoot), kRightFootAnimated, 1e-3f) && placement.feet[1].reached);
        CHECK(ctx, f.LegsKeepLength() && f.Position(f.rightLeg).z > 0.1f);
        // The upper body moves with the pelvis.
        CHECK(ctx, NearVec3(f.Position(f.spine), {10.f, 1.1f, 0.f}, 1e-4f));
    }
    // Limits: the pelvis moves no further than allowed; the foot then hangs short of the ground.
    {
        FootFixture f("krom_foot_limit");
        f.Placement().traceDown = 1.f;
        f.Placement().maxPelvisOffset = 0.3f;
        f.StepUnderLeftFoot(-0.5f);
        f.Step(0.1f);
        const auto& placement = f.Placement();
        CHECK(ctx, Near(placement.feet[0].groundOffset, -0.5f) && Near(placement.pelvisOffset, -0.3f));
        CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 0.7f, 0.f}, 1e-4f));
        CHECK(ctx, !placement.feet[0].reached && f.Position(f.leftFoot).y > -0.45f + 0.05f && f.LegsKeepLength());
        CHECK(ctx, NearVec3(f.Position(f.rightFoot), kRightFootAnimated, 1e-3f));
    }
}

static void TestFootPlacementSlopeAndTilt(test::TestContext& ctx)
{
    // A slope rising towards +x by 20 degrees.
    const float slope = 20.f * math::DEG_TO_RAD;
    const math::Vec3 normal{-std::sin(slope), std::cos(slope), 0.f};
    const auto surface = [=](float x, float, float& out, math::Vec3& n) {
        out = (x - 10.f) * std::tan(slope);
        n = normal;
        return true;
    };
    const float rise = 0.1f * std::tan(slope);

    FootFixture f("krom_foot_slope");
    f.ground.surface = surface;
    f.Step(0.1f);
    const auto& placement = f.Placement();
    CHECK(ctx, placement.solved && Near(placement.feet[0].groundOffset, rise, 1e-4f) && Near(placement.feet[1].groundOffset, -rise, 1e-4f));
    // The pelvis follows the lower foot, both feet stand 0.05 above their ground.
    CHECK(ctx, Near(placement.pelvisOffset, -rise, 1e-4f) && NearVec3(f.Position(f.hips), {10.f, 1.f - rise, 0.f}, 1e-4f));
    CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, 0.05f + rise, 0.f}, 1e-3f));
    CHECK(ctx, NearVec3(f.Position(f.rightFoot), {9.9f, 0.05f - rise, 0.f}, 1e-3f));
    // Both feet tilt to the ground.
    CHECK(ctx, NearVec3(f.Up(f.leftFoot), normal, 1e-3f) && NearVec3(f.Up(f.rightFoot), normal, 1e-3f));
    CHECK(ctx, f.LegsKeepLength());

    // The tilt is limited.
    f.Placement().maxFootTilt = 10.f;
    f.Step(0.1f);
    const float limit = 10.f * math::DEG_TO_RAD;
    CHECK(ctx, NearVec3(f.Up(f.leftFoot), {-std::sin(limit), std::cos(limit), 0.f}, 1e-3f));
    f.Placement().maxFootTilt = 0.f;
    f.Step(0.1f);
    CHECK(ctx, NearVec3(f.Up(f.leftFoot), {0.f, 1.f, 0.f}, 1e-3f) && NearVec3(f.Position(f.leftFoot), {10.1f, 0.05f + rise, 0.f}, 1e-3f));

    // A figure turned around its up axis and a scaled rig: the feet still land on the ground.
    FootFixture turned("krom_foot_slope_turned");
    turned.world->Get<TransformComponent>(turned.walker)->localRotation = math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f);
    turned.world->Get<TransformComponent>(turned.rig)->localScale = {2.f, 2.f, 2.f};
    turned.Placement().traceUp = 1.f;
    turned.Placement().traceDown = 1.f;
    turned.ground.surface = surface;
    turned.Step(0.1f);
    const auto& both = turned.Placement();
    CHECK(ctx, both.solved && both.feet[0].hit && both.feet[1].hit);
    for (const EntityID foot : {turned.leftFoot, turned.rightFoot})
    {
        const math::Vec3 at = turned.Position(foot);
        // The animated foot is 0.1 above the figure's level (rig scale 2).
        CHECK(ctx, Near(at.y, 0.1f + (at.x - 10.f) * std::tan(slope), 2e-3f));
        CHECK(ctx, NearVec3(turned.Up(foot), normal, 1e-3f));
    }
}

static void TestFootPlacementWeightAirAndSmoothing(test::TestContext& ctx)
{
    // Weight 0 leaves the animated pose, half the weight goes half the way.
    {
        FootFixture f("krom_foot_weight");
        f.StepUnderLeftFoot(0.2f);
        f.Placement().weight = 0.f;
        f.Step(0.1f);
        CHECK(ctx, !f.Placement().solved && NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f));
        f.Placement().weight = 0.5f;
        f.Step(0.1f);
        CHECK(ctx, f.Placement().solved && NearVec3(f.Position(f.leftFoot), {10.1f, 0.15f, 0.f}, 1e-3f));
        // A controller parameter multiplies the weight.
        f.Placement().weight = 1.f;
        f.Placement().weightParameter = "feet";
        CHECK(ctx, f.world->Get<AnimationPlayerComponent>(f.walker)->SetParameter(0, 0.25f));
        f.Step(0.1f);
        CHECK(ctx, Near(f.Placement().appliedWeight, 0.25f) && NearVec3(f.Position(f.leftFoot), {10.1f, 0.1f, 0.f}, 1e-3f));
        f.StepUnderLeftFoot(-0.2f);
        f.Step(0.1f);
        CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 0.95f, 0.f}, 1e-4f) && NearVec3(f.Position(f.leftFoot), {10.1f, 0.f, 0.f}, 1e-3f));

        // Scripts set the weight on the figure or from an object above it.
        ac::AnimationScriptService service(*f.system, *f.world);
        float weight = 0.f;
        CHECK(ctx, service.SetFootPlacementWeight(f.walker, 2.f) && service.GetFootPlacementWeight(f.walker, weight) && Near(weight, 1.f));
        CHECK(ctx, service.SetFootPlacementWeight(f.walker, 0.3f) && Near(f.Placement().weight, 0.3f));
        CHECK(ctx, !service.SetFootPlacementWeight(f.hips, 1.f) && !service.GetFootPlacementWeight(f.hips, weight));
    }
    // In the air the placement fades out, on the ground it fades back in.
    {
        FootFixture f("krom_foot_air");
        f.StepUnderLeftFoot(0.2f);
        f.Step(0.1f);
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, 0.25f, 0.f}, 1e-3f));
        f.ground.airborne = true;
        f.Step(0.1f);
        CHECK(ctx, Near(f.Placement().groundedBlend, 0.5f, 1e-4f) && NearVec3(f.Position(f.leftFoot), {10.1f, 0.15f, 0.f}, 1e-3f));
        f.Step(0.1f);
        CHECK(ctx, Near(f.Placement().groundedBlend, 0.f) && !f.Placement().solved);
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f));
        f.Step(0.1f);
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f));
        f.ground.airborne = false;
        f.Step(0.1f);
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, 0.15f, 0.f}, 1e-3f));
        f.Step(0.1f);
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, 0.25f, 0.f}, 1e-3f));
    }
    // Smoothing: feet and pelvis follow a change of the ground over time.
    {
        FootFixture f("krom_foot_smooth");
        f.Placement().footSpeed = 10.f;
        f.Placement().pelvisSpeed = 5.f;
        f.Step(0.1f);   // flat: the state starts here
        // A step up: the foot rises over several frames, the pelvis has nothing to follow.
        f.StepUnderLeftFoot(0.2f);
        f.Step(0.1f);
        const float rise = 0.2f * (1.f - std::exp(-1.f));
        CHECK(ctx, Near(f.Placement().feet[0].offset, rise, 1e-4f) && Near(f.Placement().pelvisOffset, 0.f));
        CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, 0.05f + rise, 0.f}, 1e-3f));
        // A step down: the pelvis follows the foot at its own speed.
        f.StepUnderLeftFoot(-0.2f);
        f.Step(0.1f);
        const float foot = rise + (-0.2f - rise) * (1.f - std::exp(-1.f));
        const float pelvis = foot * (1.f - std::exp(-0.5f));
        CHECK(ctx, Near(f.Placement().feet[0].offset, foot, 1e-4f) && Near(f.Placement().pelvisOffset, pelvis, 1e-4f));
        CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 1.f + pelvis, 0.f}, 1e-4f));
        for (int i = 0; i < 40; ++i)
            f.Step(0.1f);
        CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 0.8f, 0.f}, 1e-3f) && NearVec3(f.Position(f.leftFoot), {10.1f, -0.15f, 0.f}, 2e-3f));
        // The first frame of a figure starts on the ground it finds, without a blend.
        FootFixture fresh("krom_foot_smooth_first");
        fresh.Placement().footSpeed = 10.f;
        fresh.Placement().pelvisSpeed = 5.f;
        fresh.StepUnderLeftFoot(-0.2f);
        fresh.Step(0.1f);
        CHECK(ctx, NearVec3(fresh.Position(fresh.hips), {10.f, 0.8f, 0.f}, 1e-4f));
    }
}

static void TestFootPlacementOrderAndBones(test::TestContext& ctx)
{
    // Hand IK runs after foot placement: it reaches its point from the lowered pelvis.
    FootFixture f("krom_foot_order");
    f.StepUnderLeftFoot(-0.2f);
    TwoBoneIkComponent ik;
    ik.hasTargetPoint = true;
    ik.targetPoint = {10.4f, 1.2f, 0.2f};
    f.world->Add<TwoBoneIkComponent>(f.hand, ik);
    f.Step(0.1f);
    CHECK(ctx, NearVec3(f.Position(f.hips), {10.f, 0.8f, 0.f}, 1e-4f) && NearVec3(f.Position(f.spine), {10.f, 1.1f, 0.f}, 1e-4f));
    const auto* solved = f.world->Get<TwoBoneIkComponent>(f.hand);
    CHECK(ctx, solved->solved && solved->reached && NearVec3(f.Position(f.hand), {10.4f, 1.2f, 0.2f}, 1e-3f));
    CHECK(ctx, NearVec3(f.Position(f.leftFoot), {10.1f, -0.15f, 0.f}, 1e-3f));

    // Unknown bones: an unknown foot is skipped, an unknown pelvis switches the placement off.
    f.Placement().feet[1].bone = "Tail";
    f.Step(0.1f);
    CHECK(ctx, f.Placement().solved && !f.Placement().feet[1].traced && f.Placement().feet[0].traced);
    f.Placement().pelvisBone = "Nothing";
    f.Step(0.1f);
    CHECK(ctx, !f.Placement().solved && NearVec3(f.Position(f.leftFoot), kLeftFootAnimated, 1e-4f));
    // Named joints as in two-bone IK.
    f.Placement().pelvisBone = "Hips";
    f.Placement().feet[0].midBone = "LeftLeg";
    f.Placement().feet[0].rootBone = "LeftUpLeg";
    f.Step(0.1f);
    CHECK(ctx, f.Placement().solved && NearVec3(f.Position(f.leftFoot), {10.1f, -0.15f, 0.f}, 1e-3f));

    // Auto fill finds pelvis and feet by name.
    SkeletonAsset mixamo;
    const math::Mat4 id = math::Mat4::Identity();
    mixamo.bones.push_back({"mixamorig:Hips", -1, id});
    mixamo.bones.push_back({"mixamorig:LeftUpLeg", 0, id});
    mixamo.bones.push_back({"mixamorig:LeftLeg", 1, id});
    mixamo.bones.push_back({"mixamorig:LeftFoot", 2, id});
    mixamo.bones.push_back({"mixamorig:LeftToeBase", 3, id});
    mixamo.bones.push_back({"mixamorig:RightUpLeg", 0, id});
    mixamo.bones.push_back({"mixamorig:RightLeg", 5, id});
    mixamo.bones.push_back({"mixamorig:RightFoot", 6, id});
    FootPlacementComponent filled;
    filled.feet.resize(3);
    CHECK(ctx, ac::AutoFillFootPlacement(mixamo, filled));
    CHECK(ctx, filled.pelvisBone == "mixamorig:Hips" && filled.feet.size() == 2u);
    CHECK(ctx, filled.feet[0].bone == "mixamorig:LeftFoot" && filled.feet[1].bone == "mixamorig:RightFoot");
    // Without a bone called hips or pelvis: the bone the leg hangs on.
    SkeletonAsset other;
    other.bones.push_back({"Root", -1, id});
    other.bones.push_back({"thigh.L", 0, id});
    other.bones.push_back({"shin.L", 1, id});
    other.bones.push_back({"foot.L", 2, id});
    FootPlacementComponent one;
    CHECK(ctx, ac::AutoFillFootPlacement(other, one) && one.pelvisBone == "Root" && one.feet.size() == 1u && one.feet[0].bone == "foot.L");
    // No feet: nothing is changed.
    FootPlacementComponent kept;
    kept.pelvisBone = "Keep";
    CHECK(ctx, !ac::AutoFillFootPlacement(MakeLayerSkeleton(), kept) && kept.pelvisBone == "Keep");
}

static void TestFootPlacementSceneRoundTrip(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterAnimationComponents(components);
    ecs::World world(components);
    const EntityID figure = world.CreateEntity();
    world.Add<NameComponent>(figure, NameComponent{"Figure"});
    world.Add<TransformComponent>(figure);
    FootPlacementComponent placement;
    placement.pelvisBone = "Hips";
    placement.feet.resize(2);
    placement.feet[0].bone = "LeftFoot";
    placement.feet[0].midBone = "LeftLeg";
    placement.feet[0].rootBone = "LeftUpLeg";
    placement.feet[1].bone = "RightFoot";
    placement.traceUp = 0.4f;
    placement.traceDown = 0.7f;
    placement.maxPelvisOffset = 0.25f;
    placement.maxFootTilt = 20.f;
    placement.footSpeed = 12.f;
    placement.pelvisSpeed = 8.f;
    placement.weight = 0.8f;
    placement.weightParameter = "feet";
    placement.pelvisOffset = 4.f;            // runtime state: never saved
    placement.feet[0].groundOffset = 3.f;
    world.Add<FootPlacementComponent>(figure, placement);

    serialization::SceneSerializer serializer(world);
    serializer.RegisterDefaultHandlers();
    engine::addons::mesh_renderer::RegisterMeshRendererSerializationHandlers(serializer);
    const std::string json = serializer.SerializeToJson("feet");
    CHECK(ctx, json.find("FootPlacementComponent") != std::string::npos);
    CHECK(ctx, json.find("pelvisOffset") == std::string::npos && json.find("groundOffset") == std::string::npos);

    ecs::World loaded(components);
    serialization::SceneDeserializer deserializer(loaded);
    deserializer.RegisterDefaultHandlers();
    engine::addons::mesh_renderer::RegisterMeshRendererDeserializationHandlers(deserializer);
    const auto result = deserializer.DeserializeFromJson(json);
    CHECK(ctx, result.error.empty() && result.entitiesRead == 1u);
    const FootPlacementComponent* read = nullptr;
    loaded.View<FootPlacementComponent>([&](EntityID, const FootPlacementComponent& c) { read = &c; });
    CHECK(ctx, read != nullptr);
    if (read)
    {
        CHECK(ctx, read->pelvisBone == "Hips" && read->feet.size() == 2u);
        if (read->feet.size() == 2u)
        {
            CHECK(ctx, read->feet[0].bone == "LeftFoot" && read->feet[0].midBone == "LeftLeg" && read->feet[0].rootBone == "LeftUpLeg");
            CHECK(ctx, read->feet[1].bone == "RightFoot" && read->feet[1].midBone.empty() && read->feet[1].rootBone.empty());
            CHECK(ctx, !read->feet[0].hasState && Near(read->feet[0].groundOffset, 0.f));
        }
        CHECK(ctx, Near(read->traceUp, 0.4f) && Near(read->traceDown, 0.7f) && Near(read->maxPelvisOffset, 0.25f));
        CHECK(ctx, Near(read->maxFootTilt, 20.f) && Near(read->footSpeed, 12.f) && Near(read->pelvisSpeed, 8.f));
        CHECK(ctx, Near(read->weight, 0.8f) && read->weightParameter == "feet");
        CHECK(ctx, !read->hasPelvisState && Near(read->pelvisOffset, 0.f) && !read->solved);
    }

    // Values out of range are clamped on load; missing fields keep the defaults.
    std::string error;
    const auto clamped = ReadFootPlacementFields(
        serialization::JsonParser::Parse(R"({"weight":3,"maxFootTilt":200,"traceUp":-1,"footSpeed":-2,"feet":[{"bone":"Foot"},7]})", error));
    CHECK(ctx, error.empty() && Near(clamped.weight, 1.f) && Near(clamped.maxFootTilt, 90.f) && Near(clamped.traceUp, 0.f));
    CHECK(ctx, Near(clamped.footSpeed, 0.f) && Near(clamped.traceDown, 0.5f) && Near(clamped.maxPelvisOffset, 0.3f));
    CHECK(ctx, Near(clamped.pelvisSpeed, 10.f) && clamped.pelvisBone.empty() && clamped.feet.size() == 1u && clamped.feet[0].bone == "Foot");
}

// ─── Retargeting ─────────────────────────────────────────────────────────────

namespace {

// Source figure: metres, arm stretched out to the side (T-pose).
[[nodiscard]] SkeletonAsset MakeRetargetSourceSkeleton()
{
    const math::Mat4 id = math::Mat4::Identity();
    SkeletonAsset skeleton;
    skeleton.bones.push_back({"A_Hips", -1, id, {0.f, 1.f, 0.f}});
    skeleton.bones.push_back({"A_Spine", 0, id, {0.f, 0.5f, 0.f}});
    skeleton.bones.push_back({"A_Arm", 1, id, {0.2f, 0.f, 0.f}});
    skeleton.bones.push_back({"A_Hand", 2, id, {0.5f, 0.f, 0.f}});
    skeleton.bones.push_back({"A_Leg", 0, id, {0.1f, 0.f, 0.f}});
    skeleton.bones.push_back({"A_Foot", 4, id, {0.f, -1.f, 0.f}});
    return skeleton;
}

// The figure: other names, half the size, the arm hangs down, and a tail the
// source does not have. `scaled`: the rig sits below a node that scales
// centimetres to metres and turns Z up to Y up (SkeletonAsset::modelSpace).
[[nodiscard]] SkeletonAsset MakeRetargetTargetSkeleton(bool scaled = false)
{
    const math::Mat4 id = math::Mat4::Identity();
    const float unit = scaled ? 100.f : 1.f;
    SkeletonAsset skeleton;
    skeleton.bones.push_back({"B_Hips", -1, id, {0.f, 0.5f, 0.f}});
    skeleton.bones.push_back({"B_Spine", 0, id, math::Vec3{0.f, 0.25f, 0.f} * unit});
    skeleton.bones.push_back({"B_Arm", 1, id, math::Vec3{0.1f, 0.f, 0.f} * unit});
    skeleton.bones.push_back({"B_Hand", 2, id, math::Vec3{0.f, -0.25f, 0.f} * unit});
    skeleton.bones.push_back({"B_Leg", 0, id, math::Vec3{0.05f, 0.f, 0.f} * unit});
    skeleton.bones.push_back({"B_Foot", 4, id, math::Vec3{0.f, -0.5f, 0.f} * unit});
    skeleton.bones.push_back({"B_Tail", 0, id, math::Vec3{0.f, 0.f, -0.1f} * unit, math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, 30.f)});
    if (scaled)
    {
        const math::Quat upright = math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, -90.f);
        skeleton.modelSpace = math::Mat4::TRS({0.f, 0.f, 0.f}, upright, {0.01f, 0.01f, 0.01f});
        skeleton.bones[0].restPosition = skeleton.modelSpace.Inverse().TransformPoint({0.f, 0.5f, 0.f});
        skeleton.bones[0].restRotation = upright.Conjugate();
    }
    return skeleton;
}

// One second: the hips go 2 forward and 0.2 up, the arm lifts from the side to
// straight up, the leg swings back to level. Root motion on, an event half way.
[[nodiscard]] AnimationClip MakeRetargetSourceClip()
{
    AnimationClip clip;
    clip.name = "Walk";
    clip.duration = 1.f;
    clip.looping = true;
    const auto channel = [&](const char* bone, int32_t index, AnimationTargetProperty property) -> AnimationChannel& {
        AnimationChannel ch;
        ch.targetName = bone;
        ch.targetIndex = index;
        ch.property = property;
        clip.channels.push_back(ch);
        return clip.channels.back();
    };
    auto& hips = channel("A_Hips", 0, AnimationTargetProperty::Translation);
    SetKey(hips, 0.f, {0.f, 1.f, 0.f}, {});
    SetKey(hips, 1.f, {0.f, 1.2f, 2.f}, {});
    auto& arm = channel("A_Arm", 2, AnimationTargetProperty::Rotation);
    SetKey(arm, 0.f, {}, math::Quat::Identity());
    SetKey(arm, 1.f, {}, math::Quat::FromAxisAngleDeg({0.f, 0.f, 1.f}, 90.f));
    auto& leg = channel("A_Leg", 4, AnimationTargetProperty::Rotation);
    SetKey(leg, 0.f, {}, math::Quat::Identity());
    SetKey(leg, 1.f, {}, math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, 90.f));
    clip.rootMotion.enabled = true;
    clip.events.push_back({0.5f, "Step", 2.f, "left"});
    return clip;
}

[[nodiscard]] engine::addons::animation::RetargetMapAsset MakeRetargetMap()
{
    engine::addons::animation::RetargetMapAsset map;
    map.source = "Models/a.glb";
    map.hips = "B_Hips";
    map.bones = {{"A_Hips", "B_Hips"}, {"A_Spine", "B_Spine"}, {"A_Arm", "B_Arm"}, {"A_Hand", "B_Hand"},
                 {"A_Leg", "B_Leg"}, {"A_Foot", "B_Foot"}};
    return map;
}

// Where a bone is in model space when `clip` plays on `skeleton` at `time`.
[[nodiscard]] math::Vec3 RetargetedPlace(const AnimationClip& clip, const SkeletonAsset& skeleton, float time, size_t bone)
{
    const std::vector<BonePose> rest = SkeletonPoseEvaluator::RestPose(skeleton);
    const auto local = AnimationSampler::SampleForSkeleton(clip, time, skeleton.bones.size(), &rest);
    const auto world = SkeletonPoseEvaluator::Evaluate(skeleton, local);
    return skeleton.modelSpace.TransformPoint(world[bone].TransformPoint({0.f, 0.f, 0.f}));
}

} // namespace

static void TestRetargetMapFileRoundTrip(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const ac::RetargetMapAsset map = MakeRetargetMap();
    const std::string json = ac::SerializeRetargetMap(map);
    CHECK(ctx, json.find("\"kromretarget\": 1") != std::string::npos || json.find("\"kromretarget\":1") != std::string::npos);
    ac::RetargetMapAsset read;
    std::string error;
    CHECK(ctx, ac::ParseRetargetMap(json, read, &error) && error.empty());
    CHECK(ctx, read == map);
    CHECK(ctx, ac::SerializeRetargetMap(read) == json);
    CHECK(ctx, read.SourceOf("B_Arm") == "A_Arm" && read.SourceOf("B_Tail").empty());
    CHECK(ctx, ac::RetargetSourceSkeletonPath(read) == "Models/a.glb#skeleton/0");

    // A newer version or another kind of file is refused; a target bone counts once.
    CHECK(ctx, !ac::ParseRetargetMap(R"({"kromretarget":2,"source":"x.glb","bones":[]})", read, &error) && !error.empty());
    CHECK(ctx, !ac::ParseRetargetMap(R"({"kromanimctrl":1})", read, &error));
    CHECK(ctx, !ac::ParseRetargetMap("not json", read, &error));
    CHECK(ctx, ac::ParseRetargetMap(
        R"({"kromretarget":1,"source":"m.glb","hips":"H","bones":[{"source":"a","target":"H"},{"source":"b","target":"H"},{"source":"c"}]})",
        read, &error));
    CHECK(ctx, read.bones.size() == 1u && read.SourceOf("H") == "a" && read.hips == "H" && read.source == "m.glb");

    // Pairs: set, replace, remove.
    read.SetPair("H", "z");
    read.SetPair("K", "y");
    CHECK(ctx, read.bones.size() == 2u && read.SourceOf("H") == "z" && read.SourceOf("K") == "y");
    read.SetPair("H", {});
    CHECK(ctx, read.bones.size() == 1u && read.SourceOf("H").empty());

    // File on disk.
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_retarget_file";
    fs::remove_all(root);
    CHECK(ctx, ac::SaveRetargetMap(root / "Maps" / "Hero.retarget", map));
    ac::RetargetMapAsset loaded;
    CHECK(ctx, ac::LoadRetargetMap(root / "Maps" / "Hero.retarget", loaded, &error) && loaded == map);
    CHECK(ctx, !ac::LoadRetargetMap(root / "Maps" / "Missing.retarget", loaded, &error));
    fs::remove_all(root);
}

static void TestRetargetAutoMap(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const math::Mat4 id = math::Mat4::Identity();
    SkeletonAsset source;
    for (const char* name : {"mixamorig:Hips", "mixamorig:Spine", "mixamorig:LeftArm", "mixamorig:RightArm", "mixamorig:LeftUpLeg",
                             "mixamorig:RightUpLeg", "mixamorig:LeftLeg", "mixamorig:Head", "mixamorig:LeftHandIndex1"})
        source.bones.push_back({name, source.bones.empty() ? -1 : 0, id});
    SkeletonAsset target;
    for (const char* name : {"root", "pelvis", "spine", "upperarm_l", "upperarm_r", "thigh_l", "Thigh.R", "calf_l", "HEAD", "tail_01"})
        target.bones.push_back({name, target.bones.empty() ? -1 : static_cast<int32_t>(target.bones.size()) - 1, id});

    ac::RetargetMapAsset map;
    map.source = "Models/y.glb";
    map.bones = {{"old", "pair"}};
    ac::AutoMapRetargetBones(source, target, map);
    CHECK(ctx, map.SourceOf("pelvis") == "mixamorig:Hips" && map.SourceOf("spine") == "mixamorig:Spine");
    CHECK(ctx, map.SourceOf("upperarm_l") == "mixamorig:LeftArm" && map.SourceOf("upperarm_r") == "mixamorig:RightArm");
    CHECK(ctx, map.SourceOf("thigh_l") == "mixamorig:LeftUpLeg" && map.SourceOf("Thigh.R") == "mixamorig:RightUpLeg");
    CHECK(ctx, map.SourceOf("calf_l") == "mixamorig:LeftLeg" && map.SourceOf("HEAD") == "mixamorig:Head");
    CHECK(ctx, map.SourceOf("root").empty() && map.SourceOf("tail_01").empty() && map.SourceOf("pair").empty());
    CHECK(ctx, map.bones.size() == 8u && map.hips == "pelvis");

    // Problems are named: a bone neither model has, hips without a pair, no source.
    map.bones.push_back({"mixamorig:Nose", "nose"});
    map.hips = "root";
    const auto problems = ac::RetargetMapProblems(map, &source, target);
    CHECK(ctx, problems.size() == 3u);
    CHECK(ctx, ac::RetargetMapProblems(MakeRetargetMap(), nullptr, MakeRetargetTargetSkeleton()).size() == 1u);
    const SkeletonAsset a = MakeRetargetSourceSkeleton();
    CHECK(ctx, ac::RetargetMapProblems(MakeRetargetMap(), &a, MakeRetargetTargetSkeleton()).empty());
}

static void TestRetargetClipConversion(test::TestContext& ctx)
{
    namespace ac = engine::addons::animation;
    const SkeletonAsset source = MakeRetargetSourceSkeleton();
    const AnimationClip clip = MakeRetargetSourceClip();
    const ac::RetargetMapAsset map = MakeRetargetMap();
    const float end = 0.9999f;   // a looping clip wraps at its full length

    for (const bool scaled : {false, true})
    {
        const SkeletonAsset target = MakeRetargetTargetSkeleton(scaled);
        CHECK(ctx, ac::ClipNeedsRetarget(clip, source, target) && !ac::ClipNeedsRetarget(clip, source, source));
        const AnimationClip out = ac::RetargetClip(clip, source, target, map);
        const float eps = 2e-3f;

        // Other names: every channel names a bone of the figure, by name and index.
        CHECK(ctx, !out.channels.empty() && Near(out.duration, 1.f) && out.looping && out.name == "Walk");
        for (const AnimationChannel& ch : out.channels)
            CHECK(ctx, ch.targetIndex >= 0 && static_cast<size_t>(ch.targetIndex) < target.bones.size() &&
                           target.bones[static_cast<size_t>(ch.targetIndex)].name == ch.targetName);
        CHECK(ctx, !ac::ClipNeedsRetarget(out, source, target));

        // Hips: the movement scales with the hip height (0.5 / 1).
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, 0.f, 0), {0.f, 0.5f, 0.f}, eps));
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, 0.5f, 0), {0.f, 0.55f, 0.5f}, eps));
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, end, 0), {0.f, 0.6f, 1.f}, eps));

        // Other rest pose: the arm that hangs down in the figure's rest pose points
        // to the side like the source's at the start, and straight up at the end.
        // Other bone length: the hand stays 0.25 from the arm, not 0.5.
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, 0.f, 2), {0.1f, 0.75f, 0.f}, eps));
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, 0.f, 3), {0.35f, 0.75f, 0.f}, eps));
        const float d = 0.25f * std::sqrt(0.5f);
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, 0.5f, 3) - RetargetedPlace(out, target, 0.5f, 2), {d, d, 0.f}, eps));
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, end, 3), {0.1f, 1.1f, 1.f}, eps));
        // The leg swings like the source's, with the figure's length.
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, 0.f, 5) - RetargetedPlace(out, target, 0.f, 4), {0.f, -0.5f, 0.f}, eps));
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, end, 5) - RetargetedPlace(out, target, end, 4), {0.f, 0.f, -0.5f}, eps));

        // Unmapped bones: no channel, so the tail keeps its rest pose (it follows the hips).
        CHECK(ctx, std::none_of(out.channels.begin(), out.channels.end(), [](const AnimationChannel& ch) { return ch.targetName == "B_Tail"; }));
        CHECK(ctx, NearVec3(RetargetedPlace(out, target, end, 6) - RetargetedPlace(out, target, end, 0), {0.f, 0.f, -0.1f}, eps));

        // Events and root motion settings come along; the root motion bone is the figure's.
        CHECK(ctx, out.events == clip.events);
        CHECK(ctx, out.rootMotion.enabled && out.rootMotion.bone == "B_Hips" && out.rootMotion.horizontal && out.rootMotion.yaw &&
                       !out.rootMotion.vertical);
        CHECK_EQ(ctx, FindRootMotionBone(out, target), 0);
    }

    // A bone without a pair stays in rest: without the arm pair the arm hangs down.
    const SkeletonAsset target = MakeRetargetTargetSkeleton();
    ac::RetargetMapAsset noArm = map;
    noArm.SetPair("B_Arm", {});
    noArm.SetPair("B_Hand", {});
    const AnimationClip armless = ac::RetargetClip(clip, source, target, noArm);
    CHECK(ctx, NearVec3(RetargetedPlace(armless, target, end, 3) - RetargetedPlace(armless, target, end, 2), {0.f, -0.25f, 0.f}, 1e-3f));

    // No hips bone: turns come over, the movement does not.
    ac::RetargetMapAsset noHips = map;
    noHips.hips.clear();
    AnimationClip inPlace = clip;
    inPlace.rootMotion.enabled = false;
    const AnimationClip still = ac::RetargetClip(inPlace, source, target, noHips);
    CHECK(ctx, NearVec3(RetargetedPlace(still, target, 0.5f, 0), {0.f, 0.5f, 0.f}, 1e-3f));

    // Root motion on a bone the figure has no pair for is switched off.
    ac::RetargetMapAsset noRoot = map;
    noRoot.SetPair("B_Hips", {});
    CHECK(ctx, !ac::RetargetClip(clip, source, target, noRoot).rootMotion.enabled);
}

static void TestRetargetInAnimationSystem(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace ac = engine::addons::animation;
    const fs::path root = fs::temp_directory_path() / "krom_retarget_system";
    fs::remove_all(root);
    fs::create_directories(root);

    assets::AssetRegistry assets;
    const SkeletonHandle sourceHandle =
        assets.GetOrAddSkeleton("Models/a.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeRetargetSourceSkeleton()));
    const SkeletonHandle targetHandle =
        assets.GetOrAddSkeleton("Models/b.glb#skeleton/0", std::make_unique<SkeletonAsset>(MakeRetargetTargetSkeleton()));
    const AnimationHandle clipHandle =
        assets.GetOrAddAnimation("Models/a.glb#clip/walk", std::make_unique<AnimationClip>(MakeRetargetSourceClip()));
    CHECK(ctx, ac::SaveRetargetMap(root / "B.retarget", MakeRetargetMap()));
    ac::AnimationControllerAsset asset;
    asset.states = {{"s1", "Walk", ac::AnimationStateKind::Clip, "Models/a.glb#clip/walk"}};
    asset.entryState = "s1";
    std::ofstream(root / "Walk.animctrl") << ac::SerializeAnimationController(asset);

    ecs::ComponentMetaRegistry componentRegistry;
    RegisterCoreComponents(componentRegistry);
    RegisterAnimationComponents(componentRegistry);
    ecs::World world(componentRegistry);
    ac::AnimationSystem system(assets);
    system.SetAssetSources(root, nullptr);

    const auto addFigure = [&](SkeletonHandle skeleton, const char* map, bool controller) {
        const EntityID figure = world.CreateEntity();
        world.Add<TransformComponent>(figure);
        SkinComponent skin;
        skin.skeleton = skeleton;
        world.Add<SkinComponent>(figure, skin);
        AnimationPlayerComponent player;
        if (controller)
            player.controllerAssetPath = "Walk.animctrl";
        else
            player.SetClip(clipHandle);
        player.looping = true;
        player.retargetMap = map;
        player.Play();
        world.Add<AnimationPlayerComponent>(figure, player);
        return figure;
    };
    const auto bonePlace = [&](EntityID figure, size_t bone) {
        return world.Get<SkinComponent>(figure)->bonePalette[bone].TransformPoint({0.f, 0.f, 0.f});
    };
    const EntityID figure = addFigure(targetHandle, "B.retarget", true);
    const EntityID second = addFigure(targetHandle, "B.retarget", true);
    const EntityID original = addFigure(sourceHandle, "B.retarget", true);   // the clip's own skeleton: plays as it is
    const EntityID single = addFigure(targetHandle, "B.retarget", false);
    const EntityID unmapped = addFigure(targetHandle, "", true);             // no map: nothing is converted

    // Half a second in 5 steps: pose, root motion and the event of the converted clip.
    math::Vec3 moved{}, movedSingle{}, movedOriginal{};
    std::string events;
    for (int i = 0; i < 5; ++i)
    {
        system.Update(world, 0.1f + (i == 4 ? 0.01f : 0.f));
        moved += world.Get<AnimationPlayerComponent>(figure)->rootMotionPosition;
        movedSingle += world.Get<AnimationPlayerComponent>(single)->rootMotionPosition;
        movedOriginal += world.Get<AnimationPlayerComponent>(original)->rootMotionPosition;
        for (const auto& fired : system.FiredEvents())
            if (fired.entity == figure || fired.entity == single)
                events += fired.event->name + (fired.entity == figure ? "/figure " : "/single ");
    }
    const auto& rt = world.Get<AnimationPlayerComponent>(figure)->controllerState;
    CHECK(ctx, rt.bound && rt.retargetClips.size() == 1u && rt.retargetClips[0] != nullptr);
    // Figures of the same model share the converted clip; the source's own figure has none.
    CHECK(ctx, world.Get<AnimationPlayerComponent>(second)->controllerState.retargetClips[0] == rt.retargetClips[0]);
    CHECK(ctx, world.Get<AnimationPlayerComponent>(single)->retargetedClip == rt.retargetClips[0]);
    CHECK(ctx, world.Get<AnimationPlayerComponent>(original)->controllerState.retargetClips[0] == nullptr);
    CHECK(ctx, world.Get<AnimationPlayerComponent>(unmapped)->controllerState.retargetClips.empty());

    // Root motion: the source walks 2 per second, the figure (half the size) 1.
    CHECK(ctx, world.Get<AnimationPlayerComponent>(figure)->hasRootMotion && NearVec3(moved, {0.f, 0.f, 0.51f}, 2e-3f));
    CHECK(ctx, world.Get<AnimationPlayerComponent>(single)->hasRootMotion && NearVec3(movedSingle, {0.f, 0.f, 0.51f}, 2e-3f));
    CHECK(ctx, NearVec3(movedOriginal, {0.f, 0.f, 1.02f}, 2e-3f));
    CHECK(ctx, events == "Step/figure Step/single " || events == "Step/single Step/figure ");
    // Pose at 0.51 s, not applied: the hips are where the clip puts them, the arm half way up.
    CHECK(ctx, NearVec3(bonePlace(figure, 0), {0.f, 0.551f, 0.51f}, 2e-3f));
    CHECK(ctx, NearVec3(bonePlace(single, 0), {0.f, 0.551f, 0.51f}, 2e-3f));
    CHECK(ctx, bonePlace(figure, 3).y > bonePlace(figure, 2).y + 0.1f && bonePlace(figure, 3).x > bonePlace(figure, 2).x + 0.1f);
    CHECK(ctx, NearVec3(bonePlace(figure, 3), bonePlace(single, 3), 2e-3f));

    // Applied root motion: the horizontal part leaves the pose, the vertical stays.
    world.Get<AnimationPlayerComponent>(figure)->applyRootMotion = true;
    system.Update(world, 0.f);
    CHECK(ctx, NearVec3(bonePlace(figure, 0), {0.f, 0.551f, 0.f}, 2e-3f));
    world.Get<AnimationPlayerComponent>(figure)->applyRootMotion = false;

    // A changed map binds again: without the arm pair the arm hangs in its rest pose.
    ac::RetargetMapAsset noArm = MakeRetargetMap();
    noArm.SetPair("B_Arm", {});
    noArm.SetPair("B_Hand", {});
    system.RetargetMaps().Set("B.retarget", noArm);
    system.Update(world, 0.3f);
    CHECK(ctx, NearVec3(bonePlace(figure, 3) - bonePlace(figure, 2), {0.f, -0.25f, 0.f}, 1e-3f));
    CHECK(ctx, NearVec3(bonePlace(single, 3) - bonePlace(single, 2), {0.f, -0.25f, 0.f}, 1e-3f));
    CHECK(ctx, world.Get<AnimationPlayerComponent>(figure)->controllerState.retargetClips[0] != nullptr);

    // Map removed from the animator: back to the clip as it is.
    world.Get<AnimationPlayerComponent>(figure)->retargetMap.clear();
    world.Get<AnimationPlayerComponent>(single)->retargetMap.clear();
    system.Update(world, 0.1f);
    CHECK(ctx, world.Get<AnimationPlayerComponent>(figure)->controllerState.retargetClips.empty());
    CHECK(ctx, world.Get<AnimationPlayerComponent>(single)->retargetedClip == nullptr);
    fs::remove_all(root);
}

static void TestRetargetSceneRoundTrip(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterAnimationComponents(components);
    const auto roundTrip = [&](const std::string& map, std::string& json) {
        ecs::World world(components);
        const EntityID figure = world.CreateEntity();
        world.Add<NameComponent>(figure, NameComponent{"Figure"});
        world.Add<TransformComponent>(figure);
        AnimationPlayerComponent player;
        player.controllerAssetPath = "Animations/Walk.animctrl";
        player.retargetMap = map;
        world.Add<AnimationPlayerComponent>(figure, player);
        serialization::SceneSerializer serializer(world);
        serializer.RegisterDefaultHandlers();
        engine::addons::mesh_renderer::RegisterMeshRendererSerializationHandlers(serializer);
        json = serializer.SerializeToJson("retarget");

        ecs::World loaded(components);
        serialization::SceneDeserializer deserializer(loaded);
        deserializer.RegisterDefaultHandlers();
        engine::addons::mesh_renderer::RegisterMeshRendererDeserializationHandlers(deserializer);
        const auto result = deserializer.DeserializeFromJson(json);
        std::string read = "<none>";
        loaded.View<AnimationPlayerComponent>([&](EntityID, const AnimationPlayerComponent& c) { read = c.retargetMap; });
        return result.error.empty() ? read : std::string("<error>");
    };
    std::string with, without;
    CHECK(ctx, roundTrip("Animations/Figure.retarget", with) == "Animations/Figure.retarget");
    CHECK(ctx, with.find("\"retargetMap\"") != std::string::npos);
    // Not set: nothing is written, so files of figures without a map stay as they were.
    CHECK(ctx, roundTrip("", without).empty());
    CHECK(ctx, without.find("retargetMap") == std::string::npos);
}

int RunAnimationTests()
{
    test::TestSuite suite("Animation");

    suite.Add("Clip is reusable on other objects", TestClipIsReusableOnOtherObjects);

    suite.Add("Anim file round trip", TestAnimFileRoundTrip);
    suite.Add("Anim key editing", TestAnimKeyEditing);
    suite.Add("Model clip settings round trip", TestModelClipSettingsRoundTrip);
    suite.Add("Slice animation clip", TestSliceAnimationClip);
    suite.Add("Clip skeleton mismatch", TestSkeletonMismatch);
    suite.Add("Controller file round trip", TestControllerFileRoundTrip);
    suite.Add("Controller compile problems", TestControllerCompileProblems);
    suite.Add("Controller allows empty states", TestControllerAllowsEmptyStates);
    suite.Add("Controller transitions, triggers, blend", TestControllerTransitions);
    suite.Add("Controller priority and interrupt", TestControllerPriorityAndInterrupt);
    suite.Add("Controller drives objects", TestControllerDrivesObjects);
    suite.Add("Controller script API", TestControllerScriptApi);
    suite.Add("Clip event files", TestClipEventFiles);
    suite.Add("Clip event firing", TestClipEventFiring);
    suite.Add("Root motion across the loop", TestRootMotionAcrossLoop);
    suite.Add("Root motion axes, space, yaw, blend", TestRootMotionAxesAndSpace);
    suite.Add("AnimationSystem root motion", TestAnimationSystemRootMotion);
    suite.Add("Blend space file round trip", TestBlendSpaceFileRoundTrip);
    suite.Add("Blend space weights and phase sync", TestBlendSpaceWeightsAndPhase);
    suite.Add("Blend space pose, events, root motion", TestBlendSpaceInAnimationSystem);
    suite.Add("Blend space 2D file round trip", TestBlendSpace2DFileRoundTrip);
    suite.Add("Blend space 2D weights, border, special cases", TestBlendSpace2DWeights);
    suite.Add("Blend space 2D pose, events, root motion", TestBlendSpace2DInAnimationSystem);
    suite.Add("Sync group file round trip", TestSyncGroupFileRoundTrip);
    suite.Add("Sync group cross-fade keeps the phase", TestSyncGroupCrossFade);
    suite.Add("Sync group with blend space, problems", TestSyncGroupBlendSpaceAndProblems);
    suite.Add("Sync group events, root motion", TestSyncGroupInAnimationSystem);
    suite.Add("Rest pose of a scaled, rotated rig", TestRestPoseOfScaledRig);
    suite.Add("Root animator poses all skins of its skeleton", TestRootAnimatorPosesAllSkinsOfItsSkeleton);
    suite.Add("Layer file round trip, compile", TestLayerFileRoundTrip);
    suite.Add("Layer masks bones in AnimationSystem", TestLayerMasksBonesInAnimationSystem);
    suite.Add("Additive layer file round trip", TestAdditiveLayerFileRoundTrip);
    suite.Add("Additive layer in AnimationSystem", TestAdditiveLayerInAnimationSystem);
    suite.Add("Controller binds clips by bone name", TestControllerBindsClipsByBoneName);
    suite.Add("Controller poses bone objects (sockets)", TestControllerPosesBoneObjects);
    suite.Add("Aim constraint reaches its target", TestAimReachesTarget);
    suite.Add("Aim constraint shares and limits", TestAimSharesAndLimits);
    suite.Add("Aim constraint weight and turn speed", TestAimWeightAndTurnSpeed);
    suite.Add("Aim constraint: scaled rig, attached objects", TestAimScaledRigAndAttachedObjects);
    suite.Add("Aim constraint scene round trip", TestAimSceneRoundTrip);
    suite.Add("Two-bone IK reaches its target", TestIkReachesTarget);
    suite.Add("Two-bone IK out of reach, weight", TestIkOutOfReachAndWeight);
    suite.Add("Two-bone IK: bend of the animation, attached object", TestIkBendOfAnimationAndAttachedObject);
    suite.Add("Two-bone IK on scaled rigs", TestIkScaledRigs);
    suite.Add("Two-bone IK: chain, order, scripts", TestIkChainOrderAndScripts);
    suite.Add("Two-bone IK scene round trip", TestIkSceneRoundTrip);
    suite.Add("Foot placement: flat ground, no ground", TestFootPlacementFlatGroundAndNoGround);
    suite.Add("Foot placement: step, pelvis, limits", TestFootPlacementStepAndPelvis);
    suite.Add("Foot placement: slope, foot tilt", TestFootPlacementSlopeAndTilt);
    suite.Add("Foot placement: weight, air, smoothing", TestFootPlacementWeightAirAndSmoothing);
    suite.Add("Foot placement: order, bones, auto fill", TestFootPlacementOrderAndBones);
    suite.Add("Foot placement scene round trip", TestFootPlacementSceneRoundTrip);
    suite.Add("Retarget map file round trip", TestRetargetMapFileRoundTrip);
    suite.Add("Retarget auto map, problems", TestRetargetAutoMap);
    suite.Add("Retarget clip: names, lengths, rest pose, hips, root motion, events", TestRetargetClipConversion);
    suite.Add("Retarget in AnimationSystem", TestRetargetInAnimationSystem);
    suite.Add("Retarget scene round trip", TestRetargetSceneRoundTrip);

    suite.Add("Linear interpolation",           TestLinearInterpolation);
    suite.Add("Looping and clamping",           TestLoopingAndClamping);
    suite.Add("Empty channel returns rest pose", TestEmptyChannelReturnsRestPose);
    suite.Add("Step interpolation",             TestStepInterpolation);
    suite.Add("CubicSpline interpolation",      TestCubicSplineInterpolation);
    suite.Add("Quat slerp normalized",          TestQuatSlerpNormalized);
    suite.Add("FindKeyframeIndex edges",        TestFindKeyframeIndex);
    suite.Add("NormalizeTime",                  TestNormalizeTime);
    suite.Add("SkeletonPoseEvaluator builds bone palette",
              TestSkeletonPoseEvaluatorBuildsBonePalette);
    suite.Add("AnimationPlayerComponent control",
              TestAnimationPlayerComponentControl);
    suite.Add("AnimationSystem stops reverse non-looping at start",
              TestAnimationSystemStopsReverseNonLoopingAtStart);

    return suite.Run();
}
