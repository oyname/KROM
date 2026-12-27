#include "platform/AssetMetrics.hpp"
#include "platform/AssetFile.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/BuiltinMeshes.hpp"
#include "assets/TextureMips.hpp"
#include "assets/KMeshSerializer.hpp"
#include "assets/MeshTangents.hpp"
#include "assets/MeshletBuilder.hpp"
#include "assets/KMeshFormat.hpp"
#include "assets/TextureImporter.hpp"
#include "assets/PreparedTexture.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "jobs/JobSystem.hpp"
#include "platform/StdFilesystem.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/TextureFormatUtils.hpp"
#include "scene/Scene.hpp"
#include <sstream>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <exception>
#include <memory>
#include <vector>

namespace engine::assets {
    namespace fs = std::filesystem;
    using namespace engine::renderer;

    namespace {
        // Adds the time since construction to a TextureLoadTimings field.
        struct StageTimer
        {
            double& target;
            std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            ~StageTimer()
            {
                target += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            }
        };

        // Texture file -> TextureAsset (read, decode, conversion, mip chain).
        // CPU only, so the prefetch workers run it as well.
        bool ImportTextureFile(platform::IFilesystem& filesystem, const fs::path& path, TextureLoadRole role,
                               TextureAsset& out, AssetPipeline::TextureLoadTimings& timings)
        {
            TextureImportRequest request{};
            request.sourcePath = path;
            request.role = role;
            {
                const StageTimer timer{timings.readMs};
                bool read = false;
                if (path.extension() == ".tex")
                {
                    std::string source;
                    read = filesystem.ReadText(PathToUtf8(path).c_str(), source);
                    request.fileBytes.assign(source.begin(), source.end());
                }
                else
                {
                    read = filesystem.ReadFile(PathToUtf8(path).c_str(), request.fileBytes);
                }
                if (!read)
                {
                    Debug::LogError("AssetPipeline: failed to read texture file '%s'", PathToUtf8(path).c_str());
                    return false;
                }
            }

            if (path.extension() == ".tex")
            {
                const StageTimer timer{timings.processMs};
                return TextureImporter::Import(request, out);
            }
            // Decode and processing separately, only to time them apart.
            DecodedImage decoded;
            {
                const StageTimer timer{timings.decodeMs};
                if (!ImageDecoder::DecodeFromMemory(request.fileBytes.data(), request.fileBytes.size(), decoded))
                {
                    Debug::LogError("TextureImporter: image decode failed for '%s'", PathToUtf8(path.filename()).c_str());
                    return false;
                }
            }
            const StageTimer timer{timings.processMs};
            return TextureImporter::ImportDecodedImage(request, decoded, out);
        }
    }
    using engine::math::Vec3;
    using engine::math::Vec4;

    static std::string Trim(const std::string& s)
    {
        const auto b = s.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) return {};
        const auto e = s.find_last_not_of(" \t\r\n");
        return s.substr(b, e - b + 1);
    }

    static std::vector<std::string> SplitWs(const std::string& s)
    {
        std::istringstream iss(s);
        std::vector<std::string> parts;
        std::string p;
        while (iss >> p) parts.push_back(p);
        return parts;
    }

    static bool HasAnySuffix(const std::string& value, std::initializer_list<const char*> suffixes)
    {
        for (const char* suffix : suffixes)
        {
            const size_t suffixLen = std::char_traits<char>::length(suffix);
            if (value.size() >= suffixLen && value.compare(value.size() - suffixLen, suffixLen, suffix) == 0)
                return true;
        }
        return false;
    }

    static ShaderStage InferShaderStage(const fs::path& path, ShaderStage fallback)
    {
        const std::string filename = PathToUtf8(path.filename());
        if (HasAnySuffix(filename, {".vs.hlsl", ".vs.glsl", ".vert", ".vs", ".hlslvs"})) return ShaderStage::Vertex;
        if (HasAnySuffix(filename, {".ps.hlsl", ".fs.glsl", ".frag", ".fs", ".ps", ".hlslps"})) return ShaderStage::Fragment;
        if (HasAnySuffix(filename, {".cs.hlsl", ".cs.glsl", ".comp", ".cs"})) return ShaderStage::Compute;
        return fallback;
    }

    static ShaderSourceLanguage InferLanguageFromExt(const fs::path& path)
    {
        const std::string filename = PathToUtf8(path.filename());
        const auto ext = PathToUtf8(path.extension());
        if (HasAnySuffix(filename, {".hlsl", ".vs.hlsl", ".ps.hlsl", ".cs.hlsl", ".hlslvs", ".hlslps", ".vs", ".ps", ".cs"}))
            return ShaderSourceLanguage::HLSL;
        if (HasAnySuffix(filename, {".glsl", ".vs.glsl", ".fs.glsl", ".cs.glsl", ".vert", ".frag", ".comp"}))
            return ShaderSourceLanguage::GLSL;
        if (ext == ".wgsl")
            return ShaderSourceLanguage::WGSL;
        return ShaderSourceLanguage::Unknown;
    }

    static Format ToFormat(TextureFormat f, bool srgb)
    {
        switch (f)
        {
        case TextureFormat::RGBA8_SRGB: return Format::RGBA8_UNORM_SRGB;
        case TextureFormat::RGBA8_UNORM: return srgb ? Format::RGBA8_UNORM_SRGB : Format::RGBA8_UNORM;
        case TextureFormat::R8_UNORM: return Format::R8_UNORM;
        case TextureFormat::RG8_UNORM: return Format::RG8_UNORM;
        case TextureFormat::RGBA16F: return Format::RGBA16_FLOAT;
        case TextureFormat::R11G11B10F: return Format::R11G11B10_FLOAT;
        case TextureFormat::DEPTH24_STENCIL8: return Format::D24_UNORM_S8_UINT;
        case TextureFormat::DEPTH32F: return Format::D32_FLOAT;
        case TextureFormat::BC1: return srgb ? Format::BC1_UNORM_SRGB : Format::BC1_UNORM;
        case TextureFormat::BC3: return srgb ? Format::BC3_UNORM_SRGB : Format::BC3_UNORM;
        case TextureFormat::BC4: return Format::BC4_UNORM;
        case TextureFormat::BC5: return Format::BC5_UNORM;
        case TextureFormat::BC7: return srgb ? Format::BC7_UNORM_SRGB : Format::BC7_UNORM;
        default: return Format::Unknown;
        }
    }


    static size_t ComputeTotalTextureByteSize(const TextureAsset& asset)
    {
        size_t total = 0u;
        for (uint32_t arrayLayer = 0u; arrayLayer < std::max(1u, asset.arraySize); ++arrayLayer)
        {
            for (uint32_t mip = 0u; mip < std::max(1u, asset.mipLevels); ++mip)
            {
                const auto layout = ComputeTextureUploadLayout(
                    asset.format,
                    std::max(1u, asset.width >> mip),
                    std::max(1u, asset.height >> mip),
                    std::max(1u, asset.depth >> mip));
                total += static_cast<size_t>(layout.byteSize);
            }
        }
        return total;
    }

    static ShaderStageMask ToStageMask(ShaderStage s)
    {
        switch (s)
        {
        case ShaderStage::Vertex: return ShaderStageMask::Vertex;
        case ShaderStage::Fragment: return ShaderStageMask::Fragment;
        case ShaderStage::Compute: return ShaderStageMask::Compute;
        case ShaderStage::Geometry: return ShaderStageMask::Geometry;
        case ShaderStage::Hull: return ShaderStageMask::Hull;
        case ShaderStage::Domain: return ShaderStageMask::Domain;
        case ShaderStage::Task: return ShaderStageMask::Task;
        case ShaderStage::Mesh: return ShaderStageMask::Mesh;
        default: return ShaderStageMask::Vertex;
        }
    }

    ShaderSourceLanguage AssetPipeline::InferShaderLanguage(const fs::path& path, const std::string& source)
    {
        ShaderSourceLanguage language = InferLanguageFromExt(path);
        if (language != ShaderSourceLanguage::Unknown)
            return language;

        if (source.find("SV_Position") != std::string::npos || source.find("cbuffer") != std::string::npos)
            return ShaderSourceLanguage::HLSL;
        if (source.find("gl_Position") != std::string::npos || source.find("#version") != std::string::npos)
            return ShaderSourceLanguage::GLSL;
        if (source.find("@vertex") != std::string::npos || source.find("@fragment") != std::string::npos)
            return ShaderSourceLanguage::WGSL;
        return ShaderSourceLanguage::Unknown;
    }

    // Prefetch state, shared with the worker jobs so a job that finishes after
    // CancelTexturePrefetch() still has somewhere to drop its result.
    struct AssetPipeline::TexturePrefetch
    {
        enum class State : uint8_t { Queued, Running, Done };
        struct Entry
        {
            State state = State::Queued;
            fs::path path;
            TextureLoadRole role = TextureLoadRole::Auto;
            uint64_t timestamp = 0ull;
            bool imported = false;
            TextureAsset texture;
        };

        mutable std::mutex mutex;
        std::condition_variable changed;
        std::unordered_map<std::string, Entry> entries;
        std::deque<std::string> queue;
        uint32_t workers = 0u;      // dispatched worker jobs not yet returned
        bool shuttingDown = false;
        TextureLoadTimings timings; // summed over the workers

        [[nodiscard]] static std::string Key(const fs::path& resolved, TextureLoadRole role)
        {
            std::string key = PathToGenericUtf8(resolved.lexically_normal());
            key.push_back('\0');
            key.push_back(static_cast<char>('0' + static_cast<int>(role)));
            return key;
        }

        // One worker job: takes queued files until none are left.
        void Work(platform::IFilesystem& filesystem)
        {
            for (;;)
            {
                std::string key;
                fs::path path;
                TextureLoadRole role = TextureLoadRole::Auto;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    while (!shuttingDown && key.empty() && !queue.empty())
                    {
                        std::string next = std::move(queue.front());
                        queue.pop_front();
                        const auto it = entries.find(next);
                        if (it == entries.end() || it->second.state != State::Queued)
                            continue; // taken by the main thread or cancelled
                        it->second.state = State::Running;
                        path = it->second.path;
                        role = it->second.role;
                        key = std::move(next);
                    }
                    if (key.empty())
                    {
                        --workers;
                        changed.notify_all();
                        return;
                    }
                }

                const auto stats = filesystem.GetFileStats(PathToUtf8(path).c_str());
                TextureAsset texture;
                TextureLoadTimings jobTimings;
                const bool imported = ImportTextureFile(filesystem, path, role, texture, jobTimings);

                std::lock_guard<std::mutex> lock(mutex);
                timings.readMs += jobTimings.readMs;
                timings.decodeMs += jobTimings.decodeMs;
                timings.processMs += jobTimings.processMs;
                const auto it = entries.find(key);
                if (it != entries.end() && it->second.state == State::Running)
                {
                    it->second.state = State::Done;
                    it->second.imported = imported;
                    it->second.timestamp = stats.exists ? stats.lastModifiedTimestamp : 0ull;
                    it->second.texture = std::move(texture);
                }
                changed.notify_all();
            }
        }
    };

    AssetPipeline::AssetPipeline(AssetRegistry& registry, IDevice* device, platform::IFilesystem* fs)
        : m_registry(registry), m_device(device)
    {
        if (fs)
        {
            m_fs = fs;
        }
        else
        {
            m_ownedFs = std::make_unique<platform::StdFilesystem>();
            m_fs = m_ownedFs.get();
        }
    }

    AssetPipeline::~AssetPipeline()
    {
        // Prefetch jobs read through m_fs: let the running ones finish first.
        if (m_texturePrefetch)
        {
            std::unique_lock<std::mutex> lock(m_texturePrefetch->mutex);
            m_texturePrefetch->shuttingDown = true;
            m_texturePrefetch->queue.clear();
            m_texturePrefetch->changed.wait(lock, [&] { return m_texturePrefetch->workers == 0u; });
        }

        if (!m_device)
            return;

        for (auto& [_, tex] : m_gpuTextures)
            if (tex.IsValid())
            {
                m_registry.ForgetGpuTexture(tex);
                m_device->DestroyTexture(tex);
            }
        m_gpuTextures.clear();

        for (TextureHandle tex : m_retiredGpuTextures)
            if (tex.IsValid())
            {
                m_registry.ForgetGpuTexture(tex);
                m_device->DestroyTexture(tex);
            }
        m_retiredGpuTextures.clear();
    }

    void AssetPipeline::RegisterMeshImporter(std::unique_ptr<IAssetImporter> importer)
    {
        if (importer)
            m_meshImporters.push_back(std::move(importer));
    }

    ImportedAssetBundle AssetPipeline::ImportBundle(const std::string& path)
    {
        const auto resolved = Resolve(path);
        const std::string ext = PathToUtf8(resolved.extension());

        for (auto& importer : m_meshImporters)
        {
            if (!importer->CanImport(ext))
                continue;
            const std::string resolvedStr = PathToUtf8(resolved);
            ImportedAssetBundle bundle = importer->Import(resolvedStr);
            if (!bundle.Ok())
            {
                Debug::LogError("AssetPipeline::ImportBundle: '%s' Fehler: %s",
                    resolvedStr.c_str(), bundle.error.c_str());
                return bundle;
            }

            // Importer benennen Assets nach dem aufgeloesten Dateipfad. Daraus werden
            // Registry-Schluessel und Szenen-Referenzen ("model.glb#mesh/0") — deshalb
            // den Pfad relativ zum Asset-Root machen, sonst stehen absolute Pfade des
            // Entwickler-PCs in Szenen und exportierte Spiele finden die Modelle nicht.
            const std::string logical = ToAssetRelative(resolved);
            auto relabel = [&](std::string& assetPath) {
                if (assetPath == resolvedStr)
                    assetPath = logical;
            };
            for (MeshAsset& mesh : bundle.meshes)          relabel(mesh.path);
            for (MaterialAsset& material : bundle.materials) relabel(material.path);
            for (SkeletonAsset& skeleton : bundle.skeletons) relabel(skeleton.path);
            for (AnimationClip& clip : bundle.animations)  relabel(clip.path);
            // Meshlets as on every other load path (ReloadMesh, .kmesh): scenes
            // register the meshes of a bundle ("model.glb#mesh/0") from here.
            for (MeshAsset& mesh : bundle.meshes)
                EnsureMeshlets(mesh.submeshes);
            return bundle;
        }

        ImportedAssetBundle empty;
        empty.error = "Kein Importer registriert fuer Endung '" + ext +
                      "' (Datei: " + PathToUtf8(resolved) + ")";
        return empty;
    }

    bool AssetPipeline::HasMeshImporterFor(const std::string& path) const
    {
        const std::string ext = PathToUtf8(Resolve(path).extension());
        for (const auto& importer : m_meshImporters)
        {
            if (importer->CanImport(ext))
                return true;
        }
        return false;
    }

    void AssetPipeline::RegisterSceneDirectiveHandler(SceneDirectiveHandler handler)
    {
        if (handler)
            m_sceneDirectiveHandlers.push_back(std::move(handler));
    }

    void AssetPipeline::SetAssetRoot(const fs::path& root)
    {
        m_assetRoot = root;
    }

    fs::path AssetPipeline::Resolve(const std::string& path) const
    {
        fs::path p = PathFromUtf8(path);
        if (!m_exportRoot.empty())
        {
            const auto rel = PathFromUtf8(ToAssetRelative(p)).lexically_normal();
            if (!rel.empty() && rel.is_relative() && *rel.begin() != "..")
            {
                const auto candidate = m_exportRoot / rel;
                if (m_fs->FileExists(PathToUtf8(candidate).c_str())) return candidate;
            }
        }
        if (p.is_absolute() || m_assetRoot.empty()) return p;
        return m_assetRoot / p;
    }

    std::string AssetPipeline::ToAssetRelative(const fs::path& path) const
    {
        if (!path.is_absolute() || m_assetRoot.empty())
            return PathToGenericUtf8(path);
        std::error_code ec;
        const fs::path root = fs::weakly_canonical(m_assetRoot, ec);
        const fs::path full = fs::weakly_canonical(path, ec);
        if (ec)
            return PathToUtf8(path);
        const fs::path rel = full.lexically_relative(root);
        if (rel.empty() || rel.is_absolute() || *rel.begin() == "..")
            return PathToUtf8(path);
        return PathToGenericUtf8(rel);
    }

    MeshHandle AssetPipeline::LoadMesh(const std::string& path)
    {
        auto asset = std::make_unique<MeshAsset>();
        const MeshHandle h = m_registry.GetOrAddMesh(path, std::move(asset));
        if (IsBuiltinMeshPath(path))
        {
            // No file behind it: made once.
            if (auto* mesh = m_registry.meshes.Get(h); mesh && mesh->state != AssetState::Loaded)
            {
                if (MakeBuiltinMesh(path, *mesh))
                    EnsureMeshlets(mesh->submeshes);
                else
                {
                    mesh->state = AssetState::Failed;
                    Debug::LogError("AssetPipeline: unknown built-in mesh '%s'", path.c_str());
                }
            }
            return h;
        }
        ReloadMesh(h, Resolve(path));
        return h;
    }

    TextureHandle AssetPipeline::LoadTexture(const std::string& path, TextureLoadRole role)
    {
        // One entry per file and role, whatever form the caller uses: the asset
        // browser passes absolute paths, materials paths relative to the asset
        // root. With the path as given, opening a project decoded every texture a
        // material uses twice (seconds per 4K texture).
        const std::string fileKey = ToAssetRelative(PathFromUtf8(path));
        // A file can be sampled as color and as linear data in the same material.
        const auto keyFor = [&](TextureLoadRole r) {
            std::string key = fileKey;
            if (r != TextureLoadRole::Auto)
            {
                key.push_back('\0');
                key.push_back(r == TextureLoadRole::NormalMap ? 'n' : 'd');
            }
            return key;
        };

        auto asset = std::make_unique<TextureAsset>();
        asset->loadRole = role;
        const TextureHandle h = m_registry.GetOrAddTexture(keyFor(role), std::move(asset));
        const auto resolved = Resolve(path);
        const auto stats = m_fs->GetFileStats(PathToUtf8(resolved).c_str());
        if (auto* existing = m_registry.textures.Get(h))
        {
            if (existing->path != path)
                existing->path = path;
            if (existing->state == AssetState::Loaded &&
                stats.exists &&
                existing->lastModifiedTimestamp != 0ull &&
                existing->lastModifiedTimestamp == stats.lastModifiedTimestamp)
            {
                return h;
            }
        }

        // The same file already loaded for another role: its top mip level is the
        // decoded image, so only the role's metadata and mip chain are built anew.
        const auto reuseDecoded = [&](TextureHandle from) {
            const TextureAsset* source = m_registry.textures.Get(from);
            if (!source || !stats.exists || resolved.extension() == ".tex" ||
                source->state != AssetState::Loaded ||
                source->format != TextureFormat::RGBA8_UNORM ||
                source->lastModifiedTimestamp == 0ull ||
                source->lastModifiedTimestamp != stats.lastModifiedTimestamp)
                return false;
            const size_t baseBytes = static_cast<size_t>(source->width) * source->height * 4u;
            if (baseBytes == 0u || source->pixelData.size() < baseBytes)
                return false;

            DecodedImage image;
            image.width = source->width;
            image.height = source->height;
            image.format = DecodedImageFormat::RGBA8;
            image.bytes.assign(source->pixelData.begin(), source->pixelData.begin() + static_cast<std::ptrdiff_t>(baseBytes));

            TextureAsset* target = m_registry.textures.Get(h);
            if (!target)
                return false;
            TextureImportRequest request{};
            request.sourcePath = resolved;
            request.role = target->loadRole;
            TextureAsset loaded;
            {
                const StageTimer timer{m_textureLoadTimings.processMs};
                if (!TextureImporter::ImportDecodedImage(request, image, loaded))
                    return false;
            }
            loaded.path = target->path;
            loaded.loadRole = target->loadRole;
            loaded.debugName = PathToUtf8(resolved.filename());
            loaded.state = AssetState::Loaded;
            loaded.lastModifiedTimestamp = stats.lastModifiedTimestamp;
            loaded.gpuStatus.dirty = true;
            loaded.gpuStatus.uploaded = false;
            m_registry.KeepReplacedTexture(h);
            *target = std::move(loaded);
            return true;
        };
        for (const TextureLoadRole other : {TextureLoadRole::Auto, TextureLoadRole::NormalMap, TextureLoadRole::LinearData})
        {
            if (other == role)
                continue;
            if (const TextureHandle sibling = m_registry.FindTextureByPath(keyFor(other));
                sibling.IsValid() && reuseDecoded(sibling))
                return h;
        }

        if (!ReloadTexture(h, resolved))
            return TextureHandle::Invalid();
        return h;
    }

    ShaderHandle AssetPipeline::LoadShader(const std::string& path, ShaderStage fallbackStage)
    {
        auto asset = std::make_unique<ShaderAsset>();
        const ShaderHandle h = m_registry.GetOrAddShader(path, std::move(asset));
        if (!ReloadShader(h, Resolve(path), fallbackStage))
            return ShaderHandle::Invalid();
        return h;
    }

    MaterialHandle AssetPipeline::LoadMaterial(const std::string& path)
    {
        auto asset = std::make_unique<MaterialAsset>();
        const MaterialHandle h = m_registry.GetOrAddMaterial(path, std::move(asset));
        if (auto* existing = m_registry.materials.Get(h))
        {
            const auto resolved = Resolve(path);
            const auto stats = m_fs->GetFileStats(PathToUtf8(resolved).c_str());
            if (existing->state == AssetState::Loaded &&
                stats.exists &&
                existing->lastModifiedTimestamp != 0ull &&
                existing->lastModifiedTimestamp == stats.lastModifiedTimestamp)
            {
                return h;
            }
        }
        ReloadMaterial(h, Resolve(path));
        return h;
    }

    bool AssetPipeline::ReloadMesh(MeshHandle handle, const fs::path& path)
    {
        auto* mesh = m_registry.meshes.Get(handle);
        if (!mesh) return false;

        // .kmesh cache check: skip for files that are already .kmesh
        const std::string ext = PathToUtf8(path.extension());
        if (ext == ".kmesh")
        {
            std::vector<SubMeshData> cached;
            if (KMeshTryLoad(path, cached))
            {
                MeshAsset loaded;
                loaded.path                   = mesh->path;
                loaded.debugName              = PathToUtf8(path.filename());
                loaded.state                  = AssetState::Loaded;
                const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
                if (stats.exists) loaded.lastModifiedTimestamp = stats.lastModifiedTimestamp;
                loaded.submeshes              = std::move(cached);
                EnsureMeshlets(loaded.submeshes);
                loaded.gpuStatus.dirty        = true;
                loaded.gpuStatus.uploaded     = false;
                *mesh = std::move(loaded);
                m_registry.NotifyMeshReloaded(handle);
                return true;
            }
            mesh->state = AssetState::Failed;
            return false;
        }

        {
            const fs::path cachePath = KMeshCachePath(path);
            const auto srcStats   = m_fs->GetFileStats(PathToUtf8(path).c_str());
            const auto cacheStats = m_fs->GetFileStats(PathToUtf8(cachePath).c_str());
            if (!platform::IsPackedPath(path) && srcStats.exists && cacheStats.exists
                && cacheStats.lastModifiedTimestamp >= srcStats.lastModifiedTimestamp)
            {
                std::vector<SubMeshData> cached;
                uint32_t cachedVersion = 0u;
                if (KMeshTryLoad(cachePath, cached, &cachedVersion))
                {
                    MeshAsset loaded;
                    loaded.path                   = mesh->path;
                    loaded.debugName              = PathToUtf8(path.filename());
                    loaded.state                  = AssetState::Loaded;
                    loaded.lastModifiedTimestamp  = srcStats.lastModifiedTimestamp;
                    loaded.submeshes              = std::move(cached);
                    const uint32_t withMeshlets   = EnsureMeshlets(loaded.submeshes);
                    loaded.gpuStatus.dirty        = true;
                    loaded.gpuStatus.uploaded     = false;
                    *mesh = std::move(loaded);
                    m_registry.NotifyMeshReloaded(handle);

                    // Veralteten Cache (v1, ohne Meshlets) einmalig auf die aktuelle Version heben.
                    if (cachedVersion < kKMeshVersion && withMeshlets > 0u)
                        KMeshSave(cachePath, mesh->submeshes);
                    return true;
                }
                // Cache invalid — fall through to full import
            }
        }

        for (auto& importer : m_meshImporters)
        {
            if (!importer->CanImport(ext))
                continue;

            ImportedAssetBundle bundle = importer->Import(PathToUtf8(path));
            if (!bundle.Ok())
            {
                Debug::LogError("AssetPipeline: import failed for '%s': %s",
                    PathToUtf8(path).c_str(), bundle.error.c_str());
                mesh->state = AssetState::Failed;
                return false;
            }
            if (bundle.meshes.empty())
            {
                Debug::LogError("AssetPipeline: '%s' contains no meshes", PathToUtf8(path).c_str());
                mesh->state = AssetState::Failed;
                return false;
            }

            MeshAsset loaded;
            loaded.path      = mesh->path;
            loaded.debugName = PathToUtf8(path.filename());
            loaded.state     = AssetState::Loaded;
            const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
            if (stats.exists) loaded.lastModifiedTimestamp = stats.lastModifiedTimestamp;

            for (MeshAsset& src : bundle.meshes)
                for (SubMeshData& sm : src.submeshes)
                    loaded.submeshes.push_back(std::move(sm));
            EnsureMeshlets(loaded.submeshes);

            const std::string materialBasePath = PathToUtf8(path.lexically_normal());
            std::vector<MaterialHandle> materialHandles;
            materialHandles.reserve(bundle.materials.size());
            for (size_t mi = 0; mi < bundle.materials.size(); ++mi)
            {
                auto material = std::make_unique<MaterialAsset>(std::move(bundle.materials[mi]));
                material->path = materialBasePath + "#material/" + std::to_string(mi);
                if (material->debugName.empty())
                    material->debugName = PathToUtf8(path.stem()) + "_mat_" + std::to_string(mi);
                material->state = AssetState::Loaded;
                material->gpuStatus.dirty = true;
                material->gpuStatus.uploaded = false;

                const std::string materialPath = material->path;
                const MaterialHandle mh =
                    m_registry.GetOrAddMaterial(materialPath, std::move(material));
                materialHandles.push_back(mh);

                // Textur-Referenzen auflösen und Slot-spezifische Metadata setzen.
                auto* mat = m_registry.materials.Get(mh);
                if (mat)
                {
                    ResolveTextureRef(mat->baseColorTexture,
                        ColorSpace::SRGB,   TextureSemantic::Color,  NormalEncoding::None);
                    ResolveTextureRef(mat->emissiveTexture,
                        ColorSpace::SRGB,   TextureSemantic::Color,  NormalEncoding::None);
                    ResolveTextureRef(mat->metallicRoughnessTexture,
                        ColorSpace::Linear, TextureSemantic::Data,   NormalEncoding::None);
                    ResolveTextureRef(mat->occlusionTexture,
                        ColorSpace::Linear, TextureSemantic::Data,   NormalEncoding::None);
                    ResolveTextureRef(mat->normalTexture,
                        ColorSpace::Linear, TextureSemantic::Normal, NormalEncoding::RGB);
                }
            }

            loaded.materialHandles    = std::move(materialHandles);
            loaded.gpuStatus.dirty    = true;
            loaded.gpuStatus.uploaded = false;
            *mesh = std::move(loaded);
            m_registry.NotifyMeshReloaded(handle);

            if (ext != ".kmesh")
                KMeshSave(KMeshCachePath(path), mesh->submeshes);

            return true;
        }

        std::string source;
        if (!m_fs->ReadText(PathToUtf8(path).c_str(), source))
        {
            mesh->state = AssetState::Failed; return false;
        }

        MeshAsset loaded;
        loaded.path = mesh->path;
        loaded.debugName = PathToUtf8(path.filename());
        loaded.state = AssetState::Loaded;
        const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
        if (stats.exists) loaded.lastModifiedTimestamp = stats.lastModifiedTimestamp;

        SubMeshData sm;
        std::istringstream in(source);
        std::string line;
        while (std::getline(in, line))
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#') continue;
            auto parts = SplitWs(line);
            if (parts.empty()) continue;
            if (parts[0] == "v" && parts.size() >= 4)
            {
                sm.positions.push_back(std::stof(parts[1]));
                sm.positions.push_back(std::stof(parts[2]));
                sm.positions.push_back(std::stof(parts[3]));
            }
            else if (parts[0] == "vt" && parts.size() >= 3)
            {
                sm.uvs.push_back(std::stof(parts[1]));
                sm.uvs.push_back(std::stof(parts[2]));
            }
            else if (parts[0] == "vn" && parts.size() >= 4)
            {
                sm.normals.push_back(std::stof(parts[1]));
                sm.normals.push_back(std::stof(parts[2]));
                sm.normals.push_back(std::stof(parts[3]));
            }
            else if (parts[0] == "vc" && parts.size() >= 5)
            {
                // Vertex-Farbe: vc r g b a  (normalisierte Floats, 4 Komponenten)
                sm.colors.push_back(std::stof(parts[1]));
                sm.colors.push_back(std::stof(parts[2]));
                sm.colors.push_back(std::stof(parts[3]));
                sm.colors.push_back(std::stof(parts[4]));
            }
            else if (parts[0] == "i" && parts.size() >= 4)
            {
                sm.indices.push_back(static_cast<uint32_t>(std::stoul(parts[1])));
                sm.indices.push_back(static_cast<uint32_t>(std::stoul(parts[2])));
                sm.indices.push_back(static_cast<uint32_t>(std::stoul(parts[3])));
            }
        }
        if (sm.positions.empty()) { mesh->state = AssetState::Failed; return false; }
        EnsureTangents(sm);
        EnsureMeshlets(sm);
        loaded.submeshes = { std::move(sm) };
        loaded.gpuStatus.dirty = true;
        loaded.gpuStatus.uploaded = false;
        *mesh = std::move(loaded);
        m_registry.NotifyMeshReloaded(handle);

        if (ext != ".kmesh")
            KMeshSave(KMeshCachePath(path), mesh->submeshes);

        return true;
    }

    void AssetRegistry::KeepReplacedTexture(TextureHandle asset)
    {
        std::shared_ptr<const TextureAsset> kept;
        for (auto& [gpuTexture, source] : m_texByGpuTexture)
        {
            if (source.asset != asset || source.replaced)
                continue;
            const TextureAsset* texture = textures.Get(asset);
            if (!texture)
                return;
            if (!kept)
                kept = std::make_shared<const TextureAsset>(CopyTextureForReading(*texture, kReplacedTextureSize));
            source.replaced = kept;
        }
    }

    bool AssetPipeline::ReloadTexture(TextureHandle handle, const fs::path& path)
    {
        auto* tex = m_registry.textures.Get(handle);
        if (!tex) return false;

        TextureAsset loaded;
        bool imported = false;
        if (!TakePrefetchedTexture(path, tex->loadRole, loaded, imported))
            imported = ImportTextureFile(*m_fs, path, tex->loadRole, loaded, m_textureLoadTimings);
        if (!imported)
        {
            tex->state = AssetState::Failed;
            return false;
        }

        loaded.path = tex->path;
        loaded.loadRole = tex->loadRole;
        loaded.debugName = PathToUtf8(path.filename());
        loaded.state = AssetState::Loaded;
        const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
        if (stats.exists) loaded.lastModifiedTimestamp = stats.lastModifiedTimestamp;
        loaded.gpuStatus.dirty = true;
        loaded.gpuStatus.uploaded = false;

        m_registry.KeepReplacedTexture(handle);
        *tex = std::move(loaded);
        return true;
    }

    void AssetPipeline::PrefetchTextures(const std::vector<std::string>& paths, TextureLoadRole role)
    {
        if (!m_jobSystem || !m_jobSystem->IsParallel() || paths.empty())
            return;
        if (!m_texturePrefetch)
            m_texturePrefetch = std::make_shared<TexturePrefetch>();
        const auto state = m_texturePrefetch;

        // A few files at a time: each one in flight holds its file, the decoded
        // image and the mip chain (about 160 MB for a 4K texture), and the rest of
        // the pool stays free for frame work.
        constexpr uint32_t kMaxWorkers = 4u;
        uint32_t toDispatch = 0u;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            for (const std::string& path : paths)
            {
                const fs::path resolved = Resolve(path);
                std::string key = TexturePrefetch::Key(resolved, role);
                if (state->entries.count(key) != 0u)
                    continue;
                TexturePrefetch::Entry entry;
                entry.path = resolved;
                entry.role = role;
                state->entries.emplace(key, std::move(entry));
                state->queue.push_back(std::move(key));
            }
            const uint32_t limit = std::min(kMaxWorkers, m_jobSystem->WorkerCount());
            const size_t wanted = std::min<size_t>(state->queue.size(), limit);
            if (wanted > state->workers)
                toDispatch = static_cast<uint32_t>(wanted) - state->workers;
            state->workers += toDispatch;
        }

        platform::IFilesystem* filesystem = m_fs;
        for (uint32_t i = 0u; i < toDispatch; ++i)
        {
            // The pipeline waits for these jobs in its destructor, so m_fs outlives them.
            if (!m_jobSystem->Dispatch([state, filesystem] { state->Work(*filesystem); },
                                       jobs::JobPriority::Background))
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                --state->workers;
                state->changed.notify_all();
            }
        }
    }

    bool AssetPipeline::IsTexturePrefetchPending(const std::string& path, TextureLoadRole role) const
    {
        if (!m_texturePrefetch)
            return false;
        const std::string key = TexturePrefetch::Key(Resolve(path), role);
        std::lock_guard<std::mutex> lock(m_texturePrefetch->mutex);
        const auto it = m_texturePrefetch->entries.find(key);
        if (it == m_texturePrefetch->entries.end())
            return false;
        // Queued with no worker left (a dispatch failed): nobody will get to it.
        return it->second.state == TexturePrefetch::State::Running ||
               (it->second.state == TexturePrefetch::State::Queued && m_texturePrefetch->workers > 0u);
    }

    void AssetPipeline::CancelTexturePrefetch()
    {
        if (!m_texturePrefetch)
            return;
        std::lock_guard<std::mutex> lock(m_texturePrefetch->mutex);
        m_texturePrefetch->queue.clear();
        m_texturePrefetch->entries.clear();
        m_texturePrefetch->timings = {};
    }

    AssetPipeline::TextureLoadTimings AssetPipeline::GetTexturePrefetchTimings() const
    {
        if (!m_texturePrefetch)
            return {};
        std::lock_guard<std::mutex> lock(m_texturePrefetch->mutex);
        return m_texturePrefetch->timings;
    }

    bool AssetPipeline::TakePrefetchedTexture(const fs::path& path, TextureLoadRole role,
                                              TextureAsset& out, bool& imported)
    {
        if (!m_texturePrefetch)
            return false;
        TexturePrefetch& state = *m_texturePrefetch;
        const std::string key = TexturePrefetch::Key(path, role);
        const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());

        std::unique_lock<std::mutex> lock(state.mutex);
        auto it = state.entries.find(key);
        if (it == state.entries.end())
            return false;
        if (it->second.state == TexturePrefetch::State::Queued)
        {
            // Not started yet: load it here instead of waiting for a worker.
            state.entries.erase(it);
            return false;
        }
        if (it->second.state == TexturePrefetch::State::Running)
        {
            state.changed.wait(lock, [&] {
                it = state.entries.find(key);
                return it == state.entries.end() || it->second.state != TexturePrefetch::State::Running;
            });
            if (it == state.entries.end())
                return false;
        }

        const bool current = stats.exists && it->second.timestamp == stats.lastModifiedTimestamp;
        if (current)
        {
            imported = it->second.imported;
            out = std::move(it->second.texture);
        }
        state.entries.erase(it);
        return current;
    }

    bool AssetPipeline::ReloadShader(ShaderHandle handle, const fs::path& path, ShaderStage fallbackStage)
    {
        auto* shader = m_registry.shaders.Get(handle);
        if (!shader) return false;

        std::string source;
        if (!m_fs->ReadText(PathToUtf8(path).c_str(), source))
        {
            Debug::LogError("AssetPipeline: failed to read shader file '%s'",
                            PathToUtf8(path).c_str());
            shader->state = AssetState::Failed;
            return false;
        }

        ShaderAsset loaded;
        loaded.path = shader->path;
        loaded.debugName = PathToUtf8(path.filename());
        loaded.state = AssetState::Loaded;
        loaded.stage = InferShaderStage(path, fallbackStage);
        loaded.sourceCode = std::move(source);
        loaded.resolvedPath = PathToUtf8(path.lexically_normal());
        loaded.sourceLanguage = InferShaderLanguage(path, loaded.sourceCode);
        loaded.entryPoint = "main";
        loaded.compiledArtifacts.clear();
        const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
        if (stats.exists) loaded.lastModifiedTimestamp = stats.lastModifiedTimestamp;
        loaded.gpuStatus.dirty = true;
        loaded.gpuStatus.uploaded = false;
        *shader = std::move(loaded);
        return true;
    }

    bool AssetPipeline::ReloadMaterial(MaterialHandle handle, const fs::path& path)
    {
        auto* mat = m_registry.materials.Get(handle);
        if (!mat) return false;

        std::string source;
        if (!m_fs->ReadText(PathToUtf8(path).c_str(), source))
        {
            mat->state = AssetState::Failed; return false;
        }

        if (!ParseMaterialSource(handle, source, path)) return false;
        const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
        if (stats.exists) mat->lastModifiedTimestamp = stats.lastModifiedTimestamp;
        return true;
    }

    MaterialHandle AssetPipeline::LoadMaterialSource(const std::string& source)
    {
        // Content identity: immutable local values may share CPU assets safely.
        const std::string key = "@inline-material/" + source;
        auto asset = std::make_unique<MaterialAsset>();
        const auto handle = m_registry.GetOrAddMaterial(key, std::move(asset));
        if (auto* existing = m_registry.materials.Get(handle); existing && existing->state == AssetState::Loaded)
            return handle;
        if (!ParseMaterialSource(handle, source, "inline-material.kmat")) return MaterialHandle::Invalid();
        return handle;
    }

    bool AssetPipeline::ParseMaterialSource(MaterialHandle handle, const std::string& source, const fs::path& path)
    {
        auto* mat = m_registry.materials.Get(handle);
        if (!mat) return false;
        MaterialAsset loaded;
        loaded.path = mat->path;
        loaded.debugName = PathToUtf8(path.filename());
        loaded.state = AssetState::Loaded;
        std::istringstream in(source);
        std::string line;
        auto loadMaterialShader = [&](const std::string& shaderPath, ShaderStage stage) -> ShaderHandle
        {
            return LoadShader(shaderPath, stage);
        };
        while (std::getline(in, line))
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#') continue;
            auto parts = SplitWs(line);
            if (parts.empty()) continue;
            if (parts[0] == "graphOutputs" || parts[0] == "graphNode") loaded.graph.Read(line);
            else if (parts[0] == "template" && parts.size() >= 2) loaded.templateName = parts[1];
            else if (parts[0] == "vertex" && parts.size() >= 2)
            {
                // Rest der Zeile nach "vertex " nehmen — Pfade koennen Leerzeichen enthalten
                const auto pos = line.find_first_not_of(" \t", parts[0].size());
                const std::string shaderPath = (pos != std::string::npos) ? Trim(line.substr(pos)) : parts[1];
                loaded.vertexShaderPath = shaderPath;
                loaded.vertexShader     = loadMaterialShader(shaderPath, ShaderStage::Vertex);
            }
            else if (parts[0] == "fragment" && parts.size() >= 2)
            {
                // Rest der Zeile nach "fragment " nehmen — Pfade koennen Leerzeichen enthalten
                const auto pos = line.find_first_not_of(" \t", parts[0].size());
                const std::string shaderPath = (pos != std::string::npos) ? Trim(line.substr(pos)) : parts[1];
                loaded.fragmentShaderPath = shaderPath;
                loaded.fragmentShader     = loadMaterialShader(shaderPath, ShaderStage::Fragment);
            }
            else if (parts[0] == "transparent" && parts.size() >= 2) loaded.transparent = (parts[1] == "1" || parts[1] == "true");
            else if (parts[0] == "doubleSided" && parts.size() >= 2) loaded.doubleSided = (parts[1] == "1" || parts[1] == "true");
            else if (parts[0] == "castShadows" && parts.size() >= 2) loaded.castShadows = (parts[1] == "1" || parts[1] == "true");
            else if (parts[0] == "instanced" && parts.size() >= 2) loaded.instanced = (parts[1] == "1" || parts[1] == "true");
            else if (parts[0] == "baseColorFactor" && parts.size() >= 5)
            {
                loaded.baseColorFactor = {
                    std::stof(parts[1]), std::stof(parts[2]), std::stof(parts[3]), std::stof(parts[4])
                };
            }
            else if (parts[0] == "emissiveFactor" && parts.size() >= 4)
            {
                loaded.emissiveFactor = {
                    std::stof(parts[1]), std::stof(parts[2]), std::stof(parts[3])
                };
            }
            else if (parts[0] == "metallicFactor" && parts.size() >= 2) loaded.metallicFactor = std::stof(parts[1]);
            else if (parts[0] == "roughnessFactor" && parts.size() >= 2) loaded.roughnessFactor = std::stof(parts[1]);
            else if (parts[0] == "specularFactor" && parts.size() >= 2) loaded.specularFactor = std::stof(parts[1]);
            else if (parts[0] == "alphaCutoff" && parts.size() >= 2) loaded.alphaCutoff = std::stof(parts[1]);
            else if (parts[0] == "normalScale" && parts.size() >= 2) loaded.normalScale = std::stof(parts[1]);
            else if (parts[0] == "normalMapFormat" && parts.size() >= 2) loaded.normalMapOpenGL = parts[1] == "opengl";
            else if (parts[0] == "occlusionStrength" && parts.size() >= 2) loaded.occlusionStrength = std::stof(parts[1]);
            else if (parts[0] == "emissiveStrength" && parts.size() >= 2) loaded.emissiveStrength = std::stof(parts[1]);
            else if (parts[0] == "uvScale" && parts.size() >= 3)
                loaded.uvScale = { std::stof(parts[1]), std::stof(parts[2]) };
            else if (parts[0] == "uvOffset" && parts.size() >= 3)
                loaded.uvOffset = { std::stof(parts[1]), std::stof(parts[2]) };
            else if (parts[0] == "uvProjection" && parts.size() >= 2)
                loaded.boxProjection = parts[1] == "box";
            else if (parts[0] == "boxTileSize" && parts.size() >= 2)
                loaded.boxTileSize = std::stof(parts[1]);
            else if (parts[0] == "clearcoatFactor" && parts.size() >= 2)
                loaded.clearcoatFactor = std::stof(parts[1]);
            else if (parts[0] == "clearcoatRoughness" && parts.size() >= 2)
                loaded.clearcoatRoughness = std::stof(parts[1]);
            else if (parts[0] == "alphaMode" && parts.size() >= 2)
            {
                if (parts[1] == "mask") loaded.alphaMode = MaterialAlphaMode::Mask;
                else if (parts[1] == "blend") loaded.alphaMode = MaterialAlphaMode::Blend;
                else loaded.alphaMode = MaterialAlphaMode::Opaque;
            }
            else if (parts[0] == "baseColorTexture") {
                const auto pos = line.find_first_not_of(" \t", parts[0].size());
                loaded.baseColorTexture.path = (pos != std::string::npos) ? Trim(line.substr(pos)) : std::string{};
            }
            else if (parts[0] == "metallicRoughnessTexture") {
                const auto pos = line.find_first_not_of(" \t", parts[0].size());
                loaded.metallicRoughnessTexture.path = (pos != std::string::npos) ? Trim(line.substr(pos)) : std::string{};
            }
            else if (parts[0] == "normalTexture") {
                const auto pos = line.find_first_not_of(" \t", parts[0].size());
                loaded.normalTexture.path = (pos != std::string::npos) ? Trim(line.substr(pos)) : std::string{};
            }
            else if (parts[0] == "occlusionTexture") {
                const auto pos = line.find_first_not_of(" \t", parts[0].size());
                loaded.occlusionTexture.path = (pos != std::string::npos) ? Trim(line.substr(pos)) : std::string{};
            }
            else if (parts[0] == "emissiveTexture") {
                const auto pos = line.find_first_not_of(" \t", parts[0].size());
                loaded.emissiveTexture.path = (pos != std::string::npos) ? Trim(line.substr(pos)) : std::string{};
            }
            else if (parts[0] == "float" && parts.size() >= 3)
            {
                MaterialParam p{}; p.name = parts[1]; p.type = MaterialParam::Type::Float; p.value.f[0] = std::stof(parts[2]); loaded.params.push_back(p);
            }
            else if (parts[0] == "vec2" && parts.size() >= 4)
            {
                MaterialParam p{}; p.name = parts[1]; p.type = MaterialParam::Type::Vec2;
                p.value.f[0] = std::stof(parts[2]); p.value.f[1] = std::stof(parts[3]);
                loaded.params.push_back(p);
            }
            else if (parts[0] == "vec3" && parts.size() >= 5)
            {
                MaterialParam p{}; p.name = parts[1]; p.type = MaterialParam::Type::Vec3;
                p.value.f[0] = std::stof(parts[2]); p.value.f[1] = std::stof(parts[3]); p.value.f[2] = std::stof(parts[4]);
                loaded.params.push_back(p);
            }
            else if (parts[0] == "vec4" && parts.size() >= 6)
            {
                MaterialParam p{}; p.name = parts[1]; p.type = MaterialParam::Type::Vec4;
                p.value.f[0] = std::stof(parts[2]); p.value.f[1] = std::stof(parts[3]); p.value.f[2] = std::stof(parts[4]); p.value.f[3] = std::stof(parts[5]);
                loaded.params.push_back(p);
            }
            else if (parts[0] == "int" && parts.size() >= 3)
            {
                MaterialParam p{}; p.name = parts[1]; p.type = MaterialParam::Type::Int; p.value.i = static_cast<int32_t>(std::stoi(parts[2])); loaded.params.push_back(p);
            }
            else if (parts[0] == "bool" && parts.size() >= 3)
            {
                MaterialParam p{}; p.name = parts[1]; p.type = MaterialParam::Type::Bool; p.value.b = (parts[2] == "1" || parts[2] == "true"); loaded.params.push_back(p);
            }
            else if (parts[0] == "texture" && parts.size() >= 3)
            {
                MaterialParam p{}; p.name = parts[1]; p.type = MaterialParam::Type::Texture; p.texturePath = Trim(line.substr(line.find(parts[1], parts[0].size()) + parts[1].size())); p.texture = LoadTexture(p.texturePath); loaded.params.push_back(p);
            }
        }
        // Older PBR graphs saw the material-transformed mesh UV (not with box projection).
        if (loaded.templateName == "pbr-lit" && !loaded.boxProjection)
            loaded.graph.AdoptMaterialUV(loaded.uvScale, loaded.uvOffset);
        loaded.graph.rawMeshUV = true;
        ResolveTextureRef(loaded.baseColorTexture,
            ColorSpace::SRGB,   TextureSemantic::Color,  NormalEncoding::None);
        ResolveTextureRef(loaded.emissiveTexture,
            ColorSpace::SRGB,   TextureSemantic::Color,  NormalEncoding::None);
        ResolveTextureRef(loaded.metallicRoughnessTexture,
            ColorSpace::Linear, TextureSemantic::Data,   NormalEncoding::None);
        ResolveTextureRef(loaded.occlusionTexture,
            ColorSpace::Linear, TextureSemantic::Data,   NormalEncoding::None);
        ResolveTextureRef(loaded.normalTexture,
            ColorSpace::Linear, TextureSemantic::Normal, NormalEncoding::RGB);
        loaded.gpuStatus.dirty = true;
        loaded.gpuStatus.uploaded = false;
        *mat = std::move(loaded);
        return true;
    }

    bool AssetPipeline::LoadScene(const std::string& path, Scene& scene)
    {
        const auto resolved = PathToUtf8(Resolve(path));
        std::string source;
        if (!m_fs->ReadText(resolved.c_str(), source)) return false;

        std::unordered_map<std::string, EntityID> entities;
        std::istringstream in(source);
        std::string line;
        EntityID current = NULL_ENTITY;
        while (std::getline(in, line))
        {
            line = Trim(line);
            if (line.empty() || line[0] == '#') continue;
            auto parts = SplitWs(line);
            if (parts.empty()) continue;
            if (parts[0] == "entity" && parts.size() >= 2)
            {
                current = scene.CreateEntity(parts[1]);
                entities[parts[1]] = current;
            }
            else if (parts[0] == "position" && parts.size() >= 4 && current.IsValid())
            {
                scene.SetLocalPosition(current, Vec3{ std::stof(parts[1]), std::stof(parts[2]), std::stof(parts[3]) });
            }
            else if (parts[0] == "scale" && parts.size() >= 4 && current.IsValid())
            {
                scene.SetLocalScale(current, Vec3{ std::stof(parts[1]), std::stof(parts[2]), std::stof(parts[3]) });
            }
            else if (current.IsValid() && !m_sceneDirectiveHandlers.empty())
            {
                const SceneDirectiveContext context{ scene.GetWorld(), current, *this };
                bool handled = false;
                for (const SceneDirectiveHandler& handler : m_sceneDirectiveHandlers)
                {
                    if (handler && handler(parts[0], parts, context))
                    {
                        handled = true;
                        break;
                    }
                }
                if (handled)
                    continue;
            }
            else if (parts[0] == "parent" && parts.size() >= 2 && current.IsValid())
            {
                auto it = entities.find(parts[1]);
                if (it != entities.end()) scene.SetParent(current, it->second);
            }
        }
        scene.PropagateTransforms();
        return true;
    }

    void AssetPipeline::PollHotReload()
    {
        m_registry.meshes.ForEach([&](MeshHandle h, MeshAsset& a) {
            const auto path = Resolve(a.path);
            const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
            if (stats.exists && a.lastModifiedTimestamp != 0 && stats.lastModifiedTimestamp != a.lastModifiedTimestamp)
                ReloadMesh(h, path);
            });
        m_registry.textures.ForEach([&](TextureHandle h, TextureAsset& a) {
            const auto path = Resolve(a.path);
            const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
            if (stats.exists && a.lastModifiedTimestamp != 0 && stats.lastModifiedTimestamp != a.lastModifiedTimestamp)
                ReloadTexture(h, path);
            });
        m_registry.shaders.ForEach([&](ShaderHandle h, ShaderAsset& a) {
            const auto path = Resolve(a.path);
            const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
            if (stats.exists && a.lastModifiedTimestamp != 0 && stats.lastModifiedTimestamp != a.lastModifiedTimestamp)
                ReloadShader(h, path, a.stage);
            });
        m_registry.materials.ForEach([&](MaterialHandle h, MaterialAsset& a) {
            if (a.path.rfind("@inline-material/", 0) == 0) return;
            const auto path = Resolve(a.path);
            const auto stats = m_fs->GetFileStats(PathToUtf8(path).c_str());
            if (stats.exists && a.lastModifiedTimestamp != 0 && stats.lastModifiedTimestamp != a.lastModifiedTimestamp)
                ReloadMaterial(h, path);
            });
    }

    bool AssetPipeline::BuildShaderCache(ShaderHandle handle, ShaderTargetProfile target)
    {
        auto* shader = m_registry.shaders.Get(handle);
        if (!shader || shader->state != AssetState::Loaded)
            return false;

        CompiledShaderArtifact compiled{};
        std::string error;
        if (!renderer::ShaderCompiler::CompileForTarget(*shader, target, compiled, &error))
        {
            shader->state = AssetState::Failed;
            Debug::LogError("AssetPipeline.cpp: failed to compile shader cache '%s' for %s: %s",
                shader->debugName.c_str(), renderer::ShaderCompiler::ToString(target), error.c_str());
            return false;
        }

        auto it = std::find_if(shader->compiledArtifacts.begin(), shader->compiledArtifacts.end(), [&](const CompiledShaderArtifact& existing) {
            return existing.target == target && existing.stage == shader->stage && existing.entryPoint == compiled.entryPoint;
            });
        if (it != shader->compiledArtifacts.end())
            *it = std::move(compiled);
        else
            shader->compiledArtifacts.push_back(std::move(compiled));
        return true;
    }

    void AssetPipeline::BuildPendingShaderCaches()
    {
        if (!m_device) return;
        const auto target = renderer::ShaderCompiler::ResolveTargetProfile(*m_device);

        std::vector<ShaderHandle> pending;
        m_registry.shaders.ForEach([&](ShaderHandle h, ShaderAsset& a) {
            if (a.state != AssetState::Loaded) return;
            const bool hasCache = std::any_of(a.compiledArtifacts.begin(), a.compiledArtifacts.end(),
                [&](const CompiledShaderArtifact& artifact) {
                    return artifact.target == target && artifact.IsValid();
                });
            if (!hasCache || a.gpuStatus.dirty)
                pending.push_back(h);
        });

        if (pending.empty()) return;

        // Every pending shader is compiled, whatever happens to the others: a
        // failed compile marks only its own asset (BuildShaderCache), and an
        // exception is kept per shader and rethrown after all of them are done.
        // The callback returns void so that ParallelFor never skips a batch.
        std::vector<std::exception_ptr> exceptions(pending.size());
        const auto buildRange = [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i)
            {
                try
                {
                    BuildShaderCache(pending[i], target);
                }
                catch (...)
                {
                    exceptions[i] = std::current_exception();
                }
            }
        };

        if (m_jobSystem && m_jobSystem->IsParallel())
            (void)m_jobSystem->ParallelFor(pending.size(), buildRange, 1u);
        else
            buildRange(0u, pending.size());

        for (const std::exception_ptr& exception : exceptions)
        {
            if (exception)
                std::rethrow_exception(exception);
        }
    }

    void AssetPipeline::UploadPendingGpuAssets()
    {
        if (!m_device) return;
        BuildPendingShaderCaches();
        m_registry.textures.ForEach([&](TextureHandle h, TextureAsset& a) {
            if (a.state != AssetState::Loaded || (!a.gpuStatus.dirty && a.gpuStatus.uploaded)) return;
            const StageTimer timer{m_textureLoadTimings.uploadMs};
            TextureDesc td{};
            td.width = a.width; td.height = a.height; td.depth = a.depth; td.mipLevels = a.mipLevels;
            td.arraySize = a.isCubemap ? 6u : a.arraySize;
            td.dimension = a.isCubemap ? TextureDimension::Cubemap : TextureDimension::Tex2D;
            td.format = ToFormat(a.format, IsSRGBColorSpace(a.metadata)); td.usage = ResourceUsage::ShaderResource | ResourceUsage::CopyDest; td.initialState = ResourceState::ShaderRead; td.debugName = a.debugName;
            if (td.format == Format::Unknown)
            {
                Debug::LogError("AssetPipeline.cpp: texture '%s' uses unsupported GPU format=%u",
                    a.debugName.c_str(), static_cast<unsigned>(a.format));
                a.gpuStatus.uploaded = false;
                a.gpuStatus.dirty = true;
                return;
            }
            if (!m_device->SupportsTextureFormat(td.format, ResourceUsage::ShaderResource))
            {
                Debug::LogError("AssetPipeline.cpp: texture '%s' requests unsupported sampled format=%u on backend '%s'",
                    a.debugName.c_str(), static_cast<unsigned>(td.format), m_device->GetBackendName());
                a.gpuStatus.uploaded = false;
                a.gpuStatus.dirty = true;
                return;
            }
            const size_t expectedBytes = ComputeTotalTextureByteSize(a);
            if (expectedBytes == 0u)
            {
                Debug::LogError("AssetPipeline.cpp: texture '%s' uses unsupported upload format=%u for mip upload",
                    a.debugName.c_str(), static_cast<unsigned>(a.format));
                a.gpuStatus.uploaded = false;
                a.gpuStatus.dirty = true;
                return;
            }
            if (a.pixelData.size() != expectedBytes)
            {
                Debug::LogError("AssetPipeline.cpp: texture '%s' byte size mismatch for %u mip(s), %u layer(s): have=%zu expected=%zu",
                    a.debugName.c_str(), a.mipLevels, a.arraySize, a.pixelData.size(), expectedBytes);
                a.gpuStatus.uploaded = false;
                a.gpuStatus.dirty = true;
                return;
            }

            // Keep the original RGBA chain for CPU alpha/GI queries and as a
            // complete fallback. Only substitute the GPU payload after validation.
            const auto originalFormat = td.format;
            std::vector<uint8_t> preparedBytes;
            std::span<const uint8_t> payload(a.pixelData);
            if (m_gpuTexturesEnabled && a.format == TextureFormat::RGBA8_UNORM &&
                !a.isCubemap && a.arraySize == 1 && a.depth == 1 && !a.path.empty())
            {
                const bool normal = a.loadRole == TextureLoadRole::NormalMap;
                const bool color = !normal && IsSRGBColorSpace(a.metadata);
                const auto role = normal ? prepared::Normal : color ? prepared::Color : prepared::Linear;
                const auto fmt = normal ? Format::BC5_UNORM : color ? Format::BC7_UNORM_SRGB : Format::BC7_UNORM;
                const auto suffix = normal ? ".normal.kbc" : color ? ".color.kbc" : ".linear.kbc";
                // D3D11 requires 4-aligned base dimensions. Its tail mips are still rounded up.
                const bool aligned = ((a.width | a.height) & 3u) == 0 ||
                                     std::string_view(m_device->GetBackendName()) != "DirectX11";
                const auto name = PathToUtf8(Resolve(a.path)) + suffix;
                if (aligned && m_fs->FileExists(name.c_str()) &&
                    m_device->SupportsTextureFormat(fmt,td.usage))
                {
                    prepared::Header header{};
                    if (m_fs->ReadFile(name.c_str(),preparedBytes) &&
                        prepared::Parse(preparedBytes,header) && header.role == role &&
                        header.width == a.width && header.height == a.height && header.levels == a.mipLevels &&
                        header.sourceCrc == prepared::Checksum(payload.first(size_t(a.width)*a.height*4)))
                    {
                        td.format = fmt;
                        payload = std::span<const uint8_t>(preparedBytes).subspan(sizeof header);
                    }
                    else Debug::Log("KROM GPU: using original for invalid or stale '%s'",name.c_str());
                }
            }
            auto it = m_gpuTextures.find(h);
            if (it != m_gpuTextures.end() && it->second.IsValid() && a.gpuStatus.dirty)
            {
                // Nicht sofort zerstören: Material-Instanzen/Descriptoren können
                // den alten GPU-TextureHandle noch für bereits aufgebaute Frames
                // referenzieren. Sofortiges Destroy/Recreate erzeugt stale Handles
                // und kann Vulkan in VK_ERROR_DEVICE_LOST treiben. Der Asset-Handle
                // zeigt ab jetzt auf die neue GPU-Textur; alte Handles werden erst
                // beim AssetPipeline-Shutdown freigegeben.
                m_retiredGpuTextures.push_back(it->second);
                it->second = {};
            }
            if (it == m_gpuTextures.end())
                it = m_gpuTextures.emplace(h, m_device->CreateTexture(td)).first;
            else if (!it->second.IsValid())
                it->second = m_device->CreateTexture(td);

            if (!it->second.IsValid() && td.format != originalFormat)
            {
                td.format = originalFormat;
                payload = a.pixelData;
                it->second = m_device->CreateTexture(td);
            }
            if (!it->second.IsValid())
            {
                Debug::LogError("AssetPipeline: texture creation failed for '%s'",a.debugName.c_str());
                a.gpuStatus.uploaded = false;
                return;
            }
            size_t byteOffset = 0u;
            for (uint32_t arrayLayer = 0u; arrayLayer < std::max(1u, a.arraySize); ++arrayLayer)
            {
                for (uint32_t mip = 0u; mip < std::max(1u, a.mipLevels); ++mip)
                {
                    const uint32_t mipWidth = std::max(1u, a.width >> mip);
                    const uint32_t mipHeight = std::max(1u, a.height >> mip);
                    const uint32_t mipDepth = std::max(1u, a.depth >> mip);
                    const auto layout = ComputeTextureUploadLayout(td.format, mipWidth, mipHeight, mipDepth);
                    const size_t mipByteSize = static_cast<size_t>(layout.byteSize);
                    if (mipByteSize == 0u || (byteOffset + mipByteSize) > payload.size())
                    {
                        Debug::LogError("AssetPipeline.cpp: texture '%s' computed invalid mip upload layout at mip=%u layer=%u",
                            a.debugName.c_str(), mip, arrayLayer);
                        a.gpuStatus.uploaded = false;
                        a.gpuStatus.dirty = true;
                        return;
                    }

                    m_device->UploadTextureData(it->second, payload.data() + byteOffset, mipByteSize, mip, arrayLayer);
                    byteOffset += mipByteSize;
                }
            }

#ifdef _WIN32
            if (platform::metrics::enabled) platform::metrics::textureUploads += byteOffset;
#endif
            a.uploadedBytes = byteOffset;
            if (td.format != originalFormat)
                Debug::Log("KROM GPU: %s %s (%zu -> %zu bytes, %u mips)",a.path.c_str(),
                    td.format == Format::BC5_UNORM ? "BC5" : "BC7",expectedBytes,byteOffset,td.mipLevels);
            m_registry.SetGpuTextureAsset(it->second, h,
                td.format == Format::RGBA8_UNORM_SRGB || td.format == Format::BC7_UNORM_SRGB,
                td.format == Format::BC5_UNORM);
            a.gpuStatus.uploaded = true;
            a.gpuStatus.dirty = false;
            });

        m_registry.shaders.ForEach([&](ShaderHandle h, ShaderAsset& a) {
            if (a.state != AssetState::Loaded || (!a.gpuStatus.dirty && a.gpuStatus.uploaded)) return;
            auto it = m_gpuShaders.find(h);
            if (it != m_gpuShaders.end() && it->second.IsValid()) m_device->DestroyShader(it->second);

            ShaderHandle gpu = ShaderHandle::Invalid();
            const auto target = renderer::ShaderCompiler::ResolveTargetProfile(*m_device);
            auto compiledIt = std::find_if(a.compiledArtifacts.begin(), a.compiledArtifacts.end(), [&](const CompiledShaderArtifact& artifact) {
                return artifact.target == target && artifact.IsValid();
                });
            if (compiledIt != a.compiledArtifacts.end())
            {
                if (!compiledIt->bytecode.empty())
                {
                    gpu = m_device->CreateShaderFromBytecode(compiledIt->bytecode.data(), compiledIt->bytecode.size(), ToStageMask(a.stage), a.debugName);
                }
                else if (target == assets::ShaderTargetProfile::Vulkan_SPIRV)
                {
                    Debug::LogError("AssetPipeline.cpp: Vulkan requires SPIR-V bytecode for compiled shader '%s'", a.debugName.c_str());
                }
                else
                {
                    gpu = m_device->CreateShaderFromSource(compiledIt->sourceText, ToStageMask(a.stage), compiledIt->entryPoint, a.debugName);
                }
            }
            else
            {
                if (target == assets::ShaderTargetProfile::Vulkan_SPIRV)
                {
                    Debug::LogError("AssetPipeline.cpp: no compiled Vulkan_SPIRV artifact available for shader '%s'", a.debugName.c_str());
                }
                else
                {
                    gpu = a.bytecode.empty()
                        ? m_device->CreateShaderFromSource(a.sourceCode, ToStageMask(a.stage), a.entryPoint, a.debugName)
                        : m_device->CreateShaderFromBytecode(a.bytecode.data(), a.bytecode.size(), ToStageMask(a.stage), a.debugName);
                }
            }
            m_gpuShaders[h] = gpu;
            a.gpuStatus.uploaded = gpu.IsValid();
            a.gpuStatus.dirty = !gpu.IsValid();
            });

        m_registry.materials.ForEach([&](MaterialHandle, MaterialAsset& a) {
            if (a.state != AssetState::Loaded) return;
            a.gpuStatus.uploaded = true;
            a.gpuStatus.dirty = false;
            });
    }

    TextureHandle AssetPipeline::GetGpuTexture(TextureHandle handle) const noexcept
    {
        auto it = m_gpuTextures.find(handle);
        return it != m_gpuTextures.end() ? it->second : TextureHandle{};
    }

    ShaderHandle AssetPipeline::GetGpuShader(ShaderHandle handle) const noexcept
    {
        auto it = m_gpuShaders.find(handle);
        return it != m_gpuShaders.end() ? it->second : ShaderHandle{};
    }

    void AssetPipeline::ResolveTextureRef(MaterialTextureRef& ref,
                                          ColorSpace colorSpace,
                                          TextureSemantic semantic,
                                          NormalEncoding normalEncoding)
    {
        if (ref.path.empty()) return;

        // Preserve the original handle sharing and mip inference outside an opted-in export.
        const auto role = !m_gpuTexturesEnabled ? TextureLoadRole::Auto :
            semantic == TextureSemantic::Normal ? TextureLoadRole::NormalMap :
            colorSpace == ColorSpace::Linear ? TextureLoadRole::LinearData : TextureLoadRole::Auto;
        ref.texture = LoadTexture(ref.path,role);
        if (!ref.texture.IsValid()) return;

        auto* tex = m_registry.textures.Get(ref.texture);
        if (!tex) return;

        // Of these only the color space reaches the GPU (ToFormat). Uploading a
        // shared texture again for every material that uses it would leave the
        // materials loaded before with a copy of their own.
        const bool formatChanges = IsSRGBColorSpace(tex->metadata) != (colorSpace == ColorSpace::SRGB);
        tex->metadata.colorSpace     = colorSpace;
        tex->metadata.semantic       = semantic;
        tex->metadata.normalEncoding = normalEncoding;
        if (formatChanges)
        {
            tex->gpuStatus.dirty    = true;
            tex->gpuStatus.uploaded = false;
        }
    }

}
