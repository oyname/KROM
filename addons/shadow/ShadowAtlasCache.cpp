#include "addons/shadow/ShadowAtlasCache.hpp"

#include "core/Debug.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <cstdlib>
#include <cstring>
#include <string>

namespace engine::addons::shadow {
namespace {

// Fullscreen triangle at depth 1 (far). Drawn with the viewport and scissor of
// one tile, it clears that tile only; the render pass loads the rest.
constexpr const char* kClearTileVsHlsl = R"(
float4 main(uint id : SV_VertexID) : SV_POSITION
{
    if (id == 0u) return float4(-1.0f,  1.0f, 1.0f, 1.0f);
    if (id == 1u) return float4(-1.0f, -3.0f, 1.0f, 1.0f);
    return float4(3.0f, 1.0f, 1.0f, 1.0f);
}
)";

class SignatureHasher
{
public:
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
    uint64_t m_hash = 14695981039346656037ull;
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

} // namespace

ShadowTileSignature ComputeShadowTileSignature(const math::Mat4& adjustedViewProj,
                                               uint32_t atlasX, uint32_t atlasY, uint32_t tileSize,
                                               const renderer::DrawList& casters,
                                               const renderer::RenderQueue& queue,
                                               const renderer::MaterialSystem* materials,
                                               bool shadersCompiling) noexcept
{
    ShadowTileSignature signature{};
    signature.cacheable = !shadersCompiling;

    SignatureHasher hasher;
    hasher.AddFloats(adjustedViewProj.Data(), 16u);
    hasher.Add(atlasX);
    hasher.Add(atlasY);
    hasher.Add(tileSize);
    hasher.Add(casters.items.size());

    for (const renderer::DrawItem& item : casters.items)
    {
        // Skinned meshes change their pose without a transform change.
        if (item.boneBuffer.IsValid())
            signature.cacheable = false;

        hasher.Add(item.entity.value);
        hasher.Add(item.mesh.value);
        hasher.Add(item.material.value);
        hasher.Add(materials ? materials->GetRevision(item.material) : 0ull);
        hasher.Add(item.submeshIndex);
        hasher.Add(item.gpuVertexBuffer.value);
        hasher.Add(item.gpuIndexBuffer.value);
        hasher.Add(item.gpuIndexCount);
        hasher.Add(item.instanceCount);

        if (item.cbOffset < queue.objectConstants.size())
            hasher.AddFloats(queue.objectConstants[item.cbOffset].worldMatrix, 16u);
        else
            signature.cacheable = false;

        // A merged instanced draw: the world matrix of every instance.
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
                signature.cacheable = false;
            }
        }
    }

    signature.value = hasher.Value();
    return signature;
}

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

ShadowAtlasCache::ShadowAtlasCache()
    : m_enabled(ReadCacheEnabledFromEnvironment())
{
    if (!m_enabled)
        Debug::Log("ShadowAtlasCache: off (KROM_SHADOW_CACHE=0)");
}

ShadowAtlasCache::Atlas* ShadowAtlasCache::Acquire(renderer::IDevice& device, uint32_t size)
{
    if (!m_enabled || size == 0u)
        return nullptr;
    if (m_device && m_device != &device)
        Release();
    m_device = &device;

    for (const std::unique_ptr<Atlas>& atlas : m_atlases)
    {
        if (atlas->size == size)
            return atlas.get();
    }

    renderer::RenderTargetDesc desc{};
    desc.width = size;
    desc.height = size;
    desc.hasColor = false;
    desc.colorFormat = renderer::Format::Unknown;
    desc.hasDepth = true;
    desc.depthFormat = renderer::Format::D32_FLOAT;
    desc.sampleCount = 1u;
    desc.debugName = "ShadowAtlasCached";

    auto atlas = std::make_unique<Atlas>();
    atlas->size = size;
    atlas->renderTarget = device.CreateRenderTarget(desc);
    if (!atlas->renderTarget.IsValid())
    {
        Debug::LogError("ShadowAtlasCache: could not create a %ux%u shadow atlas", size, size);
        return nullptr;
    }
    atlas->depthTexture = device.GetRenderTargetDepthTexture(atlas->renderTarget);
    m_atlases.push_back(std::move(atlas));
    return m_atlases.back().get();
}

bool ShadowAtlasCache::EnsureClearPipeline(renderer::IDevice& device)
{
    if (m_clearPipeline.IsValid())
        return true;
    if (m_clearPipelineFailed)
        return false;

    assets::ShaderAsset asset{};
    asset.debugName = "shadow_clear_tile.vs";
    asset.stage = assets::ShaderStage::Vertex;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint = "main";
    asset.sourceCode = kClearTileVsHlsl;

    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!renderer::ShaderCompiler::CompileForTarget(asset, renderer::ShaderCompiler::ResolveTargetProfile(device),
                                                    compiled, &error))
    {
        Debug::LogError("ShadowAtlasCache: clear shader failed: %s", error.c_str());
        m_clearPipelineFailed = true;
        return false;
    }

    m_clearVs = !compiled.bytecode.empty()
        ? device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(),
                                          renderer::ShaderStageMask::Vertex, asset.debugName.c_str())
        : device.CreateShaderFromSource(compiled.sourceText.empty() ? asset.sourceCode : compiled.sourceText,
                                        renderer::ShaderStageMask::Vertex,
                                        compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(),
                                        asset.debugName.c_str());
    if (!m_clearVs.IsValid())
    {
        m_clearPipelineFailed = true;
        return false;
    }

    renderer::PipelineDesc desc{};
    desc.shaderStages.push_back({ m_clearVs, renderer::ShaderStageMask::Vertex });
    desc.topology = renderer::PrimitiveTopology::TriangleList;
    desc.colorFormat = renderer::Format::Unknown;
    desc.depthFormat = renderer::Format::D32_FLOAT;
    desc.sampleCount = 1u;
    desc.rasterizer.cullMode = renderer::CullMode::None;
    desc.depthStencil.depthEnable = true;
    desc.depthStencil.depthWrite = true;
    desc.depthStencil.depthFunc = renderer::DepthFunc::Always;
    desc.blendStates[0].writeMask = 0u;
    desc.debugName = "ShadowClearTile";
    m_clearPipeline = device.CreatePipeline(desc);
    if (!m_clearPipeline.IsValid())
    {
        Debug::LogError("ShadowAtlasCache: clear pipeline failed");
        m_clearPipelineFailed = true;
        return false;
    }
    return true;
}

void ShadowAtlasCache::ClearViewport(renderer::ICommandList& cmd) const
{
    cmd.SetPipeline(m_clearPipeline);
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
        }
        if (m_clearPipeline.IsValid())
            device->DestroyPipeline(m_clearPipeline);
        if (m_clearVs.IsValid())
            device->DestroyShader(m_clearVs);
    }
    m_atlases.clear();
    m_clearPipeline = PipelineHandle::Invalid();
    m_clearVs = ShaderHandle::Invalid();
    m_clearPipelineFailed = false;
    m_device = nullptr;
}

} // namespace engine::addons::shadow
