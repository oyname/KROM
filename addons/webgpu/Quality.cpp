#include "Quality.hpp"
#include "Context.hpp"
#include "addons/shadow/ShadowViewBuilder.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "ecs/HierarchyState.hpp"
#include <emscripten.h>
#include <fstream>
#include <deque>
#include <unordered_map>

namespace kromgpu
{
using namespace engine;
using namespace engine::renderer;
using namespace engine::math;

wgpu::TextureView NativeView(IDevice &, TextureHandle);

namespace
{
using F = wgpu::TextureFormat;
using Entry = wgpu::BindGroupEntry;
constexpr F hdr = F::RGBA16Float;
constexpr F z32 = F::Depth32Float;

struct Frame
{
    Mat4 vp, inverseVP, lightVP[4];
    Vec4 eye, forward, light, sun, ambient;
    Vec4 splits, texels, bias, shadow, flags;
};
struct Object
{
    Mat4 model, inverse;
    Vec4 color, params, emission, uv, options;
};
struct Vertex
{
    Vec3 p, n;
    Vec4 t;
    Vec2 uv;
    Vec4 tint;
};
static_assert(sizeof(Frame) == 544 && sizeof(Object) == 208 && sizeof(Vertex) == 64);

wgpu::Buffer Buffer(wgpu::BufferUsage usage, size_t size, const void *data = nullptr)
{
    wgpu::BufferDescriptor d{};
    d.size = size;
    d.usage = usage | wgpu::BufferUsage::CopyDst;
    auto b = Get().device.CreateBuffer(&d);
    if (data) Get().device.GetQueue().WriteBuffer(b, 0, data, size);
    return b;
}

wgpu::TextureView Image(F format, uint32_t w, uint32_t h,
                        wgpu::TextureUsage usage = wgpu::TextureUsage::RenderAttachment,
                        const void *data = nullptr)
{
    wgpu::TextureDescriptor d{};
    d.format = format;
    d.size = {w,h,1};
    d.usage = usage | wgpu::TextureUsage::TextureBinding;
    auto texture = Get().device.CreateTexture(&d);
    if (data)
    {
        wgpu::TexelCopyTextureInfo dst{};
        dst.texture = texture;
        wgpu::TexelCopyBufferLayout layout{};
        layout.bytesPerRow = w * 4;
        Get().device.GetQueue().WriteTexture(&dst, data, size_t(w)*h*4, &layout, &d.size);
    }
    return texture.CreateView();
}

Entry Bind(uint32_t slot, const wgpu::Buffer &b)
{
    Entry e{};
    e.binding = slot;
    e.buffer = b;
    e.size = b.GetSize();
    return e;
}
Entry Bind(uint32_t slot, const wgpu::TextureView &t)
{
    Entry e{};
    e.binding = slot;
    e.textureView = t;
    return e;
}
Entry Bind(uint32_t slot, const wgpu::Sampler &s)
{
    Entry e{};
    e.binding = slot;
    e.sampler = s;
    return e;
}
template<class Pipeline>
wgpu::BindGroup Group(const Pipeline &pipeline, std::initializer_list<Entry> entries)
{
    wgpu::BindGroupDescriptor desc{};
    desc.layout = pipeline.GetBindGroupLayout(0);
    desc.entryCount = entries.size();
    desc.entries = entries.begin();
    return Get().device.CreateBindGroup(&desc);
}
wgpu::ShaderModule Shader(const char *path)
{
    std::ifstream in(path);
    std::string source{std::istreambuf_iterator<char>(in), {}};
    wgpu::ShaderSourceWGSL code{};
    code.code = source.c_str();
    wgpu::ShaderModuleDescriptor d{};
    d.nextInChain = &code;
    d.label = path;
    return Get().device.CreateShaderModule(&d);
}
wgpu::RenderPipeline Pipeline(const wgpu::ShaderModule &vs, const wgpu::ShaderModule &ps,
                              const char *entry, std::initializer_list<F> colors, bool mesh = false)
{
    wgpu::RenderPipelineDescriptor d{};
    d.label = entry;
    d.vertex.module = vs;
    d.vertex.entryPoint = mesh ? "main" : "fullscreen";
    wgpu::VertexAttribute attributes[5]{};
    const wgpu::VertexFormat types[] = {wgpu::VertexFormat::Float32x3,wgpu::VertexFormat::Float32x3,
        wgpu::VertexFormat::Float32x4,wgpu::VertexFormat::Float32x2,wgpu::VertexFormat::Float32x4};
    const size_t offsets[] = {offsetof(Vertex,p),offsetof(Vertex,n),offsetof(Vertex,t),offsetof(Vertex,uv),offsetof(Vertex,tint)};
    wgpu::VertexBufferLayout layout{};
    wgpu::DepthStencilState depth{};
    if (mesh)
    {
        for (unsigned i=0;i<5;++i)
        {
            attributes[i].format = types[i];
            attributes[i].offset = offsets[i];
            attributes[i].shaderLocation = i;
        }
        layout.arrayStride = sizeof(Vertex);
        layout.attributeCount = 5;
        layout.attributes = attributes;
        d.vertex.buffers = &layout;
        d.vertex.bufferCount = 1;
        depth.format = z32;
        depth.depthCompare = wgpu::CompareFunction::Less;
        depth.depthWriteEnabled = true;
        if (colors.size() == 0)
        {
            // Cover the bilinear PCF footprint on grazing receivers.
            depth.depthBias = 2;
            depth.depthBiasSlopeScale = 1.8f;
        }
        d.depthStencil = &depth;
    }
    wgpu::ColorTargetState targets[4]{};
    wgpu::FragmentState fragment{};
    fragment.module = ps;
    fragment.entryPoint = entry;
    for (auto format : colors) targets[fragment.targetCount++].format = format;
    fragment.targets = targets;
    d.fragment = &fragment;
    return Get().device.CreateRenderPipeline(&d);
}

wgpu::RenderPassEncoder Begin(wgpu::CommandEncoder &encoder, const char *name,
                               std::initializer_list<wgpu::TextureView> outputs,
                               wgpu::TextureView depth = nullptr)
{
    wgpu::RenderPassDescriptor d{};
    d.label = name;
    wgpu::RenderPassColorAttachment colors[4]{};
    for (auto &view : outputs)
    {
        auto &c = colors[d.colorAttachmentCount++];
        c.view = view;
        c.loadOp = wgpu::LoadOp::Clear;
        c.storeOp = wgpu::StoreOp::Store;
    }
    d.colorAttachments = colors;
    wgpu::RenderPassDepthStencilAttachment z{};
    if (depth)
    {
        z.view = depth;
        z.depthLoadOp = wgpu::LoadOp::Clear;
        z.depthStoreOp = wgpu::StoreOp::Store;
        z.depthClearValue = 1;
        d.depthStencilAttachment = &z;
    }
    return encoder.BeginRenderPass(&d);
}
struct Geometry
{
    wgpu::Buffer vertices, indices;
    std::vector<Vertex> cpu;
    std::vector<uint32_t> faces;
    bool used = false;
    void Update(const assets::SubMeshData &s, const SkinComponent *skin)
    {
        used = true;
        if (vertices && !skin) return;
        const size_t n = s.positions.size()/3;
        cpu.resize(n);
        for (size_t i=0;i<n;++i)
        {
            auto &v = cpu[i];
            auto vec = [&](const auto &p){ return Vec3{p[3*i],p[3*i+1],p[3*i+2]}; };
            auto rgba = [&](const auto &p){ return Vec4{p[4*i],p[4*i+1],p[4*i+2],p[4*i+3]}; };
            v.p = vec(s.positions);
            v.n = s.normals.size() >= 3*n ? vec(s.normals) : Vec3::Up();
            v.t = s.tangents.size() >= 4*n ? rgba(s.tangents) : Vec4{};
            v.uv = s.uvs.size() >= 2*n ? Vec2{s.uvs[i*2],s.uvs[i*2+1]} : Vec2{};
            v.tint = s.colors.size() >= 4*n ? rgba(s.colors) : Vec4::One();
            if (skin && s.boneIndices.size() >= 4*n && s.boneWeights.size() >= 4*n)
            {
                Vec3 p{}, normal{}, t{};
                float sum = 0;
                for (size_t j=4*i;j<4*i+4;++j)
                {
                    float w = s.boneWeights[j];
                    if (w <= 0 || s.boneIndices[j] >= skin->bonePalette.size()) continue;
                    auto bone = skin->skeletonToMesh * skin->bonePalette[s.boneIndices[j]];
                    p += bone.TransformPoint(v.p)*w;
                    normal += bone.TransformDirection(v.n)*w;
                    t += bone.TransformDirection(v.t.xyz())*w;
                    sum += w;
                }
                if (sum > 0)
                {
                    v.p = p*(1.f/sum);
                    v.n = normal.Normalized();
                    v.t = {t.Normalized(), v.t.w};
                }
            }
        }
        if (!vertices)
        {
            faces = s.indices;
            if (faces.empty()) for (uint32_t i=0;i<n;++i) faces.push_back(i);
            vertices = Buffer(wgpu::BufferUsage::Vertex,n*sizeof(Vertex));
            indices = Buffer(wgpu::BufferUsage::Index,faces.size()*4,faces.data());
        }
        Get().device.GetQueue().WriteBuffer(vertices,0,cpu.data(),n*sizeof(Vertex));
    }
};
struct Draw
{
    Geometry *mesh{};
    Object object{};
    wgpu::Buffer uniform;
    wgpu::BindGroup surface, shadow;
    bool casts{};
};

struct Quality
{
    wgpu::RenderPipeline surface, caster, lighting, trace, blur, composite;
    wgpu::Buffer frame;
    wgpu::Sampler repeat, compare;
    wgpu::TextureView atlas, depth, base, normals, emission, factors, color, weight, specular, hits, filtered;
    uint32_t width{}, height{}, tile{};
    std::unordered_map<std::string,wgpu::TextureView> textures;
    std::unordered_map<const assets::SubMeshData *,Geometry> meshes;
    std::deque<Geometry> animated;
    std::vector<Draw> draws;
    int mask{}, debug{};
    bool enabled{};

    Quality()
    {
        int settings = EM_ASM_INT({
            const q = new URLSearchParams(location.search);
            if(q.get('quality') !== '1') return -1;
            return (Number(q.get('effects') ?? '3') & 7) | ((Number(q.get('debug')) & 31)<<3)
                | (q.get('cascades') === '1' ? 256 : 0);
        });
        if (settings < 0) return;
        mask = settings & 3;
        debug = (settings >> 3) & 31;
        wgpu::Limits limits{};
        Get().device.GetLimits(&limits);
        if (limits.maxColorAttachments < 4 || limits.maxColorAttachmentBytesPerSample < 32 ||
            limits.maxSampledTexturesPerShaderStage < 10 || limits.maxTextureDimension2D < 2048)
        {
            printf("KROM basic: insufficient texture or color attachment limits\n");
            return;
        }
        enabled = true;
        frame = Buffer(wgpu::BufferUsage::Uniform,sizeof(Frame));
        wgpu::SamplerDescriptor s{};
        s.magFilter = s.minFilter = wgpu::FilterMode::Linear;
        s.addressModeU = s.addressModeV = wgpu::AddressMode::Repeat;
        repeat = Get().device.CreateSampler(&s);
        s.addressModeU = s.addressModeV = wgpu::AddressMode::ClampToEdge;
        s.compare = wgpu::CompareFunction::LessEqual;
        compare = Get().device.CreateSampler(&s);
        surface = Pipeline(Shader("/web_surface.vs.wgsl"),Shader("/web_surface.ps.wgsl"),"main",
                           {hdr,hdr,hdr,F::RGBA8Unorm},true);
        caster = Pipeline(Shader("/web_shadow.vs.wgsl"),Shader("/web_shadow.ps.wgsl"),"main",{},true);
        auto post = Shader("/web_lighting.wgsl");
        lighting = Pipeline(post,post,"lighting",{hdr,hdr,hdr});
        trace = Pipeline(post,post,"trace",{hdr});
        blur = Pipeline(post,post,"blur",{hdr});
        composite = Pipeline(post,post,"composite",{Get().format});
        printf("KROM quality: directional shadows %d, SSR %d, GI %d, debug %d\n",mask&1,(mask>>1)&1,(mask>>2)&1,debug);
    }

    void Resize(uint32_t w,uint32_t h,uint32_t resolution)
    {
        if (resolution != tile)
        {
            tile = resolution;
            atlas = Image(z32,tile*2,tile*2);
        }
        if (w == width && h == height) return;
        width = w;
        height = h;
        depth = Image(z32,w,h);
        base = Image(hdr,w,h);
        normals = Image(hdr,w,h);
        emission = Image(hdr,w,h);
        factors = Image(F::RGBA8Unorm,w,h);
        color = Image(hdr,w,h);
        weight = Image(hdr,w,h);
        specular = Image(hdr,w,h);
        hits = Image(hdr,w,h);
        filtered = Image(hdr,w,h);
    }

    wgpu::TextureView Texture(assets::AssetPipeline &assets, assets::AssetRegistry &registry,
                              const std::string &path, bool srgb)
    {
        auto key = (srgb ? "color:" : "data:")+path;
        if (textures.contains(key)) return textures.at(key);
        sprite2d::SpriteImage image;
        if (path.empty() || !sprite2d::LoadSpriteImage(assets, registry, path, image))
        {
            if (!path.empty()) fprintf(stderr,"KROM quality: missing texture %s\n",path.c_str());
            image.width = image.height = 1;
            image.rgba = {255,255,255,255};
        }
        return textures[key] = Image(srgb ? F::RGBA8UnormSrgb : F::RGBA8Unorm,image.width,image.height,
                                      wgpu::TextureUsage::CopyDst,image.rgba.data());
    }

    collision::AABB Collect(ecs::World &world, assets::AssetPipeline &assets, assets::AssetRegistry &registry,
                            const RenderView &view)
    {
        collision::AABB bounds{{1e20f,1e20f,1e20f},{-1e20f,-1e20f,-1e20f}};
        for (auto &[key,m] : meshes) m.used = false;
        size_t count = 0;
        animated.clear();
        world.View<MeshComponent,WorldTransformComponent>([&](EntityID id, MeshComponent &mc, WorldTransformComponent &wt) {
            if (!mc.visible || !(mc.layerMask & view.visibilityLayerMask) ||
                !IsEntityActiveInHierarchy(world,id) || !IsEntityVisibleInHierarchy(world,id)) return;
            auto *mesh = registry.meshes.Get(mc.mesh);
            if (!mesh) return;
            auto *mat = world.Get<MaterialComponent>(id);
            auto *skin = world.Get<SkinComponent>(id);
            for (auto &s : mesh->submeshes)
            {
                if (s.positions.size() < 9) continue;
                auto mh = mat ? mat->material : MaterialHandle{};
                if (mat)
                    if (auto *slot = mat->FindSlotOverride(uint32_t(&s-mesh->submeshes.data())))
                        mh = slot->material;
                if (!mh && s.materialIndex < mesh->materialHandles.size()) mh = mesh->materialHandles[s.materialIndex];
                auto *m = registry.materials.Get(mh);
                if (count == draws.size()) draws.emplace_back();
                auto &d = draws[count++];
                auto &g = skin ? animated.emplace_back() : meshes[&s];
                g.Update(s,skin);
                d.mesh = &g;
                d.casts = mc.castShadows && (!m || m->castShadows);
                auto &o = d.object;
                o.model = wt.matrix;
                o.inverse = wt.inverse;
                o.color = m ? m->baseColorFactor : Vec4::One();
                o.params = {m ? m->PbrRoughness() : .65f, m ? m->PbrMetallic() : 0.f,
                            m ? m->PbrSpecular() : .5f,
                            m && m->alphaMode == assets::MaterialAlphaMode::Mask ? m->alphaCutoff : -1.f};
                o.emission = m ? Vec4{m->emissiveFactor*m->PbrEmissiveStrength(),
                                      m->normalTexture.path.empty() ? 0 : m->PbrNormalStrength()} : Vec4{};
                o.uv = m ? Vec4{m->uvScale.x,m->uvScale.y,m->uvOffset.x,m->uvOffset.y} : Vec4{1,1,0,0};
                auto x = o.model.TransformDirection({1,0,0});
                auto y = o.model.TransformDirection({0,1,0});
                auto z = o.model.TransformDirection({0,0,1});
                o.options = {m ? m->PbrOcclusion() : 1, m && m->templateName=="unlit" ? 1.f : 0.f,
                             Vec3::Dot(Vec3::Cross(x,y),z) < 0 ? -1.f : 1.f,0};
                for (auto &v : g.cpu)
                {
                    auto p = o.model.TransformPoint(v.p);
                    bounds.min = {std::min(p.x,bounds.min.x),std::min(p.y,bounds.min.y),std::min(p.z,bounds.min.z)};
                    bounds.max = {std::max(p.x,bounds.max.x),std::max(p.y,bounds.max.y),std::max(p.z,bounds.max.z)};
                }
                if (!d.uniform) d.uniform = Buffer(wgpu::BufferUsage::Uniform,sizeof(Object));
                Get().device.GetQueue().WriteBuffer(d.uniform,0,&o,sizeof(o));
                auto texture = [&](const std::string &path, bool srgb=false){return Texture(assets,registry,path,srgb);};
                auto albedo = texture(m ? m->baseColorTexture.path : mat ? mat->baseColorTexturePath : "",true);
                d.surface = Group(surface,{Bind(0,frame),Bind(1,d.uniform),Bind(16,albedo),Bind(40,repeat),
                    Bind(17,texture(m ? m->normalTexture.path : "")),
                    Bind(18,texture(m ? m->metallicRoughnessTexture.path : "")),
                    Bind(19,texture(m ? m->occlusionTexture.path : "")),
                    Bind(20,texture(m ? m->emissiveTexture.path : "",true))});
                d.shadow = Group(caster,{Bind(0,frame),Bind(1,d.uniform),Bind(16,albedo),Bind(40,repeat)});
            }
        });
        draws.resize(count);
        std::erase_if(meshes,[](auto &item){return !item.second.used;});
        return bounds;
    }

    void Render(IDevice &dev, ISwapchain &sc, ecs::World &world, const RenderView &view, collision::AABB bounds)
    {
        Frame f{};
        f.vp = view.projection * view.view;
        f.inverseVP = f.vp.Inverse();
        f.eye = {view.cameraPosition,1};
        f.forward = {view.view.Inverse().TransformDirection(Vec3::Forward()).Normalized(),0};
        f.ambient = {view.ambientColor*view.ambientIntensity,0};
        LightComponent sun{};
        WorldTransformComponent transform{};
        float intensity = 0;
        world.View<LightComponent,WorldTransformComponent>([&](EntityID id, LightComponent &light, WorldTransformComponent &wt) {
            if (light.type != LightType::Directional || light.intensity <= intensity ||
                !(light.layerMask & view.lightLayerMask) || !IsEntityActiveInHierarchy(world,id)) return;
            sun = light;
            transform = wt;
            intensity = light.intensity;
        });
        f.light = {transform.matrix.TransformDirection({0,0,1}).Normalized(),0};
        f.sun = {sun.color*intensity,0};
        auto &s = sun.shadowSettings;
        uint32_t cascades = (mask&1) && intensity && sun.castShadows && s.enabled ?
                            std::clamp(s.cascadeCount,1u,4u) : 0u;
        Resize(sc.GetWidth(),sc.GetHeight(),cascades ? std::clamp(s.resolution,128u,2048u) : 1u);
        f.flags = {float(mask),float(debug),float(width),float(height)};
        f.shadow = {float(cascades),float(tile),s.strength,s.normalBias};
        const float near = std::max(view.nearPlane,.001f);
        const float far = std::max(near+.01f,std::min(s.maxDistance,view.farPlane));
        float start = near;
        float splits[4]{}, texels[4]{}, bias[4]{};
        for (uint32_t i=0;i<cascades;++i)
        {
            float t = float(i+1)/cascades;
            float end = std::lerp(near+(far-near)*t,near*std::pow(far/near,t),s.cascadeLambda);
            splits[i] = end;
            std::array<Vec3,8> corners{};
            for (int j=0;j<8;++j)
            {
                float distance = (j&4) ? end : start;
                auto h = view.projection * Vec4{0,0,-distance,1};
                auto p = f.inverseVP * Vec4{(j&1) ? 1.f : -1.f,(j&2) ? 1.f : -1.f,h.z/h.w,1};
                corners[j] = p.xyz()*(1.f/p.w);
            }
            addons::shadow::ShadowRequest req{};
            req.effectiveResolution = tile;
            addons::shadow::ShadowViewBuilder::BuildDirectional(sun,transform,bounds,bounds,req,&corners);
            const auto &v = req.views.front();
            f.lightVP[i] = v.viewProj;
            texels[i] = 2.f/(v.proj.m[0][0]*tile);
            bias[i] = s.bias/(v.farPlane-v.nearPlane);
            start = end*.9f;
        }
        f.splits = {splits[0],splits[1],splits[2],splits[3]};
        f.texels = {texels[0],texels[1],texels[2],texels[3]};
        f.bias = {bias[0],bias[1],bias[2],bias[3]};
        auto &device = Get().device;
        device.GetQueue().WriteBuffer(frame,0,&f,sizeof(f));
        auto encoder = device.CreateCommandEncoder();
        auto geometry = [&](wgpu::RenderPassEncoder pass,bool shadows) {
            pass.SetPipeline(shadows ? caster : surface);
            for (unsigned i=0;i<(shadows ? cascades : 1u);++i)
            {
                if (shadows) pass.SetViewport((i%2)*tile,(i/2)*tile,tile,tile,0,1);
                for (auto &draw : draws)
                {
                    if (shadows && !draw.casts) continue;
                    pass.SetBindGroup(0,shadows ? draw.shadow : draw.surface);
                    pass.SetVertexBuffer(0,draw.mesh->vertices);
                    pass.SetIndexBuffer(draw.mesh->indices,wgpu::IndexFormat::Uint32);
                    pass.DrawIndexed(draw.mesh->faces.size(),1,0,0,i);
                }
            }
            pass.End();
        };
        geometry(Begin(encoder,"Directional cascades",{},atlas),true);
        geometry(Begin(encoder,"Surface",{base,normals,emission,factors},depth),false);
        auto screen = [&](wgpu::RenderPassEncoder pass, const wgpu::RenderPipeline &pipeline,
                          std::initializer_list<Entry> bindings) {
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0,Group(pipeline,bindings));
            pass.Draw(3);
            pass.End();
        };
        screen(Begin(encoder,"HDR lighting",{color,weight,specular}),lighting,
               {Bind(0,frame),Bind(1,depth),Bind(2,normals),Bind(3,base),Bind(4,emission),
                Bind(5,factors),Bind(6,atlas),Bind(7,compare)});
        if (mask&2)
        {
            screen(Begin(encoder,"SSR trace",{hits}),trace,
                   {Bind(0,frame),Bind(1,depth),Bind(2,normals),Bind(8,color)});
            screen(Begin(encoder,"SSR horizontal",{filtered}),blur,
                   {Bind(0,frame),Bind(1,depth),Bind(2,normals),Bind(11,hits)});
        }
        screen(Begin(encoder,"SSR composite and AgX",{NativeView(dev,{})}),composite,
               {Bind(0,frame),Bind(1,depth),Bind(2,normals),Bind(8,color),Bind(9,weight),Bind(10,specular),Bind(11,filtered)});
        auto command = encoder.Finish();
        device.GetQueue().Submit(1,&command);
    }
};
} // namespace

bool DrawQuality(IDevice &dev,ISwapchain &sc,ecs::World &world,assets::AssetPipeline &assets,
                 assets::AssetRegistry &registry,const RenderView &view)
{
    static Quality quality;
    if (!quality.enabled) return false;
    auto bounds = quality.Collect(world,assets,registry,view);
    if (quality.draws.empty()) return false;
    quality.Render(dev,sc,world,view,bounds);
    EM_ASM({ if (Number.isInteger(Module.galleryFrame))
        Module.galleryPresented = (Module.galleryPresented || 0) + 1; });
    return true;
}
} // namespace kromgpu
