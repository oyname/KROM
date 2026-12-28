#include "Quality.hpp"
#include "addons/webgpu/BlockUpload.hpp"
#include "assets/PreparedTexture.hpp"
#include "core/PathUtf8.hpp"
#include "addons/webgpu/Native.hpp"
#include "collision/SceneBvh.hpp"
#include "renderer/IBLCacheSerializer.hpp"
#include "addons/shadow/ShadowViewBuilder.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "ecs/HierarchyState.hpp"
#include <emscripten.h>
#include <fstream>
#include <array>
#include <unordered_map>

namespace kromgpu
{
using namespace engine;
using namespace engine::renderer;
using namespace engine::math;

using namespace engine::rendergraph;
namespace
{
using F = wgpu::TextureFormat;
using Entry = wgpu::BindGroupEntry;
constexpr F hdr = F::RGBA16Float;
constexpr F z32 = F::Depth32Float;

struct LocalLight
{
    Vec4 positionRange, colorOuter, directionInner, shadow;
};
struct Frame
{
    Mat4 vp, inverseVP, lightVP[4];
    Vec4 eye, forward, light, sun, ambient;
    Vec4 splits, texels, bias, shadow, flags;
    Mat4 previousVP;
    Vec4 previousEye, previousForward, gi;
    Vec4 dirtyLo, dirtyHi, background;
    Vec4 lightInfo;
    LocalLight local[8];
    Vec4 ssr;
};
struct Object
{
    Mat4 model, inverse;
    Vec4 color, params, emission, uv, options, mixA, mixB, normalBlend, normalUV, detailUV;
};
struct Vertex
{
    Vec3 p, n;
    Vec4 t;
    Vec2 uv;
    Vec4 tint;
};
static_assert(sizeof(Frame) == 1248 && sizeof(Object) == 288 && sizeof(Vertex) == 64);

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
struct Bindings
{
    BindGroups &groups;
    explicit Bindings(IDevice &dev) : groups(DeviceGroups(dev)) {}
    template<class P>
    wgpu::BindGroup Group(const P &pipeline, std::initializer_list<Entry> entries)
    {
        return groups.Find(pipeline, entries);
    }
};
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
wgpu::TextureView Cube(uint32_t size,uint32_t levels,const std::vector<uint8_t> &data)
{
    wgpu::TextureDescriptor d{};
    d.size = {size,size,6};
    d.mipLevelCount = levels;
    d.format = hdr;
    d.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    wgpu::TexelCopyTextureInfo dst{};
    dst.texture = Get().device.CreateTexture(&d);
    size_t offset = 0;
    for (uint32_t mip=0; mip<levels; ++mip)
    {
        dst.mipLevel = mip;
        wgpu::Extent3D extent{size,size,6};
        wgpu::TexelCopyBufferLayout layout{};
        layout.bytesPerRow = size*8;
        layout.rowsPerImage = size;
        size_t bytes = size_t(size)*size*48;
        Get().device.GetQueue().WriteTexture(&dst,data.data()+offset,bytes,&layout,&extent);
        offset += bytes;
        size = std::max(1u,size/2);
    }
    wgpu::TextureViewDescriptor view{};
    view.dimension = wgpu::TextureViewDimension::Cube;
    view.arrayLayerCount = 6;
    view.mipLevelCount = levels;
    return dst.texture.CreateView(&view);
}

struct Geometry
{
    collision::AABB local;
    std::shared_ptr<collision::MeshBvh> tree;
    wgpu::Buffer vertices, indices;
    std::vector<Vertex> cpu;
    std::vector<uint32_t> faces;
    std::vector<Mat4> palette;
    std::vector<Mat4> meshBones;
    std::vector<collision::BvhTriangle> poseTriangles;
    std::vector<collision::BvhNode> poseNodes;
    Mat4 skeletonToMesh{};
    uint64_t assetKey{};
    bool posed{}, poseDirty{};
    void UploadPose(const collision::GpuBvhInstance &instance,const wgpu::Buffer &nodes,
                    const wgpu::Buffer &triangles)
    {
        // The shared SceneBvh owns immutable topology. Refit this instance's
        // binary BLAS bottom-up in its own portion of the GPU pool, preserving
        // primitive order and the triangle IDs used by the lighting cache.
        if (poseTriangles.empty())
        {
            poseTriangles=tree->Triangles();
            poseNodes=tree->Nodes();
        }
        for (auto &tri : poseTriangles)
        {
            const auto *v=faces.data()+size_t(tri.primitive)*3;
            auto store=[](float (&to)[3],const Vec3 &p){to[0]=p.x;to[1]=p.y;to[2]=p.z;};
            store(tri.v0,cpu[v[0]].p);
            store(tri.v1,cpu[v[1]].p);
            store(tri.v2,cpu[v[2]].p);
        }
        for (auto it=poseNodes.rbegin();it!=poseNodes.rend();++it)
        {
            auto &box=*it;
            for (int k=0;k<3;++k)
            {
                if (!box.count)
                {
                    box.min[k]=std::min(poseNodes[box.a].min[k],poseNodes[box.a+1].min[k]);
                    box.max[k]=std::max(poseNodes[box.a].max[k],poseNodes[box.a+1].max[k]);
                    continue;
                }
                float lo=1e30f,hi=-1e30f;
                for (uint32_t j=0;j<box.count;++j)
                {
                    const auto &tri=poseTriangles[box.a+j];
                    lo=std::min({lo,tri.v0[k],tri.v1[k],tri.v2[k]});
                    hi=std::max({hi,tri.v0[k],tri.v1[k],tri.v2[k]});
                }
                box.min[k]=lo;
                box.max[k]=hi;
            }
        }
        auto queue=Get().device.GetQueue();
        queue.WriteBuffer(nodes,size_t(instance.blasNodeOffset)*sizeof(collision::BvhNode),
                          poseNodes.data(),poseNodes.size()*sizeof(collision::BvhNode));
        queue.WriteBuffer(triangles,size_t(instance.blasTriangleOffset)*sizeof(collision::BvhTriangle),
                          poseTriangles.data(),poseTriangles.size()*sizeof(collision::BvhTriangle));
        poseDirty=false;
    }
    bool used = false;
    void Update(const assets::SubMeshData &s, const SkinComponent *skin,uint64_t key)
    {
        if (vertices && key!=assetKey) *this=Geometry{};
        assetKey=key;
        used = true;
        if (vertices && !skin) return;
        if (skin)
        {
            if (vertices && palette.size()==skin->bonePalette.size() &&
                std::memcmp(&skeletonToMesh,&skin->skeletonToMesh,sizeof(Mat4))==0 &&
                (palette.empty() || !std::memcmp(palette.data(),skin->bonePalette.data(),palette.size()*sizeof(Mat4))))
                return;
            palette=skin->bonePalette;
            skeletonToMesh=skin->skeletonToMesh;
            meshBones.resize(palette.size());
            for (size_t j=0;j<palette.size();++j) meshBones[j]=skeletonToMesh*palette[j];
            posed=poseDirty=true;
        }
        const size_t n = s.positions.size()/3;
        cpu.resize(n);
        local={{1e20f,1e20f,1e20f},{-1e20f,-1e20f,-1e20f}};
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
                    const auto &bone=meshBones[s.boneIndices[j]];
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
            local.min = {std::min(v.p.x,local.min.x),std::min(v.p.y,local.min.y),std::min(v.p.z,local.min.z)};
            local.max = {std::max(v.p.x,local.max.x),std::max(v.p.y,local.max.y),std::max(v.p.z,local.max.z)};
        }
        if (!vertices)
        {
            faces = s.indices;
            if (faces.empty()) for (uint32_t i=0;i<n;++i) faces.push_back(i);
        }
        if (s.tangents.size() < 4*n && s.uvs.size() >= 2*n)
        {
            std::vector<Vec3> tangents(n),bitangents(n);
            for (size_t j=0;j+2<faces.size();j+=3)
            {
                if (faces[j]>=n || faces[j+1]>=n || faces[j+2]>=n) continue;
                auto &a=cpu[faces[j]], &b=cpu[faces[j+1]], &c=cpu[faces[j+2]];
                auto d1=b.uv-a.uv, d2=c.uv-a.uv;
                auto e1=b.p-a.p, e2=c.p-a.p;
                float det=d1.x*d2.y-d1.y*d2.x;
                if (std::abs(det)<1e-8f) continue;
                for (int k=0;k<3;++k)
                {
                    tangents[faces[j+k]]+=(e1*d2.y-e2*d1.y)*(1.f/det);
                    bitangents[faces[j+k]]+=(e2*d1.x-e1*d2.x)*(1.f/det);
                }
            }
            for (size_t j=0;j<n;++j)
            {
                auto t=tangents[j].Normalized();
                cpu[j].t={t,Vec3::Dot(Vec3::Cross(cpu[j].n,t),bitangents[j])<0 ? -1.f : 1.f};
            }
        }
        if (!vertices)
        {
            vertices = Buffer(wgpu::BufferUsage::Vertex,n*sizeof(Vertex));
            indices = Buffer(wgpu::BufferUsage::Index,faces.size()*4,faces.data());
        }
        Get().device.GetQueue().WriteBuffer(vertices,0,cpu.data(),n*sizeof(Vertex));
    }
};
struct Draw
{
    uint64_t key{},version{};
    Geometry *mesh{};
    Object object{};
    Vec3 cacheColor{},cacheEmission{};
    wgpu::Buffer uniform;
    wgpu::BindGroup surface, shadow;
    std::array<wgpu::TextureView,6> bound;
    bool casts{};
};


// Reuse KROM's packed TLAS/BLAS and their own version counters. The browser
// owns two probe sets, so no compute pass aliases a sampled subresource.
struct Indirect : Bindings
{
    using Bindings::Bindings;
    // Do not truncate the path count to zero on detailed meshes. The very
    // same count determines allocation, link offsets and both GPU dispatches.
    struct Paint { Vec4 diffuse,emission; uint32_t first,count,taps,linkOffset; };
    static_assert(sizeof(Paint)==48);
    wgpu::Buffer cache, previousCache, links, emitters;
    static constexpr uint32_t pathCount=128, scatterDepth=6;
    static constexpr size_t emitterBytes=pathCount*scatterDepth*3*sizeof(Vec4);
    uint32_t localCount{};
    wgpu::ComputePipeline update, propagate, rayTest, scatter;
    bool updateCache{}, verify{};
    std::vector<Mat4> models;
    collision::SceneBvh bvh;
    wgpu::ComputePipeline gather, farCascade;
    wgpu::Buffer top,instances,nodes,triangles,materials;
    wgpu::TextureView light[2], geo[2], farField;
    uint64_t version{}, pool{};
    uint32_t width{}, height{}, current{};
    Frame previous{};
    bool history{}, split{}, warned{}, reuse{};
    std::vector<Paint> oldPaint;

    void Init(const wgpu::ShaderModule &module,bool cascades)
    {
        split = cascades;
        auto create = [&](const char *entry){
            wgpu::ComputePipelineDescriptor d{};
            d.compute.module = module;
            d.compute.entryPoint = entry;
            d.label = entry;
            return Get().device.CreateComputePipeline(&d);
        };
        gather = create("gather");
        farCascade = create("farCascade");
        update = create("updateSurfaces");
        propagate = create("propagateLight");
        scatter = create("scatterLight");
        emitters=Buffer(wgpu::BufferUsage::Storage,emitterBytes);
        verify = EM_ASM_INT({return new URLSearchParams(location.search).get("checkRays")==="1";});
        if (verify) rayTest = create("checkRays");
    }
    void Resize(uint32_t w,uint32_t h)
    {
        if (width==w && height==h) return;
        width=w;
        height=h;
        history=false;
        for (auto &t : light) t=Image(hdr,(w+7)/8,(h+7)/8,wgpu::TextureUsage::StorageBinding);
        for (auto &t : geo) t=Image(hdr,(w+7)/8,(h+7)/8,wgpu::TextureUsage::StorageBinding);
        farField=Image(hdr,((w+15)/16)*8,((h+15)/16)*8,wgpu::TextureUsage::StorageBinding);
    }
    template<class T>
    static void Upload(wgpu::Buffer &b,const std::vector<T> &values)
    {
        size_t bytes = values.size()*sizeof(T);
        if (!b || b.GetSize()!=bytes) b=Buffer(wgpu::BufferUsage::Storage,bytes);
        Get().device.GetQueue().WriteBuffer(b,0,values.data(),bytes);
    }
    static bool WithinBudget(const std::vector<Draw> &draws)
    {
        // Conservative bound before allocating the CPU trees. Each input
        // triangle needs at most two nodes and one packed triangle.
        if (draws.size()>65535) return false;
        size_t total = emitterBytes + draws.size()*(sizeof(Paint)+sizeof(collision::GpuBvhInstance)+64);
        for (const auto &d : draws)
        {
            size_t n=d.mesh->faces.size()/3;
            total+=n*176+std::max(n,std::min<size_t>(4096,n*64))*sizeof(uint32_t);
        }
        return total <= 64u*1024u*1024u;
    }
    bool Prepare(std::vector<Draw> &draws,Frame &f)
    {
        if (!WithinBudget(draws))
        {
            if (!warned) printf("KROM quality: BVH budget exceeded, using environment lighting\n");
            warned=true;
            history=false;
            return false;
        }
        std::vector<collision::SceneBvhInstanceDesc> descriptions;
        std::vector<Paint> colors;
        uint32_t total=0,linkCount=0;
        bool lightChanged = std::memcmp(&previous.lightInfo,&f.lightInfo,sizeof(Vec4)) ||
                            std::memcmp(&previous.sun,&f.sun,sizeof(Vec4)) ||
                            std::memcmp(&previous.local,&f.local,sizeof(f.local)) ||
                            std::memcmp(&previous.ambient,&f.ambient,sizeof(Vec4)) ||
                            std::memcmp(&previous.light,&f.light,sizeof(Vec4));
        localCount=uint32_t(f.lightInfo.x);
        updateCache=false;
        for (auto &d : draws)
        {
            auto &mesh=*d.mesh;
            if (!mesh.tree)
            {
                std::vector<float> positions;
                positions.reserve(mesh.cpu.size()*3);
                for (auto &v : mesh.cpu)
                    positions.insert(positions.end(),{v.p.x,v.p.y,v.p.z});
                mesh.tree=std::make_shared<collision::MeshBvh>();
                mesh.tree->Build(positions,mesh.faces);
            }
            if (mesh.tree->Nodes().empty()) continue;
            const auto &o=d.object;
            collision::SceneBvhInstanceDesc item{};
            item.key=d.key;
            item.entity=uint32_t(d.key>>32);
            item.submesh=uint32_t(d.key);
            item.materialId=uint32_t(colors.size());
            item.blas=mesh.tree;
            item.hasPoseBounds=mesh.posed;
            if (mesh.posed) item.poseBounds=mesh.local;
            if (!d.casts) item.flags |= collision::kSceneBvhInstanceNoShadow;
            item.objectToWorld=o.model;
            item.transformVersion=d.version;
            descriptions.push_back(item);
            auto n = uint32_t(mesh.tree->Triangles().size());
            // Same diffuse + broad specular reflectance as MaterialReflectance
            // in surface_cache_update.hlsl. Bound energy for repeated bounces.
            const float metal=std::clamp(o.params.y,0.f,1.f);
            const float dielectric=.08f*std::clamp(o.params.z,0.f,1.f);
            auto reflectance=[&](float channel){
                float c=std::clamp(channel,0.f,1.f);
                return std::min(.99f,c*(1-metal)+.45f*(dielectric*(1-metal)+metal*c));
            };
            const auto &rgb=d.cacheColor;
            constexpr auto taps=[](uint32_t count){return std::clamp(4096u/count,1u,64u);};
            static_assert(taps(1)==64 && taps(2048)==2 && taps(4096)==1 && taps(4097)==1);
            Paint p{Vec4{reflectance(rgb.x),reflectance(rgb.y),reflectance(rgb.z),1},
                    Vec4{d.cacheEmission,0},total,n,taps(n),linkCount};
            linkCount+=n*p.taps;
            const auto idx=colors.size();
            if (idx>=models.size()) models.push_back(o.model);
            if (lightChanged || idx>=oldPaint.size() ||
                std::memcmp(&p,&oldPaint[idx],sizeof(Paint)) ||
                std::memcmp(&models[idx],&o.model,sizeof(Mat4)))
            {
                models[idx]=o.model;
                updateCache=true;
            }
            total+=n;
            colors.push_back(p);
        }
        bvh.Update(descriptions);
        if (!bvh.InstanceCount())
        {
            history=false;
            return false;
        }
        if (!top || version!=bvh.Version())
        {
            Upload(top,bvh.TlasNodes());
            Upload(instances,bvh.Instances());
            version=bvh.Version();
        }
        const bool changedPool=!nodes || pool!=bvh.BlasPoolVersion();
        if (changedPool)
        {
            Upload(nodes,bvh.BlasNodes());
            Upload(triangles,bvh.BlasTriangles());
            pool=bvh.BlasPoolVersion();
            history=false;
        }
        for (auto &draw : draws)
        {
            auto &g=*draw.mesh;
            if (!g.posed || (!g.poseDirty && !changedPool) || !g.tree || g.tree->Empty()) continue;
            const auto index=bvh.FindInstance(draw.key);
            if (index==UINT32_MAX) continue;
            g.UploadPose(bvh.Instances()[index],nodes,triangles);
            // Articulated motion can change the silhouette even when its box
            // and world transform are identical. Never reuse stale illumination.
            updateCache=true;
            // Keep a short history only at unchanged receiver positions.
            if (std::memcmp(&previous.vp,&f.vp,sizeof(Mat4))) history=false;
        }
        const auto cacheBytes=size_t(total)*2*sizeof(Vec4);
        const auto linkBytes=size_t(std::max(1u,linkCount))*sizeof(uint32_t);
        if (!links || links.GetSize()!=linkBytes)
        {
            links=Buffer(wgpu::BufferUsage::Storage,linkBytes);
            updateCache=true;
        }
        // A changed blocker or emitter can affect a second bounce on another
        // surface. Refresh the coupled patches even if their own transform did not change.
        if (!cache || cache.GetSize()!=cacheBytes || !history || updateCache || !bvh.Changes().empty())
        {
            if (!cache || cache.GetSize()!=cacheBytes)
            {
                cache=Buffer(wgpu::BufferUsage::Storage,cacheBytes);
                previousCache=Buffer(wgpu::BufferUsage::Storage,cacheBytes);
            }
            updateCache=true;
        }
        bool appearanceChanged=oldPaint.size()!=colors.size();
        if (!appearanceChanged)
            for (size_t i=0;i<colors.size();++i)
                appearanceChanged |= std::memcmp(&oldPaint[i],&colors[i],sizeof(Paint))!=0;
        if (updateCache || appearanceChanged)
        {
            Upload(materials,colors);
            oldPaint=std::move(colors);
            if (appearanceChanged) history=false;
        }
        // Union of swept bounds, including the space vacated by a mover.
        // A missing old/new box (spawn/despawn) has inverted extents.
        f.dirtyLo={1e20f,1e20f,1e20f,0};
        f.dirtyHi={-1e20f,-1e20f,-1e20f,0};
        for (const auto &change : bvh.Changes())
        {
            for (const auto &b : {change.oldBounds,change.newBounds})
            {
                if (b.min.x>b.max.x) continue;
                f.dirtyLo={std::min(f.dirtyLo.x,b.min.x),std::min(f.dirtyLo.y,b.min.y),std::min(f.dirtyLo.z,b.min.z),1};
                f.dirtyHi={std::max(f.dirtyHi.x,b.max.x),std::max(f.dirtyHi.y,b.max.y),std::max(f.dirtyHi.z,b.max.z),1};
            }
        }
        if (lightChanged || (f.eye.xyz()-previous.eye.xyz()).LengthSq()>.25f ||
            std::memcmp(&previous.shadow,&f.shadow,sizeof(Vec4)) ||
            std::memcmp(&previous.bias,&f.bias,sizeof(Vec4)) ||
            Vec3::Dot(f.forward.xyz(),previous.forward.xyz())<.95f) history=false;
        // Fixed rays and no surface, light or camera change produce the same
        // image. Reuse the converged probes without accumulating rounding error.
        reuse=history && bvh.Changes().empty() && !updateCache &&
              previous.gi.z>=12 && std::memcmp(&previous.vp,&f.vp,sizeof(Mat4))==0;
        f.previousVP=previous.vp;
        f.previousEye=previous.eye;
        f.previousForward=previous.forward;
        const bool stationary=history && bvh.Changes().empty() && !updateCache &&
                              std::memcmp(&previous.vp,&f.vp,sizeof(Mat4))==0;
        f.gi={history?1.f:0.f,split?1.f:0.f,stationary ? std::min(previous.gi.z+1.f,12.f) : 1.f,updateCache ? 1.f : 0.f};
        previous=f;
        history=true;
        if (!reuse) current=1-current;
        return true;
    }

    // On-demand test. Use fixed view rays so the same path also exercises
    // models with non-uniform transforms and an empty background.
    void CheckRays()
    {
        verify=false;
        std::array<Vec4,16> rays{}, expected{};
        constexpr Vec2 samples[]={{-.5f,0},{.4f,0},{.1f,.14f},{0,-.8f},
                                  {-.8f,.3f},{.93f,.77f},{.06f,-.5f},{-.3f,-.3f}};
        for (size_t i=0;i<8;++i)
        {
            auto p=previous.inverseVP*Vec4{samples[i].x,samples[i].y,.5f,1};
            Vec3 origin=previous.eye.xyz();
            auto direction=(p.xyz()*(1.f/p.w)-origin).Normalized();
            rays[i*2]={origin,1};
            rays[i*2+1]={direction,0};
            collision::SceneRayHit hit{};
            if (bvh.TraceClosest(origin,direction,.001f,100,hit))
            {
                expected[i*2]={hit.normal,hit.distance};
                expected[i*2+1].x=float(bvh.Instances()[hit.instance].materialId);
            }
            else expected[i*2].w=100;
        }
        auto buffer=Buffer(wgpu::BufferUsage::Storage|wgpu::BufferUsage::CopySrc,sizeof(rays),rays.data());
        wgpu::BufferDescriptor d{};
        d.size=sizeof(rays);
        d.usage=wgpu::BufferUsage::CopyDst|wgpu::BufferUsage::MapRead;
        auto staging=Get().device.CreateBuffer(&d);
        auto encoder=Get().device.CreateCommandEncoder();
        auto pass=encoder.BeginComputePass();
        pass.SetPipeline(rayTest);
        pass.SetBindGroup(0,Group(rayTest,{Bind(17,top),Bind(18,instances),Bind(19,nodes),Bind(20,triangles),
                                           Bind(29,buffer)}));
        pass.DispatchWorkgroups(1);
        pass.End();
        encoder.CopyBufferToBuffer(buffer,0,staging,0,sizeof(rays));
        auto command=encoder.Finish();
        Get().device.GetQueue().Submit(1,&command);
        staging.MapAsync(wgpu::MapMode::Read,0,sizeof(rays),wgpu::CallbackMode::AllowProcessEvents,
            [staging,expected,epoch=Get().generation.load()](wgpu::MapAsyncStatus status,wgpu::StringView reason){
                if (epoch != Get().generation || Get().failed) return;
                if (status!=wgpu::MapAsyncStatus::Success) return Get().Error("BVH readback",reason);
                const auto *actual=static_cast<const Vec4*>(staging.GetConstMappedRange());
                bool pass=true;
                for (int i=0;i<16;i+=2)
                {
                    if (!(std::abs(expected[i].w-actual[i].w)<.001f) ||
                        !((expected[i].xyz()-actual[i].xyz()).LengthSq()<.0001f) ||
                        expected[i+1].x!=actual[i+1].x)
                    {
                        std::fprintf(stderr,"Ray %d expected t=%g, actual=%g\n",i/2,expected[i].w,actual[i].w);
                        pass=false;
                    }
                }
                staging.Unmap();
                if (pass) std::puts("KROM: verified 8 BVH rays");
                else Get().Error("Scene BVH CPU/GPU mismatch",{});
            });
    }

    enum class Stage { Scatter, Update, Propagate, Far, Gather };
    void Record(Stage stage, wgpu::CommandEncoder &encoder,const wgpu::Buffer &frame,const wgpu::TextureView &depth,
                const wgpu::TextureView &factors,
                const wgpu::TextureView &prefilter,const wgpu::Sampler &clamp)
    {
        if (stage == Stage::Scatter)
        {
            auto pass=encoder.BeginComputePass();
            pass.SetPipeline(scatter);
            pass.SetBindGroup(0,Group(scatter,{Bind(0,frame),Bind(17,top),Bind(18,instances),
                                               Bind(19,nodes),Bind(20,triangles),Bind(21,materials),
                                               Bind(32,emitters)}));
            pass.DispatchWorkgroups(pathCount/64);
            pass.End();
        }
        else if (stage == Stage::Update)
        // All bounces use identical deterministic rays. Trace the geometry
        // once per change, then propagate radiance along those exact hits.
        {
            auto pass=encoder.BeginComputePass();
            pass.SetPipeline(update);
            pass.SetBindGroup(0,Group(update,{Bind(0,frame),Bind(13,prefilter),Bind(15,clamp),
                                           Bind(17,top),Bind(18,instances),Bind(19,nodes),Bind(20,triangles),
                                           Bind(21,materials),Bind(28,cache),Bind(31,links)}));
            pass.DispatchWorkgroups(bvh.InstanceCount(),64);
            pass.End();
        }
        else if (stage == Stage::Propagate)
        {
            std::swap(cache,previousCache);
            auto pass=encoder.BeginComputePass();
            pass.SetPipeline(propagate);
            pass.SetBindGroup(0,Group(propagate,{Bind(21,materials),Bind(28,cache),
                                                 Bind(30,previousCache),Bind(31,links)}));
            pass.DispatchWorkgroups(bvh.InstanceCount(),64);
            pass.End();
        }
        else
        {
            auto dispatch=[&](const wgpu::ComputePipeline &pipeline,wgpu::BindGroup group,uint32_t step) {
                auto pass=encoder.BeginComputePass();
                pass.SetPipeline(pipeline);
                pass.SetBindGroup(0,group);
                pass.DispatchWorkgroups((width+step-1)/step,(height+step-1)/step);
                pass.End();
            };
            if (stage == Stage::Far)
            {
                dispatch(farCascade,Group(farCascade,{Bind(0,frame),Bind(1,depth),Bind(5,factors),
                    Bind(13,prefilter),Bind(15,clamp),Bind(17,top),
                    Bind(18,instances),Bind(19,nodes),Bind(20,triangles),Bind(21,materials),Bind(22,farField),Bind(28,cache)}),16);
            }
            else dispatch(gather,Group(gather,{Bind(0,frame),Bind(1,depth),Bind(5,factors),
                Bind(13,prefilter),Bind(15,clamp),Bind(17,top),
                Bind(18,instances),Bind(19,nodes),Bind(20,triangles),Bind(21,materials),Bind(22,light[current]),
                Bind(23,geo[current]),Bind(24,light[1-current]),Bind(25,geo[1-current]),Bind(26,farField),Bind(28,cache),
                Bind(32,emitters)}),8);
        }
    }
};

struct Quality final : QualityPipeline, Bindings
{
    IDevice &dev;
    std::string environmentPath;
    WebLightingSettings lightingSettings{};
    float exposureEv{};
    uint64_t sceneRevision{};
    bool reported{}, gi{};
    uint32_t cascades{};
    uint64_t generation{};
    // Imported resources keep their handles until their native allocation changes.
    struct ImportedView { wgpu::TextureView view; TextureHandle handle; };
    struct ImportedBuffer { wgpu::Buffer buffer; BufferHandle handle; };
    std::array<ImportedView, 9> views{};
    std::array<ImportedBuffer, 13> buffers{};
    void SyncImports()
    {
        size_t i = 0;
        for (auto &view : {indirect.light[0], indirect.light[1], indirect.geo[0], indirect.geo[1],
                           indirect.farField, irradiance, prefilter, brdf, sky})
        {
            auto &item = views[i++];
            if (item.view.Get() == view.Get()) continue;
            if (item.handle) dev.DestroyTexture(item.handle);
            item = {view, RegisterView(dev, view)};
            ++generation;
        }
        if (indirect.previousCache && buffers[4].buffer.Get() == indirect.previousCache.Get())
            std::swap(buffers[4], buffers[5]);
        i = 0;
        for (auto &buffer : {frame, histogram, exposure, meterParams, indirect.cache, indirect.previousCache,
                             indirect.links, indirect.emitters, indirect.top, indirect.instances, indirect.materials,
                             indirect.nodes, indirect.triangles})
        {
            auto &item = buffers[i++];
            if (item.buffer.Get() == buffer.Get()) continue;
            if (item.handle) dev.DestroyBuffer(item.handle);
            item = {buffer, buffer ? RegisterBuffer(dev, buffer) : BufferHandle{}};
            ++generation;
        }
    }

    uint64_t revision = ~uint64_t{};
    Indirect indirect;
    wgpu::RenderPipeline surface, caster, lighting, trace, blur, composite;
    wgpu::ComputePipeline meter, adapt;
    wgpu::Buffer histogram, exposure, meterParams;
    double previousMeterMs{};
    wgpu::Buffer frame;
    wgpu::Sampler repeat, compare, clamp;
    wgpu::RenderPipeline colorMip, dataMip;
    wgpu::TextureView irradiance, prefilter, brdf, sky;
    uint32_t levels{};

    uint32_t width{}, height{}, tile{};
    std::unordered_map<std::string,wgpu::TextureView> textures;
    std::unordered_map<std::string,Vec4> textureMeans;
    std::unordered_map<uint64_t,Geometry> meshes;
    std::unordered_map<uint64_t,Geometry> animated;
    std::vector<Draw> draws;
    int mask{}, debug{};
    bool enabled{}, contacts{}, localLimitReported{};
    wgpu::Buffer empty;

    explicit Quality(IDevice &device) : Bindings(device), dev(device), indirect(device)
    {
        int settings = EM_ASM_INT({
            const q = new URLSearchParams(location.search);
            const profile=Module.kromWebProfile ?? -1;
            if(q.has('quality') ? q.get('quality') !== '1' : profile<0) return -1;
            const selected=Number(q.get('effects') ?? (profile<0 ? 3 : profile));
            const split=q.has('cascades') ? q.get('cascades') === '1' : (selected & 8);
            return (selected & 7) | ((Number(q.get('debug')) & 31)<<3) | (split ? 256 : 0);
        });
        if (settings < 0) return;
        mask = settings & 7;
        debug = (settings >> 3) & 31;
        wgpu::Limits limits{};
        Get().device.GetLimits(&limits);
        if (limits.maxColorAttachments < 4 || limits.maxColorAttachmentBytesPerSample < 32 ||
            limits.maxSampledTexturesPerShaderStage < 12 || limits.maxTextureDimension2D < 4096 ||
            limits.maxUniformBufferBindingSize<sizeof(Frame) || limits.maxSamplersPerShaderStage<2)
        {
            printf("KROM basic: insufficient texture or color attachment limits\n");
            return;
        }
        if ((mask&4) && (limits.maxStorageBuffersPerShaderStage<7 ||
            limits.maxStorageTexturesPerShaderStage<2 || limits.maxComputeInvocationsPerWorkgroup<64 ||
            limits.maxComputeWorkgroupSizeX<64 || limits.maxComputeWorkgroupStorageSize<1024 ||
            limits.maxStorageBufferBindingSize<64u*1024u*1024u || limits.maxComputeWorkgroupsPerDimension<65535))
        {
            std::puts("KROM quality: insufficient compute or storage limits for GI, using environment lighting");
            mask&=3;
        }
        enabled = true;
        empty=Buffer(wgpu::BufferUsage::Storage,144);
        contacts=EM_ASM_INT({return new URLSearchParams(location.search).get("contact")==="1";});
        frame = Buffer(wgpu::BufferUsage::Uniform,sizeof(Frame));
        wgpu::SamplerDescriptor s{};
        s.magFilter = s.minFilter = wgpu::FilterMode::Linear;
        s.addressModeU = s.addressModeV = wgpu::AddressMode::Repeat;
        s.mipmapFilter = wgpu::MipmapFilterMode::Linear;
        s.maxAnisotropy = 4;
        repeat = Get().device.CreateSampler(&s);
        s.maxAnisotropy = 1;
        s.addressModeU = s.addressModeV = wgpu::AddressMode::ClampToEdge;
        clamp = Get().device.CreateSampler(&s);
        s.compare = wgpu::CompareFunction::LessEqual;
        compare = Get().device.CreateSampler(&s);
        surface = Pipeline(Shader("/web_surface.vs.wgsl"),Shader("/web_surface.ps.wgsl"),"main",
                           {hdr,hdr,hdr,F::RGBA8Unorm},true);
        caster = Pipeline(Shader("/web_shadow.vs.wgsl"),Shader("/web_shadow.ps.wgsl"),"main",{},true);
        auto post = Shader("/web_lighting.wgsl");
        colorMip = Pipeline(post,post,"downsample",{F::RGBA8UnormSrgb});
        dataMip = Pipeline(post,post,"downsample",{F::RGBA8Unorm});
        Integrate(post);
        if (mask&4) indirect.Init(post,(settings&256)!=0);
        lighting = Pipeline(post,post,"lighting",{hdr,hdr,hdr});
        trace = Pipeline(post,post,"trace",{hdr});
        blur = Pipeline(post,post,"blur",{hdr});
        composite = Pipeline(post,post,"composite",{Get().format});
        wgpu::ComputePipelineDescriptor cd{};
        cd.compute.module=post;
        cd.compute.entryPoint="meterHdr";
        meter=Get().device.CreateComputePipeline(&cd);
        cd.compute.entryPoint="adaptExposure";
        adapt=Get().device.CreateComputePipeline(&cd);
        histogram=Buffer(wgpu::BufferUsage::Storage,64*sizeof(uint32_t));
        meterParams=Buffer(wgpu::BufferUsage::Uniform,2*sizeof(Vec4));
        exposure=Buffer(wgpu::BufferUsage::Storage,sizeof(Vec4));
        printf("KROM quality: directional shadows %d, SSR %d, GI %d, radiance cascades %d, debug %d\n",
               mask&1,(mask>>1)&1,(mask>>2)&1,int(indirect.split),debug);
    }

    void RefreshScene()
    {
        if (revision == sceneRevision) return;
        revision = sceneRevision;
        previousMeterMs=0;
        const Vec4 reset{};
        Get().device.GetQueue().WriteBuffer(exposure,0,&reset,sizeof(reset));
        meshes.clear();
        animated.clear();
        textures.clear();
        textureMeans.clear();
        draws.clear();
        indirect.history = false;
        indirect.bvh.Clear();
        levels = 0;
        const auto path = environmentPath.empty() ? "/project/Assets/Environment/web.iblcache" : environmentPath;
        IBLBakedData data;
        // Check the header before the shared loader allocates any cube storage.
        std::ifstream input(path,std::ios::binary);
        uint32_t h[8]{};
        if (input.read(reinterpret_cast<char *>(h),sizeof(h)) &&
            h[2]==IBLCacheSerializer::kBakeVersion && h[3] && h[3]<=1024 && h[4] && h[4]<=256 &&
            h[5] && h[5]<=512 && h[6] && h[6]<=10 && (h[5]>>(h[6]-1)) &&
            IBLCacheSerializer::Read(path,data) && data.IsValid())
        {
            levels = data.prefilterMipCount;
            sky = Cube(data.environmentSize,1,data.environmentData);
            irradiance = Cube(data.irradianceSize,1,data.irradianceData);
            prefilter = Cube(data.prefilterBaseSize,levels,data.prefilterData);
            printf("KROM quality: baked IBL with %u levels\n",levels);
        }
        else
        {
            if (input.is_open()) fprintf(stderr,"KROM quality: invalid IBL cache, using ambient light\n");
            sky = irradiance = prefilter = Cube(1,1,std::vector<uint8_t>(48));
        }
    }

    void Integrate(const wgpu::ShaderModule &post)
    {
        brdf = Image(hdr,256,256);
        auto encoder = Get().device.CreateCommandEncoder();
        auto pass = Begin(encoder,"Integrate split sum",{brdf});
        pass.SetPipeline(Pipeline(post,post,"integrate",{hdr}));
        pass.Draw(3);
        pass.End();
        auto commands = encoder.Finish();
        Get().device.GetQueue().Submit(1,&commands);
    }

    void Resize(uint32_t w,uint32_t h,uint32_t resolution)
    {
        if (resolution != tile)
        {
            indirect.history = false;
            tile = resolution;
            ++generation;
        }
        if (w == width && h == height) return;
        const uint64_t bytes = uint64_t(w)*h*72 + uint64_t(tile)*tile*16 +
            (mask&4 ? uint64_t((w+7)/8)*((h+7)/8)*32 + uint64_t((w+15)/16)*((h+15)/16)*512 : 0);
        std::printf("KROM quality: %ux%u, frame textures %llu bytes\n",w,h,(unsigned long long)bytes);
        width = w;
        height = h;
        indirect.Resize(mask&4 ? w : 1,mask&4 ? h : 1);
    }

    wgpu::TextureView Texture(assets::AssetPipeline &assets, assets::AssetRegistry &registry,
                              const std::string &path, bool srgb)
    {
        auto key = (srgb ? "color:" : "data:")+path;
        if (textures.contains(key)) return textures.at(key);
        if (!path.empty() && Get().device.HasFeature(wgpu::FeatureName::TextureCompressionBC))
        {
            namespace bc = engine::assets::prepared;
            std::ifstream in(assets.GetAssetRoot()/PathFromUtf8(path),std::ios::binary);
            bc::Header h{};
            if (in.read(reinterpret_cast<char*>(&h),sizeof h) && !std::memcmp(h.magic,bc::Header{}.magic,8)
                && (h.role==bc::Color)==srgb && !((h.width|h.height)&3))
            {
                in.seekg(0,std::ios::end);
                std::vector<uint8_t> data(static_cast<size_t>(in.tellg()));
                if (in.seekg(0).read(reinterpret_cast<char*>(data.data()),data.size()) && bc::Parse(data,h))
                {
                    wgpu::TextureDescriptor d{};
                    d.format=h.role==bc::Normal ? F::BC5RGUnorm : srgb ? F::BC7RGBAUnormSrgb : F::BC7RGBAUnorm;
                    d.size={h.width,h.height,1};
                    d.usage=wgpu::TextureUsage::CopyDst|wgpu::TextureUsage::TextureBinding;
                    d.mipLevelCount=h.levels;
                    auto texture=Get().device.CreateTexture(&d);
                    size_t offset=sizeof h;
                    for (unsigned level=0;level<h.levels;++level)
                        offset+=WriteBC(texture,level,0,data.data()+offset,data.size()-offset);
                    if (offset==data.size())
                    {
                        textureMeans[key]={h.mean[0],h.mean[1],h.mean[2],h.mean[3]};
                        std::printf("KROM GPU: %s BC%u, %u mips\n",path.c_str(),h.role==bc::Normal?5u:7u,h.levels);
                        return textures[key]=texture.CreateView();
                    }
                }
                EM_ASM({ if (Module['kromOriginalTextures']) Module['kromOriginalTextures']("Invalid BC mip data"); });
            }
        }
        sprite2d::SpriteImage image;
        if (path.empty() || !sprite2d::LoadSpriteImage(assets, registry, path, image))
        {
            if (!path.empty()) fprintf(stderr,"KROM quality: missing texture %s\n",path.c_str());
            image.width = image.height = 1;
            image.rgba = {255,255,255,255};
        }
        // Approximate the smallest mip once, in linear space as in the
        // desktop surface cache. Stratify large textures to bound load time.
        Vec4 sum{};
        const unsigned nx=std::min<unsigned>(64,image.width), ny=std::min<unsigned>(64,image.height);
        auto linear=[&](uint8_t v){
            float c=v/255.f;
            return !srgb ? c : c<=.04045f ? c/12.92f : std::pow((c+.055f)/1.055f,2.4f);
        };
        for (unsigned y=0;y<ny;++y)
            for (unsigned x=0;x<nx;++x)
            {
                unsigned i=(2*x+1)*image.width/(2*nx), j=(2*y+1)*image.height/(2*ny);
                const auto *v=image.rgba.data()+4*(j*image.width+i);
                sum.x+=linear(v[0]); sum.y+=linear(v[1]); sum.z+=linear(v[2]); sum.w+=v[3]/255.f;
            }
        float inv=1.f/float(nx*ny);
        textureMeans[key]={sum.x*inv,sum.y*inv,sum.z*inv,sum.w*inv};
        // Generate the complete mip chain once per material image. The sRGB
        // view decodes before filtering and encodes on render target writes.
        wgpu::TextureDescriptor d{};
        d.format=srgb ? F::RGBA8UnormSrgb : F::RGBA8Unorm;
        d.size={uint32_t(image.width),uint32_t(image.height),1};
        d.usage=wgpu::TextureUsage::CopyDst|wgpu::TextureUsage::TextureBinding|wgpu::TextureUsage::RenderAttachment;
        for (auto extent=std::max(d.size.width,d.size.height);extent>1;extent>>=1) ++d.mipLevelCount;
        auto &device=Get().device;
        auto texture=device.CreateTexture(&d);
        wgpu::TexelCopyTextureInfo dst{};
        dst.texture=texture;
        wgpu::TexelCopyBufferLayout layout{};
        layout.bytesPerRow=d.size.width*4;
        auto queue=device.GetQueue();
        queue.WriteTexture(&dst,image.rgba.data(),image.rgba.size(),&layout,&d.size);
        if (d.mipLevelCount>1)
        {
            auto encoder=device.CreateCommandEncoder();
            const auto &pipeline=srgb ? colorMip : dataMip;
            wgpu::TextureViewDescriptor view{};
            view.mipLevelCount=1;
            auto source=texture.CreateView(&view);
            for (view.baseMipLevel=1;view.baseMipLevel<d.mipLevelCount;++view.baseMipLevel)
            {
                auto target=texture.CreateView(&view);
                auto pass=Begin(encoder,"Material mip",{target});
                pass.SetPipeline(pipeline);
                pass.SetBindGroup(0,Group(pipeline,{Bind(2,source),Bind(15,clamp)}));
                pass.Draw(3);
                pass.End();
                source=target;
            }
            auto commands=encoder.Finish();
            queue.Submit(1,&commands);
        }
        return textures[key]=texture.CreateView();
    }

    collision::AABB Collect(ecs::World &world, assets::AssetPipeline &assets, assets::AssetRegistry &registry,
                            const RenderView &view)
    {
        collision::AABB bounds{{1e20f,1e20f,1e20f},{-1e20f,-1e20f,-1e20f}};
        for (auto &[key,m] : meshes) m.used = false;
        size_t count = 0;
        for (auto &[key,m] : animated) m.used=false;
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
                d.key = (uint64_t(id.value)<<32) | uint32_t(&s-mesh->submeshes.data());
                const auto *local = world.Get<TransformComponent>(id);
                d.version = local ? local->worldVersion : 0;
                const uint64_t meshKey = (uint64_t(mc.mesh.value)<<32) | uint32_t(&s-mesh->submeshes.data());
                auto &g = skin ? animated[d.key] : meshes[meshKey];
                g.Update(s,skin,meshKey);
                d.mesh = &g;
                d.casts = mc.castShadows && (!m || m->castShadows);
                auto &o = d.object;
                const Object previousObject=o;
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
                             Vec3::Dot(Vec3::Cross(x,y),z) < 0 ? -1.f : 1.f,m ? m->BoxProjectionTileSize() : 0};
                std::string basePath=m ? m->baseColorTexture.path : mat ? mat->baseColorTexturePath : "";
                std::string normalPath=m ? m->normalTexture.path : "";
                std::string detailPath;
                o.normalBlend=o.normalUV=o.detailUV=Vec4{};
                o.mixA=o.mixB=Vec4{};
                if (m)
                {
                    // Resolve simple graph outputs over the authored defaults.
                    using Type=assets::MaterialNodeType;
                    const auto &graph=m->graph;
                    auto scalar=[&](uint32_t key,float fallback){
                        auto *node=graph.Find(key);
                        return node && node->type==Type::Value ? node->value.x : fallback;
                    };
                    o.params.x=scalar(graph.roughness,o.params.x);
                    o.params.y=scalar(graph.metallic,o.params.y);
                    o.params.z=scalar(graph.specular,o.params.z);
                    o.options.x=scalar(graph.occlusion,o.options.x);
                    auto *base=graph.Find(graph.baseColor);
                    auto *normal=graph.Find(graph.normal);
                    if (base && base->type==Type::Color)
                    {
                        o.color=Vec4{base->value,o.color.w};
                        basePath.clear();
                    }
                    if (base && base->type==Type::Texture)
                    {
                        o.color=Vec4{1,1,1,o.color.w};
                        basePath=base->texturePath;
                    }
                    auto textureUV=[&](const auto *node){
                        auto scale=node->uvScale, offset=node->uvOffset;
                        auto linked=[&](uint32_t link,Vec2 &v){
                            auto *input=graph.Find(link);
                            if (input && input->type==Type::Vector2) v={input->value.x,input->value.y};
                        };
                        linked(node->uvScaleLink,scale);
                        linked(node->uvOffsetLink,offset);
                        if (auto *input=graph.Find(node->a); input && input->type==Type::UV)
                        {
                            scale.x*=input->value.x;
                            scale.y*=input->value.y;
                        }
                        return Vec4{scale.x,scale.y,offset.x,offset.y};
                    };
                    if (normal && normal->type==Type::Texture)
                    {
                        normalPath=normal->texturePath;
                        o.emission.w=scalar(graph.normalStrength,m->PbrNormalStrength());
                        o.normalUV=textureUV(normal);
                        o.normalBlend.z=1;
                    }
                    else if (normal && normal->type==Type::NormalBlend)
                    {
                        auto *a=graph.Find(normal->a);
                        auto *b=graph.Find(normal->b);
                        if (a && b && a->type==Type::Texture && b->type==Type::Texture)
                        {
                            normalPath=a->texturePath;
                            detailPath=b->texturePath;
                            o.normalUV=textureUV(a);
                            o.detailUV=textureUV(b);
                            o.normalBlend={normal->value.x,normal->value.y,2,0};
                            o.emission.w=scalar(graph.normalStrength,m->PbrNormalStrength());
                        }
                    }
                    auto *uv=base && base->type==Type::Texture ? base : normal;
                    if (base && base->type==Type::Mix)
                    {
                        auto *a=graph.Find(base->a);
                        auto *b=graph.Find(base->b);
                        auto *maskNode=graph.Find(base->c);
                        if (a && b && a->type==Type::Color && b->type==Type::Color)
                        {
                            // Fold a constant mix around a texture mask into two
                            // coefficients. The graph samples mask data in linear space.
                            float gain=1.f, bias=0.f;
                            if (maskNode && maskNode->type==Type::Mix && !maskNode->b && !maskNode->c)
                            {
                                const auto v=maskNode->value;
                                const float t=std::clamp(v.z,0.f,1.f);
                                gain=v.x*(1-t);
                                bias=v.y*t;
                                maskNode=graph.Find(maskNode->a);
                            }
                            if (maskNode && maskNode->type==Type::Texture)
                            {
                                uv=maskNode;
                                basePath=uv->texturePath;
                                o.color=Vec4{1,1,1,o.color.w};
                                o.mixA=Vec4{a->value,gain};
                                o.mixB=Vec4{b->value,bias};
                            }
                            else if (!base->c)
                            {
                                const float t=std::clamp(base->value.z,0.f,1.f);
                                o.color=Vec4{a->value*(1-t)+b->value*t,o.color.w};
                                basePath.clear();
                            }
                        }
                    }
                    if (uv && uv->type==Type::Texture)
                        o.uv=textureUV(uv);
                }
                for (unsigned corner=0;corner<8;++corner)
                {
                    auto p = o.model.TransformPoint({corner&1 ? g.local.max.x : g.local.min.x,
                                                     corner&2 ? g.local.max.y : g.local.min.y,
                                                     corner&4 ? g.local.max.z : g.local.min.z});
                    bounds.min = {std::min(p.x,bounds.min.x),std::min(p.y,bounds.min.y),std::min(p.z,bounds.min.z)};
                    bounds.max = {std::max(p.x,bounds.max.x),std::max(p.y,bounds.max.y),std::max(p.z,bounds.max.z)};
                }
                if (!d.uniform) d.uniform = Buffer(wgpu::BufferUsage::Uniform,sizeof(Object),&o);
                else if (std::memcmp(&previousObject,&o,sizeof(o)))
                    Get().device.GetQueue().WriteBuffer(d.uniform,0,&o,sizeof(o));
                auto texture = [&](const std::string &path, bool srgb=false){return Texture(assets,registry,path,srgb);};
                auto albedo = texture(basePath,o.mixA.w==0 && o.mixB.w==0);
                std::array<wgpu::TextureView,6> maps={albedo,texture(normalPath),
                    texture(m ? m->metallicRoughnessTexture.path : ""),
                    texture(m ? m->occlusionTexture.path : ""),
                    texture(m ? m->emissiveTexture.path : "",true),texture(detailPath)};
                const bool mixed=o.mixA.w!=0 || o.mixB.w!=0;
                const auto mean=textureMeans.at((mixed?"data:":"color:")+basePath);
                if (mixed)
                    d.cacheColor=Vec3::Lerp(o.mixA.xyz(),o.mixB.xyz(),
                        std::clamp(mean.x*o.mixA.w+o.mixB.w,0.f,1.f)*mean.w);
                else d.cacheColor={o.color.x*mean.x,o.color.y*mean.y,o.color.z*mean.z};
                const auto em=textureMeans.at(std::string("color:")+(m ? m->emissiveTexture.path : ""));
                d.cacheEmission={o.emission.x*em.x,o.emission.y*em.y,o.emission.z*em.z};
                bool rebind=!d.surface;
                for (size_t j=0;j<maps.size();++j) rebind|=maps[j].Get()!=d.bound[j].Get();
                if (rebind)
                {
                    d.surface=Group(surface,{Bind(0,frame),Bind(1,d.uniform),Bind(16,albedo),Bind(40,repeat),
                        Bind(17,maps[1]),Bind(18,maps[2]),Bind(19,maps[3]),Bind(20,maps[4]),Bind(21,maps[5])});
                    d.shadow=Group(caster,{Bind(0,frame),Bind(1,d.uniform),Bind(16,albedo),Bind(40,repeat)});
                    d.bound=std::move(maps);
                }
            }
        });
        draws.resize(count);
        std::erase_if(meshes,[](auto &item){return !item.second.used;});
        std::erase_if(animated,[](auto &item){return !item.second.used;});
        return bounds;
    }

    bool PrepareFrame(ISwapchain &sc, ecs::World &world, const RenderView &view, collision::AABB bounds)
    {
        Frame f{};
        f.vp = view.projection * view.view;
        f.inverseVP = f.vp.Inverse();
        f.eye = {view.cameraPosition,std::exp2(std::clamp(exposureEv,-16.f,16.f))};
        f.forward = {view.view.Inverse().TransformDirection(Vec3::Forward()).Normalized(),0};
        f.ambient = {view.ambientColor*view.ambientIntensity,float(levels)};
        f.ssr = lightingSettings.ssr;
        f.background={view.clearColor[0],view.clearColor[1],view.clearColor[2],view.clearColor[3]};
        LightComponent sun{};
        WorldTransformComponent transform{};
        float intensity = 0;
        world.View<LightComponent,WorldTransformComponent>([&](EntityID id, LightComponent &light, WorldTransformComponent &wt) {
            if (light.intensity<=0 || !(light.layerMask & view.lightLayerMask) ||
                (light.layerMask & view.lightLayerExcludeMask) || !IsEntityActiveInHierarchy(world,id)) return;
            if (light.type != LightType::Directional)
            {
                if (f.lightInfo.x>=8)
                {
                    if (!localLimitReported) std::puts("KROM quality: skipping local lights beyond eight");
                    localLimitReported=true;
                    return;
                }
                auto &slot=f.local[unsigned(f.lightInfo.x++)];
                slot.positionRange={wt.matrix.TransformPoint({}),std::max(light.range,.001f)};
                if (light.type == LightType::Area)
                {
                    // -3 selects the rectangle. Shadow storage holds its second half edge.
                    slot.colorOuter={light.color*light.intensity,-3.f};
                    slot.directionInner={wt.rotation.Rotate({.5f*std::max(.01f,light.areaWidth),0,0}),
                                         PackAreaBeam(light)};
                    slot.shadow={wt.rotation.Rotate({0,.5f*std::max(.01f,light.areaHeight),0}),0};
                    if ((mask&1) && view.enableShadows && light.castShadows && light.shadowSettings.enabled)
                    {
                        slot.shadow.w=light.shadowSettings.strength;
                        f.lightInfo.y=1;
                    }
                    return;
                }
                slot.colorOuter={light.color*light.intensity,light.type==LightType::Spot ?
                                  std::cos(light.spotOuterDeg*DEG_TO_RAD) : -2.f};
                slot.directionInner={wt.matrix.TransformDirection(Vec3::Forward()).Normalized(),
                                     std::cos(light.spotInnerDeg*DEG_TO_RAD)};
                if ((mask&1) && view.enableShadows && light.castShadows && light.shadowSettings.enabled)
                {
                    slot.shadow.x=light.shadowSettings.strength;
                    const auto &settings=light.shadowSettings;
                    const unsigned filter=unsigned(settings.filter);
                    const float texels=filter==0 ? 0.f : filter==1 ? 1.f : filter==5 ? 3.f : 2.f;
                    slot.shadow.y=2.f*texels/std::max(128u,settings.resolution);
                    f.lightInfo.y=1;
                }
                return;
            }
            if (light.intensity<=intensity) return;
            sun = light;
            transform = wt;
            intensity = light.intensity;
        });
        f.light = {transform.matrix.TransformDirection({0,0,1}).Normalized(),
                   view.backgroundMode == BackgroundMode::Skybox && levels ? 1.f : 0.f};
        f.sun = {sun.color*intensity,0};
        auto &s = sun.shadowSettings;
        cascades = (mask&1) && view.enableShadows && intensity && sun.castShadows && s.enabled ?
                            std::clamp(s.cascadeCount,1u,4u) : 0u;
        const auto resolution = cascades ? std::clamp(s.resolution,128u,2048u) : 1u;
        uint64_t w = sc.GetWidth(), h = sc.GetHeight();
        const auto bytes = w*h*72 + uint64_t(resolution)*resolution*16 +
            (mask&4 ? ((w+7)/8)*((h+7)/8)*32 + ((w+15)/16)*((h+15)/16)*512 : 0);
        if (bytes > 384ull*1024*1024)
        {
            if (!reported) std::puts("KROM basic: quality attachments would exceed 384 MiB");
            reported = true;
            indirect.history = false;
            return false;
        }
        Resize(sc.GetWidth(),sc.GetHeight(),resolution);
        f.flags = {float(mask),float(debug),float(width),float(height)};
        f.lightInfo.w = lightingSettings.farShadows && (mask&4) ? 1.f : 0.f;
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
            engine::addons::shadow::ShadowRequest req{};
            req.effectiveResolution = tile;
            engine::addons::shadow::ShadowViewBuilder::BuildDirectional(sun,transform,bounds,bounds,req,&corners);
            const auto &v = req.views.front();
            f.lightVP[i] = v.viewProj;
            texels[i] = 2.f/(v.proj.m[0][0]*tile);
            bias[i] = s.bias/(v.farPlane-v.nearPlane);
            start = end*.9f;
        }
        f.splits = {splits[0],splits[1],splits[2],splits[3]};
        f.texels = {texels[0],texels[1],texels[2],texels[3]};
        f.bias = {bias[0],bias[1],bias[2],bias[3]};
        if (contacts && cascades && s.contactShadows) f.lightInfo.z=1;
        if (((mask&4) || f.lightInfo.y || f.lightInfo.z) && !indirect.Prepare(draws,f))
        {
            f.flags.x = float(mask&3);
            f.lightInfo.y = f.lightInfo.z = 0;
        }
        auto &device = Get().device;
        device.GetQueue().WriteBuffer(frame,0,&f,sizeof(f));
        gi = (int(f.flags.x)&4) != 0;
        if (gi && indirect.verify) indirect.CheckRays();
        SyncImports();
        return true;
    }

    bool Prepare(const SceneInputs &in, const RenderView &view) override
    {
        if (!enabled) return false;
        sceneRevision = in.revision;
        const auto &path = in.environment;
        environmentPath = path.starts_with("/project/ibl/") && path.ends_with(".iblcache") &&
            path.find("..")==std::string::npos ? path : "";
        const auto &r = in.settings;
        const auto &ae = in.tonemap.autoExposure;
        exposureEv = in.tonemap.exposureEv;
        lightingSettings = {r.giFarShadows, in.tonemap.exposureMode == engine::renderer::addons::forward::ExposureMode::Auto,
            {r.ssrIntensity,r.ssrMaxRoughness,r.ssrMaxDistance,r.ssrThickness},
            {ae.minEv,ae.maxEv,ae.toBrightSpeed,ae.toDarkSpeed}};
        if (revision != sceneRevision) groups.Clear();
        RefreshScene();
        auto bounds = Collect(in.world,in.assets,in.registry,view);
        if (draws.empty()) { indirect.history = false; return false; }
        return PrepareFrame(in.swapchain,in.world,view,bounds);
    }

    uint64_t Structure() const override
    {
        return (generation<<8) | ((buffers[4].handle.value > buffers[5].handle.value)<<7) | 1u | (gi<<1) | (indirect.current<<2) | (indirect.reuse<<3) |
            (indirect.updateCache<<4) | ((indirect.localCount!=0)<<5) | (lightingSettings.autoExposure<<6);
    }

    void GeometryPass(wgpu::RenderPassEncoder pass, bool shadows)
    {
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
    }

    void Screen(wgpu::RenderPassEncoder pass, const wgpu::RenderPipeline &pipeline,
                std::initializer_list<Entry> bindings)
    {
        pass.SetPipeline(pipeline);
        pass.SetBindGroup(0,Group(pipeline,bindings));
        pass.Draw(3);
        pass.End();
    }

    void Build(RenderGraph &graph, RGResourceID output) override
    {
        auto colorTarget = [&](const char *name, Format fmt = Format::RGBA16_FLOAT) {
            return graph.CreateTransientRenderTarget(name,width,height,fmt,RGResourceKind::ColorTexture);
        };
        auto texture = [this](const RGExecContext &ec, RGResourceID id) {
            return NativeView(dev,ec.GetTexture(id));
        };
        auto storage = [&](const char *name, size_t index) {
            auto id = graph.ImportRenderTarget({}, {}, name, 0, 0, Format::Unknown, false, RGResourceKind::StorageBuffer);
            graph.SetResourceBinding(id, {}, {}, buffers[index].handle);
            return id;
        };
        auto atlas = graph.CreateTransientRenderTarget("Sun atlas",tile*2,tile*2,Format::D32_FLOAT,RGResourceKind::ShadowMap);
        auto depth = graph.CreateTransientRenderTarget("Depth",width,height,Format::D32_FLOAT,RGResourceKind::DepthStencil);
        auto base = colorTarget("Base"), normals = colorTarget("Normals"), emission = colorTarget("Emission");
        auto factors = colorTarget("Factors",Format::RGBA8_UNORM);
        auto color = colorTarget("HDR"), weight = colorTarget("Reflection weight"), specular = colorTarget("Specular");
        auto constants = storage("Frame",0);
        auto irradianceId = graph.ImportTexture(views[5].handle,"Irradiance");
        auto prefilterId = graph.ImportTexture(views[6].handle,"Prefilter");
        auto brdfId = graph.ImportTexture(views[7].handle,"BRDF");
        auto skyId = graph.ImportTexture(views[8].handle,"Sky");
        graph.AddPass("Web.Shadows").ReadTexture(constants).WriteDepthStencil(atlas)
            .Execute([=,this](const RGExecContext &ec) {
                GeometryPass(Begin(NativeEncoder(*ec.cmd),"Directional cascades",{},texture(ec,atlas)),true);
            });
        graph.AddPass("Web.Surface").ReadTexture(constants).WriteDepthStencil(depth)
            .WriteRenderTarget(base).WriteRenderTarget(normals).WriteRenderTarget(emission).WriteRenderTarget(factors)
            .Execute([=,this](const RGExecContext &ec) {
                GeometryPass(Begin(NativeEncoder(*ec.cmd),"Surface",{texture(ec,base),texture(ec,normals),
                    texture(ec,emission),texture(ec,factors)},texture(ec,depth)),false);
            });

        const auto top = storage("TLAS",8), instances = storage("Instances",9), materials = storage("Materials",10);
        const auto nodes = storage("BLAS",11), triangles = storage("Triangles",12);
        const auto current = indirect.current;
        RGResourceID light, geo;
        if (gi && !indirect.reuse)
        {
            using Stage = Indirect::Stage;
            auto record = [=,this](Stage stage) {
                return [=,this](const RGExecContext &ec) {
                    bool samples = stage == Stage::Far || stage == Stage::Gather;
                    indirect.Record(stage,NativeEncoder(*ec.cmd),frame,
                        samples ? texture(ec,depth) : nullptr, samples ? texture(ec,factors) : nullptr,prefilter,clamp);
                };
            };
            auto scene = [&](const char *name) {
                auto pass = graph.AddPass(name,RGPassType::Compute);
                pass.ReadTexture(constants).ReadTexture(top).ReadTexture(instances)
                    .ReadTexture(nodes).ReadTexture(triangles).ReadTexture(materials);
                return pass;
            };
            auto emitters = storage("Emitters",7);
            auto cache = storage("Surface radiance",4);
            if (indirect.updateCache)
            {
                if (indirect.localCount)
                    scene("Web.GI.Scatter").WriteStorageBuffer(emitters).Execute(record(Stage::Scatter));
                auto links = storage("Surface links",6);
                scene("Web.GI.Update").ReadTexture(prefilterId).WriteStorageBuffer(cache)
                    .WriteStorageBuffer(links).Execute(record(Stage::Update));
                // Distinct logical versions of the two alternating physical buffers.
                for (unsigned step=1;step<6;++step)
                {
                    auto name = "Web.GI.Bounce" + std::to_string(step);
                    auto next = storage(name.c_str(),4+(step&1));
                    graph.AddPass(name.c_str(),RGPassType::Compute).ReadTexture(cache).ReadTexture(links)
                        .ReadTexture(materials).WriteStorageBuffer(next).Execute(record(Stage::Propagate));
                    cache = next;
                }
            }
            auto farField = graph.ImportTexture(views[4].handle,"Far field");
            if (indirect.split)
                scene("Web.GI.Far").ReadTexture(depth).ReadTexture(factors).ReadTexture(prefilterId)
                    .ReadTexture(cache).WriteStorageBuffer(farField).Execute(record(Stage::Far));
            auto history = [&](unsigned index, const char *name) {
                return graph.ImportHistoryPair({},views[index+current].handle,{},views[index+1-current].handle,
                    name,(width+7)/8,(height+7)/8,Format::RGBA16_FLOAT);
            };
            auto radiance = history(0,"Radiance"), geometry = history(2,"Probe geometry");
            light = radiance.current;
            geo = geometry.current;
            scene("Web.GI.Gather").ReadTexture(depth).ReadTexture(factors).ReadTexture(prefilterId)
                .ReadTexture(cache).ReadTexture(emitters).ReadTexture(farField)
                .ReadHistoryBuffer(radiance.prev).ReadHistoryBuffer(geometry.prev)
                .WriteHistoryBuffer(light).WriteHistoryBuffer(geo).Execute(record(Stage::Gather));
        }
        else
        {
            light = graph.ImportTexture(views[current].handle,"Stored radiance");
            geo = graph.ImportTexture(views[2+current].handle,"Stored geometry");
        }
        graph.AddPass("Web.Lighting").ReadTexture(constants).ReadTexture(atlas).ReadTexture(depth)
            .ReadTexture(normals).ReadTexture(base).ReadTexture(emission).ReadTexture(factors)
            .ReadTexture(light).ReadTexture(geo).ReadTexture(irradianceId).ReadTexture(prefilterId)
            .ReadTexture(brdfId).ReadTexture(skyId).ReadTexture(top).ReadTexture(instances)
            .ReadTexture(nodes).ReadTexture(triangles)
            .WriteRenderTarget(color).WriteRenderTarget(weight).WriteRenderTarget(specular)
            .Execute([=,this](const RGExecContext &ec) {
                Screen(Begin(NativeEncoder(*ec.cmd),"HDR lighting",{texture(ec,color),texture(ec,weight),texture(ec,specular)}),lighting,
                    {Bind(0,frame),Bind(1,texture(ec,depth)),Bind(2,texture(ec,normals)),Bind(3,texture(ec,base)),
                     Bind(4,texture(ec,emission)),Bind(5,texture(ec,factors)),Bind(6,texture(ec,atlas)),Bind(7,compare),
                     Bind(12,irradiance),Bind(13,prefilter),Bind(14,brdf),Bind(15,clamp),Bind(16,texture(ec,light)),
                     Bind(27,texture(ec,geo)),Bind(30,sky),Bind(17,indirect.top ? indirect.top : empty),
                     Bind(18,indirect.instances ? indirect.instances : empty),Bind(19,indirect.nodes ? indirect.nodes : empty),
                     Bind(20,indirect.triangles ? indirect.triangles : empty)});
            });
        auto filtered = RG_INVALID_RESOURCE;
        if (mask&2)
        {
            auto hits = colorTarget("SSR hits");
            filtered = colorTarget("SSR filtered");
            graph.AddPass("Web.SSR.Trace").ReadTexture(constants).ReadTexture(depth).ReadTexture(normals)
                .ReadTexture(color).WriteRenderTarget(hits).Execute([=,this](const RGExecContext &ec) {
                    Screen(Begin(NativeEncoder(*ec.cmd),"SSR trace",{texture(ec,hits)}),trace,
                        {Bind(0,frame),Bind(1,texture(ec,depth)),Bind(2,texture(ec,normals)),Bind(8,texture(ec,color))});
                });
            graph.AddPass("Web.SSR.Filter").ReadTexture(constants).ReadTexture(depth).ReadTexture(normals)
                .ReadTexture(hits).WriteRenderTarget(filtered).Execute([=,this](const RGExecContext &ec) {
                    Screen(Begin(NativeEncoder(*ec.cmd),"SSR horizontal",{texture(ec,filtered)}),blur,
                        {Bind(0,frame),Bind(1,texture(ec,depth)),Bind(2,texture(ec,normals)),Bind(11,texture(ec,hits))});
                });
        }
        auto exposureId = storage("Exposure",2);
        if (lightingSettings.autoExposure)
        {
            auto bins = storage("Histogram",1);
            auto previousExposure = storage("Previous exposure",2);
            graph.AddPass("Web.Histogram",RGPassType::Compute).ReadTexture(color).WriteStorageBuffer(bins)
                .Execute([=,this](const RGExecContext &ec) {
                    auto pass=NativeEncoder(*ec.cmd).BeginComputePass();
                    pass.SetPipeline(meter);
                    pass.SetBindGroup(0,Group(meter,{Bind(8,texture(ec,color)),Bind(33,histogram)}));
                    pass.DispatchWorkgroups((width+15)/16,(height+15)/16);
                    pass.End();
                });
            graph.AddPass("Web.Adapt",RGPassType::Compute).ReadTexture(bins).ReadTexture(previousExposure)
                .ReadTexture(storage("Meter parameters",3))
                .WriteStorageBuffer(exposureId).Execute([this](const RGExecContext &ec) {
                    const double now=emscripten_get_now();
                    const float dt=float(std::clamp((now-previousMeterMs)*.001,0.,.25));
                    previousMeterMs=now;
                    const Vec4 params[]={lightingSettings.adaptation,{dt,0,0,0}};
                    Get().device.GetQueue().WriteBuffer(meterParams,0,params,sizeof(params));
                    auto pass=NativeEncoder(*ec.cmd).BeginComputePass();
                    pass.SetPipeline(adapt);
                    pass.SetBindGroup(0,Group(adapt,{Bind(33,histogram),Bind(34,exposure),Bind(36,meterParams)}));
                    pass.DispatchWorkgroups(1);
                    pass.End();
                });
        }
        auto post = graph.AddPass("Web.Composite");
        post.ReadTexture(mask&2 ? filtered : brdfId);
        post.ReadTexture(constants).ReadTexture(depth).ReadTexture(normals).ReadTexture(color)
            .ReadTexture(weight).ReadTexture(specular).ReadTexture(exposureId)
            .WriteRenderTarget(output).Execute([=,this](const RGExecContext &ec) {
                Screen(Begin(NativeEncoder(*ec.cmd),"SSR composite and AgX",{NativeView(dev,{})}),composite,
                    {Bind(0,frame),Bind(1,texture(ec,depth)),Bind(2,texture(ec,normals)),Bind(8,texture(ec,color)),
                     Bind(9,texture(ec,weight)),Bind(10,texture(ec,specular)),
                     Bind(11,mask&2 ? texture(ec,filtered) : brdf),Bind(35,exposure)});
                EM_ASM({ if (Number.isInteger(Module.galleryFrame))
                    Module.galleryPresented = (Module.galleryPresented || 0) + 1; });
            });
    }

};
} // namespace

std::unique_ptr<QualityPipeline> CreateQuality(IDevice &dev)
{
    return std::make_unique<Quality>(dev);
}
} // namespace kromgpu
