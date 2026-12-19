// =============================================================================
// KROM Engine - tests/test_meshlets.cpp
// MeshletBuilder: Vollständigkeit, Limits, Bounds, Eignung.
// =============================================================================
#include "TestFramework.hpp"
#include "assets/MeshletBuilder.hpp"
#include "renderer/MeshLod.hpp"
#include <limits>
#include "assets/KMeshFormat.hpp"
#include "assets/KMeshSerializer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

using namespace engine::assets;

namespace {

// Ebenes Gitter in der XY-Ebene (z = 0), gleichmäßig orientiert (CCW von +Z).
SubMeshData MakeGrid(uint32_t quadsX, uint32_t quadsY)
{
    SubMeshData sm;
    for (uint32_t y = 0; y <= quadsY; ++y)
        for (uint32_t x = 0; x <= quadsX; ++x)
        {
            sm.positions.push_back(static_cast<float>(x));
            sm.positions.push_back(static_cast<float>(y));
            sm.positions.push_back(0.f);
        }

    const uint32_t row = quadsX + 1u;
    for (uint32_t y = 0; y < quadsY; ++y)
        for (uint32_t x = 0; x < quadsX; ++x)
        {
            const uint32_t i0 = y * row + x;
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + row;
            const uint32_t i3 = i2 + 1u;
            sm.indices.insert(sm.indices.end(), { i0, i1, i3, i0, i3, i2 });
        }
    return sm;
}

// Dreieck so rotieren, dass der kleinste Index vorne steht (Winding bleibt erhalten).
std::array<uint32_t, 3> Canonical(uint32_t a, uint32_t b, uint32_t c)
{
    if (b < a && b <= c) return { b, c, a };
    if (c < a && c < b)  return { c, a, b };
    return { a, b, c };
}

void TestEveryTriangleExactlyOnce(test::TestContext& ctx)
{
    const SubMeshData sm = MakeGrid(48u, 40u); // 3840 Dreiecke
    SubMeshMeshlets out;
    CHECK(ctx, BuildMeshlets(sm, out));
    CHECK_GT(ctx, out.meshlets.size(), size_t(1));

    std::map<std::array<uint32_t, 3>, int> expected;
    for (size_t t = 0; t < sm.indices.size(); t += 3)
        ++expected[Canonical(sm.indices[t], sm.indices[t + 1], sm.indices[t + 2])];

    std::map<std::array<uint32_t, 3>, int> actual;
    size_t triangleTotal = 0;
    for (const Meshlet& m : out.meshlets)
    {
        for (uint32_t t = 0; t < m.triangleCount; ++t)
        {
            const uint8_t* tri = out.meshletTriangles.data() + m.triangleOffset + t * 3u;
            const uint32_t a = out.meshletVertices[m.vertexOffset + tri[0]];
            const uint32_t b = out.meshletVertices[m.vertexOffset + tri[1]];
            const uint32_t c = out.meshletVertices[m.vertexOffset + tri[2]];
            ++actual[Canonical(a, b, c)];
        }
        triangleTotal += m.triangleCount;
    }

    CHECK_EQ(ctx, triangleTotal, sm.indices.size() / 3u);
    CHECK(ctx, actual == expected);
}

void TestLimitsAndLayout(test::TestContext& ctx)
{
    const SubMeshData sm = MakeGrid(64u, 64u);
    SubMeshMeshlets out;
    CHECK(ctx, BuildMeshlets(sm, out));
    CHECK_EQ(ctx, out.bounds.size(), out.meshlets.size());

    bool limitsOk = true, alignedOk = true, rangesOk = true, localIndexOk = true;
    for (const Meshlet& m : out.meshlets)
    {
        limitsOk  &= m.vertexCount <= kMeshletMaxVertices && m.triangleCount <= kMeshletMaxTriangles
                  && m.vertexCount > 0u && m.triangleCount > 0u;
        alignedOk &= (m.triangleOffset & 3u) == 0u;
        rangesOk  &= m.vertexOffset + m.vertexCount <= out.meshletVertices.size()
                  && m.triangleOffset + m.triangleCount * 3u <= out.meshletTriangles.size();
        if (!rangesOk) break;
        for (uint32_t i = 0; i < m.triangleCount * 3u; ++i)
            localIndexOk &= out.meshletTriangles[m.triangleOffset + i] < m.vertexCount;
    }
    CHECK(ctx, limitsOk);
    CHECK(ctx, alignedOk);
    CHECK(ctx, rangesOk);
    CHECK(ctx, localIndexOk);
    CHECK_EQ(ctx, out.meshletTriangles.size() % 4u, size_t(0));
}

void TestBoundsContainVerticesAndConeFacesPlusZ(test::TestContext& ctx)
{
    const SubMeshData sm = MakeGrid(48u, 48u);
    SubMeshMeshlets out;
    CHECK(ctx, BuildMeshlets(sm, out));

    bool containsOk = true, coneOk = true;
    for (size_t mi = 0; mi < out.meshlets.size(); ++mi)
    {
        const Meshlet&       m = out.meshlets[mi];
        const MeshletBounds& b = out.bounds[mi];
        for (uint32_t v = 0; v < m.vertexCount; ++v)
        {
            const float* p = &sm.positions[out.meshletVertices[m.vertexOffset + v] * 3u];
            const float dx = p[0] - b.center[0], dy = p[1] - b.center[1], dz = p[2] - b.center[2];
            containsOk &= std::sqrt(dx * dx + dy * dy + dz * dz) <= b.radius * 1.001f + 1e-4f;
        }
        // Ebene Fläche: Achse zeigt nach +Z, Cutoff = sqrt(1 - 1²) = 0 (maximal cullbar).
        coneOk &= b.coneAxis[2] > 0.99f && b.coneCutoff < 0.01f;
    }
    CHECK(ctx, containsOk);
    CHECK(ctx, coneOk);
}

void TestEligibility(test::TestContext& ctx)
{
    SubMeshData small = MakeGrid(4u, 4u); // 32 Dreiecke < Mindestgröße
    CHECK(ctx, !IsMeshletEligible(small));
    CHECK(ctx, !EnsureMeshlets(small));
    CHECK(ctx, small.meshlets.Empty());

    SubMeshData skinned = MakeGrid(32u, 32u);
    skinned.boneIndices.assign(skinned.positions.size() / 3u * 4u, 0u);
    skinned.boneWeights.assign(skinned.positions.size() / 3u * 4u, 0.25f);
    CHECK(ctx, !IsMeshletEligible(skinned));
    CHECK(ctx, !EnsureMeshlets(skinned));

    MeshletBuildOptions allowSkinned;
    allowSkinned.skipSkinned = false;
    CHECK(ctx, IsMeshletEligible(skinned, allowSkinned));

    SubMeshData broken = MakeGrid(32u, 32u);
    broken.indices[5] = 1'000'000u;
    CHECK(ctx, !IsMeshletEligible(broken));
    SubMeshMeshlets out;
    CHECK(ctx, !BuildMeshlets(broken, out));
    CHECK(ctx, out.Empty());
}

void TestEnsureIsIdempotent(test::TestContext& ctx)
{
    std::vector<SubMeshData> subs;
    subs.push_back(MakeGrid(32u, 32u));
    subs.push_back(MakeGrid(2u, 2u));
    CHECK_EQ(ctx, EnsureMeshlets(subs), 1u);

    const size_t count  = subs[0].meshlets.meshlets.size();
    const auto   first  = subs[0].meshlets.meshletVertices;
    CHECK_EQ(ctx, EnsureMeshlets(subs), 1u);
    CHECK_EQ(ctx, subs[0].meshlets.meshlets.size(), count);
    CHECK(ctx, subs[0].meshlets.meshletVertices == first);
    CHECK(ctx, subs[1].meshlets.Empty());
}


std::filesystem::path TempKMeshPath(const char* name)
{
    const auto dir = std::filesystem::temp_directory_path() / "krom_test_meshlets";
    std::filesystem::create_directories(dir);
    return dir / name;
}

void PatchFile(const std::filesystem::path& path, size_t offset, uint32_t value)
{
    std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(static_cast<std::streamoff>(offset));
    f.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

bool SameMeshlets(const SubMeshMeshlets& a, const SubMeshMeshlets& b)
{
    return a.meshlets.size() == b.meshlets.size()
        && std::memcmp(a.meshlets.data(), b.meshlets.data(), a.meshlets.size() * sizeof(Meshlet)) == 0
        && std::memcmp(a.bounds.data(), b.bounds.data(), a.bounds.size() * sizeof(MeshletBounds)) == 0
        && a.meshletVertices == b.meshletVertices
        && a.meshletTriangles == b.meshletTriangles;
}

// Offset des KMeshMeshletDesc des ersten Submesh (nur Positions-Layout, stride 12).
size_t FirstMeshletDescOffset(const SubMeshData& sm, uint32_t submeshCount)
{
    return sizeof(KMeshHeader) + sizeof(KMeshAttribute)
         + submeshCount * sizeof(KMeshSubmeshDesc)
         + (sm.positions.size() / 3u) * 12u + sm.indices.size() * sizeof(uint32_t);
}

void TestKMeshV2RoundTrip(test::TestContext& ctx)
{
    std::vector<SubMeshData> subs;
    subs.push_back(MakeGrid(40u, 40u));
    subs.push_back(MakeGrid(3u, 3u)); // ohne Meshlets
    CHECK_EQ(ctx, EnsureMeshlets(subs), 1u);

    const auto path = TempKMeshPath("roundtrip_v2.kmesh");
    CHECK(ctx, KMeshSave(path, subs));

    std::vector<SubMeshData> loaded;
    uint32_t version = 0u;
    CHECK(ctx, KMeshTryLoad(path, loaded, &version));
    CHECK_EQ(ctx, version, kKMeshVersion);
    CHECK_EQ(ctx, loaded.size(), size_t(2));
    if (loaded.size() == 2u)
    {
        CHECK(ctx, SameMeshlets(loaded[0].meshlets, subs[0].meshlets));
        CHECK(ctx, loaded[1].meshlets.Empty());
        CHECK(ctx, loaded[0].indices == subs[0].indices);
    }
}

void TestKMeshV1StillLoads(test::TestContext& ctx)
{
    std::vector<SubMeshData> subs;
    subs.push_back(MakeGrid(40u, 40u)); // ohne Meshlets gespeichert → flags = 0
    const auto path = TempKMeshPath("legacy_v1.kmesh");
    CHECK(ctx, KMeshSave(path, subs));
    PatchFile(path, offsetof(KMeshHeader, version), 1u);

    std::vector<SubMeshData> loaded;
    uint32_t version = 0u;
    CHECK(ctx, KMeshTryLoad(path, loaded, &version));
    CHECK_EQ(ctx, version, 1u);
    CHECK_EQ(ctx, loaded.size(), size_t(1));
    if (!loaded.empty())
    {
        CHECK(ctx, loaded[0].meshlets.Empty());
        CHECK(ctx, EnsureMeshlets(loaded[0]));
    }

    // Unbekannte, neuere Version wird abgelehnt.
    PatchFile(path, offsetof(KMeshHeader, version), kKMeshVersion + 1u);
    CHECK(ctx, !KMeshTryLoad(path, loaded));
}

void TestKMeshRejectsCorruptMeshlets(test::TestContext& ctx)
{
    std::vector<SubMeshData> subs;
    subs.push_back(MakeGrid(40u, 40u));
    CHECK(ctx, EnsureMeshlets(subs[0]));
    const size_t descOffset   = FirstMeshletDescOffset(subs[0], 1u);
    const size_t meshletCount = subs[0].meshlets.meshlets.size();
    std::vector<SubMeshData> loaded;

    // Unplausible Anzahl → Ablehnung ohne Riesenallokation.
    const auto countPath = TempKMeshPath("corrupt_count.kmesh");
    CHECK(ctx, KMeshSave(countPath, subs));
    PatchFile(countPath, descOffset + offsetof(KMeshMeshletDesc, meshletCount), 0x7FFFFFFFu);
    CHECK(ctx, !KMeshTryLoad(countPath, loaded));

    // Vertex-Referenz außerhalb des Submesh → Ablehnung.
    const auto refPath = TempKMeshPath("corrupt_ref.kmesh");
    CHECK(ctx, KMeshSave(refPath, subs));
    const size_t firstVertexRef = descOffset + sizeof(KMeshMeshletDesc)
                                + meshletCount * (sizeof(Meshlet) + sizeof(MeshletBounds));
    PatchFile(refPath, firstVertexRef, static_cast<uint32_t>(subs[0].positions.size()));
    CHECK(ctx, !KMeshTryLoad(refPath, loaded));
}

// ---------------------------------------------------------------------------
// Grenzfälle des Builders
// ---------------------------------------------------------------------------

using TriangleSet = std::map<std::array<uint32_t, 3>, int>;

// Dreiecke des Index-Buffers ohne index-degenerierte (a == b usw.).
TriangleSet ExpectedTriangles(const SubMeshData& sm)
{
    TriangleSet expected;
    for (size_t t = 0; t + 2 < sm.indices.size(); t += 3)
    {
        const uint32_t a = sm.indices[t], b = sm.indices[t + 1], c = sm.indices[t + 2];
        if (a != b && b != c && a != c)
            ++expected[Canonical(a, b, c)];
    }
    return expected;
}

// Dreiecke der Meshlets, zurück in Submesh-Vertexindizes übersetzt.
TriangleSet MeshletTriangles(const SubMeshMeshlets& out, size_t* triangleTotal = nullptr)
{
    TriangleSet actual;
    size_t total = 0;
    for (const Meshlet& m : out.meshlets)
    {
        for (uint32_t t = 0; t < m.triangleCount; ++t)
        {
            const uint8_t* tri = out.meshletTriangles.data() + m.triangleOffset + t * 3u;
            const uint32_t a = out.meshletVertices[m.vertexOffset + tri[0]];
            const uint32_t b = out.meshletVertices[m.vertexOffset + tri[1]];
            const uint32_t c = out.meshletVertices[m.vertexOffset + tri[2]];
            ++actual[Canonical(a, b, c)];
        }
        total += m.triangleCount;
    }
    if (triangleTotal) *triangleTotal = total;
    return actual;
}

void TestEmptyAndMalformedInput(test::TestContext& ctx)
{
    SubMeshMeshlets out;
    out.meshlets.push_back(Meshlet{}); // alter Inhalt muss verschwinden
    out.meshletVertices.push_back(7u);

    SubMeshData empty;
    CHECK(ctx, !BuildMeshlets(empty, out));
    CHECK(ctx, out.Empty());
    CHECK(ctx, out.bounds.empty() && out.meshletVertices.empty() && out.meshletTriangles.empty());
    CHECK(ctx, !IsMeshletEligible(empty));
    CHECK(ctx, !EnsureMeshlets(empty));

    SubMeshData noIndices = MakeGrid(4u, 4u);
    noIndices.indices.clear();
    CHECK(ctx, !BuildMeshlets(noIndices, out));

    SubMeshData partialTriangle = MakeGrid(4u, 4u);
    partialTriangle.indices.pop_back(); // Indexzahl nicht durch 3 teilbar
    CHECK(ctx, !BuildMeshlets(partialTriangle, out));

    SubMeshData partialPosition = MakeGrid(4u, 4u);
    partialPosition.positions.pop_back(); // Positionszahl nicht durch 3 teilbar
    CHECK(ctx, !BuildMeshlets(partialPosition, out));
    CHECK(ctx, out.Empty());

    std::vector<SubMeshData> none;
    CHECK_EQ(ctx, EnsureMeshlets(none), 0u);
}

void TestDegenerateTriangles(test::TestContext& ctx)
{
    // Nach jedem dritten Dreieck ein index-degeneriertes einstreuen.
    const SubMeshData grid = MakeGrid(24u, 24u);
    const size_t validTriangles = grid.indices.size() / 3u;
    SubMeshData sm = grid;
    sm.indices.clear();
    for (size_t t = 0; t < validTriangles; ++t)
    {
        sm.indices.insert(sm.indices.end(), grid.indices.begin() + static_cast<std::ptrdiff_t>(t * 3u),
                          grid.indices.begin() + static_cast<std::ptrdiff_t>(t * 3u + 3u));
        if (t % 3u == 0u)
        {
            const uint32_t v = static_cast<uint32_t>(t % 600u);
            switch (t % 4u)
            {
            case 0u: sm.indices.insert(sm.indices.end(), { v, v, v + 1u }); break;
            case 1u: sm.indices.insert(sm.indices.end(), { v, v + 1u, v + 1u }); break;
            case 2u: sm.indices.insert(sm.indices.end(), { v + 2u, v, v + 2u }); break;
            default: sm.indices.insert(sm.indices.end(), { v, v, v }); break;
            }
        }
    }
    CHECK_GT(ctx, sm.indices.size() / 3u, validTriangles);

    SubMeshMeshlets out;
    CHECK(ctx, BuildMeshlets(sm, out));
    size_t triangleTotal = 0;
    const TriangleSet actual = MeshletTriangles(out, &triangleTotal);
    CHECK_EQ(ctx, triangleTotal, validTriangles);
    CHECK(ctx, actual == ExpectedTriangles(grid));

    // Nur degenerierte Dreiecke: keine Meshlets, kein Absturz.
    SubMeshData allDegenerate = MakeGrid(2u, 2u);
    allDegenerate.indices = { 0u, 0u, 1u, 2u, 2u, 2u, 3u, 4u, 3u };
    CHECK(ctx, !BuildMeshlets(allDegenerate, out));
    CHECK(ctx, out.Empty());
}

void TestZeroAreaMeshletKeepsConservativeBounds(test::TestContext& ctx)
{
    // Kollineare Vertices weit weg vom Ursprung: verschiedene Indizes, aber keine Fläche.
    SubMeshData sm;
    for (uint32_t i = 0; i < 12u; ++i)
        sm.positions.insert(sm.positions.end(), { 100.f + float(i), 50.f, -20.f });
    for (uint32_t i = 0; i + 2u < 12u; ++i)
        sm.indices.insert(sm.indices.end(), { i, i + 1u, i + 2u });

    SubMeshMeshlets out;
    CHECK(ctx, BuildMeshlets(sm, out));
    CHECK_EQ(ctx, out.meshlets.size(), size_t(1));
    if (out.bounds.size() == 1u)
    {
        const MeshletBounds& b = out.bounds[0];
        // Nicht Ursprung mit Radius 0, sondern eine Sphere um die Vertices.
        CHECK(ctx, std::fabs(b.center[0] - 105.5f) < 1e-3f);
        CHECK(ctx, std::fabs(b.center[1] - 50.f) < 1e-3f);
        CHECK(ctx, std::fabs(b.center[2] + 20.f) < 1e-3f);
        CHECK(ctx, std::fabs(b.radius - 5.5f) < 1e-3f);
        // Kein Cone-Culling: Cutoff 1 und Achse 0, damit dot(...) >= cutoff nie gilt.
        CHECK(ctx, b.coneCutoff == 1.f);
        CHECK(ctx, b.coneAxis[0] == 0.f && b.coneAxis[1] == 0.f && b.coneAxis[2] == 0.f);
    }
}

void TestCustomLimitsAreClamped(test::TestContext& ctx)
{
    const SubMeshData sm = MakeGrid(20u, 20u);
    const TriangleSet expected = ExpectedTriangles(sm);

    // Unterhalb der Grenzen: 3 Vertices, 1 Dreieck pro Meshlet.
    MeshletBuildOptions tiny;
    tiny.maxVertices  = 0u;
    tiny.maxTriangles = 0u;
    SubMeshMeshlets out;
    CHECK(ctx, BuildMeshlets(sm, out, tiny));
    CHECK_EQ(ctx, out.meshlets.size(), sm.indices.size() / 3u);
    bool tinyOk = true;
    for (const Meshlet& m : out.meshlets)
        tinyOk &= m.vertexCount == 3u && m.triangleCount == 1u && (m.triangleOffset & 3u) == 0u;
    CHECK(ctx, tinyOk);
    CHECK(ctx, MeshletTriangles(out) == expected);

    // Darüber: begrenzt auf die meshoptimizer-Grenzen 256/512.
    MeshletBuildOptions huge;
    huge.maxVertices  = 100000u;
    huge.maxTriangles = 100000u;
    CHECK(ctx, BuildMeshlets(sm, out, huge));
    bool hugeOk = true;
    for (const Meshlet& m : out.meshlets)
        hugeOk &= m.vertexCount <= 256u && m.triangleCount <= 512u;
    CHECK(ctx, hugeOk);
    CHECK(ctx, MeshletTriangles(out) == expected);
}

void TestFanAndSoupRespectLimits(test::TestContext& ctx)
{
    // Fächer: 400 Dreiecke um einen Vertex. 124 Dreiecke bräuchten 126 Vertices,
    // also bindet mit den Standardgrenzen das Vertexlimit 64.
    SubMeshData fan;
    fan.positions.insert(fan.positions.end(), { 0.f, 0.f, 0.f });
    for (uint32_t i = 0; i <= 400u; ++i)
    {
        const float a = float(i) * 0.0157f;
        fan.positions.insert(fan.positions.end(), { std::cos(a), std::sin(a), 0.f });
    }
    for (uint32_t i = 1; i <= 400u; ++i)
        fan.indices.insert(fan.indices.end(), { 0u, i, i + 1u });

    // Dreieckssuppe: je Dreieck 3 eigene Vertices, das Vertexlimit 64 bindet (≤ 21 Dreiecke).
    SubMeshData soup;
    for (uint32_t t = 0; t < 300u; ++t)
    {
        const float x = float(t % 20u) * 2.f, y = float(t / 20u) * 2.f;
        soup.positions.insert(soup.positions.end(), { x, y, 0.f, x + 1.f, y, 0.f, x, y + 1.f, 0.f });
        soup.indices.insert(soup.indices.end(), { t * 3u, t * 3u + 1u, t * 3u + 2u });
    }

    bool soupHitVertexLimit = false;
    for (const SubMeshData* sm : { &fan, &soup })
    {
        SubMeshMeshlets out;
        CHECK(ctx, BuildMeshlets(*sm, out));
        bool limitsOk = true;
        for (const Meshlet& m : out.meshlets)
        {
            limitsOk &= m.vertexCount <= kMeshletMaxVertices && m.triangleCount <= kMeshletMaxTriangles;
            if (sm == &soup && m.vertexCount > kMeshletMaxVertices - 3u) soupHitVertexLimit = true;
        }
        CHECK(ctx, limitsOk);
        CHECK(ctx, MeshletTriangles(out) == ExpectedTriangles(*sm));
    }
    CHECK(ctx, soupHitVertexLimit);

    // Mit Platz für 256 Vertices bindet beim Fächer das Dreieckslimit 124.
    MeshletBuildOptions wide;
    wide.maxVertices = 256u;
    SubMeshMeshlets out;
    CHECK(ctx, BuildMeshlets(fan, out, wide));
    bool fanLimitsOk = true, fanHitTriangleLimit = false;
    for (const Meshlet& m : out.meshlets)
    {
        fanLimitsOk &= m.vertexCount <= 256u && m.triangleCount <= kMeshletMaxTriangles;
        fanHitTriangleLimit |= m.triangleCount == kMeshletMaxTriangles;
    }
    CHECK(ctx, fanLimitsOk);
    CHECK(ctx, fanHitTriangleLimit);
    CHECK(ctx, MeshletTriangles(out) == ExpectedTriangles(fan));
}

// ---------------------------------------------------------------------------
// KMesh: weitere Format-Grenzfälle
// ---------------------------------------------------------------------------

void TestKMeshMixedSubmeshesAndFlagFreeV2(test::TestContext& ctx)
{
    // Ein Submesh mit Meshlets setzt das Flag; die anderen schreiben leere Abschnitte.
    std::vector<SubMeshData> subs;
    subs.push_back(MakeGrid(2u, 2u));
    subs.push_back(MakeGrid(32u, 32u));
    subs.push_back(MakeGrid(3u, 1u));
    CHECK_EQ(ctx, EnsureMeshlets(subs), 1u);

    const auto path = TempKMeshPath("mixed_sections.kmesh");
    CHECK(ctx, KMeshSave(path, subs));
    std::vector<SubMeshData> loaded;
    CHECK(ctx, KMeshTryLoad(path, loaded));
    CHECK_EQ(ctx, loaded.size(), size_t(3));
    if (loaded.size() == 3u)
    {
        CHECK(ctx, loaded[0].meshlets.Empty());
        CHECK(ctx, SameMeshlets(loaded[1].meshlets, subs[1].meshlets));
        CHECK(ctx, loaded[2].meshlets.Empty());
        CHECK(ctx, loaded[2].indices == subs[2].indices);
    }

    // Ohne Meshlets: v2-Header mit Flag 0 und ohne Meshlet-Abschnitt (Größe wie v1).
    std::vector<SubMeshData> plain;
    plain.push_back(MakeGrid(2u, 2u));
    const auto plainPath = TempKMeshPath("plain_v2.kmesh");
    CHECK(ctx, KMeshSave(plainPath, plain));
    KMeshHeader hdr{};
    {
        std::ifstream f(plainPath, std::ios::binary);
        f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    }
    CHECK_EQ(ctx, hdr.version, kKMeshVersion);
    CHECK_EQ(ctx, hdr.flags, 0u);
    CHECK_EQ(ctx, static_cast<size_t>(std::filesystem::file_size(plainPath)),
              FirstMeshletDescOffset(plain[0], 1u));
}

void TestKMeshRejectsTruncatedMeshlets(test::TestContext& ctx)
{
    std::vector<SubMeshData> subs;
    subs.push_back(MakeGrid(40u, 40u));
    CHECK(ctx, EnsureMeshlets(subs[0]));
    std::vector<SubMeshData> loaded;

    // Letzte Bytes der Micro-Indizes fehlen.
    const auto path = TempKMeshPath("truncated.kmesh");
    CHECK(ctx, KMeshSave(path, subs));
    std::filesystem::resize_file(path, std::filesystem::file_size(path) - 5u);
    CHECK(ctx, !KMeshTryLoad(path, loaded));

    // Meshlet-Abschnitt ganz abgeschnitten, Flag noch gesetzt.
    CHECK(ctx, KMeshSave(path, subs));
    std::filesystem::resize_file(path, FirstMeshletDescOffset(subs[0], 1u));
    CHECK(ctx, !KMeshTryLoad(path, loaded));
}

void TestKMeshRejectsTriangleCountBeyondIndexBuffer(test::TestContext& ctx)
{
    // Jedes Meshlet für sich gültig, zusammen aber mehr Dreiecke als der Index-Buffer:
    // das kleinste Meshlet wird mit einer Kopie des größten überschrieben.
    std::vector<SubMeshData> subs;
    subs.push_back(MakeGrid(40u, 40u));
    CHECK(ctx, EnsureMeshlets(subs[0]));
    const auto& meshlets = subs[0].meshlets.meshlets;
    const auto [minIt, maxIt] = std::minmax_element(meshlets.begin(), meshlets.end(),
        [](const Meshlet& a, const Meshlet& b) { return a.triangleCount < b.triangleCount; });
    CHECK(ctx, minIt->triangleCount < maxIt->triangleCount);

    const size_t meshletBase = FirstMeshletDescOffset(subs[0], 1u) + sizeof(KMeshMeshletDesc);
    const size_t target = meshletBase + static_cast<size_t>(minIt - meshlets.begin()) * sizeof(Meshlet);
    const auto path = TempKMeshPath("corrupt_tricount.kmesh");
    CHECK(ctx, KMeshSave(path, subs));
    PatchFile(path, target + offsetof(Meshlet, vertexOffset),   maxIt->vertexOffset);
    PatchFile(path, target + offsetof(Meshlet, triangleOffset), maxIt->triangleOffset);
    PatchFile(path, target + offsetof(Meshlet, vertexCount),    maxIt->vertexCount);
    PatchFile(path, target + offsetof(Meshlet, triangleCount),  maxIt->triangleCount);
    std::vector<SubMeshData> loaded;
    CHECK(ctx, !KMeshTryLoad(path, loaded));
}

void TestAutomaticLods(test::TestContext& ctx)
{
    auto grid = MakeGrid(32u, 32u);
    const auto original = grid.indices;
    CHECK(ctx, EnsureMeshlets(grid));
    CHECK(ctx, grid.indices == original);
    CHECK(ctx, !grid.lods.empty() && grid.lods.size() <= 4u);
    size_t previous = original.size();
    float error = 0.f;
    for (const auto& level : grid.lods)
    {
        CHECK(ctx, level.indices.size() < previous && !level.indices.empty());
        CHECK(ctx, level.error >= error && std::isfinite(level.error));
        CHECK(ctx, !level.meshlets.Empty());
        size_t triangles = 0u;
        for (const auto& m : level.meshlets.meshlets)
            triangles += m.triangleCount;
        CHECK_EQ(ctx, triangles * 3u, level.indices.size());
        CHECK(ctx, std::all_of(level.indices.begin(), level.indices.end(),
            [&](uint32_t i) { return i < grid.positions.size() / 3u; }));
        CHECK(ctx, std::all_of(level.meshlets.meshletVertices.begin(), level.meshlets.meshletVertices.end(),
            [&](uint32_t i) { return i < grid.positions.size() / 3u; }));
        previous = level.indices.size();
        error = level.error;
    }
    const auto count = grid.lods.size();
    CHECK(ctx, EnsureMeshlets(grid));
    CHECK_EQ(ctx, grid.lods.size(), count);
    const auto path = TempKMeshPath("lod_rebuild.kmesh");
    CHECK(ctx, KMeshSave(path, {grid}));
    std::vector<SubMeshData> loaded;
    CHECK(ctx, KMeshTryLoad(path, loaded));
    CHECK_EQ(ctx, EnsureMeshlets(loaded), 1u);
    if (!loaded.empty())
    {
        CHECK_EQ(ctx, loaded[0].lods.size(), count);
        if (!loaded[0].lods.empty() && count)
            CHECK(ctx, loaded[0].lods.back().indices == grid.lods.back().indices);
    }

    auto skinned = MakeGrid(20u, 20u);
    skinned.boneWeights.resize(441u * 4u);
    MeshletBuildOptions opts;
    opts.skipSkinned = false;
    CHECK(ctx, EnsureMeshlets(skinned, opts) && skinned.lods.empty());
    auto small = MakeGrid(3u, 3u);
    CHECK(ctx, !EnsureMeshlets(small) && small.lods.empty());
}

void TestLodProjection(test::TestContext& ctx)
{
    using namespace engine::renderer;
    RenderView view;
    view.projection = engine::math::Mat4::PerspectiveFovRH(1.57079633f, 1.f, .1f, 500.f);
    view.meshLodErrorPixels = 1.f;
    DrawItem draw;
    draw.boundsExtents = {1.f, 1.f, 1.f};
    draw.realBounds = draw.hasBounds = true;
    auto world = engine::math::Mat4::Identity();
    auto tolerance = [&]() { return MeshLodTolerance(view, 1000.f, 1000.f, draw, world.Data()); };
    SubMeshData sub;
    sub.lods.resize(2);
    sub.lods[0].error = .01f;
    sub.lods[1].error = .1f;
    draw.boundsCenter.z = -1.f;
    CHECK_EQ(ctx, tolerance(), 0.f);
    draw.boundsCenter.z = -11.f;
    CHECK(ctx, SelectMeshLod(sub, tolerance()) == 1u);
    draw.boundsCenter.z = -101.f;
    CHECK(ctx, SelectMeshLod(sub, tolerance()) == 2u);
    CHECK(ctx, SelectMeshLod(sub, .1f) == 2u);
    CHECK(ctx, SelectMeshLod(sub, std::numeric_limits<float>::quiet_NaN()) == 0u);
    CHECK(ctx, SelectMeshLod(sub, MeshLodTolerance(view, 3000.f, 3000.f, draw, world.Data())) == 1u);
    world.m[0][0] = -4.f;
    CHECK(ctx, SelectMeshLod(sub, tolerance()) == 1u);
    world.m[1][0] = 4.f;
    CHECK(ctx, tolerance() < 0.05f);
    view.projection = engine::math::Mat4::OrthoRH(-10.f, 10.f, -10.f, 10.f, .1f, 500.f);
    const float ortho = tolerance();
    draw.boundsCenter.z = -5.f;
    CHECK(ctx, ortho > 0.f && ortho == tolerance());
    draw.realBounds = false;
    CHECK_EQ(ctx, tolerance(), 0.f);
    draw.realBounds = true;
    view.meshLodErrorPixels = 0.f;
    CHECK_EQ(ctx, tolerance(), 0.f);
}

} // namespace

int RunMeshletTests()
{
    test::TestSuite suite("Meshlets");
    suite.Add("Static mesh LODs preserve source and rebuild from kmesh", TestAutomaticLods)
        .Add("LOD error, distance, projection and scale", TestLodProjection)
        .Add("Every triangle appears exactly once", TestEveryTriangleExactlyOnce)
        .Add("Empty and malformed input", TestEmptyAndMalformedInput)
        .Add("Degenerate triangles are dropped", TestDegenerateTriangles)
        .Add("Zero-area meshlet keeps conservative bounds", TestZeroAreaMeshletKeepsConservativeBounds)
        .Add("Custom limits are clamped", TestCustomLimitsAreClamped)
        .Add("Fan and triangle soup respect 64/124 limits", TestFanAndSoupRespectLimits)
        .Add("Limits and buffer layout", TestLimitsAndLayout)
        .Add("Bounds contain vertices, cone faces +Z", TestBoundsContainVerticesAndConeFacesPlusZ)
        .Add("Eligibility: small, skinned, broken", TestEligibility)
        .Add("EnsureMeshlets is idempotent", TestEnsureIsIdempotent)
        .Add("KMesh v2 round-trip keeps meshlets", TestKMeshV2RoundTrip)
        .Add("KMesh v1 still loads, newer version rejected", TestKMeshV1StillLoads)
        .Add("KMesh rejects corrupt meshlet data", TestKMeshRejectsCorruptMeshlets)
        .Add("KMesh mixed submeshes and flag-free v2", TestKMeshMixedSubmeshesAndFlagFreeV2)
        .Add("KMesh rejects truncated meshlet data", TestKMeshRejectsTruncatedMeshlets)
        .Add("KMesh rejects triangle count beyond index buffer", TestKMeshRejectsTriangleCountBeyondIndexBuffer);
    return suite.Run();
}
