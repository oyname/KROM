// =============================================================================
// KROM Engine - addons/sprite2d/SpriteView.cpp
// =============================================================================
#include "addons/sprite2d/SpriteView.hpp"

#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"

#include <cstdio>
#include <utility>

namespace engine::sprite2d {

bool LoadSpriteImage(assets::AssetPipeline& pipeline, const assets::AssetRegistry& registry,
                     const std::string& path, SpriteImage& out)
{
    const TextureHandle handle = pipeline.LoadTexture(path);
    const assets::TextureAsset* asset = handle.IsValid() ? registry.textures.Get(handle) : nullptr;
    if (!asset)
        return false;
    const bool rgba8 = asset->format == assets::TextureFormat::RGBA8_UNORM ||
                       asset->format == assets::TextureFormat::RGBA8_SRGB;
    const size_t bytes = static_cast<size_t>(asset->width) * asset->height * 4u;
    if (!rgba8 || asset->width == 0u || asset->height == 0u || asset->pixelData.size() < bytes)
        return false;
    out.width = asset->width;
    out.height = asset->height;
    out.rgba.assign(asset->pixelData.begin(), asset->pixelData.begin() + static_cast<std::ptrdiff_t>(bytes));
    out.srgb = asset->format == assets::TextureFormat::RGBA8_SRGB ||
               asset->metadata.colorSpace == assets::ColorSpace::SRGB;
    return true;
}

namespace {

std::optional<std::string> ReadTextFile(const std::filesystem::path& path)
{
    std::FILE* file = OpenFileUtf8(path, "rb");
    if (!file)
        return std::nullopt;
    std::string text;
    char buffer[4096];
    for (size_t read; (read = std::fread(buffer, 1u, sizeof(buffer), file)) > 0u;)
        text.append(buffer, read);
    std::fclose(file);
    return text;
}

} // namespace

void SpriteView::UseAssets(const std::unique_ptr<assets::AssetPipeline>& pipeline, const assets::AssetRegistry& registry)
{
    m_imageLoader = [&pipeline, &registry](const std::string& path, SpriteImage& image) {
        return pipeline && LoadSpriteImage(*pipeline, registry, path, image);
    };
    m_sheetLoader = [&pipeline](const std::string& path) -> std::optional<std::string> {
        if (!pipeline)
            return std::nullopt;
        return ReadTextFile(pipeline->GetAssetRoot() / PathFromUtf8(path));
    };
    m_renderer.SetImageLoader([this](const std::string& path, SpriteImage& image) { return LoadImage(path, image); });
}

void SpriteView::SetLoaders(SpriteImageLoader images, std::function<std::optional<std::string>(const std::string&)> sheets)
{
    m_imageLoader = std::move(images);
    m_sheetLoader = std::move(sheets);
    m_renderer.SetImageLoader([this](const std::string& path, SpriteImage& image) { return LoadImage(path, image); });
}

void SpriteView::DefineSheet(const std::string& name, SpriteSheet sheet)
{
    m_definedSheets[name] = std::move(sheet);
    m_pictures.erase(name);
}

void SpriteView::Reload(const std::string& path)
{
    m_pictures.erase(path);
    m_images.erase(path);
    const uint8_t none[3] = {0u, 0u, 0u};
    m_renderer.SetColorKey(path, false, none);   // drops the texture; set again on the next use
}

void SpriteView::ReloadAll()
{
    m_layersRead = false;
    m_pictures.clear();
    m_images.clear();
    m_renderer.OnDeviceShutdown();
}

const SpriteLayers& SpriteView::Layers()
{
    if (!m_layersOwn && !m_layersRead && m_sheetLoader)
    {
        m_layersRead = true;
        m_layers = SpriteLayers{};
        if (const std::optional<std::string> text = m_sheetLoader(kSpriteLayersFile))
        {
            std::string error;
            if (std::optional<SpriteLayers> layers = ReadSpriteLayers(*text, &error))
                m_layers = std::move(*layers);
            else
                Debug::LogWarning("Sprite2D: %s cannot be read: %s", kSpriteLayersFile, error.c_str());
        }
    }
    return m_layers;
}

void SpriteView::Reset()
{
    ReloadAll();
    m_definedSheets.clear();
    m_layers = SpriteLayers{};
    m_layersOwn = false;
    m_list.Clear();
}

bool SpriteView::LoadImage(const std::string& path, SpriteImage& out)
{
    if (const auto it = m_images.find(path); it != m_images.end())
    {
        out = std::move(it->second);
        m_images.erase(it);
        return true;
    }
    return m_imageLoader && m_imageLoader(path, out);
}

std::optional<SpritePicture> SpriteView::Picture(const std::string& path)
{
    if (const auto it = m_pictures.find(path); it != m_pictures.end())
        return it->second;
    std::optional<SpritePicture>& slot = m_pictures[path];
    SpritePicture picture;
    if (const auto defined = m_definedSheets.find(path); defined != m_definedSheets.end())
    {
        picture.sheet = defined->second;
    }
    else if (IsSpriteSheetPath(path))
    {
        const std::optional<std::string> text = m_sheetLoader ? m_sheetLoader(path) : std::nullopt;
        std::string error;
        std::optional<SpriteSheet> sheet = text ? ReadSpriteSheet(*text, &error) : std::nullopt;
        if (!sheet)
        {
            Debug::LogWarning("Sprite2D: sprite sheet '%s' cannot be read%s%s", path.c_str(),
                              error.empty() ? "" : ": ", error.c_str());
            return slot;
        }
        picture.sheet = std::move(*sheet);
    }
    else
    {
        picture.sheet.image = path;
    }
    // The size comes from the picture; it stays here until the renderer makes the texture.
    SpriteImage image;
    if (!m_imageLoader || !m_imageLoader(picture.sheet.image, image))
    {
        Debug::LogWarning("Sprite2D: picture '%s' cannot be loaded", picture.sheet.image.c_str());
        return slot;
    }
    picture.width = image.width;
    picture.height = image.height;
    // Solid pixels for pixel-exact collision; built once per picture.
    if (image.rgba.size() >= static_cast<size_t>(image.width) * image.height * 4u)
        picture.mask = std::make_shared<const SpriteAlphaMask>(BuildSpriteAlphaMask(
            image.width, image.height, image.rgba.data(), picture.sheet.useColorKey ? picture.sheet.colorKey : nullptr));
    m_renderer.SetColorKey(picture.sheet.image, picture.sheet.useColorKey, picture.sheet.colorKey);
    if (!m_renderer.Texture(picture.sheet.image).IsValid())
        m_images[picture.sheet.image] = std::move(image);
    slot = std::move(picture);
    return slot;
}

bool SpriteView::Submit(const ecs::World& world, const renderer::RenderView& view, renderer::IDevice* device,
                        renderer::FramePipelineCallbacks& callbacks, float snapUnit)
{
    SpriteBuildOptions options;
    options.snapUnit = snapUnit;
    options.time = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_start).count();
    BuildSpriteDrawList(world, Layers(), [this](const std::string& path) { return Picture(path); }, options, m_list);
    if (m_list.vertices.empty() || !device)
        return false;
    const math::Mat4 viewProjection = device->GetClipSpaceAdjustment() * view.projection * view.view;
    if (!m_renderer.Prepare(*device, viewProjection, m_list))
        return false;
    // In front of what is already in the pass (particles): sprites first.
    renderer::FramePipelinePassCallback previous;
    if (const renderer::FramePipelinePassCallback* existing = callbacks.Find(kSpriteLateScenePass))
        previous = *existing;
    callbacks.Register(kSpriteLateScenePass, [this, previous](const renderer::RGExecContext& execCtx) {
        m_renderer.Draw(execCtx);
        if (previous)
            previous(execCtx);
    });
    return true;
}

} // namespace engine::sprite2d
