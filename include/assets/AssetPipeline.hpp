#pragma once
#include "assets/AssetImporter.hpp"
#include "assets/AssetRegistry.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine {
class Scene;
}

namespace engine::ecs {
class World;
}

namespace engine::platform {
class IFilesystem;
class StdFilesystem;
}

namespace engine::renderer {
class IDevice;
}

namespace engine::jobs {
class JobSystem;
}

namespace engine::assets {

class AssetPipeline
{
public:
    // AssetPipeline ist bewusst eine engine-runtime-nahe Schicht:
    // Sie verbindet Asset-Registry, Dateisystem, Shader-Compile-Pfad und
    // optionalen GPU-Upload. Sie ist kein minimaler Core-Mechanismus.
    struct SceneDirectiveContext
    {
        ecs::World& world;
        EntityID entity = NULL_ENTITY;
        AssetPipeline& pipeline;
    };

    using SceneDirectiveHandler = std::function<bool(const std::string& directive,
                                                     const std::vector<std::string>& parts,
                                                     const SceneDirectiveContext& context)>;

    // fs: optionaler IFilesystem - bei nullptr wird intern StdFilesystem verwendet.
    // Für Tests: NullFilesystem injizieren → kein echtes Dateisystem nötig.
    AssetPipeline(AssetRegistry& registry,
                  renderer::IDevice* device = nullptr,
                  platform::IFilesystem* fs = nullptr);
    ~AssetPipeline();

    // Worker pool of the engine for CPU work that can run in parallel (shader
    // caches). Not owned; it has to outlive the pipeline or be reset to nullptr.
    // Without a running pool that work runs on the calling thread.
    void SetJobSystem(jobs::JobSystem* jobSystem) noexcept { m_jobSystem = jobSystem; }

    void SetAssetRoot(const std::filesystem::path& root);
    // An exported content tree may coexist with the editor source tree during readback tests.
    void SetExportRoot(const std::filesystem::path& root, bool gpuTextures) {
        m_exportRoot = root;
        m_gpuTexturesEnabled = gpuTextures;
    }
    [[nodiscard]] const std::filesystem::path& GetAssetRoot() const noexcept { return m_assetRoot; }
    // Pfad relativ zum Asset-Root (mit '/'), wenn er darunter liegt; sonst unveraendert.
    [[nodiscard]] std::string ToAssetRelative(const std::filesystem::path& path) const;

    // Registriert einen Importer für bestimmte Dateiendungen (z.B. GltfImporter für .gltf/.glb).
    // Der Aufrufer muss das Format nicht kennen — ImportBundle() wählt automatisch.
    void RegisterMeshImporter(std::unique_ptr<IAssetImporter> importer);

    // Importiert eine 3D-Asset-Datei über den passenden registrierten Importer.
    // Format-agnostisch: .glb, .fbx, .obj, .usd — alles was einen Importer hat.
    // Gibt bundle.Ok()==false zurück wenn kein Importer registriert ist.
    [[nodiscard]] ImportedAssetBundle ImportBundle(const std::string& path);
    // True if a registered importer handles the extension of the resolved path
    // (the same test ImportBundle uses to pick an importer).
    [[nodiscard]] bool HasMeshImporterFor(const std::string& path) const;

    [[nodiscard]] MeshHandle LoadMesh(const std::string& path);
    [[nodiscard]] TextureHandle LoadTexture(const std::string& path, TextureLoadRole role = TextureLoadRole::Auto);
    [[nodiscard]] ShaderHandle LoadShader(const std::string& path, ShaderStage fallbackStage = ShaderStage::Vertex);
    [[nodiscard]] MaterialHandle LoadMaterial(const std::string& path);
    [[nodiscard]] MaterialHandle LoadMaterialSource(const std::string& source);
    bool LoadScene(const std::string& path, Scene& scene);

    void RegisterSceneDirectiveHandler(SceneDirectiveHandler handler);
    void ClearSceneDirectiveHandlers() { m_sceneDirectiveHandlers.clear(); }

    void PollHotReload();
    bool BuildShaderCache(ShaderHandle handle, ShaderTargetProfile target);
    void BuildPendingShaderCaches();
    void UploadPendingGpuAssets();

    // Time spent loading textures since the last ResetTextureLoadTimings(), split
    // by stage. Diagnostics only (e.g. the editor's project-load log).
    struct TextureLoadTimings
    {
        double readMs = 0.0;    // file bytes from disk
        double decodeMs = 0.0;  // PNG/JPG/HDR decode
        double processMs = 0.0; // format conversion and mip chain
        double uploadMs = 0.0;  // GPU texture creation and upload
    };
    [[nodiscard]] const TextureLoadTimings& GetTextureLoadTimings() const noexcept { return m_textureLoadTimings; }
    void ResetTextureLoadTimings() noexcept { m_textureLoadTimings = {}; }

    // Reads, decodes and processes texture files on the job pool, a few at a time,
    // so that a later LoadTexture of the same file and role only takes the result
    // and uploads it on the calling thread. The workers never touch the device.
    // Does nothing without a parallel pool. Results nobody takes stay in memory
    // until CancelTexturePrefetch().
    void PrefetchTextures(const std::vector<std::string>& paths, TextureLoadRole role = TextureLoadRole::Auto);
    // True while a prefetch of this file and role is queued or running.
    [[nodiscard]] bool IsTexturePrefetchPending(const std::string& path,
                                                TextureLoadRole role = TextureLoadRole::Auto) const;
    // Drops queued prefetches and results not yet taken; running ones finish and
    // are dropped too.
    void CancelTexturePrefetch();
    // Time the workers spent on prefetches (read, decode, process), summed over
    // all workers since the last CancelTexturePrefetch().
    [[nodiscard]] TextureLoadTimings GetTexturePrefetchTimings() const;

    [[nodiscard]] TextureHandle GetGpuTexture(TextureHandle handle) const noexcept;
    [[nodiscard]] ShaderHandle GetGpuShader(ShaderHandle handle) const noexcept;

private:
    AssetRegistry& m_registry;
    renderer::IDevice* m_device = nullptr;
    platform::IFilesystem* m_fs = nullptr;
    jobs::JobSystem* m_jobSystem = nullptr;
    std::unique_ptr<platform::StdFilesystem> m_ownedFs; // Fallback wenn kein IFilesystem injiziert wurde
    std::filesystem::path m_assetRoot;

    std::vector<std::unique_ptr<IAssetImporter>> m_meshImporters;

    std::filesystem::path m_exportRoot;
    bool m_gpuTexturesEnabled = false;
    std::unordered_map<TextureHandle, TextureHandle> m_gpuTextures;
    std::vector<TextureHandle>                      m_retiredGpuTextures;
    TextureLoadTimings                              m_textureLoadTimings;
    struct TexturePrefetch;
    std::shared_ptr<TexturePrefetch>                m_texturePrefetch;
    std::unordered_map<ShaderHandle, ShaderHandle> m_gpuShaders;

    std::filesystem::path Resolve(const std::string& path) const;

    std::vector<SceneDirectiveHandler> m_sceneDirectiveHandlers;

    bool ReloadMesh(MeshHandle handle, const std::filesystem::path& path);
    bool ReloadTexture(TextureHandle handle, const std::filesystem::path& path);
    // Moves a finished prefetch of this file and role into out (waits if it is
    // running). False if there is none or the file changed since; then the
    // caller loads it itself. imported tells whether the prefetch succeeded.
    [[nodiscard]] bool TakePrefetchedTexture(const std::filesystem::path& path, TextureLoadRole role,
                                             TextureAsset& out, bool& imported);
    bool ReloadShader(ShaderHandle handle, const std::filesystem::path& path, ShaderStage fallbackStage);
    static ShaderSourceLanguage InferShaderLanguage(const std::filesystem::path& path, const std::string& source);
    bool ReloadMaterial(MaterialHandle handle, const std::filesystem::path& path);
    bool ParseMaterialSource(MaterialHandle handle, const std::string& source, const std::filesystem::path& path);

    // Lädt die Textur unter ref.path (falls nicht leer), setzt die richtige
    // TextureMetadata für den jeweiligen PBR-Slot und speichert den Handle in ref.texture.
    void ResolveTextureRef(MaterialTextureRef& ref,
                           ColorSpace colorSpace,
                           TextureSemantic semantic,
                           NormalEncoding normalEncoding);
};

}
