#pragma once
// =============================================================================
// KROM Engine - assets/SkeletonAsset.hpp
// CPU-seitige Skeleton-Daten fuer Animation/Skinning.
// =============================================================================
#include "assets/AssetBase.hpp"
#include "core/Math.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace engine::assets {

using math::Mat4;

struct Bone
{
    std::string name;
    int32_t     parentIndex = -1; // -1 = root
    Mat4        inverseBindMatrix = Mat4::Identity();
    // Local transform of the joint in the model (rest pose): the pose without a
    // clip, and the value of bones a clip does not animate.
    math::Vec3  restPosition = math::Vec3::Zero();
    math::Quat  restRotation = math::Quat::Identity();
    math::Vec3  restScale    = math::Vec3::One();
};

struct SkeletonAsset : AssetBase
{
    std::vector<Bone> bones; // Index = bone ID, parentIndex points into this array
    // Where the skeleton's space lies in its model file: the world transform there
    // of the root joint's parent node (identity when it has none). Poses of two
    // models are compared in model space through it (retargeting): rigs often sit
    // below a node that turns them upright or scales centimetres to metres.
    Mat4 modelSpace = Mat4::Identity();
};

} // namespace engine::assets
