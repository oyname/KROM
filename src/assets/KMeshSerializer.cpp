// =============================================================================
// KROM Engine — src/assets/KMeshSerializer.cpp
// Binary mesh cache: flat SubMeshData arrays -> interleaved .kmesh file.
// =============================================================================
#include "platform/AssetFile.hpp"
#include "assets/KMeshSerializer.hpp"
#include "core/PathUtf8.hpp"
#include "assets/KMeshFormat.hpp"
#include "renderer/RendererTypes.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <system_error>

namespace engine::assets {

using renderer::Format;
using renderer::VertexSemantic;

namespace {

struct AttrDesc
{
    VertexSemantic semantic;
    Format         format;
    uint32_t       offset;
};

struct MeshLayout
{
    std::vector<AttrDesc> attrs;
    uint32_t stride       = 0;
    uint32_t normalOff    = 0;
    uint32_t tangentOff   = 0;
    uint32_t uvOff        = 0;
    uint32_t colorOff     = 0;
    uint32_t boneWOff     = 0;
    uint32_t boneIOff     = 0;
    bool     hasNormal    = false;
    bool     hasTangent   = false;
    bool     hasUV        = false;
    bool     hasColor     = false;
    bool     hasBone      = false;
};

MeshLayout BuildLayout(const SubMeshData& sm)
{
    MeshLayout L;
    uint32_t off = 0;

    L.attrs.push_back({VertexSemantic::Position, Format::RGB32_FLOAT, off});
    off += 12;

    if (!sm.normals.empty()) {
        L.normalOff = off;
        L.attrs.push_back({VertexSemantic::Normal, Format::RGB32_FLOAT, off});
        off += 12;
        L.hasNormal = true;
    }
    if (!sm.tangents.empty()) {
        L.tangentOff = off;
        L.attrs.push_back({VertexSemantic::Tangent, Format::RGBA32_FLOAT, off});
        off += 16;
        L.hasTangent = true;
    }
    if (!sm.uvs.empty()) {
        L.uvOff = off;
        L.attrs.push_back({VertexSemantic::TexCoord0, Format::RG32_FLOAT, off});
        off += 8;
        L.hasUV = true;
    }
    if (!sm.colors.empty()) {
        L.colorOff = off;
        L.attrs.push_back({VertexSemantic::Color0, Format::RGBA32_FLOAT, off});
        off += 16;
        L.hasColor = true;
    }
    if (!sm.boneWeights.empty()) {
        L.boneWOff = off;
        L.attrs.push_back({VertexSemantic::BoneWeight, Format::RGBA32_FLOAT, off});
        off += 16;
        L.boneIOff = off;
        L.attrs.push_back({VertexSemantic::BoneIndex, Format::RGBA32_UINT, off});
        off += 16;
        L.hasBone = true;
    }

    L.stride = off;
    return L;
}

bool LayoutCompatible(const MeshLayout& L, const SubMeshData& sm)
{
    return (L.hasNormal  == !sm.normals.empty())
        && (L.hasTangent == !sm.tangents.empty())
        && (L.hasUV      == !sm.uvs.empty())
        && (L.hasColor   == !sm.colors.empty())
        && (L.hasBone    == (!sm.boneWeights.empty() || !sm.boneIndices.empty()));
}

bool ValidateSubmeshForLayout(const SubMeshData& sm, const MeshLayout& L)
{
    if (sm.positions.empty() || (sm.positions.size() % 3) != 0)
        return false;

    const size_t vc = sm.positions.size() / 3;
    if (vc > std::numeric_limits<uint32_t>::max())
        return false;

    return (!L.hasNormal  || sm.normals.size()     == vc * 3)
        && (!L.hasTangent || sm.tangents.size()    == vc * 4)
        && (!L.hasUV      || sm.uvs.size()         == vc * 2)
        && (!L.hasColor   || sm.colors.size()      == vc * 4)
        && (!L.hasBone    || (sm.boneWeights.size() == vc * 4
                           && sm.boneIndices.size() == vc * 4))
        && sm.indices.size() <= std::numeric_limits<uint32_t>::max();
}

uint32_t FormatSizeBytes(Format format)
{
    switch (format)
    {
    case Format::RG32_FLOAT:    return 8u;
    case Format::RGB32_FLOAT:   return 12u;
    case Format::RGBA32_FLOAT:  return 16u;
    case Format::RGBA32_UINT:   return 16u;
    default:                    return 0u;
    }
}

bool AddAttributeBounds(uint32_t offset, uint32_t size, uint32_t stride)
{
    return size != 0u && offset <= stride && size <= stride - offset;
}

template<typename T>
void WriteVector(std::ofstream& f, const std::vector<T>& v)
{
    if (!v.empty())
        f.write(reinterpret_cast<const char*>(v.data()),
                static_cast<std::streamsize>(v.size() * sizeof(T)));
}

template<typename T>
bool ReadVector(std::istream& f, std::vector<T>& v, size_t count)
{
    v.resize(count);
    if (count == 0u) return true;
    f.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(count * sizeof(T)));
    return static_cast<bool>(f);
}

void WriteMeshletSection(std::ofstream& f, const SubMeshMeshlets& m)
{
    KMeshMeshletDesc desc{};
    desc.meshletCount      = static_cast<uint32_t>(m.meshlets.size());
    desc.vertexRefCount    = static_cast<uint32_t>(m.meshletVertices.size());
    desc.triangleByteCount = static_cast<uint32_t>(m.meshletTriangles.size());
    f.write(reinterpret_cast<const char*>(&desc), sizeof(desc));
    WriteVector(f, m.meshlets);
    WriteVector(f, m.bounds);
    WriteVector(f, m.meshletVertices);
    WriteVector(f, m.meshletTriangles);
}

// Strukturprüfung: Offsets/Counts innerhalb der Arrays, Referenzen innerhalb des Submesh.
bool ValidateMeshlets(const SubMeshMeshlets& m, uint32_t vertexCount, uint32_t indexCount)
{
    if (m.bounds.size() != m.meshlets.size())
        return false;
    // Meshlets decken höchstens die Dreiecke des Index-Buffers ab (degenerierte fehlen).
    uint64_t triangleTotal = 0u;
    for (const Meshlet& ml : m.meshlets)
        triangleTotal += ml.triangleCount;
    if (triangleTotal > indexCount / 3u)
        return false;
    for (uint32_t v : m.meshletVertices)
        if (v >= vertexCount) return false;

    for (const Meshlet& ml : m.meshlets)
    {
        if (ml.vertexCount == 0u || ml.triangleCount == 0u
            || ml.vertexCount > 256u || ml.triangleCount > 512u
            || (ml.triangleOffset & 3u) != 0u)
            return false;
        if (static_cast<uint64_t>(ml.vertexOffset) + ml.vertexCount > m.meshletVertices.size())
            return false;
        const uint64_t triBytes = static_cast<uint64_t>(ml.triangleCount) * 3u;
        if (static_cast<uint64_t>(ml.triangleOffset) + triBytes > m.meshletTriangles.size())
            return false;
        for (uint64_t i = 0; i < triBytes; ++i)
            if (m.meshletTriangles[ml.triangleOffset + i] >= ml.vertexCount)
                return false;
    }
    return true;
}

bool ReadMeshletSection(std::istream& f, std::uintmax_t fileSize, SubMeshMeshlets& out,
                        uint32_t vertexCount, uint32_t indexCount)
{
    out.Clear();
    KMeshMeshletDesc desc{};
    f.read(reinterpret_cast<char*>(&desc), sizeof(desc));
    if (!f) return false;

    // Plausibilitätsgrenzen gegen Riesenallokationen aus kaputten Dateien.
    const uint64_t triangles = indexCount / 3u;
    if (desc.meshletCount > triangles
        || desc.vertexRefCount > indexCount
        || desc.triangleByteCount > static_cast<uint64_t>(indexCount) + 4ull * desc.meshletCount)
        return false;

    // Und nie mehr anfordern, als die Datei noch liefern kann.
    const std::streamoff pos = f.tellg();
    if (pos < 0 || static_cast<std::uintmax_t>(pos) > fileSize)
        return false;
    const std::uintmax_t needed =
          static_cast<std::uintmax_t>(desc.meshletCount) * (sizeof(Meshlet) + sizeof(MeshletBounds))
        + static_cast<std::uintmax_t>(desc.vertexRefCount) * sizeof(uint32_t)
        + desc.triangleByteCount;
    if (needed > fileSize - static_cast<std::uintmax_t>(pos))
        return false;

    return ReadVector(f, out.meshlets,         desc.meshletCount)
        && ReadVector(f, out.bounds,           desc.meshletCount)
        && ReadVector(f, out.meshletVertices,  desc.vertexRefCount)
        && ReadVector(f, out.meshletTriangles, desc.triangleByteCount)
        && ValidateMeshlets(out, vertexCount, indexCount);
}

} // anonymous namespace

// ---------------------------------------------------------------------------

std::filesystem::path KMeshCachePath(const std::filesystem::path& sourcePath)
{
    std::filesystem::path cacheName = sourcePath.stem();
    cacheName += L".kmesh";
    return sourcePath.parent_path() / cacheName;
}

bool KMeshSave(const std::filesystem::path& cachePath, const std::vector<SubMeshData>& submeshes)
{
    if (platform::IsPackedPath(cachePath)) return false;
    if (submeshes.empty()) return false;

    const MeshLayout L = BuildLayout(submeshes[0]);

    for (size_t i = 0; i < submeshes.size(); ++i)
    {
        if (!LayoutCompatible(L, submeshes[i]))
        {
            Debug::LogWarning("KMeshSave: submesh %zu layout mismatch, skipping cache for '%s'",
                i, PathToUtf8(cachePath).c_str());
            return false;
        }
        if (!ValidateSubmeshForLayout(submeshes[i], L))
        {
            Debug::LogWarning("KMeshSave: submesh %zu has invalid channel lengths, skipping cache for '%s'",
                i, PathToUtf8(cachePath).c_str());
            return false;
        }
    }

    std::ofstream f(cachePath, std::ios::binary | std::ios::trunc);
    if (!f)
    {
        Debug::LogWarning("KMeshSave: cannot write '%s'", PathToUtf8(cachePath).c_str());
        return false;
    }

    const bool writeMeshlets = std::any_of(submeshes.begin(), submeshes.end(),
        [](const SubMeshData& sm) { return !sm.meshlets.Empty(); });

    // Header
    KMeshHeader hdr{};
    hdr.magic          = kKMeshMagic;
    hdr.version        = kKMeshVersion;
    hdr.submeshCount   = static_cast<uint32_t>(submeshes.size());
    hdr.attributeCount = static_cast<uint32_t>(L.attrs.size());
    hdr.vertexStride   = L.stride;
    hdr.flags          = writeMeshlets ? kKMeshFlagHasMeshlets : 0u;
    f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));

    // Attribute table
    for (const auto& a : L.attrs)
    {
        KMeshAttribute ka{};
        ka.semantic = static_cast<uint8_t>(a.semantic);
        ka.format   = static_cast<uint32_t>(a.format);
        ka.offset   = a.offset;
        f.write(reinterpret_cast<const char*>(&ka), sizeof(ka));
    }

    // Submesh descriptors
    for (const auto& sm : submeshes)
    {
        const uint32_t vc = static_cast<uint32_t>(sm.positions.size() / 3);

        float aabbMin[3] = { 1e30f,  1e30f,  1e30f };
        float aabbMax[3] = {-1e30f, -1e30f, -1e30f };
        for (uint32_t vi = 0; vi < vc; ++vi)
            for (int c = 0; c < 3; ++c)
            {
                aabbMin[c] = std::min(aabbMin[c], sm.positions[vi * 3 + c]);
                aabbMax[c] = std::max(aabbMax[c], sm.positions[vi * 3 + c]);
            }

        KMeshSubmeshDesc desc{};
        desc.vertexCount   = vc;
        desc.indexCount    = static_cast<uint32_t>(sm.indices.size());
        desc.materialIndex = sm.materialIndex;
        std::memcpy(desc.aabbMin, aabbMin, 12);
        std::memcpy(desc.aabbMax, aabbMax, 12);
        f.write(reinterpret_cast<const char*>(&desc), sizeof(desc));
    }

    // Interleaved vertex data + indices per submesh
    for (const auto& sm : submeshes)
    {
        const uint32_t vc = static_cast<uint32_t>(sm.positions.size() / 3);

        for (uint32_t vi = 0; vi < vc; ++vi)
        {
            f.write(reinterpret_cast<const char*>(&sm.positions[vi * 3]), 12);

            if (L.hasNormal)
                f.write(reinterpret_cast<const char*>(&sm.normals[vi * 3]), 12);

            if (L.hasTangent)
                f.write(reinterpret_cast<const char*>(&sm.tangents[vi * 4]), 16);

            if (L.hasUV)
                f.write(reinterpret_cast<const char*>(&sm.uvs[vi * 2]), 8);

            if (L.hasColor)
                f.write(reinterpret_cast<const char*>(&sm.colors[vi * 4]), 16);

            if (L.hasBone)
            {
                f.write(reinterpret_cast<const char*>(&sm.boneWeights[vi * 4]), 16);
                f.write(reinterpret_cast<const char*>(&sm.boneIndices[vi * 4]), 16);
            }
        }

        f.write(reinterpret_cast<const char*>(sm.indices.data()),
                static_cast<std::streamsize>(sm.indices.size() * sizeof(uint32_t)));

        if (writeMeshlets)
            WriteMeshletSection(f, sm.meshlets);
    }

    if (!f.good())
    {
        Debug::LogWarning("KMeshSave: write error for '%s'", PathToUtf8(cachePath).c_str());
        f.close();
        std::filesystem::remove(cachePath);
        return false;
    }

    Debug::LogVerbose("KMeshSave: cached '%s' (%zu submeshes, stride=%u)",
        PathToUtf8(cachePath).c_str(), submeshes.size(), L.stride);
    return true;
}

bool KMeshTryLoad(const std::filesystem::path& cachePath, std::vector<SubMeshData>& outSubmeshes,
                  uint32_t* outVersion)
{
    engine::platform::AssetInput f(cachePath, std::ios::binary);
    if (!f) return false;

    KMeshHeader hdr{};
    f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!f
        || hdr.magic   != kKMeshMagic
        || hdr.version < kKMeshMinReadVersion
        || hdr.version > kKMeshVersion
        || hdr.submeshCount   == 0
        || hdr.attributeCount == 0
        || hdr.vertexStride   == 0)
    {
        Debug::LogWarning("KMeshTryLoad: bad header in '%s'", PathToUtf8(cachePath).c_str());
        return false;
    }

    // Attribute table
    uint32_t posOff = 0, normalOff = 0, tangentOff = 0, uvOff = 0;
    uint32_t colorOff  = 0, boneWOff   = 0, boneIOff = 0;
    bool hasPosition = false, hasNormal = false, hasTangent = false, hasUV = false;
    bool hasColor    = false, hasBoneWeight = false, hasBoneIndex = false;

    for (uint32_t i = 0; i < hdr.attributeCount; ++i)
    {
        KMeshAttribute ka{};
        f.read(reinterpret_cast<char*>(&ka), sizeof(ka));
        if (!f) return false;

        const auto sem = static_cast<VertexSemantic>(ka.semantic);
        const auto fmt = static_cast<Format>(ka.format);
        const uint32_t size = FormatSizeBytes(fmt);
        if (!AddAttributeBounds(ka.offset, size, hdr.vertexStride))
        {
            Debug::LogWarning("KMeshTryLoad: invalid attribute bounds in '%s'",
                PathToUtf8(cachePath).c_str());
            return false;
        }

        switch (sem)
        {
        case VertexSemantic::Position:
            if (fmt != Format::RGB32_FLOAT) return false;
            posOff = ka.offset; hasPosition = true; break;
        case VertexSemantic::Normal:
            if (fmt != Format::RGB32_FLOAT) return false;
            normalOff  = ka.offset; hasNormal  = true; break;
        case VertexSemantic::Tangent:
            if (fmt != Format::RGBA32_FLOAT) return false;
            tangentOff = ka.offset; hasTangent = true; break;
        case VertexSemantic::TexCoord0:
            if (fmt != Format::RG32_FLOAT) return false;
            uvOff      = ka.offset; hasUV      = true; break;
        case VertexSemantic::Color0:
            if (fmt != Format::RGBA32_FLOAT) return false;
            colorOff   = ka.offset; hasColor   = true; break;
        case VertexSemantic::BoneWeight:
            if (fmt != Format::RGBA32_FLOAT) return false;
            boneWOff   = ka.offset; hasBoneWeight = true; break;
        case VertexSemantic::BoneIndex:
            if (fmt != Format::RGBA32_UINT) return false;
            boneIOff   = ka.offset; hasBoneIndex = true; break;
        default: break;
        }
    }
    if (!hasPosition || hasBoneWeight != hasBoneIndex)
    {
        Debug::LogWarning("KMeshTryLoad: missing required attributes in '%s'",
            PathToUtf8(cachePath).c_str());
        return false;
    }
    const bool hasBone = hasBoneWeight && hasBoneIndex;
    // v1 hatte an der Stelle von flags ein reserviertes Feld; nur v2+ wertet es aus.
    const bool hasMeshlets = hdr.version >= 2u && (hdr.flags & kKMeshFlagHasMeshlets) != 0u;

    // Dateigröße begrenzt alle folgenden Allokationen: kein Zähler aus der
    // Datei darf mehr Speicher anfordern, als die Datei Bytes liefern kann.
    std::error_code sizeEc;
    const std::uintmax_t fileSize = engine::platform::AssetSize(cachePath, sizeEc);
    const std::streamoff pos = f.tellg();
    if (sizeEc || pos < 0 || static_cast<std::uintmax_t>(pos) > fileSize)
        return false;
    std::uintmax_t remaining = fileSize - static_cast<std::uintmax_t>(pos);

    if (hdr.submeshCount > remaining / sizeof(KMeshSubmeshDesc))
    {
        Debug::LogWarning("KMeshTryLoad: submesh count exceeds file size in '%s'",
            PathToUtf8(cachePath).c_str());
        return false;
    }
    remaining -= static_cast<std::uintmax_t>(hdr.submeshCount) * sizeof(KMeshSubmeshDesc);

    // Submesh descriptors
    std::vector<KMeshSubmeshDesc> descs(hdr.submeshCount);
    for (uint32_t i = 0; i < hdr.submeshCount; ++i)
    {
        f.read(reinterpret_cast<char*>(&descs[i]), sizeof(KMeshSubmeshDesc));
        if (!f) return false;
    }

    const uint32_t stride = hdr.vertexStride;

    // Payload aller Submeshes gegen die Restgröße prüfen, bevor alloziert wird
    for (const auto& desc : descs)
    {
        const std::uintmax_t vtxBytes = static_cast<std::uintmax_t>(desc.vertexCount) * stride;
        const std::uintmax_t idxBytes = static_cast<std::uintmax_t>(desc.indexCount) * sizeof(uint32_t);
        if (vtxBytes > remaining || idxBytes > remaining - vtxBytes)
        {
            Debug::LogWarning("KMeshTryLoad: submesh data exceeds file size in '%s'",
                PathToUtf8(cachePath).c_str());
            return false;
        }
        remaining -= vtxBytes + idxBytes;
    }

    outSubmeshes.clear();
    outSubmeshes.reserve(hdr.submeshCount);

    for (uint32_t si = 0; si < hdr.submeshCount; ++si)
    {
        const auto& desc = descs[si];
        SubMeshData sm;
        sm.materialIndex = desc.materialIndex;

        const size_t vc = desc.vertexCount;
        sm.positions.resize(vc * 3u);
        if (hasNormal)  sm.normals.resize(vc * 3u);
        if (hasTangent) sm.tangents.resize(vc * 4u);
        if (hasUV)      sm.uvs.resize(vc * 2u);
        if (hasColor)   sm.colors.resize(vc * 4u);
        if (hasBone)    { sm.boneWeights.resize(vc * 4u);
                          sm.boneIndices.resize(vc * 4u); }
        sm.indices.resize(desc.indexCount);

        // Block-read all vertex data at once — preserves interleaved bytes for GPU fast path.
        const size_t vtxBytes = vc * stride;
        sm.rawInterleavedBytes.resize(vtxBytes);
        f.read(reinterpret_cast<char*>(sm.rawInterleavedBytes.data()),
               static_cast<std::streamsize>(vtxBytes));
        if (!f) return false;
        sm.rawVertexStride = stride;

        for (size_t vi = 0; vi < vc; ++vi)
        {
            const uint8_t* row = sm.rawInterleavedBytes.data() + vi * stride;

            std::memcpy(&sm.positions[vi * 3], row + posOff, 12);

            if (hasNormal)  std::memcpy(&sm.normals[vi * 3],     row + normalOff,  12);
            if (hasTangent) std::memcpy(&sm.tangents[vi * 4],    row + tangentOff, 16);
            if (hasUV)      std::memcpy(&sm.uvs[vi * 2],         row + uvOff,       8);
            if (hasColor)   std::memcpy(&sm.colors[vi * 4],      row + colorOff,   16);
            if (hasBone)  { std::memcpy(&sm.boneWeights[vi * 4], row + boneWOff,   16);
                            std::memcpy(&sm.boneIndices[vi * 4], row + boneIOff,    16); }
        }

        f.read(reinterpret_cast<char*>(sm.indices.data()),
               static_cast<std::streamsize>(static_cast<size_t>(desc.indexCount) * sizeof(uint32_t)));
        if (!f) return false;

        if (hasMeshlets
            && !ReadMeshletSection(f, fileSize, sm.meshlets, desc.vertexCount, desc.indexCount))
        {
            Debug::LogWarning("KMeshTryLoad: invalid meshlet data in '%s' (submesh %u)",
                PathToUtf8(cachePath).c_str(), si);
            return false;
        }

        outSubmeshes.push_back(std::move(sm));
    }

    if (outVersion) *outVersion = hdr.version;
    Debug::LogVerbose("KMeshTryLoad: loaded '%s' (v%u, %u submeshes%s)",
        PathToUtf8(cachePath).c_str(), hdr.version, hdr.submeshCount,
        hasMeshlets ? ", meshlets" : "");
    return true;
}

} // namespace engine::assets
