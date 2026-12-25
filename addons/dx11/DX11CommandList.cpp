#include "DX11Device.hpp"
#include "core/Debug.hpp"
#include <algorithm>

#ifdef _WIN32
#   define WIN32_LEAN_AND_MEAN
#   define NOMINMAX
#   include <windows.h>
#   include <d3d11.h>
#   include <d3d11_1.h>
#   include <d3dcompiler.h>
#   include <dxgi.h>
#endif

namespace engine::renderer::dx11 {

// =============================================================================
// DX11CommandList
// =============================================================================

DX11CommandList::DX11CommandList(ID3D11DeviceContext* ctx, DX11DeviceResources* res,
                                  bool deferred, uint32_t* devCounter, DX11GpuTimestamps* timestamps)
    : m_ctx(ctx), m_res(res), m_deferred(deferred), m_devCounter(devCounter), m_timestamps(timestamps)
{
#ifdef _WIN32
    // Interface support is fixed for the lifetime of the context. Avoid querying
    // it again for every per-object constant-buffer binding.
    if (m_ctx)
        m_ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&m_ctx1));
#endif
}

DX11CommandList::~DX11CommandList()
{
#ifdef _WIN32
    SafeRelease(m_cmdList);
    SafeRelease(m_ctx1);
#endif
}

uint32_t DX11CommandList::WriteGpuTimestamp()
{
    // Queries go to the immediate context; deferred lists would replay them out of order.
    if (m_deferred || !m_timestamps)
        return kInvalidGpuTimestamp;
    return m_timestamps->Write();
}

void DX11CommandList::Begin()
{
    m_draws = 0u;
    m_vsCBs = 0u; m_psCBs = 0u; m_vsBound = false; m_psBound = false; m_inputLayoutBound = false; m_vbBound = false; m_ibBound = false;
#ifdef _WIN32
    if (m_ctx)
    {
        if (m_deferred)
            m_ctx->ClearState();

        ID3D11Buffer* nullCBs[CBSlots::COUNT] = {};
        m_ctx->VSSetConstantBuffers(0u, CBSlots::COUNT, nullCBs);
        m_ctx->PSSetConstantBuffers(0u, CBSlots::COUNT, nullCBs);
        m_ctx->CSSetConstantBuffers(0u, CBSlots::COUNT, nullCBs);
    }
#endif
}

void DX11CommandList::End()
{
#ifdef _WIN32
    if (m_deferred && m_ctx)
        m_ctx->FinishCommandList(FALSE, &m_cmdList);
#endif
}

void DX11CommandList::BeginRenderPass(const RenderPassBeginInfo& info)
{
#ifdef _WIN32
    m_activeRT = info.renderTarget;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    // The read-only view lets shaders sample the same depth during the pass.
    const auto selectDsv = [&info](const auto& target) {
        return info.readOnlyDepth && !info.clearDepth && !info.clearStencil && target.dsvReadOnly
            ? target.dsvReadOnly : target.dsv;
    };

    if (info.renderTarget.IsValid())
    {
        auto* rt = m_res->renderTargets.Get(info.renderTarget);
        if (rt) { rtv = info.depthOnly ? nullptr : rt->rtv; dsv = selectDsv(*rt); }
    }
    if (info.depthTarget.IsValid())
    {
        auto* depthTarget = m_res->renderTargets.Get(info.depthTarget);
        dsv = depthTarget ? selectDsv(*depthTarget) : nullptr;
    }
    // Textures and buffer SRVs share the t registers: clear up to the higher
    // end (the scene BVH of ray-traced shadows sits at t24..t27).
    constexpr uint32_t kSrvSlots = std::max(TexSlots::COUNT, BufSRVSlots::COUNT);
    ID3D11ShaderResourceView* nullSRVs[kSrvSlots] = {};
    m_ctx->VSSetShaderResources(0, kSrvSlots, nullSRVs);
    m_ctx->PSSetShaderResources(0, kSrvSlots, nullSRVs);
    m_ctx->CSSetShaderResources(0, kSrvSlots, nullSRVs);
    // Main target in slot 0, extra colour targets (MRT) behind it.
    ID3D11RenderTargetView* rtvs[1u + kMaxExtraColorTargets] = {};
    uint32_t rtvCount = 0u;
    if (rtv)
    {
        rtvs[rtvCount++] = rtv;
        const uint32_t extraCount = std::min(info.extraColorTargetCount, kMaxExtraColorTargets);
        for (uint32_t i = 0u; i < extraCount; ++i)
        {
            auto* extra = m_res->renderTargets.Get(info.extraColorTargets[i]);
            if (!extra || !extra->rtv)
                break;
            rtvs[rtvCount++] = extra->rtv;
        }
    }
    m_rtvCount = rtvCount;
    m_dsvBound = dsv != nullptr;
    m_ctx->OMSetRenderTargets(rtvCount, rtvCount ? rtvs : nullptr, dsv);

    if (rtv && info.clearColor)
        m_ctx->ClearRenderTargetView(rtv, info.colorClear.color);
    if (info.clearExtraColors)
        for (uint32_t i = 1u; i < rtvCount; ++i)
            m_ctx->ClearRenderTargetView(rtvs[i], info.extraColorClears[i - 1u].color);
    if (dsv && (info.clearDepth || info.clearStencil))
    {
        UINT flags = 0;
        if (info.clearDepth)   flags |= D3D11_CLEAR_DEPTH;
        if (info.clearStencil) flags |= D3D11_CLEAR_STENCIL;
        // depthClear is written as for normal depth (1 = far); reversed depth
        // stores far as 0 (RendererTypes.hpp, kSceneDepthReversed).
        const float clearDepth = info.reversedZ ? 1.0f - info.depthClear.depth : info.depthClear.depth;
        m_ctx->ClearDepthStencilView(dsv, flags, clearDepth, info.depthClear.stencil);
    }
#else
    (void)info;
#endif
}

void DX11CommandList::EndRenderPass()
{
#ifdef _WIN32
    // RT unbinden -- wichtig fuer RT -> SRV-Uebergang
    ID3D11RenderTargetView* nullRTV = nullptr;
    m_ctx->OMSetRenderTargets(0, &nullRTV, nullptr);
    m_activeRT = RenderTargetHandle::Invalid();
    m_rtvCount = 0u;
    m_dsvBound = false;
#endif
}

void DX11CommandList::SetPipeline(PipelineHandle pipeline)
{
    m_activePipeline = pipeline;
#ifdef _WIN32
    auto* p = m_res->pipelines.Get(pipeline);
    if (!p || !p->isValid()) return;

    if (p->cs)
    {
        m_vsBound = false;
        m_psBound = false;
        m_inputLayoutBound = false;
        m_ctx->VSSetShader(nullptr, nullptr, 0);
        m_ctx->PSSetShader(nullptr, nullptr, 0);
        m_ctx->CSSetShader(p->cs, nullptr, 0);
        m_ctx->IASetInputLayout(nullptr);
        return;
    }

    m_vsBound = p->vs != nullptr;
    m_psBound = p->ps != nullptr;
    m_inputLayoutBound = p->il != nullptr;
    m_topology = p->topology;
    m_ctx->VSSetShader(p->vs, nullptr, 0);
    m_ctx->PSSetShader(p->ps, nullptr, 0);
    m_ctx->CSSetShader(nullptr, nullptr, 0);
    m_ctx->IASetInputLayout(p->il);  // null = kein Vertex-Input (SV_VertexID, Fullscreen-Triangle)
    if (p->bs) { const float bf[4]{}; m_ctx->OMSetBlendState(p->bs, bf, 0xFFFFFFFFu); }
    if (p->rs)  m_ctx->RSSetState(p->rs);
    if (p->dss) m_ctx->OMSetDepthStencilState(p->dss, 0u);
    m_ctx->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(p->topology));
#else
    (void)pipeline;
#endif
}

void DX11CommandList::SetVertexBuffer(uint32_t slot, BufferHandle h, uint32_t offset)
{
#ifdef _WIN32
    auto* e = m_res->buffers.Get(h);
    if (!e) return;

    // Stride aus BufferDesc::stride (gesetzt bei CreateBuffer aus dem VertexLayout)
    UINT stride = e->stride;

    // Fallback: Stride aus der aktiven Pipeline ableiten
    if (stride == 0u) {
        auto* p = m_res->pipelines.Get(m_activePipeline);
        if (p) {
            for (const auto& binding : p->vertexLayout.bindings) {
                if (binding.binding == slot) {
                    stride = binding.stride;
                    break;
                }
            }
        }
    }

    UINT off = offset;
    m_vbBound = e->buffer != nullptr;
    m_vbStride = stride;
    m_vbOffset = off;
    m_ctx->IASetVertexBuffers(slot, 1, &e->buffer, &stride, &off);
#else
    (void)slot; (void)h; (void)offset;
#endif
}

void DX11CommandList::SetIndexBuffer(BufferHandle h, bool is32bit, uint32_t offset)
{
#ifdef _WIN32
    if (!h.IsValid())
    {
        // Invalid handle: unbind, so the buffer may be bound for writing next.
        m_ibBound = false;
        m_ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0u);
        return;
    }
    auto* e = m_res->buffers.Get(h);
    if (!e) return;
    m_ibBound = e->buffer != nullptr;
    m_ibFormat = static_cast<uint32_t>(is32bit ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT);
    m_ibOffset = offset;
    m_ctx->IASetIndexBuffer(e->buffer,
        is32bit ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, offset);
#else
    (void)h; (void)is32bit; (void)offset;
#endif
}

void DX11CommandList::SetConstantBuffer(uint32_t slot, BufferHandle h, ShaderStageMask stages)
{
#ifdef _WIN32
    auto* e = m_res->buffers.Get(h);
    ID3D11Buffer* buffer = e ? e->buffer : nullptr;
    if (HasFlag(stages, ShaderStageMask::Vertex))
    {
        if (buffer) m_vsCBs |= (1u << slot);
        m_ctx->VSSetConstantBuffers(slot, 1, &buffer);
    }
    if (HasFlag(stages, ShaderStageMask::Fragment))
    {
        if (buffer) m_psCBs |= (1u << slot);
        m_ctx->PSSetConstantBuffers(slot, 1, &buffer);
    }
    if (HasFlag(stages, ShaderStageMask::Compute))
        m_ctx->CSSetConstantBuffers(slot, 1, &buffer);
#else
    (void)slot; (void)h; (void)stages;
#endif
}

void DX11CommandList::SetConstantBufferRange(uint32_t slot, BufferBinding binding, ShaderStageMask stages)
{
#ifdef _WIN32
    auto* e = m_res->buffers.Get(binding.buffer);
    if (!e || !e->buffer)
    {
        ID3D11Buffer* nullBuffer = nullptr;
        if (HasFlag(stages, ShaderStageMask::Vertex))
            m_ctx->VSSetConstantBuffers(slot, 1, &nullBuffer);
        if (HasFlag(stages, ShaderStageMask::Fragment))
            m_ctx->PSSetConstantBuffers(slot, 1, &nullBuffer);
        if (HasFlag(stages, ShaderStageMask::Compute))
            m_ctx->CSSetConstantBuffers(slot, 1, &nullBuffer);
        return;
    }

    // D3D11.1: VSSetConstantBuffers1 mit Offset+Size in Einheiten von 16 Bytes (float4).
    //
    // Pflichtanforderungen der D3D11.1-Runtime (silent draw-drop bei Verletzung):
    //   - firstConstant muss Vielfaches von 16 sein → garantiert durch kConstantBufferAlignment (256 = 16*16)
    //   - numConstants   muss Vielfaches von 16 sein → muss auf 256-Byte-Grenze aufgerundet werden
    //   - Mindestgröße der Bindung: 256 Bytes
    if (m_ctx1)
    {
        // firstConstant: offset ist Vielfaches von 256, daher firstConstant Vielfaches von 16 ✓
        const UINT firstConstant = binding.offset / 16u;
        // numConstants auf nächstes Vielfaches von 16 aufrunden (= 256-Byte-Granularität)
        const UINT numConstants  = ((binding.size + 255u) & ~255u) / 16u;
        if (HasFlag(stages, ShaderStageMask::Vertex)) {
            m_vsCBs |= (1u << slot);
            m_ctx1->VSSetConstantBuffers1(slot, 1u, &e->buffer, &firstConstant, &numConstants);
        }
        if (HasFlag(stages, ShaderStageMask::Fragment)) {
            m_psCBs |= (1u << slot);
            m_ctx1->PSSetConstantBuffers1(slot, 1u, &e->buffer, &firstConstant, &numConstants);
        }
        if (HasFlag(stages, ShaderStageMask::Compute))
            m_ctx1->CSSetConstantBuffers1(slot, 1u, &e->buffer, &firstConstant, &numConstants);
        return;
    }
    // Fallback D3D11.0: ganzen Buffer binden.
    SetConstantBuffer(slot, binding.buffer, stages);
#else
    (void)slot; (void)binding; (void)stages;
#endif
}

void DX11CommandList::SetShaderResource(uint32_t slot, TextureHandle h, ShaderStageMask stages)
{
#ifdef _WIN32
    auto* e = m_res->textures.Get(h);
    ID3D11ShaderResourceView* srv = e ? e->srv : nullptr;
        if (HasFlag(stages, ShaderStageMask::Vertex))   m_ctx->VSSetShaderResources(slot, 1, &srv);
    if (HasFlag(stages, ShaderStageMask::Fragment)) m_ctx->PSSetShaderResources(slot, 1, &srv);
    if (HasFlag(stages, ShaderStageMask::Compute))  m_ctx->CSSetShaderResources(slot, 1, &srv);
#else
    (void)slot; (void)h; (void)stages;
#endif
}

void DX11CommandList::SetShaderResource(uint32_t slot, BufferHandle h, ShaderStageMask stages)
{
#ifdef _WIN32
    auto* e = m_res->buffers.Get(h);
    ID3D11ShaderResourceView* srv = e ? e->srv : nullptr;
    if (HasFlag(stages, ShaderStageMask::Vertex))   m_ctx->VSSetShaderResources(slot, 1, &srv);
    if (HasFlag(stages, ShaderStageMask::Fragment)) m_ctx->PSSetShaderResources(slot, 1, &srv);
    if (HasFlag(stages, ShaderStageMask::Compute))  m_ctx->CSSetShaderResources(slot, 1, &srv);
#else
    (void)slot; (void)h; (void)stages;
#endif
}

void DX11CommandList::SetUnorderedAccess(uint32_t slot, TextureHandle h, ShaderStageMask stages)
{
#ifdef _WIN32
    (void)stages;
    auto* e = m_res->textures.Get(h);
    ID3D11UnorderedAccessView* uav = e ? e->uav : nullptr;
    UINT initialCounts = UINT(-1);
    m_ctx->CSSetUnorderedAccessViews(slot, 1, &uav, &initialCounts);
#else
    (void)slot; (void)h; (void)stages;
#endif
}

void DX11CommandList::SetUnorderedAccess(uint32_t slot, BufferHandle h, ShaderStageMask stages)
{
#ifdef _WIN32
    (void)stages;
    auto* e = m_res->buffers.Get(h);
    ID3D11UnorderedAccessView* uav = e ? e->uav : nullptr;
    UINT initialCounts = UINT(-1);
    m_ctx->CSSetUnorderedAccessViews(slot, 1, &uav, &initialCounts);
#else
    (void)slot; (void)h; (void)stages;
#endif
}

void DX11CommandList::SetSampler(uint32_t slot, uint32_t samplerIdx, ShaderStageMask stages)
{
#ifdef _WIN32
    ID3D11SamplerState* ss = (samplerIdx < m_res->samplers.size())
                             ? m_res->samplers[samplerIdx].sampler : nullptr;
        if (HasFlag(stages, ShaderStageMask::Vertex))   m_ctx->VSSetSamplers(slot, 1, &ss);
    if (HasFlag(stages, ShaderStageMask::Fragment)) m_ctx->PSSetSamplers(slot, 1, &ss);
    if (HasFlag(stages, ShaderStageMask::Compute))  m_ctx->CSSetSamplers(slot, 1, &ss);
#else
    (void)slot; (void)samplerIdx; (void)stages;
#endif
}

void DX11CommandList::SetViewport(float x, float y, float w, float h, float mn, float mx)
{
#ifdef _WIN32
    const D3D11_VIEWPORT vp{ x, y, w, h, mn, mx };
    m_viewport[0] = x; m_viewport[1] = y; m_viewport[2] = w; m_viewport[3] = h; m_viewport[4] = mn; m_viewport[5] = mx;
    m_ctx->RSSetViewports(1, &vp);
#else
    (void)x; (void)y; (void)w; (void)h; (void)mn; (void)mx;
#endif
}

void DX11CommandList::SetScissor(int32_t x, int32_t y, uint32_t w, uint32_t h)
{
#ifdef _WIN32
    const D3D11_RECT r{ x, y, x + static_cast<int>(w), y + static_cast<int>(h) };
    m_scissor[0] = x; m_scissor[1] = y; m_scissor[2] = x + static_cast<int32_t>(w); m_scissor[3] = y + static_cast<int32_t>(h);
    m_ctx->RSSetScissorRects(1, &r);
#else
    (void)x; (void)y; (void)w; (void)h;
#endif
}

void DX11CommandList::Draw(uint32_t verts, uint32_t inst, uint32_t firstVert, uint32_t firstInst)
{
#ifdef _WIN32
    m_ctx->DrawInstanced(verts, inst, firstVert, firstInst);
#else
    (void)verts; (void)inst; (void)firstVert; (void)firstInst;
#endif
    ++m_draws;
}

void DX11CommandList::DrawIndexed(uint32_t idx, uint32_t inst, uint32_t firstIdx,
                                   int32_t voff, uint32_t firstInst)
{
#ifdef _WIN32
    m_ctx->DrawIndexedInstanced(idx, inst, firstIdx, voff, firstInst);
#else
    (void)idx; (void)inst; (void)firstIdx; (void)voff; (void)firstInst;
#endif
    ++m_draws;
}

// D3D11 has no multi-draw: one call per record. SV_InstanceID does not include
// StartInstanceLocation here either; the per-draw constants carry the base.
void DX11CommandList::DrawIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount, uint32_t stride)
{
#ifdef _WIN32
    const auto* entry = m_res->buffers.Get(args);
    if (!entry || !entry->buffer)
        return;
    for (uint32_t i = 0u; i < drawCount; ++i)
        m_ctx->DrawInstancedIndirect(entry->buffer, static_cast<UINT>(byteOffset + uint64_t(i) * stride));
#else
    (void)args; (void)byteOffset; (void)stride;
#endif
    m_draws += drawCount;
}

void DX11CommandList::DrawIndexedIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount, uint32_t stride)
{
#ifdef _WIN32
    const auto* entry = m_res->buffers.Get(args);
    if (!entry || !entry->buffer)
        return;
    for (uint32_t i = 0u; i < drawCount; ++i)
        m_ctx->DrawIndexedInstancedIndirect(entry->buffer, static_cast<UINT>(byteOffset + uint64_t(i) * stride));
#else
    (void)args; (void)byteOffset; (void)stride;
#endif
    m_draws += drawCount;
}

void DX11CommandList::Dispatch(uint32_t gx, uint32_t gy, uint32_t gz)
{
#ifdef _WIN32
    m_ctx->Dispatch(gx, gy, gz);
#else
    (void)gx; (void)gy; (void)gz;
#endif
}

void DX11CommandList::DispatchIndirect(BufferHandle args, uint64_t byteOffset)
{
#ifdef _WIN32
    const auto* entry = m_res->buffers.Get(args);
    if (entry && entry->buffer)
        m_ctx->DispatchIndirect(entry->buffer, static_cast<UINT>(byteOffset));
#else
    (void)args; (void)byteOffset;
#endif
}

// Transitions: DX11 ist implizit -- RT->SRV wird durch EndRenderPass abgedeckt.
void DX11CommandList::TransitionResource(BufferHandle, ResourceState, ResourceState) {}
void DX11CommandList::TransitionResource(TextureHandle tex, ResourceState before, ResourceState after)
{
#ifdef _WIN32
    // RT -> ShaderRead: sicherstellen dass RT ungebunden ist.
    // Wird durch EndRenderPass() + OMSetRenderTargets(0,...) gehandhabt.
    if (before == ResourceState::RenderTarget && after == ResourceState::ShaderRead)
        if (m_activeRT.IsValid()) m_ctx->Flush();
#else
    (void)tex; (void)before; (void)after;
#endif
}
void DX11CommandList::TransitionRenderTarget(RenderTargetHandle, ResourceState, ResourceState) {}

void DX11CommandList::CopyBuffer(BufferHandle dst, uint64_t dstOff,
                                  BufferHandle src, uint64_t srcOff, uint64_t size)
{
#ifdef _WIN32
    auto* d = m_res->buffers.Get(dst);
    auto* s = m_res->buffers.Get(src);
    if (!d || !s) return;
    D3D11_BOX box{};
    box.left = static_cast<UINT>(srcOff); box.right = static_cast<UINT>(srcOff + size);
    box.top = 0; box.bottom = 1; box.front = 0; box.back = 1;
    m_ctx->CopySubresourceRegion(d->buffer, 0, static_cast<UINT>(dstOff), 0, 0, s->buffer, 0, &box);
#else
    (void)dst; (void)dstOff; (void)src; (void)srcOff; (void)size;
#endif
}

void DX11CommandList::CopyTexture(TextureHandle dst, uint32_t dstMip,
                                   TextureHandle src, uint32_t srcMip)
{
#ifdef _WIN32
    auto* d = m_res->textures.Get(dst);
    auto* s = m_res->textures.Get(src);
    if (!d || !s) return;
    m_ctx->CopySubresourceRegion(d->tex, dstMip, 0, 0, 0, s->tex, srcMip, nullptr);
#else
    (void)dst; (void)dstMip; (void)src; (void)srcMip;
#endif
}

void DX11CommandList::Submit(QueueType)
{
#ifdef _WIN32
    if (m_deferred && m_cmdList)
    {
        // Voraussetzung: der Aufrufer muss den Immediate Context haben
        // um ExecuteCommandList aufzurufen. Hier kein Zugriff darauf --
        // Deferred Context ist ein optionaler Pfad, Immediate ist Standard.
    }
#endif
    if (m_devCounter) *m_devCounter += m_draws;
    m_draws = 0u;
}


} // namespace engine::renderer::dx11
