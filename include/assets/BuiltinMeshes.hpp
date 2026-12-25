#pragma once
// =============================================================================
// KROM Engine - assets/BuiltinMeshes.hpp
// Basic shapes every project has without a file. They are addressed like mesh
// files ("@builtin/cube"), so scenes, prefabs and particles keep them the same
// way. Units are meters, the origin is the middle, all have a UV map.
// =============================================================================

#include "assets/AssetRegistry.hpp"

#include <array>
#include <string>
#include <string_view>

namespace engine::assets {

enum class BuiltinMesh : uint8_t { Cube, Sphere, Cylinder, Capsule, Cone, Plane, Quad };

inline constexpr std::array kBuiltinMeshes{BuiltinMesh::Cube, BuiltinMesh::Sphere, BuiltinMesh::Cylinder, BuiltinMesh::Capsule,
                                           BuiltinMesh::Cone, BuiltinMesh::Plane, BuiltinMesh::Quad};

inline constexpr std::string_view kBuiltinMeshPrefix = "@builtin/";

// "Cube"; also the lower case name of the path.
[[nodiscard]] const char* BuiltinMeshName(BuiltinMesh mesh) noexcept;
[[nodiscard]] std::string BuiltinMeshPath(BuiltinMesh mesh);
[[nodiscard]] inline bool IsBuiltinMeshPath(std::string_view path) noexcept { return path.starts_with(kBuiltinMeshPrefix); }

// Cube, sphere and quad are 1 m wide; cylinder, capsule and cone 1 m wide and
// 2 m high; the plane is 10 x 10 m and looks up, the quad looks along +Z.
[[nodiscard]] SubMeshData MakeBuiltinMesh(BuiltinMesh mesh);
// false = no such shape.
[[nodiscard]] bool MakeBuiltinMesh(std::string_view path, MeshAsset& out);

} // namespace engine::assets
