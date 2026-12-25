#include "assets/MeshletBuilder.hpp"
#include "meshoptimizer/meshoptimizer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace engine::assets {

namespace {

[[nodiscard]] bool HasValidGeometry(const SubMeshData& subMesh) noexcept
{
    if (subMesh.positions.empty() || (subMesh.positions.size() % 3u) != 0u)
        return false;
    if (subMesh.indices.empty() || (subMesh.indices.size() % 3u) != 0u)
        return false;

    const size_t vertexCount = subMesh.positions.size() / 3u;
    for (uint32_t index : subMesh.indices)
        if (index >= vertexCount)
            return false;
    return true;
}

// Dreiecke mit doppeltem Index erzeugen nie Pixel; meshoptimizer würde sie
// trotzdem in Meshlets packen.
[[nodiscard]] bool IsIndexDegenerate(uint32_t a, uint32_t b, uint32_t c) noexcept
{
    return a == b || b == c || a == c;
}

// Ersatz-Bounds für Meshlets ohne Dreieck mit Fläche (meshoptimizer liefert dort
// Center = 0, Radius = 0): Sphere um die AABB der Vertices, kein Cone-Culling.
[[nodiscard]] MeshletBounds ConservativeBounds(const unsigned int* verts, size_t vertexCount,
                                               const float* positions) noexcept
{
    float lo[3] = { positions[verts[0] * 3u], positions[verts[0] * 3u + 1u], positions[verts[0] * 3u + 2u] };
    float hi[3] = { lo[0], lo[1], lo[2] };
    for (size_t v = 1; v < vertexCount; ++v)
        for (uint32_t k = 0; k < 3u; ++k)
        {
            const float p = positions[verts[v] * 3u + k];
            lo[k] = std::min(lo[k], p);
            hi[k] = std::max(hi[k], p);
        }

    MeshletBounds bounds;
    for (uint32_t k = 0; k < 3u; ++k)
        bounds.center[k] = bounds.coneApex[k] = 0.5f * (lo[k] + hi[k]);
    float radiusSq = 0.f;
    for (size_t v = 0; v < vertexCount; ++v)
    {
        float d2 = 0.f;
        for (uint32_t k = 0; k < 3u; ++k)
        {
            const float d = positions[verts[v] * 3u + k] - bounds.center[k];
            d2 += d * d;
        }
        radiusSq = std::max(radiusSq, d2);
    }
    bounds.radius     = std::sqrt(radiusSq);
    bounds.coneCutoff = 1.f; // nie per Cone verwerfen (Achse bleibt 0)
    return bounds;
}

[[nodiscard]] bool IsSkinned(const SubMeshData& subMesh) noexcept
{
    return !subMesh.boneIndices.empty() || !subMesh.boneWeights.empty();
}

} // namespace

bool IsMeshletEligible(const SubMeshData& subMesh, const MeshletBuildOptions& options) noexcept
{
    if (options.skipSkinned && IsSkinned(subMesh))
        return false;
    if (subMesh.indices.size() / 3u < options.minSubmeshTriangles)
        return false;
    return HasValidGeometry(subMesh);
}

bool BuildMeshlets(const SubMeshData& subMesh, SubMeshMeshlets& out, const MeshletBuildOptions& options)
{
    out.Clear();
    if (!HasValidGeometry(subMesh))
        return false;

    // meshoptimizer-Grenzen: maxVertices in [3, 256], maxTriangles in [1, 512].
    const size_t maxVertices  = std::clamp<size_t>(options.maxVertices, 3u, 256u);
    const size_t maxTriangles = std::clamp<size_t>(options.maxTriangles, 1u, 512u);

    const float* positions   = subMesh.positions.data();
    const size_t vertexCount = subMesh.positions.size() / 3u;
    constexpr size_t kPositionStride = sizeof(float) * 3u;

    // Index-degenerierte Dreiecke verwerfen; der klassische Index-Buffer bleibt unverändert.
    std::vector<uint32_t> indices;
    indices.reserve(subMesh.indices.size());
    for (size_t t = 0; t + 2u < subMesh.indices.size(); t += 3u)
    {
        const uint32_t a = subMesh.indices[t], b = subMesh.indices[t + 1u], c = subMesh.indices[t + 2u];
        if (!IsIndexDegenerate(a, b, c))
            indices.insert(indices.end(), { a, b, c });
    }
    const size_t indexCount = indices.size();
    if (indexCount == 0u)
        return false;

    const size_t maxMeshlets = meshopt_buildMeshletsBound(indexCount, maxVertices, maxTriangles);
    std::vector<meshopt_Meshlet> rawMeshlets(maxMeshlets);
    std::vector<unsigned int>    rawVertices(indexCount);
    std::vector<unsigned char>   rawTriangles(indexCount);

    const size_t meshletCount = meshopt_buildMeshlets(rawMeshlets.data(),
                                                      rawVertices.data(),
                                                      rawTriangles.data(),
                                                      indices.data(),
                                                      indexCount,
                                                      positions,
                                                      vertexCount,
                                                      kPositionStride,
                                                      maxVertices,
                                                      maxTriangles,
                                                      options.coneWeight);
    if (meshletCount == 0u)
        return false;

    out.meshlets.reserve(meshletCount);
    out.bounds.reserve(meshletCount);
    out.meshletVertices.reserve(indexCount / 2u);
    out.meshletTriangles.reserve(indexCount + meshletCount * 3u);

    for (size_t i = 0; i < meshletCount; ++i)
    {
        const meshopt_Meshlet& m = rawMeshlets[i];
        unsigned int*  verts = rawVertices.data()  + m.vertex_offset;
        unsigned char* tris  = rawTriangles.data() + m.triangle_offset;

        meshopt_optimizeMeshlet(verts, tris, m.triangle_count, m.vertex_count);

        const meshopt_Bounds b = meshopt_computeMeshletBounds(verts, tris, m.triangle_count,
                                                              positions, vertexCount, kPositionStride);

        Meshlet meshlet;
        meshlet.vertexOffset   = static_cast<uint32_t>(out.meshletVertices.size());
        meshlet.triangleOffset = static_cast<uint32_t>(out.meshletTriangles.size());
        meshlet.vertexCount    = m.vertex_count;
        meshlet.triangleCount  = m.triangle_count;
        out.meshlets.push_back(meshlet);

        MeshletBounds bounds;
        const bool noAreaTriangle = b.radius == 0.f && b.cone_cutoff == 0.f
            && b.cone_axis[0] == 0.f && b.cone_axis[1] == 0.f && b.cone_axis[2] == 0.f;
        if (noAreaTriangle)
        {
            bounds = ConservativeBounds(verts, m.vertex_count, positions);
        }
        else
        {
            std::memcpy(bounds.center,   b.center,    sizeof(bounds.center));
            bounds.radius = b.radius;
            std::memcpy(bounds.coneApex, b.cone_apex, sizeof(bounds.coneApex));
            std::memcpy(bounds.coneAxis, b.cone_axis, sizeof(bounds.coneAxis));
            // Ohne nutzbaren Cone liefert meshoptimizer cutoff 1 und Achse 0:
            // dot(..., 0) = 0 < 1, der Test verwirft also nie.
            bounds.coneCutoff = b.cone_cutoff;
        }
        out.bounds.push_back(bounds);

        out.meshletVertices.insert(out.meshletVertices.end(), verts, verts + m.vertex_count);
        out.meshletTriangles.insert(out.meshletTriangles.end(), tris, tris + m.triangle_count * 3u);
        // Jedes Meshlet beginnt 4-Byte-aligned (ByteAddressBuffer-Zugriff auf der GPU).
        while ((out.meshletTriangles.size() & 3u) != 0u)
            out.meshletTriangles.push_back(0u);
    }

    out.meshletVertices.shrink_to_fit();
    out.meshletTriangles.shrink_to_fit();
    return true;
}

namespace {

// Rebuild from LOD 0 at each target so the error is relative to the original.
// Preserve open boundaries (including material borders) and reuse the exact
// vertex stream. No change to the kmesh format or to physics and ray queries.
void BuildLods(SubMeshData& sub, const MeshletBuildOptions& options)
{
    const size_t vertices = sub.positions.size() / 3u;
    const size_t triangles = sub.indices.size() / 3u;
    if (triangles < kMeshletMinSubmeshTriangles || IsSkinned(sub) ||
        !HasValidGeometry(sub) || !sub.colors.empty() ||
        !std::all_of(sub.positions.begin(), sub.positions.end(), [](float x) { return std::isfinite(x); }))
        return;

    constexpr size_t stride = sizeof(float) * 3u;
    const float extent = meshopt_simplifyScale(sub.positions.data(), vertices, stride);
    if (!(extent > 0.f) || !std::isfinite(extent))
        return;

    const bool normals = sub.normals.size() == vertices * 3u;
    const bool uv = sub.uvs.size() == vertices * 2u;
    // Normals weigh enough that dropping the vertices beside a bevel or an edge counts
    // as an error: otherwise its normal spreads over the flat face next to it and
    // shades it like a shadow that appears at the switch.
    constexpr float weights[] = {0.5f, 0.5f, 0.5f, 0.1f, 0.1f};
    std::vector<float> attributes(vertices * 5u, 0.f);
    for (size_t i = 0; i < vertices; ++i)
    {
        if (normals) std::copy_n(&sub.normals[i * 3u], 3u, &attributes[i * 5u]);
        if (uv) std::copy_n(&sub.uvs[i * 2u], 2u, &attributes[i * 5u + 3u]);
    }
    if (!std::all_of(attributes.begin(), attributes.end(), [](float x) { return std::isfinite(x); }))
        return;

    SubMeshData scratch;
    scratch.positions = sub.positions;
    size_t previous = sub.indices.size();
    for (const size_t divisor : {2u, 5u, 14u, 48u})
    {
        const size_t target = std::max<size_t>(32u, triangles / divisor) * 3u;
        if (target >= previous)
            continue;
        scratch.indices.resize(sub.indices.size());
        float relative = 0.f;
        const size_t count = meshopt_simplifyWithAttributes(
            scratch.indices.data(), sub.indices.data(), sub.indices.size(), sub.positions.data(),
            vertices, stride, attributes.data(), 5u * sizeof(float), weights, 5u, nullptr,
            target, 0.12f, meshopt_SimplifyLockBorder, &relative);
        if (!count || count >= previous - previous / 10u || !std::isfinite(relative))
            break;
        scratch.indices.resize(count);
        // The simplifier keeps the source triangle order with holes, which the
        // post-transform vertex cache handles poorly. Reordering keeps the
        // triangles (same image) and saves vertex shader work in every pass.
        {
            // Keep the source order where it is already better (small parts).
            std::vector<uint32_t> reordered(count);
            meshopt_optimizeVertexCache(reordered.data(), scratch.indices.data(), count, vertices);
            if (meshopt_analyzeVertexCache(reordered.data(), count, vertices, 32u, 0u, 0u).acmr <
                meshopt_analyzeVertexCache(scratch.indices.data(), count, vertices, 32u, 0u, 0u).acmr)
                std::copy(reordered.begin(), reordered.end(), scratch.indices.begin());
        }
        MeshLod level;
        // A flat mesh can have zero geometric error. Keep dense geometry up
        // close for interpolation, and avoid using tiny triangles at distance.
        const float floor = 0.0025f * static_cast<float>(divisor);
        level.error = std::max(relative, floor) * extent;
        if (!sub.lods.empty())
            level.error = std::max(level.error, sub.lods.back().error);
        if (!BuildMeshlets(scratch, level.meshlets, options))
            break;
        level.indices.assign(scratch.indices.begin(), scratch.indices.end());
        sub.lods.push_back(std::move(level));
        previous = count;
        if (count > target + target / 10u)
            break; // reached a topology or error limit
    }
}

} // namespace

bool EnsureMeshlets(SubMeshData& subMesh, const MeshletBuildOptions& options)
{
    if (subMesh.meshlets.Empty())
    {
        subMesh.lods.clear();
        if (!IsMeshletEligible(subMesh, options) || !BuildMeshlets(subMesh, subMesh.meshlets, options))
            return false;
    }
    if (subMesh.lods.empty())
        BuildLods(subMesh, options);
    return true;
}

uint32_t EnsureMeshlets(std::vector<SubMeshData>& subMeshes, const MeshletBuildOptions& options)
{
    uint32_t withMeshlets = 0u;
    for (SubMeshData& subMesh : subMeshes)
        if (EnsureMeshlets(subMesh, options))
            ++withMeshlets;
    return withMeshlets;
}

} // namespace engine::assets
