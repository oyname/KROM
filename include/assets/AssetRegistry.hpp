#pragma once
// =============================================================================
// KROM Engine - assets/AssetRegistry.hpp
// Asset-Handle-System mit Generationen - CPU-seitige Asset-Verwaltung.
// Trennung: CPU-Asset (Rohdaten) vs GPU-Ressource (backend-spezifisch).
// Architektur geeignet für Hot-Reload und Streaming.
//
// header-only (bewusst): AssetStore<T, Tag> ist ein vollständig parametrisiertes
// Klassen-Template. Alle Member-Definitionen müssen in jedem includierenden
// Translation-Unit sichtbar sein - eine Auslagerung in eine .cpp-Datei würde
// explizite Template-Instantiierungen für alle Asset-Typen erfordern und die
// Typsicherheit durch den Tag-Parameter unterlaufen.
// Nicht-Template-Hilfsfunktionen (z.B. ComputeBounds) sind inline, da sie eng
// an die Asset-Daten gebunden sind und keine externe Abhängigkeit erzeugen.
// =============================================================================
#include "assets/AssetBase.hpp"
#include "assets/MaterialGraph.hpp"
#include "assets/SkeletonAsset.hpp"
#include "assets/AnimationClip.hpp"
#include "assets/MeshletTypes.hpp"
#include "core/Types.hpp"
#include "core/Math.hpp"
#include "core/Debug.hpp"
#include "renderer/ShaderContract.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>
#include <string>
#include <memory>
#include <functional>
#include <unordered_map>

namespace engine::assets {

// GPU-Ressourcen-Status - backend-seitig befüllt
struct GpuUploadStatus
{
    bool uploaded = false;
    bool dirty    = false; // Asset wurde geändert, GPU-Ressource veraltet
};

// =============================================================================
// Mesh-Asset (CPU)
// =============================================================================
// Derived on import, including loads from older kmesh caches. Each level
// references the original vertices, retaining the layout and material slots.
struct MeshLod
{
    std::vector<uint32_t> indices;
    SubMeshMeshlets meshlets;
    float error = 0.f; // absolute object-space simplification error
};

struct SubMeshData
{
    std::vector<float>    positions;  // 3 floats per vertex
    std::vector<float>    normals;    // 3 floats
    std::vector<float>    tangents;   // 4 floats per vertex: xyz=tangent, w=handedness
    std::vector<float>    uvs;        // 2 floats
    std::vector<float>    colors;     // 4 floats per vertex (RGBA) 
    std::vector<uint32_t> indices;
    std::vector<float>    boneWeights; // 4 floats per vertex (xyzw, sum = 1.0)
    std::vector<uint32_t> boneIndices;  // 4 uints per vertex (bone index in palette)
    uint32_t              materialIndex = 0u;

    // Vorinterleaved Bytes aus .kmesh — wenn befüllt, erlaubt GpuResourceRuntime
    // einen direkten Memcpy-Upload ohne erneutes Interleaving aus den flat arrays.
    std::vector<uint8_t> rawInterleavedBytes;
    uint32_t             rawVertexStride = 0u;

    // Meshlets für GPU-Culling (leer: Submesh nutzt den klassischen Draw-Pfad).
    // Referenzieren Indizes in positions/rawInterleavedBytes; siehe MeshletBuilder.
    SubMeshMeshlets      meshlets;
    std::vector<MeshLod> lods; // additional levels, ordered fine to coarse
};

struct MeshAsset : AssetBase
{
    std::vector<SubMeshData>    submeshes;
    std::vector<MaterialHandle> materialHandles; // index == SubMeshData::materialIndex
    GpuUploadStatus gpuStatus{};
    uint64_t geometryRevision = 0u;
    // False for meshes whose normals must be used exactly as supplied (krom.h
    // MeshData::generateNormals = false): runtime code must neither fill zero
    // normals nor normalise the others. True for everything else.
    bool generateMissingNormals = true;

    // True if any submesh carries bone weights and indices (needs a skinning shader).
    [[nodiscard]] bool HasSkinning() const noexcept
    {
        for (const auto& sub : submeshes)
            if (!sub.boneWeights.empty() && !sub.boneIndices.empty())
                return true;
        return false;
    }

    // AABB of all vertices. The editor asks for it every frame for every mesh
    // entity, so the result is cached. The cache is rebuilt when the geometry
    // revision, the submesh count or a position array (size or storage) changed.
    // Code that edits existing positions in place must call InvalidateBounds().
    void ComputeBounds(math::Vec3& outMin, math::Vec3& outMax) const
    {
        const size_t signature = BoundsSignature();
        if (!boundsCache.valid || boundsCache.revision != geometryRevision || boundsCache.signature != signature)
        {
            math::Vec3 lo( FLT_MAX,  FLT_MAX,  FLT_MAX);
            math::Vec3 hi(-FLT_MAX, -FLT_MAX, -FLT_MAX);
            for (const auto& sub : submeshes)
            {
                const float* p = sub.positions.data();
                for (size_t i = 0; i + 2 < sub.positions.size(); i += 3)
                {
                    lo.x = std::min(lo.x, p[i]);     hi.x = std::max(hi.x, p[i]);
                    lo.y = std::min(lo.y, p[i + 1]); hi.y = std::max(hi.y, p[i + 1]);
                    lo.z = std::min(lo.z, p[i + 2]); hi.z = std::max(hi.z, p[i + 2]);
                }
            }
            boundsCache = {true, geometryRevision, signature, lo, hi};
        }
        outMin = boundsCache.min;
        outMax = boundsCache.max;
    }

    void InvalidateBounds() const noexcept { boundsCache.valid = false; }

    // Cache of ComputeBounds (main thread only, like every caller).
    struct BoundsCache
    {
        bool       valid = false;
        uint64_t   revision = 0u;
        size_t     signature = 0u;
        math::Vec3 min{};
        math::Vec3 max{};
    };
    mutable BoundsCache boundsCache{};

private:
    [[nodiscard]] size_t BoundsSignature() const noexcept
    {
        size_t h = submeshes.size();
        for (const auto& sub : submeshes)
        {
            h = h * 1000003u ^ reinterpret_cast<uintptr_t>(sub.positions.data());
            h = h * 1000003u ^ sub.positions.size();
        }
        return h;
    }
};

// =============================================================================
// Texture-Asset (CPU)
// =============================================================================
enum class TextureFormat : uint8_t
{
    Unknown = 0,
    RGBA8_UNORM, RGBA8_SRGB,
    R8_UNORM, RG8_UNORM,
    BC1, BC3, BC4, BC5, BC7,
    RGBA16F, R11G11B10F,
    DEPTH24_STENCIL8, DEPTH32F,
};

enum class TextureSemantic : uint8_t
{
    Color = 0,
    Normal,
    Data,
    HDR,
    Depth,
};

enum class NormalEncoding : uint8_t
{
    None = 0,
    RGB,
    BC5_XY,
};

enum class ColorSpace : uint8_t
{
    Linear = 0,
    SRGB,
};

struct TextureMetadata
{
    TextureSemantic semantic = TextureSemantic::Color;
    NormalEncoding normalEncoding = NormalEncoding::None;
    ColorSpace colorSpace = ColorSpace::SRGB;
    bool generateMipmaps = true;
};

enum class TextureLoadRole { Auto, LinearData, NormalMap };

[[nodiscard]] inline bool IsNormalMap(const TextureMetadata& metadata) noexcept
{
    return metadata.semantic == TextureSemantic::Normal;
}

[[nodiscard]] inline bool IsSRGBColorSpace(const TextureMetadata& metadata) noexcept
{
    return metadata.colorSpace == ColorSpace::SRGB;
}

[[nodiscard]] inline bool RequiresNormalZReconstruction(const TextureMetadata& metadata) noexcept
{
    return metadata.normalEncoding == NormalEncoding::BC5_XY;
}

struct TextureAsset : AssetBase
{
    uint32_t            width       = 0u;
    uint32_t            height      = 0u;
    uint32_t            depth       = 1u;
    uint32_t            mipLevels   = 1u;
    uint32_t            arraySize   = 1u;
    TextureFormat       format      = TextureFormat::RGBA8_UNORM;
    std::vector<uint8_t> pixelData;
    GpuUploadStatus     gpuStatus{};
    TextureMetadata     metadata{};
    TextureLoadRole     loadRole = TextureLoadRole::Auto;
    uint64_t            uploadedBytes = 0; // includes only GPU mip payloads, not CPU originals
    // Metadaten fuer importierte Texturpfade. Fuer IBL kann eine 2D-Equirect-HDR
    // Quelle importiert und spaeter in echte CubeMaps konvertiert werden; echte
    // importierte CubeMaps laufen ueber dieses Flag direkt als Cubemap-Ressource.
    bool                isCubemap   = false;
};

// =============================================================================
// Shader-Asset (CPU)
// =============================================================================
enum class ShaderStage : uint8_t
{
    Vertex   = 0,
    Fragment = 1,
    Compute  = 2,
    Geometry = 3,
    Hull     = 4,
    Domain   = 5,
    Task     = 6,
    Mesh     = 7,
};

enum class ShaderSourceLanguage : uint8_t
{
    Unknown = 0,
    HLSL,
    GLSL,
    WGSL,
};

enum class ShaderTargetProfile : uint8_t
{
    Generic = 0,
    Null,
    DirectX11_SM5,
    DirectX12_SM6,
    Vulkan_SPIRV,
};

struct ShaderDependencyRecord
{
    std::string path;
    uint64_t    contentHash = 0ull;
};

struct CompiledShaderArtifact
{
    ShaderTargetProfile  target = ShaderTargetProfile::Generic;
    ShaderStage          stage = ShaderStage::Vertex;
    std::string          entryPoint = "main";
    std::string          debugName;
    std::vector<uint8_t> bytecode;
    std::string          sourceText;
    uint64_t             sourceHash = 0ull;
    std::vector<std::string> defines;
    std::string          cacheKey;
    uint32_t             cacheSchemaVersion = 0u;
    std::vector<ShaderDependencyRecord> dependencies;
    engine::renderer::ShaderPipelineContract contract;

    [[nodiscard]] bool IsValid() const noexcept { return !bytecode.empty() || !sourceText.empty(); }
};

struct ShaderAsset : AssetBase
{
    ShaderStage                       stage     = ShaderStage::Vertex;
    ShaderSourceLanguage              sourceLanguage = ShaderSourceLanguage::Unknown;
    std::string                       entryPoint = "main";
    std::string                       sourceCode;    // Logische Shader-Quelle
    std::string                       resolvedPath;  // absolute/aufgeloeste Quelldatei fuer Includes/Cache
    std::vector<uint8_t>              bytecode;      // Legacy-Fallback / vorkompiliert
    std::vector<CompiledShaderArtifact> compiledArtifacts; // backend-/profilgerichtete Artefakte
    GpuUploadStatus                   gpuStatus{};
};

// =============================================================================
// Material-Asset (CPU)
// =============================================================================
struct MaterialParam
{
    enum class Type : uint8_t { Float, Vec2, Vec3, Vec4, Int, Bool, Texture };
    std::string name;
    Type        type;
    union {
        float     f[4];
        int32_t   i;
        bool      b;
    } value{};
    TextureHandle texture; // wenn type == Texture
    std::string texturePath;
};

enum class MaterialAlphaMode : uint8_t
{
    Opaque = 0,
    Mask,
    Blend,
};

struct MaterialTextureRef
{
    std::string   path;
    TextureHandle texture;
    uint32_t      texCoord = 0u;
};

struct MaterialAsset : AssetBase
{
    std::string               templateName = "pbr-lit";
    ShaderHandle              vertexShader;
    ShaderHandle              fragmentShader;
    // Pfade für Custom-Template — persistiert im .mat-File als "vertex" / "fragment"
    std::string               vertexShaderPath;
    std::string               fragmentShaderPath;
    std::vector<MaterialParam> params;
    GpuUploadStatus           gpuStatus{};
    bool                      transparent     = false;
    bool                      doubleSided     = false;
    bool                      castShadows     = true;
    bool                      instanced       = false;

    math::Vec4                baseColorFactor{1.f, 1.f, 1.f, 1.f};
    float                     metallicFactor  = 1.f;
    float                     roughnessFactor = 1.f;
    float                     specularFactor = 0.5f; // Unreal convention: dielectric F0 = 0.08 * specular.
    math::Vec3                emissiveFactor{0.f, 0.f, 0.f};
    float                     emissiveStrength = 1.f;
    float                     alphaCutoff = 0.5f;
    MaterialAlphaMode         alphaMode = MaterialAlphaMode::Opaque;

    MaterialTextureRef        baseColorTexture;
    MaterialTextureRef        metallicRoughnessTexture;
    MaterialTextureRef        normalTexture;
    MaterialTextureRef        occlusionTexture;
    MaterialTextureRef        emissiveTexture;
    float                     normalScale = 1.f;
    bool                      normalMapOpenGL = false; // green points up (OpenGL, glTF); default: down (DirectX)
    float                     occlusionStrength = 1.f;
    math::Vec2                uvScale{1.f, 1.f};
    math::Vec2                uvOffset{0.f, 0.f};
    MaterialGraph             graph;
    bool                      boxProjection = false;
    float                     boxTileSize = 1.f;
    // Clear coat layer of the pbr-lit template (as glTF KHR_materials_clearcoat /
    // Unreal ClearCoat): strength 0..1 (0 = no layer) and its own roughness 0..1.
    float                     clearcoatFactor = 0.f;
    float                     clearcoatRoughness = 0.f;

    static constexpr float kMinBoxTileSize = 0.001f;

    [[nodiscard]] float PbrMetallic() const { return graph.ResolveValue(graph.metallic, metallicFactor, 1.f); }
    [[nodiscard]] float PbrRoughness() const { return graph.ResolveValue(graph.roughness, roughnessFactor, 1.f); }
    [[nodiscard]] float PbrSpecular() const
    {
        const float value = graph.ResolveValue(graph.specular, specularFactor, 1.f);
        return std::isfinite(value) ? std::clamp(value, 0.f, 1.f) : 0.5f;
    }
    // Negative for OpenGL normal maps: the shaders flip green by the sign.
    [[nodiscard]] float PbrNormalStrength() const
    {
        const float strength = graph.ResolveValue(graph.normalStrength, normalScale, 4.f);
        return normalMapOpenGL ? -strength : strength;
    }
    [[nodiscard]] float PbrOcclusion() const { return graph.ResolveValue(graph.occlusion, occlusionStrength, 4.f); }
    [[nodiscard]] float PbrEmissiveStrength() const { return graph.ResolveValue(graph.emissiveStrength, emissiveStrength, kHardScalarMaximum); }

    [[nodiscard]] const std::string& PbrNormalPath() const { return graph.ResolveTexture(graph.normal, normalTexture.path); }
    [[nodiscard]] const std::string& PbrOrmPath() const { return graph.ResolveTexture(graph.orm, metallicRoughnessTexture.path); }

    // Value for the emissiveFactor parameter. A linked graph replaces the color, so only
    // the strength remains and the shader multiplies the graph result by it.
    [[nodiscard]] math::Vec3 RuntimeEmissive() const
    {
        const math::Vec3 color = CompileMaterialGraph(graph).outputs.y >= 0.f ? math::Vec3{1.f, 1.f, 1.f} : emissiveFactor;
        const float strength = PbrEmissiveStrength();
        return {color.x * strength, color.y * strength, color.z * strength};
    }

    // Custom shaders cannot evaluate a graph: linked Texture nodes replace their texture slots.
    [[nodiscard]] MaterialAsset WithGraphTextures() const
    {
        MaterialAsset result = *this;
        result.baseColorTexture.path = graph.ResolveTexture(graph.baseColor, baseColorTexture.path);
        result.emissiveTexture.path = graph.ResolveTexture(graph.emissive, emissiveTexture.path);
        result.normalTexture.path = PbrNormalPath();
        result.metallicRoughnessTexture.path = PbrOrmPath();
        result.emissiveStrength = PbrEmissiveStrength();
        result.graph = {};
        return result;
    }

    [[nodiscard]] float ClearcoatStrength() const noexcept
    {
        return std::isfinite(clearcoatFactor) ? std::clamp(clearcoatFactor, 0.f, 1.f) : 0.f;
    }
    [[nodiscard]] float ClearcoatRoughness() const noexcept
    {
        return std::isfinite(clearcoatRoughness) ? std::clamp(clearcoatRoughness, 0.f, 1.f) : 0.f;
    }

    [[nodiscard]] float BoxProjectionTileSize() const noexcept
    {
        if (!boxProjection)
            return 0.f; // The shaders use mesh UVs when the tile size is zero.
        return std::isfinite(boxTileSize) && boxTileSize >= kMinBoxTileSize ? boxTileSize : 1.f;
    }
};

// =============================================================================
// AssetStore<T, Tag>
// Typsicherer Handle-basierter Store für einen Asset-Typ.
// Generationssichere Slots (analog zu KROM's ResourceStore).
// =============================================================================
template<typename T, typename Tag>
class AssetStore
{
public:
    using HandleType = Handle<Tag>;

    HandleType Add(std::unique_ptr<T> asset)
    {
        if (!m_freeSlots.empty())
        {
            uint32_t idx = m_freeSlots.back();
            m_freeSlots.pop_back();
            uint32_t gen = m_generations[idx] + 1u;
            if (gen == 0u) gen = 1u;
            m_generations[idx] = gen;
            m_slots[idx] = std::move(asset);
            return HandleType::Make(idx, gen);
        }
        uint32_t idx = static_cast<uint32_t>(m_slots.size());
        m_slots.push_back(std::move(asset));
        m_generations.push_back(1u);
        return HandleType::Make(idx, 1u);
    }

    [[nodiscard]] T* Get(HandleType handle) noexcept
    {
        if (!IsValid(handle)) return nullptr;
        return m_slots[handle.Index()].get();
    }

    [[nodiscard]] const T* Get(HandleType handle) const noexcept
    {
        if (!IsValid(handle)) return nullptr;
        return m_slots[handle.Index()].get();
    }

    void Remove(HandleType handle)
    {
        if (!IsValid(handle)) return;
        m_slots[handle.Index()].reset();
        m_freeSlots.push_back(handle.Index());
    }

    [[nodiscard]] bool IsValid(HandleType handle) const noexcept
    {
        const uint32_t idx = handle.Index();
        if (!handle.IsValid()) return false;
        if (idx >= m_slots.size()) return false;
        return m_generations[idx] == handle.Generation() && m_slots[idx] != nullptr;
    }

    [[nodiscard]] size_t Count() const noexcept { return m_slots.size() - m_freeSlots.size(); }

    // Iteration über alle gültigen Assets
    template<typename Func>
    void ForEach(Func&& fn)
    {
        for (uint32_t i = 0; i < m_slots.size(); ++i)
        {
            if (m_slots[i])
                fn(HandleType::Make(i, m_generations[i]), *m_slots[i]);
        }
    }
    template<typename Func>
    void ForEach(Func&& fn) const
    {
        for (uint32_t i = 0; i < m_slots.size(); ++i)
        {
            if (m_slots[i])
                fn(HandleType::Make(i, m_generations[i]), static_cast<const T&>(*m_slots[i]));
        }
    }

private:
    std::vector<std::unique_ptr<T>> m_slots;
    std::vector<uint32_t>           m_generations;
    std::vector<uint32_t>           m_freeSlots;
};

// =============================================================================
// AssetRegistry - zentrale Asset-Verwaltung
// Registriert Assets, vergibt Handles, erlaubt Pfad-basiertes Lookup.
// =============================================================================
class AssetRegistry
{
public:
    // --- Stores ---
    AssetStore<MeshAsset,     MeshTag>     meshes;
    AssetStore<TextureAsset,  TextureTag>  textures;
    AssetStore<ShaderAsset,   ShaderTag>   shaders;
    AssetStore<MaterialAsset, MaterialTag> materials;
    AssetStore<SkeletonAsset,  SkeletonTag>  skeletons;
    AssetStore<AnimationClip,  AnimationTag> animations;

    // --- Pfad-Cache ---
    [[nodiscard]] MeshHandle GetOrAddMesh(const std::string& path, std::unique_ptr<MeshAsset> asset)
    {
        auto it = m_meshByPath.find(path);
        if (it != m_meshByPath.end()) return it->second;
        asset->path = path;
        MeshHandle h = meshes.Add(std::move(asset));
        m_meshByPath[path] = h;
        return h;
    }

    // Wie GetOrAddMesh, aber aktualisiert existierende Asset-Daten wenn der Pfad
    // bereits bekannt ist (nötig für Re-Import eines geänderten Modells).
    [[nodiscard]] MeshHandle ReplaceOrAddMesh(const std::string& path, std::unique_ptr<MeshAsset> asset)
    {
        auto it = m_meshByPath.find(path);
        if (it != m_meshByPath.end())
        {
            const MeshHandle handle = it->second;
            MeshAsset* existing = meshes.Get(handle);
            if (existing && asset)
            {
                asset->path = path;
                *existing = std::move(*asset);
                NotifyMeshReloaded(handle);
            }
            return handle;
        }
        asset->path = path;
        MeshHandle h = meshes.Add(std::move(asset));
        m_meshByPath[path] = h;
        return h;
    }

    [[nodiscard]] TextureHandle GetOrAddTexture(const std::string& path, std::unique_ptr<TextureAsset> asset)
    {
        auto it = m_texByPath.find(path);
        if (it != m_texByPath.end()) return it->second;
        asset->path = path;
        TextureHandle h = textures.Add(std::move(asset));
        m_texByPath[path] = h;
        return h;
    }

    [[nodiscard]] ShaderHandle GetOrAddShader(const std::string& path, std::unique_ptr<ShaderAsset> asset)
    {
        auto it = m_shaderByPath.find(path);
        if (it != m_shaderByPath.end()) return it->second;
        asset->path = path;
        ShaderHandle h = shaders.Add(std::move(asset));
        m_shaderByPath[path] = h;
        return h;
    }

    [[nodiscard]] MaterialHandle GetOrAddMaterial(const std::string& path, std::unique_ptr<MaterialAsset> asset)
    {
        auto it = m_materialByPath.find(path);
        if (it != m_materialByPath.end()) return it->second;
        asset->path = path;
        MaterialHandle h = materials.Add(std::move(asset));
        m_materialByPath[path] = h;
        return h;
    }

    [[nodiscard]] AnimationHandle GetOrAddAnimation(const std::string& path, std::unique_ptr<AnimationClip> clip)
    {
        auto it = m_animByPath.find(path);
        if (it != m_animByPath.end()) return it->second;
        clip->path = path;
        AnimationHandle h = animations.Add(std::move(clip));
        m_animByPath[path] = h;
        return h;
    }

    [[nodiscard]] SkeletonHandle GetOrAddSkeleton(const std::string& path, std::unique_ptr<SkeletonAsset> asset)
    {
        auto it = m_skeletonByPath.find(path);
        if (it != m_skeletonByPath.end()) return it->second;
        asset->path = path;
        SkeletonHandle h = skeletons.Add(std::move(asset));
        m_skeletonByPath[path] = h;
        return h;
    }

    // Lookups through the path index of the current project (ClearPathCaches
    // resets it on a project switch); invalid handle when not registered.
    [[nodiscard]] MeshHandle FindMeshByPath(const std::string& path) const
    {
        const auto it = m_meshByPath.find(path);
        return it != m_meshByPath.end() ? it->second : MeshHandle{};
    }
    // Key as AssetPipeline::LoadTexture builds it (file path, plus the role).
    [[nodiscard]] TextureHandle FindTextureByPath(const std::string& path) const
    {
        const auto it = m_texByPath.find(path);
        return it != m_texByPath.end() ? it->second : TextureHandle{};
    }
    // Materials refer to GPU textures: this leads back to the asset (its
    // pixelData). An asset uploaded again gets a new GPU texture, while materials
    // may keep the one before: each live GPU texture stays known, with
    // the texels it was made from (KeepReplacedTexture).
    // srgb: the GPU decodes its color when it is sampled (one asset can have both kinds).
    void SetGpuTextureAsset(TextureHandle gpuTexture, TextureHandle asset, bool srgb = false, bool bc5 = false)
    {
        m_texByGpuTexture[gpuTexture] = GpuTextureSource{ asset, srgb, nullptr, bc5 };
    }
    [[nodiscard]] bool IsGpuNormalBC5(TextureHandle gpuTexture) const
    {
        const auto it = m_texByGpuTexture.find(gpuTexture);
        return it != m_texByGpuTexture.end() && it->second.bc5;
    }
    void ForgetGpuTexture(TextureHandle gpuTexture) { m_texByGpuTexture.erase(gpuTexture); }
    [[nodiscard]] const TextureAsset* FindTextureByGpuTexture(TextureHandle gpuTexture) const
    {
        const auto it = m_texByGpuTexture.find(gpuTexture);
        if (it == m_texByGpuTexture.end())
            return nullptr;
        return it->second.replaced ? it->second.replaced.get() : textures.Get(it->second.asset);
    }
    // Before the asset gets other texels: what its GPU textures so far hold.
    // Only the mip readers on the CPU take, at kReplacedTextureSize.
    static constexpr uint32_t kReplacedTextureSize = 512u;
    void KeepReplacedTexture(TextureHandle asset);
    [[nodiscard]] bool IsGpuTextureSrgb(TextureHandle gpuTexture) const
    {
        const auto it = m_texByGpuTexture.find(gpuTexture);
        return it != m_texByGpuTexture.end() && it->second.srgb;
    }
    [[nodiscard]] MaterialHandle FindMaterialByPath(const std::string& path) const
    {
        const auto it = m_materialByPath.find(path);
        return it != m_materialByPath.end() ? it->second : MaterialHandle{};
    }
    [[nodiscard]] SkeletonHandle FindSkeletonByPath(const std::string& path) const
    {
        const auto it = m_skeletonByPath.find(path);
        return it != m_skeletonByPath.end() ? it->second : SkeletonHandle{};
    }
    [[nodiscard]] AnimationHandle FindAnimationByPath(const std::string& path) const
    {
        const auto it = m_animByPath.find(path);
        return it != m_animByPath.end() ? it->second : AnimationHandle{};
    }

    // Leert alle Pfad-Caches (m_*ByPath).
    // Muss vor dem Laden eines neuen Projekts aufgerufen werden, damit relative
    // Asset-Pfade nicht fälschlicherweise auf Handles aus dem alten Projekt zeigen.
    // Die eigentlichen Asset-Daten (AssetStore-Slots) bleiben erhalten – GPU-Ressourcen
    // werden dadurch nicht freigegeben, lediglich der Pfad→Handle-Index wird gelöscht.
    void ClearPathCaches()
    {
        m_meshByPath.clear();
        m_texByPath.clear();
        m_shaderByPath.clear();
        m_materialByPath.clear();
        m_skeletonByPath.clear();
        m_animByPath.clear();
    }

    // Callback für Hot-Reload: wird aufgerufen wenn Asset neu geladen wurde
    using OnAssetReloaded = std::function<void(MeshHandle)>;
    void SetMeshReloadCallback(OnAssetReloaded cb) { m_meshReloadCb = std::move(cb); }

    void NotifyMeshReloaded(MeshHandle h)
    {
        if (auto* mesh = meshes.Get(h))
            mesh->geometryRevision = ++m_meshGeometryRevision;
        if (m_meshReloadCb)
            m_meshReloadCb(h);
    }

private:
    std::unordered_map<std::string, MeshHandle>     m_meshByPath;
    std::unordered_map<std::string, TextureHandle>  m_texByPath;
    struct GpuTextureSource
    {
        TextureHandle asset;
        bool srgb = false;
        std::shared_ptr<const TextureAsset> replaced;   // set when the asset has other texels now
        bool bc5 = false;
    };
    std::unordered_map<TextureHandle, GpuTextureSource> m_texByGpuTexture;
    std::unordered_map<std::string, ShaderHandle>   m_shaderByPath;
    std::unordered_map<std::string, MaterialHandle> m_materialByPath;
    std::unordered_map<std::string, SkeletonHandle>  m_skeletonByPath;
    std::unordered_map<std::string, AnimationHandle> m_animByPath;
    uint64_t m_meshGeometryRevision = 0u;
    OnAssetReloaded m_meshReloadCb;
};

} // namespace engine::assets
