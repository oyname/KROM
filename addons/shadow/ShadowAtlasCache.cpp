#include "addons/shadow/ShadowAtlasCache.hpp"

#include "core/Debug.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace engine::addons::shadow {
namespace {

// Fullscreen triangle at depth 1 (far). Drawn with the viewport and scissor of
// one tile or strip, it clears only that part; the render pass loads the rest.
constexpr const char* kClearTileVsHlsl = R"(
float4 main(uint id : SV_VertexID) : SV_POSITION
{
    if (id == 0u) return float4(-1.0f,  1.0f, 1.0f, 1.0f);
    if (id == 1u) return float4(-1.0f, -3.0f, 1.0f, 1.0f);
    return float4(3.0f, 1.0f, 1.0f, 1.0f);
}
)";

// Copies the static tile (wrap-around addressed, own depth range) into the
// main tile, in the cascade's current depth range. Far (1) stays far.
constexpr const char* kCopyStaticPsHlsl = R"(
cbuffer ShadowCopy : register(b2)
{
    float4 gTile;    // x, y = tile origin, z = tile size
    float4 gWrap;    // x, y = wrap offset
    float4 gDepth;   // x = scale, y = bias
};
Texture2D<float> gStaticDepth : register(t8);

float main(float4 pos : SV_POSITION) : SV_DEPTH
{
    const int n = int(gTile.z);
    const int2 origin = int2(gTile.xy);
    const int2 local = int2(pos.xy) - origin;
    const int2 src = (local + int2(gWrap.xy)) % n;
    const float ds = gStaticDepth.Load(int3(origin + src, 0));
    if (ds >= 1.0f)
        return 1.0f;
    return saturate(ds * gDepth.x + gDepth.y);
}
)";

constexpr uint64_t kFnvOffset = 14695981039346656037ull;

class SignatureHasher
{
public:
    explicit SignatureHasher(uint64_t seed = kFnvOffset) noexcept : m_hash(seed) {}

    void Add(uint64_t v) noexcept
    {
        // FNV-1a over the 8 bytes.
        for (int i = 0; i < 8; ++i)
        {
            m_hash ^= (v >> (i * 8)) & 0xFFull;
            m_hash *= 1099511628211ull;
        }
    }

    void AddFloats(const float* values, size_t count) noexcept
    {
        for (size_t i = 0; i < count; ++i)
        {
            uint32_t bits = 0u;
            std::memcpy(&bits, &values[i], sizeof(bits));
            Add(bits);
        }
    }

    [[nodiscard]] uint64_t Value() const noexcept { return m_hash; }

private:
    uint64_t m_hash = kFnvOffset;
};

[[nodiscard]] bool ReadCacheEnabledFromEnvironment() noexcept
{
#if defined(_MSC_VER)
    char* value = nullptr;
    size_t length = 0u;
    if (_dupenv_s(&value, &length, "KROM_SHADOW_CACHE") != 0 || !value)
        return true;
    const bool enabled = !(value[0] == '0' && value[1] == '\0');
    std::free(value);
    return enabled;
#else
    const char* value = std::getenv("KROM_SHADOW_CACHE");
    return !(value && value[0] == '0' && value[1] == '\0');
#endif
}

[[nodiscard]] bool RectsOverlap(uint32_t ax, uint32_t ay, uint32_t as,
                                uint32_t bx, uint32_t by, uint32_t bs) noexcept
{
    return ax < bx + bs && bx < ax + as && ay < by + bs && by < ay + as;
}

[[nodiscard]] math::Vec4 Row(const math::Mat4& m, int r) noexcept
{
    return { m.m[0][r], m.m[1][r], m.m[2][r], m.m[3][r] };
}

[[nodiscard]] bool NearlyEqual(float a, float b, float relative) noexcept
{
    return std::fabs(a - b) <= relative * std::max(1.0f, std::max(std::fabs(a), std::fabs(b)));
}

[[nodiscard]] bool IsOrthographic(const math::Mat4& m) noexcept
{
    const math::Vec4 r3 = Row(m, 3);
    return std::fabs(r3.x) < 1e-7f && std::fabs(r3.y) < 1e-7f && std::fabs(r3.z) < 1e-7f &&
           std::fabs(r3.w - 1.0f) < 1e-6f;
}

[[nodiscard]] float Length3(const math::Vec4& v) noexcept
{
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

// World matrix of the item and of every instance of a merged draw.
[[nodiscard]] bool HashItemMatrices(const renderer::DrawItem& item,
                                    const renderer::RenderQueue& queue,
                                    SignatureHasher& hasher) noexcept
{
    bool complete = true;
    hasher.Add(item.instanceCount);
    if (item.cbOffset < queue.objectConstants.size())
        hasher.AddFloats(queue.objectConstants[item.cbOffset].worldMatrix, 16u);
    else
        complete = false;

    if (item.instanceCount > 1u)
    {
        const size_t first = item.firstInstance;
        const size_t end = first + item.instanceCount;
        if (end <= queue.instanceObjectConstants.size())
        {
            for (size_t i = first; i < end; ++i)
                hasher.AddFloats(queue.instanceObjectConstants[i].worldMatrix, 16u);
        }
        else
        {
            complete = false;
        }
    }
    return complete;
}

void HashItemContent(const renderer::DrawItem& item,
                     const renderer::MaterialSystem* materials,
                     SignatureHasher& hasher) noexcept
{
    hasher.Add(item.entity.value);
    hasher.Add(item.mesh.value);
    hasher.Add(item.material.value);
    hasher.Add(materials ? materials->GetRevision(item.material) : 0ull);
    hasher.Add(item.submeshIndex);
    hasher.Add(item.gpuVertexBuffer.value);
    hasher.Add(item.gpuIndexBuffer.value);
    hasher.Add(item.gpuIndexCount);
}

// The caster looks different every frame although nothing about the draw
// changes: a skinned pose, or a material graph that moves the cutout over time.
[[nodiscard]] bool ChangesEveryFrame(const renderer::DrawItem& item, const renderer::MaterialSystem* materials) noexcept
{
    return item.boneBuffer.IsValid() ||
           (materials && renderer::GetMaterialGraphCutout(*materials, item.material).animated);
}

[[nodiscard]] ShaderHandle CompileHlsl(renderer::IDevice& device, assets::ShaderStage stage,
                                       const char* source, const char* debugName)
{
    assets::ShaderAsset asset{};
    asset.debugName = debugName;
    asset.stage = stage;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint = "main";
    asset.sourceCode = source;

    const renderer::ShaderStageMask stageMask = stage == assets::ShaderStage::Vertex
        ? renderer::ShaderStageMask::Vertex
        : renderer::ShaderStageMask::Fragment;

    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!renderer::ShaderCompiler::CompileForTarget(asset, renderer::ShaderCompiler::ResolveTargetProfile(device),
                                                    compiled, &error))
    {
        Debug::LogError("ShadowAtlasCache: shader '%s' failed: %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(),
                                               stageMask, debugName);
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? asset.sourceCode : compiled.sourceText,
                                         stageMask,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(),
                                         debugName);
}

[[nodiscard]] PipelineHandle CreateDepthPipeline(renderer::IDevice& device, ShaderHandle vs, ShaderHandle ps,
                                                 const char* debugName)
{
    renderer::PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, renderer::ShaderStageMask::Vertex });
    if (ps.IsValid())
        desc.shaderStages.push_back({ ps, renderer::ShaderStageMask::Fragment });
    desc.topology = renderer::PrimitiveTopology::TriangleList;
    desc.colorFormat = renderer::Format::Unknown;
    desc.depthFormat = renderer::Format::D32_FLOAT;
    desc.sampleCount = 1u;
    desc.rasterizer.cullMode = renderer::CullMode::None;
    desc.depthStencil.depthEnable = true;
    desc.depthStencil.depthWrite = true;
    desc.depthStencil.depthFunc = renderer::DepthFunc::Always;
    desc.blendStates[0].writeMask = 0u;
    desc.debugName = debugName;
    return device.CreatePipeline(desc);
}

[[nodiscard]] RenderTargetHandle CreateDepthAtlas(renderer::IDevice& device, uint32_t size, const char* name)
{
    renderer::RenderTargetDesc desc{};
    desc.width = size;
    desc.height = size;
    desc.hasColor = false;
    desc.colorFormat = renderer::Format::Unknown;
    desc.hasDepth = true;
    desc.depthFormat = renderer::Format::D32_FLOAT;
    desc.sampleCount = 1u;
    desc.debugName = name;
    return device.CreateRenderTarget(desc);
}

[[nodiscard]] bool SameOwner(const std::weak_ptr<const void>& a, const std::shared_ptr<const void>& b) noexcept
{
    return !a.owner_before(b) && !b.owner_before(a);
}

} // namespace

// ---- Signatures -------------------------------------------------------------

ShadowTileSignature ComputeShadowTileSignature(const math::Mat4& adjustedViewProj,
                                               uint32_t atlasX, uint32_t atlasY, uint32_t tileSize,
                                               const renderer::DrawList& casters,
                                               const renderer::RenderQueue& queue,
                                               const renderer::MaterialSystem* materials,
                                               bool shadersCompiling,
                                               uint64_t salt) noexcept
{
    ShadowTileSignature signature{};
    signature.cacheable = !shadersCompiling;

    SignatureHasher hasher;
    hasher.AddFloats(adjustedViewProj.Data(), 16u);
    hasher.Add(atlasX);
    hasher.Add(atlasY);
    hasher.Add(tileSize);
    hasher.Add(salt);
    hasher.Add(casters.items.size());

    for (const renderer::DrawItem& item : casters.items)
    {
        if (ChangesEveryFrame(item, materials))
            signature.cacheable = false;
        HashItemContent(item, materials, hasher);
        if (!HashItemMatrices(item, queue, hasher))
            signature.cacheable = false;
    }

    signature.value = hasher.Value();
    return signature;
}

// ---- Static / dynamic casters -------------------------------------------------

uint64_t ShadowCasterMotionTracker::Classify(const renderer::DrawList& list,
                                             const renderer::RenderQueue& queue,
                                             const renderer::MaterialSystem* materials,
                                             uint64_t frame,
                                             renderer::DrawList& outStatic,
                                             renderer::DrawList& outDynamic)
{
    outStatic.items.clear();
    outDynamic.items.clear();
    outStatic.passId = list.passId;
    outDynamic.passId = list.passId;
    outStatic.sorted = list.sorted;
    outDynamic.sorted = list.sorted;

    // Per instance, independent of how draws are grouped or ordered: the
    // shadow list is sorted by camera distance, so merged instanced draws
    // regroup while the camera moves. The static set signature is an
    // order-independent sum over the static instances.
    uint64_t staticSum = 0u;
    uint64_t staticXor = 0u;
    uint64_t staticCount = 0u;
    std::vector<uint64_t> instanceHashes;
    for (const renderer::DrawItem& item : list.items)
    {
        const uint32_t count = std::max(1u, item.instanceCount);
        bool dynamic = ChangesEveryFrame(item, materials);
        instanceHashes.clear();
        for (uint32_t i = 0u; i < count; ++i)
        {
            EntityID entity = item.entity;
            const float* world = nullptr;
            if (count > 1u)
            {
                const size_t index = static_cast<size_t>(item.firstInstance) + i;
                if (index < queue.instanceObjectConstants.size())
                    world = queue.instanceObjectConstants[index].worldMatrix;
                if (index < queue.instanceEntities.size())
                    entity = queue.instanceEntities[index];
            }
            else if (item.cbOffset < queue.objectConstants.size())
            {
                world = queue.objectConstants[item.cbOffset].worldMatrix;
            }
            if (!world)
            {
                dynamic = true;
                break;
            }

            SignatureHasher keyHasher;
            keyHasher.Add(entity.value);
            keyHasher.Add(item.mesh.value);
            keyHasher.Add(item.submeshIndex);
            const uint64_t key = keyHasher.Value();

            SignatureHasher matrixHasher;
            matrixHasher.AddFloats(world, 16u);
            const uint64_t matrixHash = matrixHasher.Value();

            auto [it, inserted] = m_motion.try_emplace(key);
            Motion& motion = it->second;
            if (inserted || motion.matrixHash != matrixHash)
            {
                motion.matrixHash = matrixHash;
                motion.lastChange = frame;
            }
            motion.lastSeen = frame;
            if (frame - motion.lastChange < kStillFrames)
                dynamic = true;

            // What is drawn, without the draw's grouping (item.entity is
            // only its first instance).
            SignatureHasher content;
            content.Add(item.material.value);
            content.Add(materials ? materials->GetRevision(item.material) : 0ull);
            content.Add(item.gpuVertexBuffer.value);
            content.Add(item.gpuIndexBuffer.value);
            content.Add(item.gpuIndexCount);
            content.Add(key);
            content.Add(matrixHash);
            instanceHashes.push_back(content.Value());
        }

        if (dynamic)
        {
            outDynamic.items.push_back(item);
            continue;
        }
        outStatic.items.push_back(item);
        for (const uint64_t hash : instanceHashes)
        {
            staticSum += hash;
            staticXor ^= hash * 0x9E3779B97F4A7C15ull;
            ++staticCount;
        }
    }
    SignatureHasher staticSet;
    staticSet.Add(staticSum);
    staticSet.Add(staticXor);
    staticSet.Add(staticCount);

    // Forget casters that are gone.
    if ((frame & 63u) == 0u)
    {
        for (auto it = m_motion.begin(); it != m_motion.end();)
        {
            if (it->second.lastSeen + 2u * kStillFrames < frame)
                it = m_motion.erase(it);
            else
                ++it;
        }
    }
    return staticSet.Value();
}

// ---- Scrolling ------------------------------------------------------------------

ShadowScroll ComputeShadowScroll(const math::Mat4& referenceViewProj,
                                 const math::Mat4& currentViewProj,
                                 uint32_t tileSize) noexcept
{
    ShadowScroll scroll{};
    if (tileSize == 0u)
        return scroll;

    if (!IsOrthographic(referenceViewProj) || !IsOrthographic(currentViewProj))
    {
        scroll.compatible = std::memcmp(referenceViewProj.Data(), currentViewProj.Data(), sizeof(float) * 16u) == 0;
        return scroll;
    }

    // Same orientation and size of the window.
    for (int r = 0; r < 2; ++r)
    {
        const math::Vec4 a = Row(referenceViewProj, r);
        const math::Vec4 b = Row(currentViewProj, r);
        if (!NearlyEqual(a.x, b.x, 1e-5f) || !NearlyEqual(a.y, b.y, 1e-5f) || !NearlyEqual(a.z, b.z, 1e-5f))
            return scroll;
    }
    // Same light direction (the depth range may differ: it is remapped).
    const math::Vec4 za = Row(referenceViewProj, 2);
    const math::Vec4 zb = Row(currentViewProj, 2);
    const float la = Length3(za);
    const float lb = Length3(zb);
    if (la <= 0.0f || lb <= 0.0f)
        return scroll;
    const float cosAngle = (za.x * zb.x + za.y * zb.y + za.z * zb.z) / (la * lb);
    if (cosAngle < 1.0f - 1e-6f)
        return scroll;

    // Window moved in whole texels (the cascades snap to the texel grid).
    const float half = 0.5f * static_cast<float>(tileSize);
    const float fx = (Row(referenceViewProj, 0).w - Row(currentViewProj, 0).w) * half;
    const float fy = (Row(currentViewProj, 1).w - Row(referenceViewProj, 1).w) * half;
    const float rx = std::round(fx);
    const float ry = std::round(fy);
    if (std::fabs(fx - rx) > 0.15f || std::fabs(fy - ry) > 0.15f)
        return scroll;
    if (std::fabs(rx) >= static_cast<float>(tileSize) || std::fabs(ry) >= static_cast<float>(tileSize))
        return scroll;

    scroll.compatible = true;
    scroll.dx = static_cast<int32_t>(rx);
    scroll.dy = static_cast<int32_t>(ry);
    return scroll;
}

math::Mat4 ScrollShadowReference(const math::Mat4& referenceViewProj, const ShadowScroll& scroll,
                                 uint32_t tileSize) noexcept
{
    const float ndcPerTexel = 2.0f / static_cast<float>(std::max(1u, tileSize));
    math::Mat4 result = referenceViewProj;
    result.m[3][0] -= static_cast<float>(scroll.dx) * ndcPerTexel;
    result.m[3][1] += static_cast<float>(scroll.dy) * ndcPerTexel;
    return result;
}

void ComputeExposedShadowStrips(int32_t dx, int32_t dy, uint32_t tileSize,
                                std::vector<ShadowTileRect>& out)
{
    out.clear();
    const int32_t n = static_cast<int32_t>(tileSize);
    if (n <= 0)
        return;
    dx = std::clamp(dx, -n, n);
    dy = std::clamp(dy, -n, n);

    // New pixel p shows old pixel p + d; it is new where p + d leaves the window.
    uint32_t keptX0 = 0u;
    uint32_t keptX1 = tileSize;
    if (dx > 0)
    {
        out.push_back({ static_cast<uint32_t>(n - dx), 0u, tileSize, tileSize });
        keptX1 = static_cast<uint32_t>(n - dx);
    }
    else if (dx < 0)
    {
        out.push_back({ 0u, 0u, static_cast<uint32_t>(-dx), tileSize });
        keptX0 = static_cast<uint32_t>(-dx);
    }

    ShadowTileRect band{};
    if (dy > 0)
        band = { keptX0, static_cast<uint32_t>(n - dy), keptX1, tileSize };
    else if (dy < 0)
        band = { keptX0, 0u, keptX1, static_cast<uint32_t>(-dy) };
    if (!band.Empty())
        out.push_back(band);
}

void SplitShadowRectAtWrap(const ShadowTileRect& rect, uint32_t wrapX, uint32_t wrapY,
                           uint32_t tileSize, std::vector<ShadowWrappedPiece>& out)
{
    out.clear();
    if (rect.Empty() || tileSize == 0u)
        return;
    wrapX %= tileSize;
    wrapY %= tileSize;

    // Window pixel p lands at (p + wrap) mod N; split where that passes N.
    const uint32_t splitX = tileSize - wrapX;
    const uint32_t splitY = tileSize - wrapY;
    const uint32_t xs[3] = { rect.x0, std::clamp(splitX, rect.x0, rect.x1), rect.x1 };
    const uint32_t ys[3] = { rect.y0, std::clamp(splitY, rect.y0, rect.y1), rect.y1 };
    for (int iy = 0; iy < 2; ++iy)
    {
        for (int ix = 0; ix < 2; ++ix)
        {
            const ShadowTileRect piece{ xs[ix], ys[iy], xs[ix + 1], ys[iy + 1] };
            if (piece.Empty())
                continue;
            out.push_back({ piece, (piece.x0 + wrapX) % tileSize, (piece.y0 + wrapY) % tileSize });
        }
    }
}

math::Mat4 MakeShadowCropMatrix(const ShadowTileRect& rect, uint32_t tileSize) noexcept
{
    const float n = static_cast<float>(std::max(1u, tileSize));
    const float left   = 2.0f * static_cast<float>(rect.x0) / n - 1.0f;
    const float right  = 2.0f * static_cast<float>(rect.x1) / n - 1.0f;
    const float top    = 1.0f - 2.0f * static_cast<float>(rect.y0) / n;
    const float bottom = 1.0f - 2.0f * static_cast<float>(rect.y1) / n;

    math::Mat4 crop = math::Mat4::Identity();
    crop.m[0][0] = 2.0f / (right - left);
    crop.m[3][0] = -(right + left) / (right - left);
    crop.m[1][1] = 2.0f / (top - bottom);
    crop.m[3][1] = -(top + bottom) / (top - bottom);
    return crop;
}

math::Mat4 ReplaceDepthRow(const math::Mat4& viewProj, const math::Vec4& depthRow) noexcept
{
    math::Mat4 result = viewProj;
    result.m[0][2] = depthRow.x;
    result.m[1][2] = depthRow.y;
    result.m[2][2] = depthRow.z;
    result.m[3][2] = depthRow.w;
    return result;
}

math::Vec4 GetDepthRow(const math::Mat4& viewProj) noexcept
{
    return Row(viewProj, 2);
}

math::Vec4 ComputeStaticDepthRow(const math::Mat4& viewProj,
                                 const renderer::DrawList& staticCasters) noexcept
{
    const math::Vec4 row = Row(viewProj, 2);
    if (!IsOrthographic(viewProj))
        return row;

    float lo = 0.0f;
    float hi = 1.0f;
    for (const renderer::DrawItem& item : staticCasters.items)
    {
        if (!item.hasBounds)
            continue;
        const math::Vec3& c = item.boundsCenter;
        const math::Vec3& e = item.boundsExtents;
        const float d = row.x * c.x + row.y * c.y + row.z * c.z + row.w;
        const float extent = std::fabs(row.x) * e.x + std::fabs(row.y) * e.y + std::fabs(row.z) * e.z;
        lo = std::min(lo, d - extent);
        hi = std::max(hi, d + extent);
    }
    const float margin = (hi - lo) * 0.01f;
    lo -= margin;
    hi += margin;
    const float invRange = 1.0f / (hi - lo);
    return { row.x * invRange, row.y * invRange, row.z * invRange, (row.w - lo) * invRange };
}

ShadowDepthRemap ComputeShadowDepthRemap(const math::Vec4& staticDepthRow,
                                         const math::Vec4& currentDepthRow) noexcept
{
    const float ls = Length3(staticDepthRow);
    const float lc = Length3(currentDepthRow);
    if (ls <= 0.0f || lc <= 0.0f)
        return {};
    // Parallel rows: static = k * (current - current.w) + static.w.
    const float k = ls / lc;
    return { 1.0f / k, currentDepthRow.w - staticDepthRow.w / k };
}

// ---- Cache --------------------------------------------------------------------

bool ShadowAtlasCache::Atlas::IsTileValid(uint32_t x, uint32_t y, uint32_t tileSize,
                                          uint64_t signature) const noexcept
{
    for (const Tile& tile : tiles)
    {
        if (tile.x == x && tile.y == y && tile.size == tileSize)
            return tile.signature == signature;
    }
    return false;
}

void ShadowAtlasCache::Atlas::StoreTile(uint32_t x, uint32_t y, uint32_t tileSize,
                                        uint64_t signature, bool cacheable)
{
    for (size_t i = 0; i < tiles.size();)
    {
        const Tile& tile = tiles[i];
        if (RectsOverlap(tile.x, tile.y, tile.size, x, y, tileSize))
        {
            tiles[i] = tiles.back();
            tiles.pop_back();
        }
        else
        {
            ++i;
        }
    }
    if (cacheable)
        tiles.push_back(Tile{ x, y, tileSize, signature });
}

ShadowAtlasCache::StaticTile& ShadowAtlasCache::Atlas::FindOrAddStaticTile(uint32_t x, uint32_t y,
                                                                           uint32_t tileSize)
{
    for (StaticTile& tile : staticTiles)
    {
        if (tile.x == x && tile.y == y && tile.size == tileSize)
            return tile;
    }
    // A new layout: tiles it overlaps are no longer valid.
    for (size_t i = 0; i < staticTiles.size();)
    {
        if (RectsOverlap(staticTiles[i].x, staticTiles[i].y, staticTiles[i].size, x, y, tileSize))
        {
            staticTiles[i] = staticTiles.back();
            staticTiles.pop_back();
        }
        else
        {
            ++i;
        }
    }
    StaticTile tile{};
    tile.x = x;
    tile.y = y;
    tile.size = tileSize;
    staticTiles.push_back(tile);
    return staticTiles.back();
}

void ShadowAtlasCache::Atlas::ResetContent() noexcept
{
    tiles.clear();
    staticTiles.clear();
    motion.Clear();
    plans.clear();
    frame = 0u;
}

ShadowAtlasCache::ShadowAtlasCache()
    : m_enabled(ReadCacheEnabledFromEnvironment())
{
    if (!m_enabled)
        Debug::Log("ShadowAtlasCache: off (KROM_SHADOW_CACHE=0)");
}

ShadowAtlasCache::Atlas* ShadowAtlasCache::Acquire(renderer::IDevice& device, uint32_t size,
                                                   const std::shared_ptr<const void>& owner, uint64_t viewKey)
{
    if (!m_enabled || size == 0u || !owner)
        return nullptr;
    if (m_device && m_device != &device)
        Release();
    m_device = &device;

    const auto isFree = [this](const Atlas& atlas)
    {
        // Owner gone, given up, or not rendered for a long time (view closed).
        return atlas.free || atlas.owner.expired() || atlas.lastUse + kStaleUses < m_useCounter;
    };

    Atlas* reusable = nullptr;
    uint32_t taken = 0u;
    for (const std::unique_ptr<Atlas>& atlas : m_atlases)
    {
        if (!atlas->free && SameOwner(atlas->owner, owner) && atlas->viewKey == viewKey)
        {
            if (atlas->size == size)
            {
                Touch(*atlas);
                return atlas.get();
            }
            // The view switched to another size: its old atlas is free again.
            atlas->free = true;
        }
        if (isFree(*atlas))
        {
            if (!reusable && atlas->size == size)
                reusable = atlas.get();
        }
        else
        {
            ++taken;
        }
    }

    if (reusable)
    {
        reusable->owner = owner;
        reusable->viewKey = viewKey;
        reusable->free = false;
        reusable->ResetContent();
        Touch(*reusable);
        return reusable;
    }
    if (taken >= kMaxOwners)
        return nullptr;

    auto atlas = std::make_unique<Atlas>();
    atlas->size = size;
    atlas->owner = owner;
    atlas->viewKey = viewKey;
    atlas->renderTarget = CreateDepthAtlas(device, size, "ShadowAtlasCached");
    atlas->staticRenderTarget = CreateDepthAtlas(device, size, "ShadowAtlasStatic");
    if (!atlas->renderTarget.IsValid() || !atlas->staticRenderTarget.IsValid())
    {
        Debug::LogError("ShadowAtlasCache: could not create %ux%u shadow atlases", size, size);
        if (atlas->renderTarget.IsValid())
            device.DestroyRenderTarget(atlas->renderTarget);
        if (atlas->staticRenderTarget.IsValid())
            device.DestroyRenderTarget(atlas->staticRenderTarget);
        return nullptr;
    }
    atlas->depthTexture = device.GetRenderTargetDepthTexture(atlas->renderTarget);
    atlas->staticDepthTexture = device.GetRenderTargetDepthTexture(atlas->staticRenderTarget);
    Touch(*atlas);
    m_atlases.push_back(std::move(atlas));
    return m_atlases.back().get();
}

bool ShadowAtlasCache::EnsurePipelines(renderer::IDevice& device)
{
    if (m_clearPipeline.IsValid() && m_copyPipeline.IsValid())
        return true;
    if (m_pipelinesFailed)
        return false;

    m_clearVs = CompileHlsl(device, assets::ShaderStage::Vertex, kClearTileVsHlsl, "shadow_clear_tile.vs");
    m_copyPs = CompileHlsl(device, assets::ShaderStage::Fragment, kCopyStaticPsHlsl, "shadow_copy_static.ps");
    if (m_clearVs.IsValid())
        m_clearPipeline = CreateDepthPipeline(device, m_clearVs, ShaderHandle::Invalid(), "ShadowClearTile");
    if (m_clearVs.IsValid() && m_copyPs.IsValid())
        m_copyPipeline = CreateDepthPipeline(device, m_clearVs, m_copyPs, "ShadowCopyStatic");

    if (!m_clearPipeline.IsValid() || !m_copyPipeline.IsValid())
    {
        Debug::LogError("ShadowAtlasCache: pipelines failed, shadow cache off");
        m_pipelinesFailed = true;
        return false;
    }
    return true;
}

void ShadowAtlasCache::ClearViewport(renderer::ICommandList& cmd) const
{
    cmd.SetPipeline(m_clearPipeline);
    cmd.Draw(3u, 1u, 0u, 0u);
}

void ShadowAtlasCache::CopyStaticIntoViewport(renderer::ICommandList& cmd, TextureHandle staticDepth) const
{
    cmd.SetPipeline(m_copyPipeline);
    cmd.SetShaderResource(renderer::TexSlots::PassSRV0, staticDepth, renderer::ShaderStageMask::Fragment);
    cmd.Draw(3u, 1u, 0u, 0u);
}

void ShadowAtlasCache::Release() noexcept
{
    renderer::IDevice* device = m_device;
    if (device)
    {
        for (const std::unique_ptr<Atlas>& atlas : m_atlases)
        {
            if (atlas->renderTarget.IsValid())
                device->DestroyRenderTarget(atlas->renderTarget);
            if (atlas->staticRenderTarget.IsValid())
                device->DestroyRenderTarget(atlas->staticRenderTarget);
        }
        if (m_clearPipeline.IsValid())
            device->DestroyPipeline(m_clearPipeline);
        if (m_copyPipeline.IsValid())
            device->DestroyPipeline(m_copyPipeline);
        if (m_clearVs.IsValid())
            device->DestroyShader(m_clearVs);
        if (m_copyPs.IsValid())
            device->DestroyShader(m_copyPs);
    }
    m_atlases.clear();
    m_clearPipeline = PipelineHandle::Invalid();
    m_copyPipeline = PipelineHandle::Invalid();
    m_clearVs = ShaderHandle::Invalid();
    m_copyVs = ShaderHandle::Invalid();
    m_copyPs = ShaderHandle::Invalid();
    m_pipelinesFailed = false;
    m_device = nullptr;
}

} // namespace engine::addons::shadow
