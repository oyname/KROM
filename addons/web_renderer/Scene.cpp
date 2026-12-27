#include "Scene.hpp"
#include "Quality.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderPipelineInterfaces.hpp"
#include <emscripten.h>
#include "addons/ui/UiDrawList.hpp"
#include "ecs/World.hpp"
#include "ecs/HierarchyState.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include <fstream>
#include <unordered_map>

namespace kromgpu
{
using namespace engine;
using namespace engine::renderer;
namespace
{
struct Vertex
{
    math::Vec3 p;
    float u, v;
    math::Vec4 color;
    math::Vec3 normal{0, 0, 1};
    math::Vec2 material{-1, 0};
    math::Vec4 border{};
};
struct Camera
{
    math::Mat4 viewProjection;
    math::Vec4 position, lightDirection, lightColor, ambientColor;
};
static_assert(sizeof(Camera) == 128);
struct Batch
{
    TextureHandle texture;
    uint32_t first, count, pipeline, sampler;
};
struct FrameData
{
    PipelineHandle pipelines[4];
    uint32_t smooth{}, point{};
    BufferHandle camera, vertices, indices;
    size_t vsize{}, isize{};
    std::unordered_map<std::string, TextureHandle> images;
    std::vector<Batch> batches;
    std::vector<Vertex> verticesCpu;
    std::vector<uint32_t> indicesCpu;
    std::unique_ptr<QualityPipeline> effects;
    bool quality{}, valid{};
    size_t opaque{};
    uint64_t scene = UINT64_MAX;
    uint32_t uploadRevision{};
    std::array<std::vector<uint32_t>, 2> sampled, scratch;

    // Batch order can change every frame. Rebuild only when the set of
    // imported resources changes, never for a new pose or a new draw count.
    void UpdateInputs()
    {
        for (auto &set : scratch) set.clear();
        for (size_t i=0; i<batches.size(); ++i)
            scratch[i>=opaque].push_back(batches[i].texture.value);
        for (auto &set : scratch)
        {
            std::sort(set.begin(), set.end());
            set.erase(std::unique(set.begin(), set.end()), set.end());
        }
        if (sampled != scratch)
        {
            ++uploadRevision;
            sampled.swap(scratch);
        }
    }
    engine::addons::text::GlyphAtlas atlas;
    TextureHandle textAtlas, uiAtlas;
    uint64_t atlasRevision{};
    std::unordered_map<const engine::addons::ui::UiImage *, std::pair<uint64_t, TextureHandle>> pictures;
    uint32_t pictureGeneration{};

    TextureHandle UploadUiImage(IDevice &dev, uint32_t width, uint32_t height, const std::vector<uint8_t> &bytes)
    {
        TextureDesc d{};
        d.width = width;
        d.height = height;
        d.format = Format::RGBA8_UNORM;
        auto image = dev.CreateTexture(d);
        if (image)
            dev.UploadTextureData(image, bytes.data(), bytes.size());
        return image;
    }
    TextureHandle Picture(IDevice &dev, const engine::addons::ui::UiImage *image)
    {
        if (!image || image->mips.empty())
            return {};
        auto &[version, texture] = pictures[image];
        if (!texture || version != image->version)
        {
            if (texture)
                dev.DestroyTexture(texture);
            auto rgba = image->mips.front();
            for (size_t i = 0; i + 3 < rgba.size(); i += 4)
                if (rgba[i + 3])
                    for (int c = 0; c < 3; ++c)
                        rgba[i + c] = uint8_t(std::min(255, rgba[i + c] * 255 / rgba[i + 3]));
            texture = UploadUiImage(dev, image->width, image->height, rgba);
            version = image->version;
        }
        return texture;
    }

    bool Initialize(IDevice &dev, Format format)
    {
        auto load = [&](const char *path, ShaderStageMask stage) {
            std::ifstream in(path);
            std::string source{std::istreambuf_iterator<char>(in), {}};
            if (source.empty())
                return ShaderHandle{};
            return dev.CreateShaderFromSource(source, stage, "main", path);
        };
        auto vs = load("/web_forward.vs.wgsl", ShaderStageMask::Vertex);
        auto ps = load("/web_forward.ps.wgsl", ShaderStageMask::Fragment);
        if (!vs || !ps)
            return false;
        PipelineDesc d{};
        d.shaderStages = {{vs, ShaderStageMask::Vertex}, {ps, ShaderStageMask::Fragment}};
        d.colorFormat = format;
        d.vertexLayout.bindings = {{0, sizeof(Vertex)}};
        d.vertexLayout.attributes = {{VertexSemantic::Position, Format::RGB32_FLOAT, 0, offsetof(Vertex, p)},
                                     {VertexSemantic::TexCoord0, Format::RG32_FLOAT, 0, offsetof(Vertex, u)},
                                     {VertexSemantic::Normal, Format::RGB32_FLOAT, 0, offsetof(Vertex, normal)},
                                     {VertexSemantic::TexCoord1, Format::RG32_FLOAT, 0, offsetof(Vertex, material)},
                                     {VertexSemantic::Tangent, Format::RGBA32_FLOAT, 0, offsetof(Vertex, border)},
                                     {VertexSemantic::Color0, Format::RGBA32_FLOAT, 0, offsetof(Vertex, color)}};
        for (int mode = 0; mode < 4; ++mode)
        {
            d.depthStencil.depthWrite = mode == 0;
            d.depthStencil.depthEnable = mode == 0;
            auto &b = d.blendStates[0];
            b.blendEnable = mode != 0;
            b.srcBlend = mode == 3 ? BlendFactor::DstColor : BlendFactor::SrcAlpha;
            b.dstBlend = mode == 2 ? BlendFactor::One : BlendFactor::InvSrcAlpha;
            pipelines[mode] = dev.CreatePipeline(d);
            if (!pipelines[mode])
                return false;
        }
        SamplerDesc s{};
        // Keep the original single-level sampler for forward and UI images.
        s.mipFilter = FilterMode::Nearest;
        smooth = dev.CreateSampler(s);
        s.minFilter = s.magFilter = FilterMode::Nearest;
        s.addressU = s.addressV = WrapMode::Clamp;
        point = dev.CreateSampler(s);
        BufferDesc b{};
        b.byteSize = sizeof(Camera);
        b.type = BufferType::Constant;
        camera = dev.CreateBuffer(b);
        effects = CreateQuality(dev);
        return camera.IsValid();
    }
    TextureHandle Image(IDevice &dev, assets::AssetPipeline &assets, assets::AssetRegistry &registry,
                        const std::string &path)
    {
        if (auto it = images.find(path); it != images.end())
            return it->second;
        sprite2d::SpriteImage image;
        if (path.empty())
        {
            image.width = image.height = 1;
            image.rgba = {255, 255, 255, 255};
        }
        else if (!sprite2d::LoadSpriteImage(assets, registry, path, image))
        {
            fprintf(stderr, "Cannot load WebGPU texture %s\n", path.c_str());
            return {};
        }
        TextureDesc d{};
        d.width = image.width;
        d.height = image.height;
        d.format = Format::RGBA8_UNORM_SRGB;
        auto t = dev.CreateTexture(d);
        if (!t)
            return {};
        dev.UploadTextureData(t, image.rgba.data(), image.rgba.size());
        return images[path] = t;
    }
};

bool Prepare(FrameData &data, const SceneInputs &inputs, const RenderView &view, float time)
{
    auto &[dev, sc, world, assets, registry, sprites, ui, text, environment, revision, tonemap, settings] = inputs;
    if (!data.effects && !data.Initialize(dev, sc.GetBackbufferFormat())) return false;
    if (revision != data.scene)
    {
        for (auto &[path, image] : data.images) dev.DestroyTexture(image);
        data.images.clear();
        data.scene = revision;
    }
    auto &vertices = data.verticesCpu;
    auto &indices = data.indicesCpu;
    auto &batches = data.batches;
    vertices.clear();
    indices.clear();
    batches.clear();
    const bool quality = data.quality = data.effects->Prepare(inputs, view);
    if (!quality) world.View<MeshComponent, WorldTransformComponent>(
        [&](EntityID id, MeshComponent &mc, WorldTransformComponent &wt) {
            if (!mc.visible || !(mc.layerMask & view.visibilityLayerMask) || !IsEntityActiveInHierarchy(world, id) ||
                !IsEntityVisibleInHierarchy(world, id))
                return;
            auto *mesh = registry.meshes.Get(mc.mesh);
            if (!mesh)
                return;
            auto *mat = world.Get<MaterialComponent>(id);
            for (auto &sub : mesh->submeshes)
            {
                MaterialHandle mh = mat ? mat->material : MaterialHandle{};
                if (mat)
                {
                    if (auto *slot = mat->FindSlotOverride(uint32_t(&sub - mesh->submeshes.data())))
                        mh = slot->material;
                }
                if (!mh && sub.materialIndex < mesh->materialHandles.size())
                    mh = mesh->materialHandles[sub.materialIndex];
                auto *m = registry.materials.Get(mh);
                auto color = m ? m->baseColorFactor : math::Vec4{1, 1, 1, 1};
                const std::string path = m ? m->baseColorTexture.path : mat ? mat->baseColorTexturePath : "";
                auto image = data.Image(dev, assets, registry, path);
                uint32_t base = vertices.size(), first = indices.size();
                for (size_t i = 0; i < sub.positions.size() / 3; ++i)
                {
                    auto *p = &sub.positions[3 * i];
                    const auto pos = wt.matrix.TransformPoint({p[0], p[1], p[2]});
                    Vertex v{pos, 0, 0, color};
                    if (sub.uvs.size() >= 2 * i + 2)
                    {
                        v.u = sub.uvs[2 * i];
                        v.v = sub.uvs[2 * i + 1];
                        if (m)
                        {
                            v.u = v.u * m->uvScale.x + m->uvOffset.x;
                            v.v = v.v * m->uvScale.y + m->uvOffset.y;
                        }
                    }
                    if (sub.normals.size() >= 3 * i + 3 && (!m || m->templateName != "unlit"))
                    {
                        auto *n = &sub.normals[3 * i];
                        // Inverse transpose handles non-uniform model scaling.
                        auto &a = wt.inverse.m;
                        v.normal = math::Vec3{a[0][0] * n[0] + a[0][1] * n[1] + a[0][2] * n[2],
                                              a[1][0] * n[0] + a[1][1] * n[1] + a[1][2] * n[2],
                                              a[2][0] * n[0] + a[2][1] * n[1] + a[2][2] * n[2]}
                                       .Normalized();
                        v.material = {m ? m->roughnessFactor : 0.65f, m ? m->metallicFactor : 0.f};
                    }
                    vertices.push_back(v);
                }
                if (base == vertices.size())
                    continue;
                for (auto index : sub.indices)
                    indices.push_back(base + index);
                if (sub.indices.empty())
                    for (uint32_t i = base; i < vertices.size(); ++i)
                        indices.push_back(i);
                batches.push_back({image, first, uint32_t(indices.size() - first), 0, data.smooth});
            }
        });
    data.opaque = batches.size();
    sprite2d::SpriteDrawList list;
    sprite2d::BuildSpriteDrawList(
        world, sprites.Layers(), [&](auto &p) { return sprites.Picture(p); }, {0, time}, list);
    const uint32_t offset = vertices.size();
    for (auto &v : list.vertices)
        vertices.push_back({v.position, v.u, v.v, v.color});
    for (auto &b : list.batches)
    {
        auto texture = data.Image(dev, assets, registry, b.texture);
        batches.push_back({texture, uint32_t(indices.size()), b.vertexCount, uint32_t(b.blend) + 1,
                           b.filter == sprite2d::SpriteFilter::Point ? data.point : data.smooth});
        for (uint32_t i = 0; i < b.vertexCount; ++i)
            indices.push_back(offset + b.firstVertex + i);
    }
    // Overlays use drawable pixels. The sprite camera does not affect menu hit areas or text.
    auto overlayVertex = [&](float x, float y, float u, float v, math::Vec4 color, TextureHandle image) -> Vertex & {
        if (batches.empty() || batches.back().texture != image || batches.back().pipeline != 1 ||
            batches.back().sampler != data.smooth)
            batches.push_back({image, uint32_t(indices.size()), 0, 1, data.smooth});
        ++batches.back().count;
        indices.push_back(uint32_t(vertices.size()));
        auto &vertex = vertices.emplace_back();
        vertex.p = {x * 2 / sc.GetWidth() - 1, 1 - y * 2 / sc.GetHeight(), 0};
        vertex.u = u;
        vertex.v = v;
        vertex.color = color;
        vertex.material = {-3, 0};
        return vertex;
    };
    const auto &frame = ui.Update(world, sc.GetWidth(), sc.GetHeight());
    if (!frame.layouts.empty())
    {
        engine::addons::ui::UiDrawList layout;
        data.atlas.BeginFrame(ui.Fonts().Generation());
        for (auto *item : frame.layouts)
            engine::addons::ui::AppendUiLayout(*item, ui.Fonts(), data.atlas, layout, &ui.Images());
        if (data.pictureGeneration != ui.Images().Generation())
        {
            for (const auto &[image, entry] : data.pictures)
                if (entry.second)
                    dev.DestroyTexture(entry.second);
            data.pictures.clear();
            data.pictureGeneration = ui.Images().Generation();
        }
        if (data.atlasRevision != data.atlas.Revision() && !data.atlas.Pixels().empty())
        {
            std::vector<uint8_t> pixels(data.atlas.Pixels().size() * 4, 255);
            for (size_t i = 0; i < data.atlas.Pixels().size(); ++i)
                pixels[4 * i + 3] = data.atlas.Pixels()[i];
            if (data.uiAtlas)
                dev.DestroyTexture(data.uiAtlas);
            data.uiAtlas = data.UploadUiImage(dev, data.atlas.Size(), data.atlas.Size(), pixels);
            data.atlasRevision = data.atlas.Revision();
        }
        auto white = data.Image(dev, assets, registry, "");
        size_t batch = 0;
        for (size_t i = 0; i < layout.vertices.size(); ++i)
        {
            while (batch + 1 < layout.batches.size() && i >= layout.batches[batch + 1].firstVertex)
                ++batch;
            const auto &v = layout.vertices[i];
            const auto &shape = layout.shapes[size_t(v.shape)];
            const auto *r = shape.gradient;
            float x = std::clamp((v.x - r[0]) / std::max(0.001f, r[2] - r[0]), 0.f, 1.f);
            float y = std::clamp((v.y - r[1]) / std::max(0.001f, r[3] - r[1]), 0.f, 1.f);
            const auto &c = shape.colors;
            auto shade = [&](int k) {
                return (c[0][k] * (1 - x) + c[1][k] * x) * (1 - y) + (c[2][k] * (1 - x) + c[3][k] * x) * y;
            };
            auto image = white;
            float scale = 1;
            if (shape.source == 1)
            {
                image = data.uiAtlas;
                scale = 1.f / data.atlas.Size();
            }
            else if (shape.source == 2)
            {
                image = data.Picture(dev, layout.batches[batch].image);
            }
            auto &out =
                overlayVertex(v.x, v.y, v.u * scale, v.v * scale, {shade(0), shade(1), shade(2), shade(3)}, image);
            if (shape.source != 1)
            {
                const auto *rect = shape.rect;
                out.normal = {v.x - (rect[0] + rect[2]) * .5f, v.y - (rect[1] + rect[3]) * .5f, shape.cornerRadius};
                out.material = {-2, shape.borderWidth};
                const auto *b = shape.borderColor;
                out.border = {b[0], b[1], b[2], b[3]};
            }
        }
    }
    if (text.PendingVertexCount())
    {
        if (text.ConsumeAtlasChange() || !data.textAtlas)
        {
            if (data.textAtlas)
                dev.DestroyTexture(data.textAtlas);
            const auto &font = text.Font();
            data.textAtlas = data.UploadUiImage(dev, font.Width(), font.Height(), font.Pixels());
        }
        for (const auto &v : text.PendingVertices())
            overlayVertex(v.x, v.y, v.u, v.v, v.color, data.textAtlas);
    }
    auto upload = [&](BufferType type, BufferHandle &h, size_t &capacity, const auto &values) {
        size_t bytes = values.size() * sizeof(values.front());
        if (!bytes)
            return true;
        if (!h || capacity < bytes)
        {
            if (h)
                dev.DestroyBuffer(h);
            BufferDesc d{};
            d.byteSize = capacity = std::max(bytes, capacity + capacity / 2);
            d.type = type;
            h = dev.CreateBuffer(d);
            if (!h) return false;
            ++data.uploadRevision;
        }
        return dev.UploadBufferData(h, values.data(), bytes);
    };
    if (!upload(BufferType::Vertex, data.vertices, data.vsize, vertices) ||
        !upload(BufferType::Index, data.indices, data.isize, indices))
        return false;
    Camera camera{};
    camera.viewProjection = dev.GetClipSpaceAdjustment() * view.projection * view.view;
    auto &eye = view.cameraPosition;
    camera.position = {eye.x, eye.y, eye.z, 1};
    auto ambient = view.ambientColor * view.ambientIntensity;
    camera.ambientColor = {ambient.x, ambient.y, ambient.z, 0};
    float brightest = -1;
    world.View<LightComponent, WorldTransformComponent>(
        [&](EntityID id, LightComponent &light, WorldTransformComponent &wt) {
            if (light.type != LightType::Directional || light.intensity <= brightest ||
                !IsEntityActiveInHierarchy(world, id))
                return;
            brightest = light.intensity;
            auto direction = wt.matrix.TransformDirection({0, 0, 1}).Normalized();
            camera.lightDirection = {direction.x, direction.y, direction.z, 0};
            auto rgb = light.color * light.intensity;
            camera.lightColor = {rgb.x, rgb.y, rgb.z, 0};
        });
    for (auto &batch : batches) if (!batch.texture) return false;
    data.UpdateInputs();
    return dev.UploadBufferData(data.camera, &camera, sizeof(camera));
}

void Record(const FrameData &data, ICommandList *cmd, bool overlay)
{
    ICommandList::RenderPassBeginInfo pass{};
    pass.clearColor = !overlay;
    pass.clearDepth = !overlay || data.quality;
    pass.colorClear.color[0] = .05f;
    pass.colorClear.color[1] = .07f;
    pass.colorClear.color[2] = .1f;
    cmd->BeginRenderPass(pass);
    for (size_t i = overlay ? data.opaque : 0; i < (overlay ? data.batches.size() : data.opaque); ++i)
    {
        const auto &b = data.batches[i];
        cmd->SetPipeline(data.pipelines[b.pipeline]);
        cmd->SetVertexBuffer(0, data.vertices);
        cmd->SetIndexBuffer(data.indices);
        cmd->SetConstantBuffer(0, data.camera, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
        cmd->SetShaderResource(0, b.texture, ShaderStageMask::Fragment);
        cmd->SetSampler(0, b.sampler, ShaderStageMask::Fragment);
        cmd->DrawIndexed(b.count, 1, b.first);
    }
    cmd->EndRenderPass();
}

struct WebPipeline final : IRenderPipeline, ISceneExtractionStep
{
    std::function<SceneInputs()> inputs;
    mutable FrameData data;
    std::string_view GetName() const noexcept override { return "web-renderer"; }
    void Extract(const SceneExtractionContext &ctx) const override
    {
        data.valid = ctx.view && Prepare(data, inputs(), *ctx.view, ctx.timeSeconds);
    }
    uint64_t GetStructureRevision() const noexcept override
    {
        if (!data.valid) return UINT64_MAX;
        return (uint64_t(data.uploadRevision) << 32) | (data.quality ? data.effects->Structure() : 0);
    }
    bool Build(const RenderPipelineBuildContext &ctx, RenderPipelineBuildResult &result) const override
    {
        if (!data.valid) return false;
        auto &graph = ctx.renderGraph;
        auto output = result.backbuffer = graph.ImportBackbuffer(ctx.backbufferRT, ctx.backbufferTex,
            ctx.viewportWidth, ctx.viewportHeight);
        auto buffer = [&](const char *name, BufferHandle h) {
            auto id = graph.ImportRenderTarget({}, {}, name, 0, 0, Format::Unknown, false,
                                                rendergraph::RGResourceKind::Buffer);
            graph.SetResourceBinding(id, {}, {}, h);
            return id;
        };
        auto camera = buffer("Camera",data.camera);
        auto vertices = buffer("Vertices",data.vertices);
        auto indices = buffer("Indices",data.indices);
        std::unordered_map<uint32_t,uint32_t> images;
        auto batches = [&](bool overlay) {
            auto pass = graph.AddPass(overlay ? "Web.SpritesUI" : "Web.Basic");
            if (!data.sampled[overlay].empty())
            {
                pass.ReadTexture(camera).ReadTexture(vertices).ReadTexture(indices);
                for (auto handle : data.sampled[overlay])
                {
                    auto [it, inserted] = images.try_emplace(handle);
                    if (inserted) it->second = graph.ImportTexture(TextureHandle(handle),"Batch texture");
                    pass.ReadTexture(it->second);
                }
            }
            // Write-after-write orders the attachment load after scene color.
            pass.WriteRenderTarget(output).Execute(
                [this,overlay](const auto &ec) { Record(data, ec.cmd, overlay); });
        };
        if (data.quality) data.effects->Build(graph, output);
        else batches(false);
        batches(true);
        graph.AddPass("Web.Present").Present(output);
        return true;
    }
};

struct WebFeature final : IEngineFeature
{
    std::shared_ptr<WebPipeline> pipeline = std::make_shared<WebPipeline>();
    std::string_view GetName() const noexcept override { return pipeline->GetName(); }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("web-renderer"); }
    void Register(FeatureRegistrationContext &ctx) override
    {
        ctx.RegisterSceneExtractionStep(pipeline);
        ctx.RegisterRenderPipeline(pipeline, true);
    }
    bool Initialize(const FeatureInitializationContext &) override { return true; }
    void Shutdown(const FeatureShutdownContext &) override { pipeline->data = {}; }
};
} // namespace

std::unique_ptr<IEngineFeature> CreateWebRenderer(std::function<SceneInputs()> inputs)
{
    auto feature = std::make_unique<WebFeature>();
    feature->pipeline->inputs = std::move(inputs);
    return feature;
}
} // namespace kromgpu
