#pragma once
// =============================================================================
// KROM Engine - addons/particles/ParticleRenderer.hpp
// GPU-Darstellung des Partikel-Addons. Keine ECS-Abhaengigkeit.
//
// Submit baut aus den Billboards des Frames kameraausgerichtete Quads (CPU,
// 6 Vertices je Partikel) und Draw-Batches je Textur. Prepare legt fehlende
// Texturen ausserhalb des Render-Passes an (Laden ueber den Loader der App).
// Der Partikel-Pass ("frame.particles") zeichnet nach Opaque/Transparent in
// HDRSceneColor: gegen deren implizite Tiefe getestet, ohne Tiefe zu
// schreiben, zuerst die sortierten Blend-Modes (von hinten nach vorn), dann
// additiv. Ohne eigene Textur nutzt jeder Partikel eine erzeugte weiche Scheibe.
//
// Fragment shader: shaders/particle.ps.hlsl in variants (plain, with soft edges
// and light, with a material) or the shader of a "custom" material
// (ParticleMaterial.hpp). What the scene provides comes in RGExecContext::sceneInputs.
// =============================================================================

#include "addons/particles/ParticleMaterial.hpp"
#include "addons/particles/ParticleSystem.hpp"
#include "core/Math.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderPipelineTypes.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <array>

namespace engine::assets {
enum class ShaderTargetProfile : uint8_t;
class AssetPipeline;
class AssetRegistry;
}

namespace engine::particles {

inline constexpr std::string_view kParticleFrameExecutor = "frame.particles";

struct ParticleVertex
{
    math::Vec3 position;
    float u = 0.f, v = 0.f;
    math::Vec4 color;
    math::Vec3 normal{0.f, 0.f, 1.f};      // bent over the image like a ball
    math::Vec4 particle{};                 // age, random number, soft distance, 1 = lit
    float texU = 0.f, texV = 0.f;          // 0..1 over the whole image, for materials
    float nextU = 0.f, nextV = 0.f, frameBlend = 0.f;   // place in the next frame, share of it
};

// Converts one billboard to geometry, including atlas clipping, without a GPU.
[[nodiscard]] bool BuildParticleQuad(const ParticleBillboard& billboard, uint32_t textureWidth,
    uint32_t textureHeight, const math::Vec3& right, const math::Vec3& up,
    std::array<ParticleVertex, 6>& vertices, const ParticleFrame* rectangle = nullptr);

// One model for the GPU, ParticleInstance in the vertex shader.
struct ParticleInstance
{
    math::Vec4 axisX, axisY, axisZ;        // xyz: axis of the mesh in the world, scaled; w: position
    math::Vec4 color;
    math::Vec4 particle;                   // as in ParticleVertex
    math::Vec4 uvRect{0.f, 0.f, 1.f, 1.f};
    math::Vec4 nextUvRect{0.f, 0.f, 1.f, 1.f};
    math::Vec4 blend{};                    // x: share of the next frame
};

// false: the frame shows nothing (as BuildParticleQuad).
[[nodiscard]] bool BuildParticleInstance(const ParticleBillboard& billboard, uint32_t textureWidth,
    uint32_t textureHeight, ParticleInstance& instance);

struct ParticleMeshVertex
{
    math::Vec3 position;
    math::Vec3 normal;
    float u = 0.f, v = 0.f;
};

struct ParticleMeshData
{
    std::vector<ParticleMeshVertex> vertices;
    std::vector<uint32_t> indices;
};

// Ball with diameter 1.
[[nodiscard]] ParticleMeshData MakeParticleSphere();
// All parts of a mesh in one; empty when it has no triangles.
[[nodiscard]] ParticleMeshData MakeParticleMesh(const assets::MeshAsset& mesh);

// Bild fuer eine Partikel-Textur: RGBA8, Zeile fuer Zeile von oben.
struct ParticleImage
{
    uint32_t width  = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba;
    bool srgb = true;   // Farbbild (sRGB); false = lineare Daten
};

// Laedt das Bild zu einem Asset-Pfad; false = nicht ladbar (Partikel nutzen
// dann die weiche Scheibe, der Fehler wird einmal geloggt).
using ParticleTextureLoader = std::function<bool(const std::string& path, ParticleImage& out)>;

// Ein Draw: zusammenhaengende Vertices mit gleicher Mischung und Textur.
struct ParticleDrawBatch
{
    ParticleBlendMode blend = ParticleBlendMode::Alpha;
    bool        requiresTexture = false;
    bool        scene = false;     // soft edges or light: reads depth and lights of the scene
    std::string material;          // leer = eingebautes Aussehen
    std::vector<ParticleMaterialValue> materialValues;   // numbers of the emitter for its material
    std::string texture;           // leer = weiche Scheibe
    uint32_t    firstVertex = 0u;
    uint32_t    vertexCount = 0u;
    // Sphere and Model: instances instead of vertices.
    ParticleRenderMode mode = ParticleRenderMode::Image;
    std::string model;
    uint32_t    firstInstance = 0u;
    uint32_t    instanceCount = 0u;
};

// Camera as the images need it.
struct ParticleCamera
{
    math::Vec3 right{1.f, 0.f, 0.f};
    math::Vec3 up{0.f, 1.f, 0.f};
    math::Vec3 eye{};
    bool perspective = false;   // false: the same view direction everywhere, eye does not count
};

// Axes of an image in the world by its alignment, for BuildParticleQuad.
void ParticleImageAxes(const ParticleBillboard& billboard, const ParticleCamera& camera, math::Vec3& right, math::Vec3& up);

class ParticleRenderer final : public ParticleSizeSource
{
public:
    ParticleRenderer() = default;
    ~ParticleRenderer() override;

    ParticleRenderer(const ParticleRenderer&) = delete;
    ParticleRenderer& operator=(const ParticleRenderer&) = delete;

    void SetTextureLoader(ParticleTextureLoader loader);

    // Known once a particle with the file was submitted (models: prepared).
    [[nodiscard]] std::optional<float> TextureAspect(const std::string& path) const override;
    [[nodiscard]] std::optional<float> ModelRadius(const std::string& path) const override;

    // Materials of the emitters; without a source they are drawn without.
    void SetMaterialSource(std::unique_ptr<ParticleMaterialSource> source);

    // viewProjection inkl. Clip-Space-Anpassung des Devices; view fuer die
    // Kamera-Achsen der Billboards. projection (with the same adjustment) gives
    // the distances of the soft edges.
    void SetCamera(const math::Mat4& viewProjection, const math::Mat4& view,
                   const math::Mat4& projection = math::Mat4::Identity()) noexcept;
    void Submit(std::span<const ParticleBillboard> alpha,
                std::span<const ParticleBillboard> additive);
    void Clear() noexcept;

    // Nach Submit, vor dem Rendern (ausserhalb eines Render-Passes): laedt und
    // laedt hoch, was an Texturen fuer die anstehenden Batches fehlt.
    void Prepare(renderer::IDevice& device);

    [[nodiscard]] uint32_t PendingParticleCount() const noexcept;
    [[nodiscard]] bool HasPending() const noexcept { return PendingParticleCount() > 0u; }
    [[nodiscard]] std::vector<ParticleDrawBatch> PendingBatches() const;

    void Flush(const renderer::RGExecContext& execCtx);
    void OnDeviceShutdown() noexcept;
    [[nodiscard]] renderer::FramePipelinePassCallback MakeFrameCallback();

    // Also for models: why the material of an emitter is not shown as intended (file missing, shader
    // does not compile); empty = no problem or not used yet.
    [[nodiscard]] std::string MaterialError(const std::string& path) const;
    // Does the scene light particles with this material? Empty = not loaded or broken.
    [[nodiscard]] std::optional<bool> MaterialLit(const std::string& path) const;
    // Numbers of the material's own shader an emitter can set; empty = none or not loaded.
    [[nodiscard]] std::vector<ParticleMaterialValue> MaterialValues(const std::string& path) const;

private:
    static constexpr size_t kBlendModes = 4u;

    // Quads, or meshes by the sides they show.
    enum class Geometry : uint8_t { Quads, Outside, Inside, BothSides };
    static constexpr size_t kGeometries = 4u;

    // One fragment shader with its pipelines, created on first use.
    struct Program
    {
        ShaderHandle fragmentShader = ShaderHandle::Invalid();
        std::array<PipelineHandle, kBlendModes * kGeometries> pipelines{};
        bool failed = false;
    };
    // Built-in variants: scene inputs times {none, material, material with graph},
    // then the lit surface without and with graph.
    static constexpr size_t kBuiltinPrograms = 8u;

    struct Mesh
    {
        const assets::MeshAsset* source = nullptr;
        uint64_t revision = 0u;
        BufferHandle vertices = BufferHandle::Invalid();
        BufferHandle indices = BufferHandle::Invalid();
        uint32_t indexCount = 0u;   // 0 = not usable
        float radius = 0.f;         // farthest vertex from the origin
    };

    struct Material
    {
        bool loaded = false;       // usable; otherwise the emitter looks as without one
        bool graph = false;
        bool custom = false;       // program holds a working shader of its own
        bool ownImage = false;
        bool lit = false;          // the look depends on the light of the scene
        bool doubleSided = false;
        uint32_t checkIn = 0u;     // frames until the files are looked at again
        std::string error;
        std::vector<uint8_t> constants;
        std::vector<ParticleMaterialTexture> textures;
        std::vector<ParticleMaterialValue> values;   // numbers of the file its own shader reads
        // Custom shader.
        uint64_t shaderKey = 0u;   // source the program was built from, 0 = none
        Program program;
        renderer::ReflectedConstantBuffer layout;
        renderer::ReflectedTextureBindings bindings;
    };

    struct GpuResources
    {
        ShaderHandle vertexShader = ShaderHandle::Invalid();
        ShaderHandle meshVertexShader = ShaderHandle::Invalid();
        std::array<Program, kBuiltinPrograms> programs{};
        // Copies used this frame; owned by the rings below.
        BufferHandle vertexBuffer = BufferHandle::Invalid();
        BufferHandle constantsBuffer = BufferHandle::Invalid();
        BufferHandle instanceBuffer = BufferHandle::Invalid();
        renderer::FrameRingBuffer vertexBuffers;
        renderer::FrameRingBuffer constantsBuffers;
        renderer::FrameRingBuffer instanceBuffers;
        TextureHandle defaultTexture = TextureHandle::Invalid();   // weiche Scheibe
        TextureHandle premultipliedDisc = TextureHandle::Invalid();   // the same, color times opacity
        TextureHandle whiteTexture = TextureHandle::Invalid();
        // Own handle: a sampler slot is not a handle on every device. Lives as long as the device.
        uint32_t repeatSampler = UINT32_MAX;
        bool vertexShaderFailed = false;
        bool meshVertexShaderFailed = false;
    };

    void AppendQuads(std::span<const ParticleBillboard> billboards, bool additive);
    bool EnsureBuffers(renderer::IDevice& device, uint32_t requiredVertices, uint32_t requiredInstances, uint32_t constantBytes);
    bool EnsureVertexShader(renderer::IDevice& device, bool mesh);
    static void UploadMesh(renderer::IDevice& device, const ParticleMeshData& data, const char* name, Mesh& mesh);
    static void DestroyMesh(renderer::IDevice& device, Mesh& mesh) noexcept;
    void PrepareModel(renderer::IDevice& device, const std::string& path);
    bool EnsureDefaultTexture(renderer::IDevice& device);
    void PrepareMaterial(renderer::IDevice& device, const std::string& path, Material& material);
    void UpdateCustomProgram(renderer::IDevice& device, const ParticleMaterialData& data, Material& material);
    static void DestroyProgram(renderer::IDevice& device, Program& program) noexcept;
    // Pipeline for a batch; invalid when its shader does not compile.
    [[nodiscard]] PipelineHandle BuiltinPipeline(renderer::IDevice& device, size_t program, ParticleBlendMode blend, Geometry geometry);
    [[nodiscard]] PipelineHandle ProgramPipeline(renderer::IDevice& device, Program& program, ParticleBlendMode blend, Geometry geometry);
    void DestroyGpuResources(renderer::IDevice& device) noexcept;
    [[nodiscard]] TextureHandle ResolveTexture(const ParticleDrawBatch& batch, const Material* material) const;

    math::Mat4 m_viewProjection = math::Mat4::Identity();
    math::Vec4 m_depthParams{0.f, 0.f, 0.f, 1.f};
    ParticleCamera m_camera;
    std::vector<ParticleVertex> m_vertices;
    std::vector<ParticleInstance> m_instances;
    std::vector<ParticleDrawBatch> m_batches;
    ParticleTextureLoader m_loader;
    // Pfad -> GPU-Textur; Invalid = Laden fehlgeschlagen (nicht erneut versuchen).
    std::unordered_map<std::string, TextureHandle> m_textures;
    std::unordered_map<std::string, ParticleImage> m_images;
    std::unique_ptr<ParticleMaterialSource> m_materialSource;
    std::unordered_map<std::string, Material> m_materials;
    std::unordered_map<std::string, Mesh> m_models;
    std::vector<std::weak_ptr<const ParticleLook>> m_warnedLooks;
    GpuResources m_gpu{};
    renderer::IDevice* m_device = nullptr;
    mutable std::mutex m_mutex;
};

// Kompiliert alle eingebauten Varianten fuer ein Ziel ohne Device (fuer Tests).
[[nodiscard]] bool CompileParticleShaders(assets::ShaderTargetProfile target, std::string* error);

// Materials read through the asset pipeline, looked up per load.
[[nodiscard]] std::unique_ptr<ParticleMaterialSource> MakeAssetMaterialSource(
    const std::unique_ptr<assets::AssetPipeline>& pipeline, const assets::AssetRegistry& registry);

// Laedt ein Bild (Pfad relativ zum Asset-Root) ueber die Asset-Pipeline als
// RGBA8; false bei Ladefehler oder anderem Format (z. B. HDR).
[[nodiscard]] bool LoadParticleImage(assets::AssetPipeline& pipeline, const assets::AssetRegistry& registry,
                                     const std::string& path, ParticleImage& out);

// Erzeugt die weiche Scheibe (Standard-Textur) als RGBA8 size x size.
[[nodiscard]] ParticleImage MakeSoftDiscImage(uint32_t size);

// Registriert den Partikel-Pass; ohne Callback baut die Pipeline ihn nicht.
inline void AddParticleCallback(renderer::FramePipelineCallbacks& callbacks, ParticleRenderer& particles)
{
    callbacks.Register(kParticleFrameExecutor, particles.MakeFrameCallback());
}

} // namespace engine::particles
