#pragma once
// =============================================================================
// KROM Engine - assets/MeshletTypes.hpp
// CPU-seitige Meshlet-Daten pro Submesh. Meshlet und MeshletBounds sind
// byte-identisch zum GPU-Layout (StructuredBuffer) des Culling-Pfads.
// Siehe doc/PLAN_GPU_DRIVEN_GEOMETRY.md.
// =============================================================================
#include <cstdint>
#include <vector>

namespace engine::assets {

inline constexpr uint32_t kMeshletMaxVertices  = 64u;
inline constexpr uint32_t kMeshletMaxTriangles = 124u;
inline constexpr float    kMeshletConeWeight   = 0.25f;

// Submeshes mit weniger Dreiecken bekommen keine Meshlets (alter Draw-Pfad).
inline constexpr uint32_t kMeshletMinSubmeshTriangles = 256u;

struct Meshlet
{
    uint32_t vertexOffset   = 0u; // Index in SubMeshMeshlets::meshletVertices
    uint32_t triangleOffset = 0u; // Byte-Offset in SubMeshMeshlets::meshletTriangles (4-Byte-aligned)
    uint32_t vertexCount    = 0u;
    uint32_t triangleCount  = 0u;
};
static_assert(sizeof(Meshlet) == 16);

struct MeshletBounds
{
    float center[3]   = { 0.f, 0.f, 0.f };
    float radius      = 0.f;
    float coneApex[3] = { 0.f, 0.f, 0.f };
    // Backface, wenn dot(normalize(coneApex - cameraPos), coneAxis) >= coneCutoff.
    // Ebene Fläche → 0, zu breit gestreute Normalen → 1 (kein Cone-Culling möglich;
    // die Achse ist dann 0, damit der Test nie verwirft).
    float coneCutoff  = 1.f;
    float coneAxis[3] = { 0.f, 0.f, 0.f };
    float pad         = 0.f;
};
static_assert(sizeof(MeshletBounds) == 48);

struct SubMeshMeshlets
{
    std::vector<Meshlet>       meshlets;
    std::vector<MeshletBounds> bounds;           // parallel zu meshlets
    std::vector<uint32_t>      meshletVertices;  // lokaler Index → Submesh-Vertexindex
    std::vector<uint8_t>       meshletTriangles; // 3 lokale Indizes pro Dreieck, je Meshlet auf 4 Byte aufgefüllt

    [[nodiscard]] bool Empty() const noexcept { return meshlets.empty(); }
    void Clear() noexcept
    {
        meshlets.clear();
        bounds.clear();
        meshletVertices.clear();
        meshletTriangles.clear();
    }
};

} // namespace engine::assets
