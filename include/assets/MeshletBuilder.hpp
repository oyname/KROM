#pragma once
// =============================================================================
// KROM Engine - assets/MeshletBuilder.hpp
// Zerlegt ein Submesh in Meshlets (meshoptimizer) inklusive Bounding-Sphere
// und Normal-Cone pro Meshlet. Der Vertex- und Index-Buffer des Submesh
// bleibt unverändert; Meshlets verweisen auf die Original-Vertexindizes.
// =============================================================================
#include "assets/AssetRegistry.hpp"

namespace engine::assets {

struct MeshletBuildOptions
{
    uint32_t maxVertices         = kMeshletMaxVertices;
    uint32_t maxTriangles        = kMeshletMaxTriangles;
    float    coneWeight          = kMeshletConeWeight;
    uint32_t minSubmeshTriangles = kMeshletMinSubmeshTriangles;
    bool     skipSkinned         = true; // Bounds gelten nur in Bind-Pose
};

// true, wenn das Submesh Meshlets bekommen soll (Größe, Skinning, gültige Daten).
[[nodiscard]] bool IsMeshletEligible(const SubMeshData& subMesh,
                                     const MeshletBuildOptions& options = {}) noexcept;

// Baut die Meshlets neu nach out. Prüft die Eignung nicht, nur die Datengültigkeit.
// Rückgabe false (out leer) bei ungültigen Positionen/Indizes.
bool BuildMeshlets(const SubMeshData& subMesh,
                   SubMeshMeshlets& out,
                   const MeshletBuildOptions& options = {});

// Baut Meshlets, wenn das Submesh geeignet ist und noch keine hat.
// Nicht geeignete Submeshes behalten leere Meshlets.
// Rückgabe: true, wenn das Submesh danach Meshlets hat.
bool EnsureMeshlets(SubMeshData& subMesh, const MeshletBuildOptions& options = {});

// EnsureMeshlets für alle Submeshes; Rückgabe: Anzahl Submeshes mit Meshlets.
uint32_t EnsureMeshlets(std::vector<SubMeshData>& subMeshes,
                        const MeshletBuildOptions& options = {});

} // namespace engine::assets
