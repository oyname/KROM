#include "Scene.hpp"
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
    std::unique_ptr<IFence> complete;
    uint64_t submitted{};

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
        smooth = dev.CreateSampler(s);
        s.minFilter = s.magFilter = FilterMode::Nearest;
        s.addressU = s.addressV = WrapMode::Clamp;
        point = dev.CreateSampler(s);
        BufferDesc b{};
        b.byteSize = sizeof(Camera);
        b.type = BufferType::Constant;
        camera = dev.CreateBuffer(b);
        complete = dev.CreateFence(0);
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
} // namespace
bool DrawScene(IDevice &dev, ISwapchain &sc, ecs::World &world, assets::AssetPipeline &assets,
               assets::AssetRegistry &registry, MaterialSystem &, const RenderView &view, sprite2d::SpriteView &sprites,
               float time)
{
    // One WebAssembly module owns a single game and device until page reload.
    static FrameData data;
    if (!data.complete && !data.Initialize(dev, sc.GetBackbufferFormat()))
        return false;
    dev.EndFrame(); // deliver completions before applying back pressure
    if (data.submitted >= data.complete->GetValue() + 3)
        return true;
    if (!sc.AcquireForFrame())
        return !sc.NeedsRecreate();
    dev.BeginFrame();
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<Batch> batches;
    world.View<MeshComponent, WorldTransformComponent>(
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
    auto upload = [&](BufferType type, BufferHandle &h, size_t &capacity, const auto &values) {
        size_t bytes = values.size() * sizeof(values.front());
        if (!bytes)
            return true;
        if (capacity < bytes)
        {
            if (h)
                dev.DestroyBuffer(h);
            BufferDesc d{};
            d.byteSize = capacity = bytes;
            d.type = type;
            h = dev.CreateBuffer(d);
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
    dev.UploadBufferData(data.camera, &camera, sizeof(camera));
    auto cmd = dev.CreateCommandList();
    cmd->Begin();
    ICommandList::RenderPassBeginInfo pass{};
    pass.colorClear.color[0] = .05f;
    pass.colorClear.color[1] = .07f;
    pass.colorClear.color[2] = .1f;
    cmd->BeginRenderPass(pass);
    for (auto b : batches)
    {
        if (!b.texture)
            return false;
        cmd->SetPipeline(data.pipelines[b.pipeline]);
        cmd->SetVertexBuffer(0, data.vertices);
        cmd->SetIndexBuffer(data.indices);
        cmd->SetConstantBuffer(0, data.camera, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
        cmd->SetShaderResource(0, b.texture, ShaderStageMask::Fragment);
        cmd->SetSampler(0, b.sampler, ShaderStageMask::Fragment);
        cmd->DrawIndexed(b.count, 1, b.first);
    }
    cmd->EndRenderPass();
    cmd->End();
    cmd->Submit();
    data.complete->Signal(++data.submitted);
    sc.Present(true);
    dev.EndFrame();
    return true;
}
} // namespace kromgpu
