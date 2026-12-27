#include "Native.hpp"
#include "BlockUpload.hpp"
#include "Readback.hpp"
#include "renderer/IDevice.hpp"
#include <unordered_map>
#include <algorithm>
#include <cstring>

namespace kromgpu
{
using namespace engine;
using namespace engine::renderer;

static void Unsupported(const char *operation)
{
    Get().Error("Unsupported WebGPU operation", operation);
}
struct Fence final : IFence
{
    std::shared_ptr<uint64_t> done;
    std::shared_ptr<unsigned> pending;
    Fence(uint64_t n, std::shared_ptr<unsigned> count) : done(std::make_shared<uint64_t>(n)), pending(std::move(count))
    {
    }
    void Signal(uint64_t n) override
    {
        ++*pending;
        Get().device.GetQueue().OnSubmittedWorkDone(wgpu::CallbackMode::AllowProcessEvents,
                                                    [value = done, count = pending, n, epoch = Get().generation.load()](wgpu::QueueWorkDoneStatus s, wgpu::StringView m) {
                                                        --*count;
                                                        if (epoch != Get().generation) return;
                                                        if (s == wgpu::QueueWorkDoneStatus::Success)
                                                            *value = std::max(n, *value);
                                                        else
                                                            Get().Error("Submission failed", m);
                                                    });
    }
    void Wait(uint64_t n, uint64_t) override
    {
        if (*done < n)
            Unsupported("blocking fence wait on animation thread");
    }
    uint64_t GetValue() const override
    {
        return *done;
    }
};

struct Swapchain final : ISwapchain
{
    BindGroups &groups;
    RenderTargetHandle backbuffer;
    std::shared_ptr<unsigned> pending;
    Swapchain(BindGroups &cache, RenderTargetHandle handle, std::shared_ptr<unsigned> count)
        : groups(cache), backbuffer(handle), pending(std::move(count)) {}
    wgpu::TextureView color, depth;
    SwapchainFrameStatus status{};
    bool AcquireForFrame() override
    {
        if (color) return true;
        Get().instance.ProcessEvents();
        // Yield to the browser before the orchestrator rotates its three
        // frame slots. A synchronous fence wait cannot progress on this thread.
        if (!CanRenderFrame()) return false;
        color = Get().Acquire();
        status.hasRenderableBackbuffer = bool(color);
        status.phase = color ? SwapchainFramePhase::Acquired : SwapchainFramePhase::Idle;
        return bool(color);
    }
    void Present(bool) override
    {
        color = nullptr;
        Get().Present();
        status.phase = SwapchainFramePhase::Presented;
        status.hasRenderableBackbuffer = false;
    }
    void Resize(uint32_t w, uint32_t h) override
    {
        color = nullptr;
        groups.Clear();
        status = {};
        depth = nullptr;
        Get().Resize(w, h);
        status.bufferCount = 1;
        if (!w || !h)
            return;
        wgpu::TextureDescriptor td{};
        td.size = {w, h, 1};
        td.format = wgpu::TextureFormat::Depth32Float;
        td.usage = wgpu::TextureUsage::RenderAttachment;
        depth = Get().device.CreateTexture(&td).CreateView();
    }
    uint32_t GetCurrentBackbufferIndex() const override
    {
        return 0;
    }
    TextureHandle GetBackbufferTexture(uint32_t) const override
    {
        return {};
    }
    RenderTargetHandle GetBackbufferRenderTarget(uint32_t) const override
    {
        return color ? backbuffer : RenderTargetHandle{};
    }
    uint32_t GetWidth() const override
    {
        return Get().width;
    }
    uint32_t GetHeight() const override
    {
        return Get().height;
    }
    bool CanRenderFrame() const override
    {
        return depth && !Get().failed && *pending < 3;
    }
    bool NeedsRecreate() const override
    {
        return Get().failed;
    }
    SwapchainFrameStatus QueryFrameStatus() const override
    {
        return status;
    }
    SwapchainRuntimeDesc GetRuntimeDesc() const override
    {
        SwapchainRuntimeDesc d{};
        d.explicitAcquire = true;
        d.explicitPresentTransition = false;
        d.tracksPerBufferOwnership = false;
        return d;
    }
    Format GetBackbufferFormat() const override
    {
        return Get().format == wgpu::TextureFormat::BGRA8Unorm ? Format::BGRA8_UNORM : Format::RGBA8_UNORM;
    }
};

static wgpu::TextureFormat NativeFormat(Format f)
{
    switch (f)
    {
    case Format::BC5_UNORM: return wgpu::TextureFormat::BC5RGUnorm;
    case Format::BC7_UNORM: return wgpu::TextureFormat::BC7RGBAUnorm;
    case Format::BC7_UNORM_SRGB: return wgpu::TextureFormat::BC7RGBAUnormSrgb;
    case Format::RGBA16_FLOAT: return wgpu::TextureFormat::RGBA16Float;
    case Format::RGBA8_UNORM: return wgpu::TextureFormat::RGBA8Unorm;
    case Format::RGBA8_UNORM_SRGB: return wgpu::TextureFormat::RGBA8UnormSrgb;
    case Format::BGRA8_UNORM: return wgpu::TextureFormat::BGRA8Unorm;
    case Format::D32_FLOAT: return wgpu::TextureFormat::Depth32Float;
    default: return wgpu::TextureFormat::Undefined;
    }
}

struct Device final : IDevice
{
    struct Target { TextureHandle color, depth; };
    std::unordered_map<uint32_t, Target> targets;
    std::shared_ptr<unsigned> pending = std::make_shared<unsigned>();
    BindGroups groups;
    wgpu::Limits limits{};
    // Only the default, full-range view is persistent. Swapchain views are
    // owned exclusively by Swapchain between acquire and present.
    std::unordered_map<uint32_t, wgpu::TextureView> views;
    wgpu::TextureView View(TextureHandle h)
    {
        if (auto i = views.find(h.value); i != views.end()) return i->second;
        return views[h.value] = textures.at(h.value).CreateView();
    }
    Swapchain *surface{};
    uint32_t draws{}, serial{};
    std::unordered_map<uint32_t, wgpu::Buffer> buffers;
    std::unordered_map<uint32_t, std::vector<uint8_t>> mapped;
    std::unordered_map<uint32_t, wgpu::Texture> textures;
    std::unordered_map<uint32_t, wgpu::ShaderModule> shaders;
    std::unordered_map<uint32_t, wgpu::RenderPipeline> pipelines;
    std::vector<wgpu::Sampler> samplers;
    std::unordered_map<uint32_t, wgpu::ComputePipeline> computePipelines;
    uint64_t epoch{};
    bool Initialize(const DeviceDesc &) override
    {
        if (!Get().ready || Get().failed || Get().device.GetLimits(&limits) != wgpu::Status::Success)
            return false;
        epoch = Get().generation;
        return true;
    }
    bool IsDeviceLost() const noexcept override
    {
        return epoch != Get().generation || Get().failed || Get().state == Status::Shutdown;
    }
    bool SupportsDrawIndirect() const noexcept override
    {
        return !IsDeviceLost() && Get().device.HasFeature(wgpu::FeatureName::IndirectFirstInstance);
    }
    bool SupportsDispatchIndirect() const noexcept override { return true; }
    uint64_t GetMaxShaderBufferBytes() const noexcept override
    {
        return limits.maxStorageBufferBindingSize;
    }
    void Shutdown() override
    {
        surface = nullptr;
        groups.Clear();
        views.clear();
        buffers.clear();
        mapped.clear();
        textures.clear();
        targets.clear();
        shaders.clear();
        pipelines.clear();
        computePipelines.clear();
        samplers.clear();
        if (epoch && epoch == Get().generation) Get().Stop();
    }
    // WebGPU retains referenced GPU objects until work completes. No CPU work
    // or mapped storage is owned by in-flight commands.
    void WaitIdle() override
    {
        Get().instance.ProcessEvents();
    }
    std::unique_ptr<ISwapchain> CreateSwapchain(const SwapchainDesc &d) override
    {
        auto result = std::make_unique<Swapchain>(groups, RenderTargetHandle(++serial), pending);
        surface = result.get();
        surface->Resize(d.width, d.height);
        return result;
    }
    BufferHandle CreateBuffer(const BufferDesc &d) override
    {
        wgpu::BufferDescriptor b{};
        b.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::CopySrc;
        switch (d.type)
        {
        case BufferType::Vertex:
            b.usage |= wgpu::BufferUsage::Vertex;
            break;
        case BufferType::Index:
            b.usage |= wgpu::BufferUsage::Index;
            break;
        case BufferType::Constant:
            b.usage |= wgpu::BufferUsage::Uniform;
            break;
        default:
            b.usage |= wgpu::BufferUsage::Storage;
            break;
        }
        if (!d.byteSize || d.byteSize > limits.maxBufferSize) return {};
        if (HasFlag(d.usage, ResourceUsage::IndirectArgs)) b.usage |= wgpu::BufferUsage::Indirect;
        b.size = (d.byteSize + 3) & ~uint64_t(3);
        buffers[++serial] = Get().device.CreateBuffer(&b);
        return BufferHandle(serial);
    }
    void DestroyBuffer(BufferHandle h) override
    {
        groups.Clear();
        buffers.erase(h.value);
        mapped.erase(h.value);
    }
    void *MapBuffer(BufferHandle h) override
    {
        auto &copy = mapped[h.value];
        copy.resize(buffers.at(h.value).GetSize());
        return copy.data();
    }
    void UnmapBuffer(BufferHandle h) override
    {
        auto &copy = mapped.at(h.value);
        UploadBufferData(h, copy.data(), copy.size(), 0);
        mapped.erase(h.value);
    }
    bool UploadBufferData(BufferHandle h, const void *p, size_t size, size_t offset) override
    {
        auto &b = buffers.at(h.value);
        if (!p || offset % 4 || size % 4 || offset + size > b.GetSize())
            return false;
        Get().device.GetQueue().WriteBuffer(b, offset, p, size);
        return true;
    }
    bool SupportsTextureFormat(Format f, ResourceUsage usage) const override
    {
        if (HasFlag(usage, ResourceUsage::UnorderedAccess) && f != Format::RGBA8_UNORM && f != Format::RGBA16_FLOAT)
            return false;
        if (IsBC(NativeFormat(f)))
            return Get().device.HasFeature(wgpu::FeatureName::TextureCompressionBC) &&
                !HasFlag(usage,ResourceUsage::RenderTarget) && !HasFlag(usage,ResourceUsage::DepthStencil) &&
                !HasFlag(usage,ResourceUsage::UnorderedAccess);
        return NativeFormat(f) != wgpu::TextureFormat::Undefined &&
               !(f == Format::D32_FLOAT && HasFlag(usage, ResourceUsage::RenderTarget)) &&
               !(f != Format::D32_FLOAT && HasFlag(usage, ResourceUsage::DepthStencil));
    }
    TextureHandle CreateTexture(const TextureDesc &d) override
    {
        if (!d.width || !d.height || !d.mipLevels || d.width > limits.maxTextureDimension2D ||
            d.height > limits.maxTextureDimension2D || d.arraySize > limits.maxTextureArrayLayers ||
            (d.dimension != TextureDimension::Tex2D && d.dimension != TextureDimension::Tex2DArray) ||
            d.sampleCount != 1 || !SupportsTextureFormat(d.format, d.usage))
        {
            return {};
        }
        wgpu::TextureDescriptor t{};
        const bool bc=IsBC(NativeFormat(d.format));
        if (bc && ((d.width|d.height)&3)) return {};
        t.size = {d.width, d.height, std::max(1u,d.arraySize)};
        t.mipLevelCount = d.mipLevels;
        t.usage = wgpu::TextureUsage::CopyDst | wgpu::TextureUsage::CopySrc | wgpu::TextureUsage::TextureBinding;
        if (HasFlag(d.usage, ResourceUsage::RenderTarget) || HasFlag(d.usage, ResourceUsage::DepthStencil))
            t.usage |= wgpu::TextureUsage::RenderAttachment;
        if (HasFlag(d.usage, ResourceUsage::UnorderedAccess)) t.usage |= wgpu::TextureUsage::StorageBinding;
        t.format = NativeFormat(d.format);
        textures[++serial] = Get().device.CreateTexture(&t);
        return TextureHandle(serial);
    }
    void DestroyTexture(TextureHandle h) override
    {
        groups.Clear();
        views.erase(h.value);
        textures.erase(h.value);
    }
    void UploadTextureData(TextureHandle h, const void *p, size_t bytes, uint32_t level, uint32_t slice) override
    {
        wgpu::TexelCopyTextureInfo dst{};
        dst.texture = textures.at(h.value);
        if (IsBC(dst.texture.GetFormat()))
        {
            if (level>=dst.texture.GetMipLevelCount() || !WriteBC(dst.texture,level,slice,p,bytes))
                Unsupported("compressed texture upload layout");
            return;
        }
        if (level >= dst.texture.GetMipLevelCount() || slice >= dst.texture.GetDepthOrArrayLayers())
            return Unsupported("texture mip or layer");
        dst.origin.z = slice;
        dst.mipLevel = level;
        wgpu::Extent3D size{std::max(1u, dst.texture.GetWidth() >> level),
                            std::max(1u, dst.texture.GetHeight() >> level), 1};
        wgpu::TexelCopyBufferLayout layout{};
        layout.bytesPerRow = size.width * (dst.texture.GetFormat() == wgpu::TextureFormat::RGBA16Float ? 8 : 4);
        if (!p || bytes < size.height * layout.bytesPerRow)
            return Unsupported("texture upload layout");
        Get().device.GetQueue().WriteTexture(&dst, p, bytes, &layout, &size);
    }
    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc &d) override
    {
        if (!d.width || !d.height || d.sampleCount != 1 || (!d.hasDepth && !d.hasColor) ||
            (d.hasColor && !SupportsTextureFormat(d.colorFormat, ResourceUsage::RenderTarget)) ||
            (d.hasDepth && d.depthFormat != Format::D32_FLOAT))
            return {};
        Target result{};
        TextureDesc t{};
        t.width = d.width;
        t.height = d.height;
        if (d.hasColor)
        {
            t.format = d.colorFormat;
            t.usage = ResourceUsage::RenderTarget;
            result.color = CreateTexture(t);
        }
        if (d.hasDepth)
        {
            t.format = d.depthFormat;
            t.usage = ResourceUsage::DepthStencil;
            result.depth = CreateTexture(t);
        }
        targets[++serial] = result;
        return RenderTargetHandle(serial);
    }
    void DestroyRenderTarget(RenderTargetHandle h) override
    {
        if (auto t = targets.extract(h.value))
        {
            if (t.mapped().color) DestroyTexture(t.mapped().color);
            if (t.mapped().depth) DestroyTexture(t.mapped().depth);
        }
    }
    TextureHandle GetRenderTargetColorTexture(RenderTargetHandle h) const override
    {
        return targets.contains(h.value) ? targets.at(h.value).color : TextureHandle{};
    }
    TextureHandle GetRenderTargetDepthTexture(RenderTargetHandle h) const override
    {
        return targets.contains(h.value) ? targets.at(h.value).depth : TextureHandle{};
    }
    ShaderHandle CreateShaderFromSource(const std::string &code, ShaderStageMask, const std::string &,
                                        const std::string &label) override
    {
        wgpu::ShaderSourceWGSL source{};
        source.code = code.c_str();
        wgpu::ShaderModuleDescriptor desc{};
        desc.label = label.c_str();
        desc.nextInChain = &source;
        shaders[++serial] = Get().device.CreateShaderModule(&desc);
        return ShaderHandle(serial);
    }
    ShaderHandle CreateShaderFromBytecode(const void *, size_t, ShaderStageMask, const std::string &) override
    {
        Unsupported("binary shader, expected WGSL");
        return {};
    }
    void DestroyShader(ShaderHandle h) override
    {
        shaders.erase(h.value);
    }
    PipelineHandle CreatePipeline(const PipelineDesc &d) override;
    void DestroyPipeline(PipelineHandle h) override
    {
        groups.Clear();
        pipelines.erase(h.value);
        computePipelines.erase(h.value);
    }
    uint32_t CreateSampler(const SamplerDesc &d) override
    {
        wgpu::SamplerDescriptor sd{};
        sd.lodMinClamp = d.minLod;
        sd.lodMaxClamp = d.maxLod;
        sd.mipmapFilter = d.mipFilter == FilterMode::Nearest ? wgpu::MipmapFilterMode::Nearest : wgpu::MipmapFilterMode::Linear;
        if (d.minFilter == FilterMode::Linear)
            sd.minFilter = wgpu::FilterMode::Linear;
        if (d.magFilter == FilterMode::Linear)
            sd.magFilter = wgpu::FilterMode::Linear;
        auto address = [](WrapMode mode) {
            if (mode == WrapMode::Repeat) return wgpu::AddressMode::Repeat;
            if (mode == WrapMode::Mirror) return wgpu::AddressMode::MirrorRepeat;
            return wgpu::AddressMode::ClampToEdge;
        };
        sd.addressModeU = address(d.addressU);
        sd.addressModeV = address(d.addressV);
        sd.addressModeW = address(d.addressW);
        if (d.minFilter == FilterMode::Anisotropic || d.magFilter == FilterMode::Anisotropic)
        {
            sd.maxAnisotropy = uint16_t(std::clamp(d.maxAniso,1u,16u));
            sd.minFilter = sd.magFilter = wgpu::FilterMode::Linear;
            sd.mipmapFilter = wgpu::MipmapFilterMode::Linear;
        }
        samplers.push_back(Get().device.CreateSampler(&sd));
        return static_cast<uint32_t>(samplers.size() - 1);
    }
    std::unique_ptr<ICommandList> CreateCommandList(QueueType) override;
    std::unique_ptr<IFence> CreateFence(uint64_t n) override
    {
        return std::make_unique<Fence>(n, pending);
    }
    void BeginFrame() override
    {
        draws = 0;
        if (surface && !IsDeviceLost()) surface->AcquireForFrame();
    }
    void EndFrame() override
    {
        Get().instance.ProcessEvents();
    }
    uint32_t GetDrawCallCount() const override
    {
        return draws;
    }
    const char *GetBackendName() const override
    {
        return "WebGPU";
    }
};

PipelineHandle Device::CreatePipeline(const PipelineDesc &d)
{
    if (d.pipelineClass == PipelineClass::Compute)
    {
        if (d.shaderStages.size() != 1 || d.shaderStages.front().stage != ShaderStageMask::Compute)
        {
            Unsupported("expected one WGSL compute stage");
            return {};
        }
        auto &stage = d.shaderStages.front();
        wgpu::ComputePipelineDescriptor desc{};
        desc.compute.module = shaders.at(stage.handle.value);
        desc.compute.entryPoint = stage.entry.c_str();
        desc.label = d.debugName.c_str();
        computePipelines[++serial] = Get().device.CreateComputePipeline(&desc);
        return PipelineHandle(serial);
    }
    if (d.extraColorCount > kMaxExtraColorTargets || d.extraColorCount >= limits.maxColorAttachments || d.sampleCount != 1 || d.topology != PrimitiveTopology::TriangleList ||
        d.vertexLayout.bindings.size() != 1)
    {
        Unsupported("pipeline layout");
        return {};
    }
    wgpu::RenderPipelineDescriptor pd{};
    wgpu::FragmentState fs{};
    for (auto &stage : d.shaderStages)
    {
        auto &module = shaders.at(stage.handle.value);
        if (stage.stage == ShaderStageMask::Vertex)
        {
            pd.vertex.module = module;
            pd.vertex.entryPoint = stage.entry.c_str();
        }
        else if (stage.stage == ShaderStageMask::Fragment)
        {
            fs.module = module;
            fs.entryPoint = stage.entry.c_str();
        }
        else
        {
            Unsupported("shader stage");
            return {};
        }
    }
    std::vector<wgpu::VertexAttribute> attrs;
    for (auto &a : d.vertexLayout.attributes)
    {
        wgpu::VertexAttribute attr{};
        attr.offset = a.offset;
        attr.shaderLocation = uint32_t(a.semantic);
        switch (a.format)
        {
        case Format::RG32_FLOAT:
            attr.format = wgpu::VertexFormat::Float32x2;
            break;
        case Format::RGB32_FLOAT:
            attr.format = wgpu::VertexFormat::Float32x3;
            break;
        case Format::RGBA32_FLOAT:
            attr.format = wgpu::VertexFormat::Float32x4;
            break;
        default:
            Unsupported("vertex type");
            return {};
        }
        attrs.push_back(attr);
    }
    wgpu::VertexBufferLayout vb{};
    vb.arrayStride = d.vertexLayout.bindings[0].stride;
    vb.attributes = attrs.data();
    vb.attributeCount = attrs.size();
    pd.vertex.bufferCount = 1;
    pd.vertex.buffers = &vb;
    std::array<wgpu::ColorTargetState, 1 + kMaxExtraColorTargets> output{};
    auto &target = output[0];
    target.format = NativeFormat(d.colorFormat);
    for (uint32_t n = 0; n < d.extraColorCount; ++n)
    {
        output[n+1].format = NativeFormat(d.extraColorFormats[n]);
        output[n+1].writeMask = wgpu::ColorWriteMask(d.extraColorWriteMask);
    }
    wgpu::BlendState blend{};
    auto &b = d.blendStates[0];
    if (b.blendEnable)
    {
        blend.color.srcFactor =
            b.srcBlend == BlendFactor::DstColor ? wgpu::BlendFactor::Dst : wgpu::BlendFactor::SrcAlpha;
        blend.color.dstFactor =
            b.dstBlend == BlendFactor::One ? wgpu::BlendFactor::One : wgpu::BlendFactor::OneMinusSrcAlpha;
        blend.alpha.operation = wgpu::BlendOperation::Add;
        blend.alpha.srcFactor = wgpu::BlendFactor::One;
        blend.alpha.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
        target.blend = &blend;
    }
    fs.targetCount = d.colorFormat == Format::Unknown ? 0 : 1 + d.extraColorCount;
    fs.targets = output.data();
    pd.fragment = fs.module ? &fs : nullptr;
    wgpu::DepthStencilState depth{};
    depth.format = wgpu::TextureFormat::Depth32Float;
    depth.depthWriteEnabled = d.depthStencil.depthWrite;
    static constexpr wgpu::CompareFunction comparisons[]{
        wgpu::CompareFunction::Never,        wgpu::CompareFunction::Less,    wgpu::CompareFunction::Equal,
        wgpu::CompareFunction::LessEqual,    wgpu::CompareFunction::Greater, wgpu::CompareFunction::NotEqual,
        wgpu::CompareFunction::GreaterEqual, wgpu::CompareFunction::Always};
    depth.depthCompare = d.depthStencil.depthEnable ? comparisons[size_t(EffectiveDepthFunc(d.depthStencil))]
                                                    : wgpu::CompareFunction::Always;
    pd.depthStencil = d.depthFormat == Format::Unknown ? nullptr : &depth;
    pipelines[++serial] = Get().device.CreateRenderPipeline(&pd);
    return PipelineHandle(serial);
}

struct Commands final : ICommandList
{
    Device &gpu;
    wgpu::CommandEncoder encoder;
    wgpu::RenderPassEncoder pass;
    wgpu::CommandBuffer commands;
    wgpu::RenderPipeline pipeline;
    wgpu::ComputePipeline compute;
    std::vector<wgpu::BindGroupEntry> bindings;
    wgpu::BindGroupEntry &Entry(uint32_t binding)
    {
        for (auto &entry : bindings)
            if (entry.binding == binding) { entry = {}; entry.binding = binding; return entry; }
        auto &entry = bindings.emplace_back();
        entry.binding = binding;
        return entry;
    }
    explicit Commands(Device &d) : gpu(d)
    {
    }
    void Begin() override
    {
        bindings.clear();
        pipeline = nullptr;
        compute = nullptr;
        encoder = Get().device.CreateCommandEncoder();
    }
    void End() override
    {
        commands = encoder.Finish();
    }
    void BeginRenderPass(const RenderPassBeginInfo &i) override
    {
        if (i.extraColorTargetCount > kMaxExtraColorTargets || i.extraColorTargetCount >= gpu.limits.maxColorAttachments)
            return Unsupported("attachment count");
        auto view = [&](TextureHandle h) {
            return h ? gpu.View(h) : wgpu::TextureView{};
        };
        std::array<wgpu::RenderPassColorAttachment, 1 + kMaxExtraColorTargets> colors{};
        auto &color = colors[0];
        const bool canvas = !i.renderTarget || (gpu.surface && i.renderTarget == gpu.surface->backbuffer);
        if (!i.depthOnly)
            color.view = canvas ? gpu.surface->color : view(gpu.GetRenderTargetColorTexture(i.renderTarget));
        for (uint32_t n = 0; n < i.extraColorTargetCount; ++n)
        {
            auto &extra = colors[1+n];
            extra.view = view(gpu.GetRenderTargetColorTexture(i.extraColorTargets[n]));
            extra.loadOp = i.clearExtraColors ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
            extra.storeOp = wgpu::StoreOp::Store;
            auto &v = i.extraColorClears[n].color;
            extra.clearValue = {v[0], v[1], v[2], v[3]};
        }
        color.loadOp = i.clearColor ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
        color.storeOp = wgpu::StoreOp::Store;
        auto &c = i.colorClear.color;
        color.clearValue = {c[0], c[1], c[2], c[3]};
        wgpu::RenderPassDepthStencilAttachment depth{};
        auto z = i.depthTarget ? i.depthTarget : i.renderTarget;
        depth.view = z && (!gpu.surface || z != gpu.surface->backbuffer)
            ? view(gpu.GetRenderTargetDepthTexture(z)) : gpu.surface->depth;
        depth.depthClearValue = i.reversedZ ? 1.f - i.depthClear.depth : i.depthClear.depth;
        depth.depthLoadOp = i.clearDepth ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
        depth.depthStoreOp = wgpu::StoreOp::Store;
        wgpu::RenderPassDescriptor desc{};
        desc.colorAttachmentCount = i.depthOnly ? 0 : 1 + i.extraColorTargetCount;
        desc.colorAttachments = colors.data();
        desc.depthStencilAttachment = depth.view ? &depth : nullptr;
        pass = encoder.BeginRenderPass(&desc);
    }
    void EndRenderPass() override
    {
        pass.End();
        pass = nullptr;
    }
    void SetPipeline(PipelineHandle h) override
    {
        if (auto i = gpu.computePipelines.find(h.value); i != gpu.computePipelines.end())
        {
            if (pass)
                return Unsupported("compute pipeline inside render pass");
            if (compute.Get() != i->second.Get()) bindings.clear();
            pipeline = nullptr;
            compute = i->second;
            return;
        }
        compute = nullptr;
        if (pipeline.Get() != gpu.pipelines.at(h.value).Get()) bindings.clear();
        pipeline = gpu.pipelines.at(h.value);
        pass.SetPipeline(pipeline);
    }
    void SetVertexBuffer(uint32_t slot, BufferHandle h, uint32_t offset) override
    {
        pass.SetVertexBuffer(slot, gpu.buffers.at(h.value), offset);
    }
    void SetIndexBuffer(BufferHandle h, bool wide, uint32_t offset) override
    {
        pass.SetIndexBuffer(gpu.buffers.at(h.value), wide ? wgpu::IndexFormat::Uint32 : wgpu::IndexFormat::Uint16,
                            offset);
    }
    void SetConstantBuffer(uint32_t slot, BufferHandle h, ShaderStageMask s) override
    {
        SetConstantBufferRange(slot, {h, 0, uint32_t(gpu.buffers.at(h.value).GetSize())}, s);
    }
    void SetConstantBufferRange(uint32_t slot, BufferBinding b, ShaderStageMask) override
    {
        if (slot >= 16 || !gpu.buffers.contains(b.buffer.value) || !b.size ||
            !(gpu.buffers.at(b.buffer.value).GetUsage() & wgpu::BufferUsage::Uniform) ||
            b.offset % gpu.limits.minUniformBufferOffsetAlignment || b.size > gpu.limits.maxUniformBufferBindingSize ||
            uint64_t(b.offset) + b.size > gpu.buffers.at(b.buffer.value).GetSize())
            return Unsupported("uniform slot or range");
        auto &entry = Entry(slot);
        entry.buffer = gpu.buffers.at(b.buffer.value);
        entry.offset = b.offset;
        entry.size = b.size;
    }
    void SetShaderResource(uint32_t slot, TextureHandle h, ShaderStageMask) override
    {
        if (slot >= 24 || !gpu.textures.contains(h.value)) return Unsupported("texture binding");
        Entry(16 + slot).textureView = gpu.View(h);
    }
    void SetSampler(uint32_t slot, uint32_t index, ShaderStageMask) override
    {
        if (slot >= 8 || index >= gpu.samplers.size()) return Unsupported("sampler binding");
        Entry(40 + slot).sampler = gpu.samplers[index];
    }
    void SetViewport(float x, float y, float w, float h, float a, float b) override
    {
        pass.SetViewport(x, y, w, h, a, b);
    }
    void SetScissor(int32_t x, int32_t y, uint32_t w, uint32_t h) override
    {
        pass.SetScissorRect(x, y, w, h);
    }
    bool Bind()
    {
        if (!pipeline || !pass || gpu.IsDeviceLost()) return false;
        if (!bindings.empty()) pass.SetBindGroup(0, gpu.groups.Find(pipeline, bindings));
        ++gpu.draws;
        return true;
    }
    void Draw(uint32_t n, uint32_t instances, uint32_t first, uint32_t start) override
    {
        if (Bind())
            pass.Draw(n, instances, first, start);
    }
    void DrawIndexed(uint32_t n, uint32_t instances, uint32_t first, int32_t offset, uint32_t start) override
    {
        if (Bind())
            pass.DrawIndexed(n, instances, first, offset, start);
    }
    bool ValidArguments(BufferHandle h, uint64_t offset, uint32_t count, uint32_t stride, uint32_t size)
    {
        auto it = gpu.buffers.find(h.value);
        if (it == gpu.buffers.end() || !(it->second.GetUsage() & wgpu::BufferUsage::Indirect) ||
            offset % 4 || stride % 4 || stride < size || offset > it->second.GetSize() ||
            (count && uint64_t(count-1)*stride + size > it->second.GetSize()-offset))
        {
            Unsupported("indirect argument buffer or range");
            return false;
        }
        return count != 0;
    }
    void DrawIndirect(BufferHandle h, uint64_t offset, uint32_t count, uint32_t stride) override
    {
        if (!gpu.SupportsDrawIndirect()) return Unsupported("indirect first instance");
        if (!ValidArguments(h, offset, count, stride, sizeof(DrawIndirectArgs)) || !Bind()) return;
        for (uint32_t i=0; i<count; ++i)
            pass.DrawIndirect(gpu.buffers.at(h.value), offset + uint64_t(i)*stride);
        gpu.draws += count-1;
    }
    void DrawIndexedIndirect(BufferHandle h, uint64_t offset, uint32_t count, uint32_t stride) override
    {
        if (!gpu.SupportsDrawIndirect()) return Unsupported("indirect first instance");
        if (!ValidArguments(h, offset, count, stride, sizeof(DrawIndexedIndirectArgs)) || !Bind()) return;
        for (uint32_t i=0; i<count; ++i)
            pass.DrawIndexedIndirect(gpu.buffers.at(h.value), offset + uint64_t(i)*stride);
        gpu.draws += count-1;
    }
    void DispatchIndirect(BufferHandle h, uint64_t offset) override
    {
        if (gpu.IsDeviceLost()) return;
        if (pass || !compute) return Unsupported("indirect dispatch outside compute");
        if (!ValidArguments(h, offset, 1, sizeof(DispatchIndirectArgs), sizeof(DispatchIndirectArgs))) return;
        auto work = encoder.BeginComputePass();
        work.SetPipeline(compute);
        if (!bindings.empty()) work.SetBindGroup(0, gpu.groups.Find(compute, bindings));
        work.DispatchWorkgroupsIndirect(gpu.buffers.at(h.value), offset);
        work.End();
    }
    void SetUnorderedAccess(uint32_t slot, BufferHandle h, ShaderStageMask stages) override
    {
        if (slot >= gpu.limits.maxStorageBuffersPerShaderStage || stages != ShaderStageMask::Compute)
            return Unsupported("compute storage buffer slot");
        Storage(48 + slot, h);
    }
    void SetUnorderedAccess(uint32_t slot, TextureHandle h, ShaderStageMask stages) override
    {
        if (slot >= gpu.limits.maxStorageTexturesPerShaderStage || stages != ShaderStageMask::Compute ||
            !gpu.textures.contains(h.value) || gpu.textures.at(h.value).GetMipLevelCount() != 1 ||
            !(gpu.textures.at(h.value).GetUsage() & wgpu::TextureUsage::StorageBinding))
            return Unsupported("compute storage texture usage or mip count");
        Entry(48 + slot).textureView = gpu.View(h);
    }
    void Storage(uint32_t binding, BufferHandle h)
    {
        if (!gpu.buffers.contains(h.value) || gpu.buffers.at(h.value).GetSize() > gpu.limits.maxStorageBufferBindingSize ||
            !(gpu.buffers.at(h.value).GetUsage() & wgpu::BufferUsage::Storage))
            return Unsupported("storage buffer usage or size");
        auto &entry = Entry(binding);
        entry.buffer = gpu.buffers.at(h.value);
        entry.size = entry.buffer.GetSize();
    }
    void SetShaderResource(uint32_t slot, BufferHandle h, ShaderStageMask) override
    {
        if (slot >= 24) return Unsupported("storage SRV slot");
        Storage(16 + slot, h);
    }
    void Dispatch(uint32_t x, uint32_t y, uint32_t z) override
    {
        if (gpu.IsDeviceLost()) return;
        if (pass || !compute || std::max({x,y,z}) > gpu.limits.maxComputeWorkgroupsPerDimension)
            return Unsupported("compute dispatch or dimensions");
        auto computePass = encoder.BeginComputePass();
        computePass.SetPipeline(compute);
        if (!bindings.empty()) computePass.SetBindGroup(0, gpu.groups.Find(compute, bindings));
        computePass.DispatchWorkgroups(x, y, z);
        computePass.End();
    }
    // WebGPU inserts transitions between its usage scopes.
    void TransitionResource(BufferHandle, ResourceState, ResourceState) override
    {
    }
    void TransitionResource(TextureHandle, ResourceState, ResourceState) override
    {
    }
    void TransitionRenderTarget(RenderTargetHandle, ResourceState, ResourceState) override
    {
    }
    void CopyBuffer(BufferHandle dst, uint64_t d, BufferHandle src, uint64_t s, uint64_t n) override
    {
        encoder.CopyBufferToBuffer(gpu.buffers.at(src.value), s, gpu.buffers.at(dst.value), d, n);
    }
    void CopyTexture(TextureHandle dst, uint32_t d, TextureHandle src, uint32_t s) override
    {
        wgpu::TexelCopyTextureInfo in{}, out{};
        in.texture = gpu.textures.at(src.value);
        in.mipLevel = s;
        out.texture = gpu.textures.at(dst.value);
        out.mipLevel = d;
        if (s >= in.texture.GetMipLevelCount() || d >= out.texture.GetMipLevelCount() ||
            in.texture.GetFormat() != out.texture.GetFormat() ||
            in.texture.GetDepthOrArrayLayers() != out.texture.GetDepthOrArrayLayers())
            return Unsupported("texture copy format, mip or array layers");
        wgpu::Extent3D size{std::max(1u, in.texture.GetWidth() >> s), std::max(1u, in.texture.GetHeight() >> s), 1};
        size.depthOrArrayLayers = in.texture.GetDepthOrArrayLayers();
        if (size.width > std::max(1u, out.texture.GetWidth() >> d) ||
            size.height > std::max(1u, out.texture.GetHeight() >> d))
            return Unsupported("texture copy extent");
        encoder.CopyTextureToTexture(&in, &out, &size);
    }
    void Submit(QueueType) override
    {
        if (!gpu.IsDeviceLost()) Get().device.GetQueue().Submit(1, &commands);
        commands = nullptr;
    }
};
std::unique_ptr<ICommandList> Device::CreateCommandList(QueueType q)
{
    if (q != QueueType::Graphics)
        return {};
    return std::make_unique<Commands>(*this);
}
static bool MapResult(wgpu::CommandEncoder encoder, wgpu::Buffer staging,
                      std::function<void(std::span<const uint32_t>)> consume);
bool ReadTexture32Async(IDevice &device, TextureHandle h, std::function<void(std::span<const uint32_t>)> consume)
{
    auto *gpu = dynamic_cast<Device *>(&device);
    if (!gpu || gpu->IsDeviceLost() || !gpu->textures.contains(h.value) || !consume) return false;
    auto &src = gpu->textures.at(h.value);
    if (src.GetWidth() % 64 || src.GetFormat() == wgpu::TextureFormat::RGBA16Float) return false;
    wgpu::Extent3D size{src.GetWidth(),src.GetHeight(),1};
    wgpu::TexelCopyTextureInfo from{};
    from.texture = src;
    if (src.GetFormat() == wgpu::TextureFormat::Depth32Float)
        from.aspect = wgpu::TextureAspect::DepthOnly;
    wgpu::BufferDescriptor d{};
    d.size = size_t(size.width)*size.height*4;
    d.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
    wgpu::TexelCopyBufferInfo to{};
    to.buffer = Get().device.CreateBuffer(&d);
    to.layout.bytesPerRow = size.width*4;
    auto encoder = Get().device.CreateCommandEncoder();
    encoder.CopyTextureToBuffer(&from,&to,&size);
    return MapResult(encoder,to.buffer,std::move(consume));
}
bool ReadBufferAsync(IDevice &device, BufferHandle h, std::function<void(std::span<const uint32_t>)> consume)
{
    auto *gpu = dynamic_cast<Device *>(&device);
    if (!gpu || gpu->IsDeviceLost() || !gpu->buffers.contains(h.value) || !consume)
        return false;
    auto &src = gpu->buffers.at(h.value);
    wgpu::BufferDescriptor d{};
    d.size = src.GetSize();
    d.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
    auto staging = Get().device.CreateBuffer(&d);
    auto encoder = Get().device.CreateCommandEncoder();
    encoder.CopyBufferToBuffer(src, 0, staging, 0, d.size);
    return MapResult(encoder,staging,std::move(consume));
}
static bool MapResult(wgpu::CommandEncoder encoder, wgpu::Buffer staging,
                      std::function<void(std::span<const uint32_t>)> consume)
{
    auto buffer = encoder.Finish();
    Get().device.GetQueue().Submit(1, &buffer);
    staging.MapAsync(wgpu::MapMode::Read, 0, staging.GetSize(), wgpu::CallbackMode::AllowProcessEvents,
                     [epoch = Get().generation.load(), staging, consume = std::move(consume)](wgpu::MapAsyncStatus status, wgpu::StringView reason) {
                         if (epoch != Get().generation || Get().failed) return;
                         if (status != wgpu::MapAsyncStatus::Success)
                         {
                             Get().Error("Map readback", reason);
                             consume({});
                             return;
                         }
                         auto values = static_cast<const uint32_t *>(staging.GetConstMappedRange());
                         consume({values, size_t(staging.GetSize() / sizeof(uint32_t))});
                         staging.Unmap();
                     });
    return true;
}
wgpu::TextureView NativeView(IDevice &device, TextureHandle texture)
{
    auto &gpu = static_cast<Device &>(device);
    return texture ? gpu.View(texture) : gpu.surface->color;
}

wgpu::CommandEncoder &NativeEncoder(ICommandList &cmd) { return static_cast<Commands &>(cmd).encoder; }
BindGroups &DeviceGroups(IDevice &dev) { return static_cast<Device &>(dev).groups; }

TextureHandle RegisterView(IDevice &dev, const wgpu::TextureView &view)
{
    auto &gpu = static_cast<Device &>(dev);
    gpu.views[++gpu.serial] = view;
    return TextureHandle(gpu.serial);
}
BufferHandle RegisterBuffer(IDevice &dev, const wgpu::Buffer &buffer)
{
    auto &gpu = static_cast<Device &>(dev);
    gpu.buffers[++gpu.serial] = buffer;
    return BufferHandle(gpu.serial);
}

static DeviceFactory::Registrar registration{DeviceFactory::BackendType::WebGPU,
                                             []() -> std::unique_ptr<IDevice> { return std::make_unique<Device>(); },
                                             [] { return std::vector<AdapterInfo>{{0, "WebGPU"}}; }};
} // namespace kromgpu
