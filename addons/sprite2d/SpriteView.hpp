#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/SpriteView.hpp
// Draws the sprites of one world from one camera. Bundles what an app would
// otherwise repeat each frame: resolve pictures and sheets (asset pipeline),
// build the sorted draw list, create textures outside the render pass and add
// the sprites to the late scene pass. One SpriteView per camera.
//
// The late scene pass is the one the particle addon uses ("frame.particles"):
// sprites are added in front of what is registered there, so call Submit
// after the particles: sprites first, particle effects over them.
// =============================================================================
#include "addons/sprite2d/SpriteBatch.hpp"
#include "addons/sprite2d/SpriteRenderer.hpp"
#include "renderer/RenderFrameTypes.hpp"

#include <chrono>
#include "platform/VisualClock.hpp"
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace engine::assets { class AssetPipeline; class AssetRegistry; }
namespace engine::ecs { class World; }

namespace engine::sprite2d {

inline constexpr std::string_view kSpriteLateScenePass = "frame.particles";

class SpriteView
{
public:
    // Pictures and .sprite sheets relative to the asset root. The pipeline is
    // looked up per load, so it may be created later.
    void UseAssets(const std::unique_ptr<assets::AssetPipeline>& pipeline, const assets::AssetRegistry& registry);
    // Own loaders (tests, tools): picture and the text of a .sprite file.
    void SetLoaders(SpriteImageLoader images, std::function<std::optional<std::string>(const std::string&)> sheets);

    // Own layers (wrapper DefineSortingLayer, editor). Without them the view
    // reads kSpriteLayersFile from the assets on first use.
    void SetLayers(SpriteLayers layers) { m_layers = std::move(layers); m_layersOwn = true; }
    [[nodiscard]] const SpriteLayers& Layers();

    // A sheet that exists only in memory under name (Krom::LoadAnimSprite):
    // sprites whose image is name use it instead of a .sprite file.
    void DefineSheet(const std::string& name, SpriteSheet sheet);

    // Sheets and pictures are read again on the next use (file changed).
    void Reload(const std::string& path);
    void ReloadAll();
    // Back to the state of a new view: no sheets, pictures, textures or own layers.
    void Reset();

    // Builds the sprites of world as view sees them and adds them to the late
    // scene pass. False (nothing registered) without sprites or device.
    // snapUnit > 0: world units of one virtual pixel (Camera2D pixel snap).
    bool Submit(const ecs::World& world, const renderer::RenderView& view, renderer::IDevice* device,
                renderer::FramePipelineCallbacks& callbacks, float snapUnit = 0.f);

    [[nodiscard]] const SpriteDrawList& DrawList() const noexcept { return m_list; }
    [[nodiscard]] SpriteRenderer& Renderer() noexcept { return m_renderer; }
    // The resolved sheet of a path (a plain picture gives a one-frame sheet).
    [[nodiscard]] std::optional<SpritePicture> Picture(const std::string& path);
    void OnDeviceShutdown() noexcept { m_renderer.OnDeviceShutdown(); }

private:
    bool LoadImage(const std::string& path, SpriteImage& out);

    SpriteRenderer m_renderer;
    SpriteLayers m_layers;
    bool m_layersOwn = false;      // SetLayers: never read from the file
    bool m_layersRead = false;     // the file was read (again after ReloadAll)
    SpriteDrawList m_list;
    // Clock of animated tiles (seconds since the view was made).
    std::chrono::steady_clock::time_point m_start = engine::platform::VisualClock::Now();
    SpriteImageLoader m_imageLoader;
    std::function<std::optional<std::string>(const std::string&)> m_sheetLoader;
    std::unordered_map<std::string, std::optional<SpritePicture>> m_pictures;   // nullopt = failed
    std::unordered_map<std::string, SpriteSheet> m_definedSheets;
    std::unordered_map<std::string, SpriteImage> m_images;   // loaded for the size, until the texture exists
};

// Loads a picture through the asset pipeline as RGBA8; false on error or another format.
[[nodiscard]] bool LoadSpriteImage(assets::AssetPipeline& pipeline, const assets::AssetRegistry& registry,
                                   const std::string& path, SpriteImage& out);

} // namespace engine::sprite2d
