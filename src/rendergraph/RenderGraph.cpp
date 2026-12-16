// =============================================================================
// KROM Engine - src/rendergraph/RenderGraph.cpp
// RenderGraph: Kompilierung, Topologie, State-Planung, Execute.
// =============================================================================
#include "rendergraph/RenderGraph.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <cassert>
#include <unordered_set>

// BufferHandle liegt in engine::, nicht engine::renderer:: - Alias zur Lesbarkeit
using engine::BufferHandle;

namespace engine::rendergraph {

    namespace {

        [[nodiscard]] bool IsActiveDependency(const std::vector<RGPass>& passes, RGPassID dep) noexcept
        {
            return dep != RG_INVALID_PASS && dep < passes.size() && passes[dep].enabled;
        }

        void PruneInactiveDependencies(std::vector<RGPass>& passes)
        {
            for (RGPass& pass : passes)
            {
                if (!pass.enabled)
                    continue;

                std::vector<RGPassID> filtered;
                filtered.reserve(pass.dependencies.size());
                for (RGPassID dep : pass.dependencies)
                {
                    if (!IsActiveDependency(passes, dep) || dep == pass.id)
                        continue;

                    if (std::find(filtered.begin(), filtered.end(), dep) != filtered.end())
                        continue;

                    filtered.push_back(dep);
                }
                pass.dependencies = std::move(filtered);
            }
        }

    } // namespace

    // ---------------------------------------------------------------------------
    // Free-Funktionen
    // ---------------------------------------------------------------------------

    ResourceState AccessTypeToResourceState(RGAccessType type) noexcept
    {
        switch (type) {
        case RGAccessType::RenderTarget:    return ResourceState::RenderTarget;
        case RGAccessType::DepthWrite:      return ResourceState::DepthWrite;
        case RGAccessType::DepthRead:       return ResourceState::DepthRead;
        case RGAccessType::ShaderResource:  return ResourceState::ShaderRead;
        case RGAccessType::UnorderedAccess: return ResourceState::UnorderedAccess;
        case RGAccessType::CopySource:      return ResourceState::CopySource;
        case RGAccessType::CopyDest:        return ResourceState::CopyDest;
        case RGAccessType::Present:         return ResourceState::Present;
        case RGAccessType::HistoryRead:     return ResourceState::ShaderRead;
        case RGAccessType::HistoryWrite:    return ResourceState::RenderTarget;
        default:                            return ResourceState::Unknown;
        }
    }

    void RGExecContext::CheckDeclared(RGResourceID id) const noexcept
    {
        if (!pass || !resourceDescs || id >= resourceDescs->size())
            return;
        const auto ownerOf = [&](RGResourceID r)
        {
            const RGResourceID parent = (*resourceDescs)[r].depthAttachmentOf;
            return parent < resourceDescs->size() ? parent : r;
        };
        const RGResourceID owner = ownerOf(id);
        if ((*resourceDescs)[owner].lifetime != RGResourceLifetime::Transient)
            return;
        for (const RGResourceAccess& acc : pass->accesses)
        {
            if (acc.resource < resourceDescs->size() && ownerOf(acc.resource) == owner)
                return;
        }
        for (const RGResourceID resource : pass->keepAlive)
        {
            if (resource < resourceDescs->size() && ownerOf(resource) == owner)
                return;
        }
        try
        {
            static std::unordered_set<std::string> reported;
            std::string key = pass->debugName + "|" + (*resourceDescs)[id].debugName;
            if (reported.insert(std::move(key)).second)
                Debug::LogWarning("RenderGraph: pass '%s' uses transient '%s' without declaring it; "
                                  "its target may be shared with another resource",
                                  pass->debugName.c_str(), (*resourceDescs)[id].debugName.c_str());
        }
        catch (...)
        {
        }
    }

    TextureHandle RGExecContext::GetTexture(RGResourceID id) const noexcept
    {
        if (!resources || id >= resources->size()) return TextureHandle::Invalid();
        CheckDeclared(id);
        return (*resources)[id].texture;
    }

    RenderTargetHandle RGExecContext::GetRenderTarget(RGResourceID id) const noexcept
    {
        if (!resources || id >= resources->size()) return RenderTargetHandle::Invalid();
        CheckDeclared(id);
        return (*resources)[id].renderTarget;
    }

    BufferHandle RGExecContext::GetBuffer(RGResourceID id) const noexcept
    {
        if (!resources || id >= resources->size()) return BufferHandle::Invalid();
        return (*resources)[id].buffer;
    }

    // ---------------------------------------------------------------------------
    // RGPassBuilder
    // ---------------------------------------------------------------------------

    RGPassBuilder& RGPassBuilder::Execute(std::function<void(const RGExecContext&)> fn)
    {
        m_pass.executeFn = std::move(fn);
        return *this;
    }

    RGPassBuilder& RGPassBuilder::SetEnabled(bool enabled)
    {
        m_pass.enabled = enabled;
        return *this;
    }

    // ---------------------------------------------------------------------------
    // RenderGraph - öffentliche Schnittstelle
    // ---------------------------------------------------------------------------

    void RenderGraph::Reset()
    {
        m_resources.clear();
        m_passes.clear();
        m_sortedPasses.clear();
        m_valid = false;
        m_topologyKey = 0ull;
    }

    RGResourceID RenderGraph::ImportRenderTarget(RenderTargetHandle rt,
        TextureHandle tex,
        const char* name,
        uint32_t w, uint32_t h,
        renderer::Format fmt,
        bool externalOutput,
        RGResourceKind kind)
    {
        return AddResource(name, RGResourceLifetime::Imported,
            kind,
            tex, rt, BufferHandle::Invalid(),
            w, h, fmt, externalOutput);
    }

    RGResourceID RenderGraph::ImportTexture(TextureHandle tex, const char* name,
        uint32_t w, uint32_t h,
        renderer::Format fmt)
    {
        return AddResource(name, RGResourceLifetime::Imported,
            RGResourceKind::ColorTexture,
            tex, RenderTargetHandle::Invalid(),
            BufferHandle::Invalid(),
            w, h, fmt, false);
    }

    RGResourceID RenderGraph::ImportBackbuffer(RenderTargetHandle rt,
        TextureHandle tex,
        uint32_t w, uint32_t h)
    {
        return AddResource("Backbuffer", RGResourceLifetime::Imported,
            RGResourceKind::Backbuffer,
            tex, rt, BufferHandle::Invalid(),
            w, h, renderer::Format::Unknown, true);
    }

    RGResourceID RenderGraph::CreateTransientRenderTarget(const char* name,
        uint32_t w, uint32_t h,
        renderer::Format fmt,
        RGResourceKind kind,
        uint32_t sampleCount)
    {
        const RGResourceID id = AddResource(name, RGResourceLifetime::Transient, kind,
            TextureHandle::Invalid(),
            RenderTargetHandle::Invalid(),
            BufferHandle::Invalid(),
            w, h, fmt, false);
        if (id < m_resources.size())
            m_resources[id].sampleCount = sampleCount > 1u ? sampleCount : 1u;
        return id;
    }

    RGResourceID RenderGraph::UseDepthAttachment(RGResourceID target, const char* name)
    {
        if (target >= m_resources.size())
            return RG_INVALID_RESOURCE;

        const auto& parent = m_resources[target];
        const uint32_t samples = parent.sampleCount;
        const RGResourceID id = AddResource(name, parent.lifetime, RGResourceKind::DepthStencil,
            TextureHandle::Invalid(), RenderTargetHandle::Invalid(), BufferHandle::Invalid(),
            parent.width, parent.height, kSceneDepthFormat, false);
        m_resources[id].depthAttachmentOf = target;
        m_resources[id].sampleCount = samples;
        return id;
    }

    RGPassBuilder RenderGraph::AddPass(const char* name, RGPassType type)
    {
        RGPass pass;
        pass.id = static_cast<RGPassID>(m_passes.size());
        pass.debugName = name ? name : "";
        pass.type = type;
        m_passes.push_back(std::move(pass));
        return RGPassBuilder(m_passes.back());
    }

    void RenderGraph::SetTransientRenderTarget(RGResourceID id,
        RenderTargetHandle rt,
        TextureHandle tex)
    {
        if (id < m_resources.size())
        {
            m_resources[id].renderTarget = rt;
            m_resources[id].texture = tex;
        }
    }

    void RenderGraph::SetResourceBinding(RGResourceID id,
        RenderTargetHandle rt,
        TextureHandle tex,
        BufferHandle buf)
    {
        if (id < m_resources.size())
        {
            m_resources[id].renderTarget = rt;
            m_resources[id].texture = tex;
            m_resources[id].buffer = buf;
        }
    }

    void RenderGraph::ClearTransientResourceBindings()
    {
        for (RGResourceDesc& res : m_resources)
        {
            if (res.lifetime != RGResourceLifetime::Transient)
                continue;
            res.renderTarget = RenderTargetHandle::Invalid();
            res.texture = TextureHandle::Invalid();
            res.buffer = BufferHandle::Invalid();
        }
    }

    void RenderGraph::SyncImportedResourceStates(const renderer::IDevice& device)
    {
        for (RGResourceDesc& res : m_resources)
        {
            if (res.lifetime != RGResourceLifetime::Imported)
                continue;

            ResourceStateRecord state{};
            if (res.texture.IsValid())
                state = device.QueryTextureState(res.texture);
            else if (res.renderTarget.IsValid())
                state = device.QueryRenderTargetState(res.renderTarget);
            else if (res.buffer.IsValid())
                state = device.QueryBufferState(res.buffer);

            const bool authoritativeRuntimeState =
                state.authoritativeOwner == ResourceStateAuthority::BackendResource ||
                state.authoritativeOwner == ResourceStateAuthority::ExternalSwapchain;

            if (state.currentState != ResourceState::Unknown && authoritativeRuntimeState)
                res.plannedInitialState = state.currentState;
            else if (state.currentState != ResourceState::Unknown && !authoritativeRuntimeState)
                Debug::LogWarning("RenderGraph: ignoring non-authoritative imported resource state owner %u", static_cast<unsigned>(state.authoritativeOwner));
            else if (res.kind == RGResourceKind::Backbuffer)
                res.plannedInitialState = ResourceState::Present;
            else if (res.plannedInitialState == ResourceState::Unknown)
                res.plannedInitialState = ResourceState::Common;

            if (res.externalOutput)
            {
                res.plannedFinalState = (res.kind == RGResourceKind::Backbuffer)
                    ? ResourceState::Present
                    : ResourceState::Common;
            }
            else
            {
                res.plannedFinalState = res.plannedInitialState;
            }
        }
    }

    bool RenderGraph::Compile()
    {
        m_valid = false;
        m_sortedPasses.clear();

        if (m_passes.empty()) return false;

        // A pass that names a resource the graph does not have (a recipe access
        // to a resource no contributor declared) would index past the tables
        // below: refuse the graph instead.
        for (const auto& pass : m_passes)
            for (const auto& acc : pass.accesses)
                if (acc.resource == RG_INVALID_RESOURCE || acc.resource >= m_resources.size())
                {
                    Debug::LogError("RenderGraph.cpp: Compile - Pass '%s' nutzt eine unbekannte Ressource",
                                    pass.debugName.c_str());
                    return false;
                }

        BuildDependencies();

        if (!TopologicalSort())
        {
            Debug::LogError("RenderGraph.cpp: Compile - Zyklus im Graph erkannt!");
            return false;
        }

        // Dead Pass Elimination: Passes die zu keiner Sink-Ressource beitragen
        // werden deaktiviert (enabled = false). Senken = externalOutput-Ressourcen.
        // WAR (Write-After-Read) detection: must run before CullDeadPasses()
        // because dead-pass culling disables passes that only read (no output),
        // making them invisible to a post-cull check.
        {
            std::unordered_map<RGResourceID, std::string> lastReader;
            for (RGPassID pid : m_sortedPasses)
            {
                if (pid >= m_passes.size()) continue;
                const RGPass& pass = m_passes[pid];
                for (const RGResourceAccess& acc : pass.accesses)
                {
                    if (acc.resource >= m_resources.size()) continue;
                    if (acc.IsWrite())
                    {
                        auto it = lastReader.find(acc.resource);
                        if (it != lastReader.end())
                        {
                            const RGResourceDesc& r = m_resources[acc.resource];
                            Debug::LogError(
                                "RenderGraph.cpp: Compile - WAR hazard: Pass '%s' schreibt '%s' "
                                "das bereits von Pass '%s' gelesen wurde",
                                pass.debugName.c_str(), r.debugName.c_str(), it->second.c_str());
                            return false;
                        }
                    }
                    else if (acc.IsRead())
                    {
                        lastReader[acc.resource] = pass.debugName;
                    }
                }
            }
        }

        CullDeadPasses();

        // Nach dem Culling duerfen deaktivierte Passes keine aktiven Kanten mehr bilden.
        PruneInactiveDependencies(m_passes);

        // Nochmals sortieren damit deaktivierte Passes rausfallen
        m_sortedPasses.clear();
        if (!TopologicalSort())
        {
            Debug::LogError("RenderGraph.cpp: Compile - Zyklus nach CullDeadPasses!");
            return false;
        }

        ComputeLifetimes();
        PlanResourceStates();

        if (!Validate()) return false;

        m_valid = true;
        m_topologyKey = ComputeTopologyKey(m_passes, m_sortedPasses);
        Debug::LogVerbose("RenderGraph.cpp: Compile - %zu passes active, %zu resources, key=0x%llx",
            m_sortedPasses.size(), m_resources.size(),
            static_cast<unsigned long long>(m_topologyKey));
        return true;
    }

    void RenderGraph::Execute(const RGExecContext& ctx) const
    {
        if (!m_valid)
        {
            Debug::LogError("RenderGraph::Execute - Graph nicht kompiliert");
            return;
        }
        // Interne Materialisierung für die alte API (kein externer CompiledFrame)
        CompiledFrame frame;
        const_cast<RenderGraph*>(this)->MaterializeFrame(frame);
        frame.valid = true;
        Execute(frame, ctx);
    }

    void RenderGraph::PrintGraph() const
    {
        Debug::Log("RenderGraph.cpp: === RenderGraph ===");
        Debug::Log("  Resources (%zu):", m_resources.size());
        for (const auto& r : m_resources)
            Debug::Log("    [%u] %s (%s)", r.id, r.debugName.c_str(),
                r.lifetime == RGResourceLifetime::Imported ? "imported" : "transient");

        Debug::Log("  Passes (%zu), sorted:", m_sortedPasses.size());
        for (RGPassID pid : m_sortedPasses)
        {
            const RGPass& p = m_passes[pid];
            Debug::Log("    [%u] %s (%s)", p.id, p.debugName.c_str(),
                p.type == RGPassType::Graphics ? "Graphics" : "Compute");
        }
    }

    // ---------------------------------------------------------------------------
    // Private Implementierungen
    // ---------------------------------------------------------------------------

    RGResourceID RenderGraph::AddResource(const char* name,
        RGResourceLifetime lifetime,
        RGResourceKind kind,
        TextureHandle tex,
        RenderTargetHandle rt,
        BufferHandle buf,
        uint32_t w, uint32_t h,
        renderer::Format fmt,
        bool externalOutput)
    {
        const RGResourceID id = static_cast<RGResourceID>(m_resources.size());
        RGResourceDesc r;
        r.id = id;
        r.debugName = name ? name : "";
        r.lifetime = lifetime;
        r.kind = kind;
        r.texture = tex;
        r.renderTarget = rt;
        r.buffer = buf;
        r.width = w;
        r.height = h;
        r.format = fmt;
        r.externalOutput = externalOutput;
        if (kind == RGResourceKind::Backbuffer)
        {
            r.plannedInitialState = renderer::ResourceState::Present;
            r.plannedFinalState = renderer::ResourceState::Present;
        }
        m_resources.push_back(r);
        return id;
    }

    void RenderGraph::BuildDependencies()
    {
        for (auto& pass : m_passes)
            pass.dependencies.clear();
        for (auto& res : m_resources)
        {
            res.producerPass = RG_INVALID_PASS;
            res.firstUsePass = RG_INVALID_PASS;
            res.lastUsePass = RG_INVALID_PASS;
            res.writeGeneration = 0u;
            if (!res.externalOutput)
                res.plannedFinalState = res.plannedInitialState;
        }

        auto addDependency = [](RGPass& pass, RGPassID dep)
            {
                if (dep == RG_INVALID_PASS || dep == pass.id)
                    return;
                for (RGPassID existing : pass.dependencies)
                    if (existing == dep)
                        return;
                pass.dependencies.push_back(dep);
            };

        for (size_t resIndex = 0; resIndex < m_resources.size(); ++resIndex)
        {
            std::vector<RGPassID> priorReaders;
            RGPassID lastWriter = RG_INVALID_PASS;

            for (auto& pass : m_passes)
            {
                bool reads = false;
                bool writes = false;
                for (const auto& acc : pass.accesses)
                {
                    if (acc.resource != resIndex)
                        continue;
                    reads |= acc.IsRead();
                    writes |= acc.IsWrite() || acc.type == RGAccessType::Present || acc.type == RGAccessType::HistoryWrite;
                }
                if (!reads && !writes)
                    continue;

                if (reads)
                {
                    if (lastWriter != RG_INVALID_PASS)
                    {
                        addDependency(pass, lastWriter);
                    }
                    else if (m_resources[resIndex].lifetime == RGResourceLifetime::Transient)
                    {
                        for (size_t futurePassIndex = pass.id + 1u; futurePassIndex < m_passes.size(); ++futurePassIndex)
                        {
                            bool futureWrites = false;
                            for (const auto& futureAcc : m_passes[futurePassIndex].accesses)
                            {
                                if (futureAcc.resource != resIndex)
                                    continue;
                                futureWrites |= futureAcc.IsWrite() || futureAcc.type == RGAccessType::Present || futureAcc.type == RGAccessType::HistoryWrite;
                            }
                            if (futureWrites)
                            {
                                addDependency(pass, static_cast<RGPassID>(futurePassIndex));
                                break;
                            }
                        }
                    }
                }

                if (writes)
                {
                    if (lastWriter != RG_INVALID_PASS)
                        addDependency(pass, lastWriter);
                    for (RGPassID reader : priorReaders)
                        addDependency(pass, reader);
                    lastWriter = pass.id;
                    priorReaders.clear();
                    if (m_resources[resIndex].producerPass == RG_INVALID_PASS)
                        m_resources[resIndex].producerPass = pass.id;
                }

                if (reads)
                    priorReaders.push_back(pass.id);
            }
        }
    }

    void RenderGraph::ComputeLifetimes()
    {
        for (auto& r : m_resources)
        {
            r.firstUsePass = RG_INVALID_PASS;
            r.lastUsePass = RG_INVALID_PASS;
        }

        for (const RGPassID pid : m_sortedPasses)
        {
            const auto& pass = m_passes[pid];
            if (!pass.enabled)
                continue;

            for (const auto& acc : pass.accesses)
            {
                RGResourceDesc& r = m_resources[acc.resource];
                if (r.firstUsePass == RG_INVALID_PASS)
                    r.firstUsePass = pid;
                r.lastUsePass = pid;
            }
        }

        // Spans of the transient targets in execution order, with each depth
        // attachment folded into the target it belongs to.
        for (auto& r : m_resources)
        {
            r.firstUseOrder = UINT32_MAX;
            r.lastUseOrder = UINT32_MAX;
        }
        for (auto& pass : m_passes)
            pass.transientFirstUses.clear();
        for (uint32_t order = 0u; order < m_sortedPasses.size(); ++order)
        {
            const auto& pass = m_passes[m_sortedPasses[order]];
            if (!pass.enabled)
                continue;
            const auto extendSpan = [&](RGResourceID resource)
            {
                if (resource >= m_resources.size())
                    return;
                RGResourceID owner = resource;
                if (m_resources[owner].depthAttachmentOf < m_resources.size())
                    owner = m_resources[owner].depthAttachmentOf;
                RGResourceDesc& r = m_resources[owner];
                if (r.lifetime != RGResourceLifetime::Transient)
                    return;
                if (r.firstUseOrder == UINT32_MAX)
                    r.firstUseOrder = order;
                r.lastUseOrder = order;
            };
            for (const auto& acc : pass.accesses)
                extendSpan(acc.resource);
            for (const RGResourceID resource : pass.keepAlive)
                extendSpan(resource);
        }
        for (const auto& r : m_resources)
        {
            if (r.lifetime != RGResourceLifetime::Transient ||
                r.depthAttachmentOf != RG_INVALID_RESOURCE ||
                r.firstUseOrder == UINT32_MAX)
                continue;
            m_passes[m_sortedPasses[r.firstUseOrder]].transientFirstUses.push_back(r.id);
        }
    }

    void RenderGraph::PlanResourceStates()
    {
        for (auto& pass : m_passes)
        {
            pass.beginTransitions.clear();
            pass.endTransitions.clear();
        }

        // Iteriert in topologisch sortierter Ausführungsreihenfolge (nicht Einfüge-Reihenfolge).
        // Damit sind die Transitions korrekt - jeder Pass sieht den State den der Vorgänger
        // hinterlassen hat.
        for (auto& res : m_resources)
        {
            renderer::ResourceState cur = res.plannedInitialState != renderer::ResourceState::Unknown
                ? res.plannedInitialState
                : renderer::ResourceState::Common;

            for (RGPassID pid : m_sortedPasses)
            {
                auto& pass = m_passes[pid];
                if (!pass.enabled) continue;

                for (const auto& acc : pass.accesses)
                {
                    if (acc.resource != res.id) continue;
                    const renderer::ResourceState req = AccessTypeToResourceState(acc.type);
                    if (req != cur && req != renderer::ResourceState::Unknown)
                    {
                        pass.beginTransitions.push_back({ res.id, cur, req });
                        cur = req;
                    }
                }
            }
            res.plannedFinalState = cur;

            // Externe Outputs am Ende des letzten aktiven Passes in Ziel-State überführen.
            // Backbuffer: Present - ausser ein Pass hat ihn bewusst lesbar gemacht
            // (Offscreen-Ansicht ohne Present, z.B. Editor-Panel; ImGui samplet ihn).
            // Andere persistente Ausgaben (z.B. GTAO-History) samplet der naechste
            // Frame: ShaderRead statt Common, denn Common laesst unter Vulkan das
            // Layout stehen und der Wechsel fiele dann in einen Render-Pass.
            if (res.externalOutput && !m_sortedPasses.empty())
            {
                const renderer::ResourceState dst =
                    (res.kind == RGResourceKind::Backbuffer)
                    ? (cur == renderer::ResourceState::ShaderRead ? cur : renderer::ResourceState::Present)
                    : renderer::ResourceState::ShaderRead;
                if (cur != dst)
                    m_passes[m_sortedPasses.back()].endTransitions.push_back({ res.id, cur, dst });
                res.plannedFinalState = dst;
            }
        }
    }

    void RenderGraph::CullDeadPasses()
    {
        const size_t nPasses = m_passes.size();
        const size_t nResources = m_resources.size();
        if (nPasses == 0u) return;

        // Hilfsfunktion: ist ein Zugriff ein effektiver "Schreiber" (produziert Inhalt)?
        // Present gilt als Schreiber weil er den Backbuffer für die Anzeige verbraucht.
        auto isEffectiveWrite = [](const RGResourceAccess& acc) noexcept {
            return acc.IsWrite()
                || acc.type == RGAccessType::Present
                || acc.type == RGAccessType::HistoryWrite;
            };

        // Schritt 1: Senken = Ressourcen mit externalOutput=true
        std::vector<bool> isSink(nResources, false);
        for (const auto& r : m_resources)
            if (r.externalOutput) isSink[r.id] = true;

        // Schritt 2: Rückwärts-Reachability - wer schreibt (transitiv) in eine Senke?
        std::vector<bool> liveRes(nResources, false);
        std::vector<bool> livePass(nPasses, false);

        // Seed: Senk-Ressourcen sind lebendig
        for (size_t i = 0; i < nResources; ++i)
            if (isSink[i]) liveRes[i] = true;

        // Fixed-Point in reverse topologischer Reihenfolge
        bool changed = true;
        int  iters = 0;
        while (changed)
        {
            changed = false;
            ++iters;
            for (int pi = static_cast<int>(m_sortedPasses.size()) - 1; pi >= 0; --pi)
            {
                const RGPassID pid = m_sortedPasses[static_cast<size_t>(pi)];
                auto& pass = m_passes[pid];
                if (!pass.enabled) continue;

                // Pass ist lebendig wenn er effektiv in eine lebendige Ressource schreibt -
                // oder eine Senke benutzt: Ein Pass, der eine externe Ausgabe nur fuer den
                // Endzustand liest (z.B. "BackbufferShaderRead" einer Offscreen-Ansicht),
                // darf nicht wegfallen, sonst endet sie im falschen Zustand.
                if (!livePass[pid])
                {
                    for (const auto& acc : pass.accesses)
                    {
                        if ((isEffectiveWrite(acc) || isSink[acc.resource]) && liveRes[acc.resource])
                        {
                            livePass[pid] = true;
                            changed = true;
                            break;
                        }
                    }
                }

                // Wenn lebendig: alle gelesenen Ressourcen auch lebendig machen
                if (livePass[pid])
                {
                    for (const auto& acc : pass.accesses)
                    {
                        if (!liveRes[acc.resource])
                        {
                            liveRes[acc.resource] = true; changed = true;
                        }
                    }
                }
            }
        }

        Debug::LogVerbose("RenderGraph.cpp: CullDeadPasses - %d fixed-point iterations", iters);

        // Schritt 3: tote Passes deaktivieren
        uint32_t culledCount = 0u;
        for (auto& pass : m_passes)
        {
            if (pass.enabled && !livePass[pass.id])
            {
                pass.enabled = false;
                ++culledCount;
                Debug::LogVerbose("RenderGraph.cpp: CullDeadPasses - culled '%s'",
                    pass.debugName.c_str());
            }
        }
        if (culledCount == 0u)
            Debug::LogVerbose("RenderGraph.cpp: CullDeadPasses - all passes alive");
        else
            Debug::LogVerbose("RenderGraph.cpp: CullDeadPasses - %u passes culled", culledCount);
    }

    bool RenderGraph::TopologicalSort()
    {
        const size_t n = m_passes.size();
        std::vector<int> inDegree(n, 0);
        std::vector<std::vector<RGPassID>> outgoing(n);

        for (RGPassID passId = 0u; passId < static_cast<RGPassID>(n); ++passId)
        {
            RGPass& pass = m_passes[passId];
            if (!pass.enabled)
            {
                pass.dependencies.clear();
                continue;
            }

            std::vector<RGPassID> filtered;
            filtered.reserve(pass.dependencies.size());
            for (RGPassID dep : pass.dependencies)
            {
                if (!IsActiveDependency(m_passes, dep) || dep == pass.id)
                    continue;

                if (std::find(filtered.begin(), filtered.end(), dep) != filtered.end())
                    continue;

                filtered.push_back(dep);
                ++inDegree[pass.id];
                outgoing[dep].push_back(pass.id);
            }
            pass.dependencies = std::move(filtered);
        }

        std::vector<RGPassID> queue;
        queue.reserve(n);
        for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i)
        {
            if (m_passes[i].enabled && inDegree[i] == 0)
                queue.push_back(i);
        }

        m_sortedPasses.clear();
        m_sortedPasses.reserve(n);

        while (!queue.empty())
        {
            std::sort(queue.begin(), queue.end()); // stabile Reihenfolge
            const RGPassID cur = queue.front();
            queue.erase(queue.begin());
            m_sortedPasses.push_back(cur);

            for (RGPassID dependent : outgoing[cur])
            {
                if (!m_passes[dependent].enabled)
                    continue;

                if (--inDegree[dependent] == 0)
                    queue.push_back(dependent);
            }
        }

        size_t enabledCount = 0u;
        for (const RGPass& p : m_passes)
        {
            if (p.enabled)
                ++enabledCount;
        }
        return m_sortedPasses.size() == enabledCount;
    }

    bool RenderGraph::Validate() const
    {
        bool ok = true;
        for (const auto& pass : m_passes)
        {
            if (!pass.enabled) continue;
            if (pass.accesses.empty())
            {
                Debug::LogError("RenderGraph.cpp: Validate - Pass '%s' hat keine Resource-Zugriffe", pass.debugName.c_str());
                ok = false;
                continue;
            }

            std::unordered_map<RGResourceID, RGAccessMode> perPassUsage;
            for (const auto& acc : pass.accesses)
            {
                if (acc.resource >= m_resources.size())
                {
                    Debug::LogError("RenderGraph.cpp: Validate - Pass '%s' referenziert ungueltige Ressource %u",
                        pass.debugName.c_str(), acc.resource);
                    ok = false;
                    continue;
                }

                const RGResourceDesc& r = m_resources[acc.resource];
                auto it = perPassUsage.find(acc.resource);
                if (it != perPassUsage.end())
                {
                    const bool writeConflict = (it->second != RGAccessMode::Read) || (acc.mode != RGAccessMode::Read);
                    if (writeConflict)
                    {
                        Debug::LogError("RenderGraph.cpp: Validate - Pass '%s' hat mehrfachen schreibenden Zugriff auf '%s'",
                            pass.debugName.c_str(), r.debugName.c_str());
                        ok = false;
                    }
                }
                else
                {
                    perPassUsage.emplace(acc.resource, acc.mode);
                }

                if (acc.IsRead() && r.lifetime == RGResourceLifetime::Transient && r.producerPass == RG_INVALID_PASS)
                {
                    Debug::LogError("RenderGraph.cpp: Validate - transiente Ressource '%s' gelesen von Pass '%s' ohne Produzenten",
                        r.debugName.c_str(), pass.debugName.c_str());
                    ok = false;
                }

                // Transient targets come from the runtime's pool after Compile,
                // once the pass order (and so what may share a target) is known.
                const bool needsPhysicalHandle =
                    r.lifetime != RGResourceLifetime::Transient && (
                    r.kind == RGResourceKind::Backbuffer ||
                    r.kind == RGResourceKind::ColorTexture ||
                    r.kind == RGResourceKind::RenderTarget ||
                    r.kind == RGResourceKind::DepthStencil ||
                    r.kind == RGResourceKind::ShadowMap ||
                    r.kind == RGResourceKind::HistoryBuffer);
                if (needsPhysicalHandle && !r.texture.IsValid() && !r.renderTarget.IsValid())
                {
                    Debug::LogError("RenderGraph.cpp: Validate - Ressource '%s' ist nicht materialisiert (kein Texture/RT-Handle)",
                        r.debugName.c_str());
                    ok = false;
                }
            }
        }
        return ok;
    }


    uint64_t RenderGraph::ComputeTopologyKey(const std::vector<RGPass>& passes,
        const std::vector<RGPassID>& sorted) noexcept
    {
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };

        mix(static_cast<uint64_t>(sorted.size()));
        for (RGPassID pid : sorted)
        {
            if (pid >= passes.size())
                continue;

            const RGPass& p = passes[pid];
            if (!p.enabled)
                continue;

            mix(static_cast<uint64_t>(p.type));
            mix(static_cast<uint64_t>(p.accesses.size()));
            for (const RGResourceAccess& a : p.accesses)
            {
                mix(static_cast<uint64_t>(a.resource));
                mix(static_cast<uint64_t>(a.type));
                mix(static_cast<uint64_t>(a.mode));
            }
        }
        return h;
    }
    void RenderGraph::ApplyTransitions(const RGExecContext& ctx,
        const std::vector<RGPlannedTransition>& transitions) const
    {
        if (!ctx.cmd || transitions.empty()) return;
        for (const auto& t : transitions)
        {
            const RGResourceDesc& res = m_resources[t.resource];
            if (res.texture.IsValid())
                ctx.cmd->TransitionResource(res.texture, t.before, t.after);
            else if (res.renderTarget.IsValid())
                ctx.cmd->TransitionRenderTarget(res.renderTarget, t.before, t.after);
            else if (res.buffer.IsValid())
                ctx.cmd->TransitionResource(res.buffer, t.before, t.after);
        }
    }

} // namespace engine::rendergraph

// =============================================================================
// KROM Engine - RenderGraph: CompiledFrame-Erweiterungen
// =============================================================================

namespace engine::rendergraph {

    // ---------------------------------------------------------------------------
    // Compile(CompiledFrame&)
    // ---------------------------------------------------------------------------

    bool RenderGraph::Compile(CompiledFrame& outFrame)
    {
        outFrame.Reset();
        if (!Compile())
        {
            outFrame.errorMessage = "Compile(CompiledFrame) - interne Kompilierung fehlgeschlagen";
            return false;
        }
        return ResolveCompiledFrame(outFrame);
    }

    bool RenderGraph::ResolveCompiledFrame(CompiledFrame& outFrame) const
    {
        outFrame.Reset();
        if (!m_valid)
        {
            outFrame.errorMessage = "ResolveCompiledFrame - graph not compiled";
            return false;
        }

        // Transient targets are taken after Compile; by now every used one needs one.
        for (const RGResourceDesc& r : m_resources)
        {
            if (r.lifetime != RGResourceLifetime::Transient || r.firstUsePass == RG_INVALID_PASS)
                continue;
            if (r.kind == RGResourceKind::Buffer || r.kind == RGResourceKind::StorageBuffer)
                continue;
            if (!r.texture.IsValid() && !r.renderTarget.IsValid())
            {
                Debug::LogError("RenderGraph.cpp: ResolveCompiledFrame - transient resource '%s' has no target",
                    r.debugName.c_str());
                outFrame.errorMessage = "ResolveCompiledFrame - transient resource without target";
                return false;
            }
        }

        MaterializeFrame(outFrame);

        // Barrier-Optimierung: No-Ops eliminieren, Folge-Transitions mergen
        outFrame.barrierStats = OptimizeBarriers(outFrame);

        // Resource Versioning: Stale-Reads und fehlende Writes prüfen
        outFrame.versioningWarnings = CheckResourceVersioning();
        for (const auto& w : outFrame.versioningWarnings)
            Debug::LogWarning("RenderGraph Versioning: %s", w.c_str());

        outFrame.valid = true;
        Debug::LogVerbose("RenderGraph::ResolveCompiledFrame - %zu passes, key=0x%llx",
            outFrame.passes.size(),
            static_cast<unsigned long long>(outFrame.topologyKey));
        return true;
    }

    // ---------------------------------------------------------------------------
    // MaterializeFrame
    // ---------------------------------------------------------------------------

    void RenderGraph::MaterializeFrame(CompiledFrame& outFrame) const
    {
        outFrame.resources.clear();
        outFrame.resources.reserve(m_resources.size());
        for (const RGResourceDesc& r : m_resources)
        {
            CompiledResourceSnapshot snap;
            snap.id = r.id;
            snap.debugName = r.debugName;
            snap.texture = r.texture;
            snap.renderTarget = r.renderTarget;
            snap.buffer = r.buffer;
            snap.initialState = r.plannedInitialState;
            snap.finalState = r.plannedFinalState;
            snap.width = r.width;
            snap.height = r.height;
            snap.format = r.format;
            outFrame.resources.push_back(std::move(snap));
        }

        outFrame.passes.clear();
        outFrame.passes.reserve(m_sortedPasses.size());
        QueueType previousQueue = QueueType::Graphics;
        uint32_t nextSubmissionId = 0u;
        bool havePreviousQueue = false;
        for (RGPassID pid : m_sortedPasses)
        {
            if (pid >= m_passes.size()) continue;
            const RGPass& pass = m_passes[pid];
            if (!pass.enabled) continue;

            CompiledPassEntry entry;
            entry.passIndex = pid;
            switch (pass.type)
            {
            case RGPassType::Compute:
                entry.declaredQueue = QueueType::Compute;
                break;
            case RGPassType::Transfer:
                entry.declaredQueue = QueueType::Transfer;
                break;
            case RGPassType::Graphics:
            default:
                entry.declaredQueue = QueueType::Graphics;
                break;
            }

            entry.executionQueue = entry.declaredQueue;
            if (!havePreviousQueue)
            {
                previousQueue = entry.executionQueue;
                havePreviousQueue = true;
            }
            else if (entry.executionQueue != previousQueue)
            {
                ++nextSubmissionId;
                previousQueue = entry.executionQueue;
            }
            entry.submissionId = nextSubmissionId;
            if (entry.executionQueue != QueueType::Graphics)
                ++outFrame.normalizedNonGraphicsPassCount;

            entry.debugName = pass.debugName;

            auto materialize = [&](const std::vector<RGPlannedTransition>& src,
                std::vector<CompiledTransition>& dst)
                {
                    dst.reserve(src.size());
                    for (const RGPlannedTransition& t : src)
                    {
                        if (t.resource >= outFrame.resources.size()) continue;
                        const CompiledResourceSnapshot& res = outFrame.resources[t.resource];
                        CompiledTransition ct;
                        ct.texture = res.texture;
                        ct.renderTarget = res.renderTarget;
                        ct.buffer = res.buffer;
                        ct.before = t.before;
                        ct.after = t.after;
                        ct.debugName = res.debugName.c_str();
                        dst.push_back(ct);
                    }
                };
            materialize(pass.beginTransitions, entry.beginTransitions);
            materialize(pass.endTransitions, entry.endTransitions);
            outFrame.passes.push_back(std::move(entry));
        }

        outFrame.queueModel = outFrame.normalizedNonGraphicsPassCount > 0u
            ? FrameQueueModel::MultiQueue
            : FrameQueueModel::SingleGraphicsQueueV1;

        outFrame.interQueueDependencies.clear();
        std::unordered_map<RGPassID, QueueType> compiledPassQueues;
        compiledPassQueues.reserve(outFrame.passes.size());
        for (const CompiledPassEntry& pass : outFrame.passes)
            compiledPassQueues[pass.passIndex] = pass.executionQueue;

        const auto addInterQueueDependency = [&](RGPassID producerPassIndex,
            RGPassID consumerPassIndex,
            QueueDependencyScope scope)
            {
                if (producerPassIndex == RG_INVALID_PASS || consumerPassIndex == RG_INVALID_PASS || producerPassIndex == consumerPassIndex)
                    return;

                const auto producerQueueIt = compiledPassQueues.find(producerPassIndex);
                const auto consumerQueueIt = compiledPassQueues.find(consumerPassIndex);
                if (producerQueueIt == compiledPassQueues.end() || consumerQueueIt == compiledPassQueues.end())
                    return;

                const QueueType producerQueue = producerQueueIt->second;
                const QueueType consumerQueue = consumerQueueIt->second;
                if (producerQueue == consumerQueue)
                    return;

                for (const CompiledInterQueueDependency& existing : outFrame.interQueueDependencies)
                {
                    if (existing.producerPassIndex == producerPassIndex &&
                        existing.consumerPassIndex == consumerPassIndex &&
                        existing.producerQueue == producerQueue &&
                        existing.consumerQueue == consumerQueue)
                    {
                        return;
                    }
                }

                outFrame.interQueueDependencies.push_back(CompiledInterQueueDependency{
                    producerPassIndex,
                    producerQueue,
                    consumerPassIndex,
                    consumerQueue,
                    QueueSyncPrimitive::Fence,
                    scope,
                    QueueOwnershipTransferPoint::AfterSubmit
                    });
            };

        for (const CompiledPassEntry& compiledPass : outFrame.passes)
        {
            const RGPass& pass = m_passes[compiledPass.passIndex];
            for (RGPassID dep : pass.dependencies)
                addInterQueueDependency(dep, compiledPass.passIndex, QueueDependencyScope::Submission);
        }

        struct ResourceHazardState
        {
            RGPassID lastWriter = RG_INVALID_PASS;
            std::vector<RGPassID> activeReaders;
        };

        std::unordered_map<RGResourceID, ResourceHazardState> resourceHazards;
        resourceHazards.reserve(m_resources.size());

        for (const CompiledPassEntry& compiledPass : outFrame.passes)
        {
            const RGPass& pass = m_passes[compiledPass.passIndex];
            for (const RGResourceAccess& access : pass.accesses)
            {
                if (access.resource == RG_INVALID_RESOURCE)
                    continue;

                ResourceHazardState& hazard = resourceHazards[access.resource];
                if (access.IsRead())
                {
                    addInterQueueDependency(hazard.lastWriter, compiledPass.passIndex, QueueDependencyScope::ResourceOwnership);
                    if (std::find(hazard.activeReaders.begin(), hazard.activeReaders.end(), compiledPass.passIndex) == hazard.activeReaders.end())
                        hazard.activeReaders.push_back(compiledPass.passIndex);
                }

                if (access.IsWrite())
                {
                    addInterQueueDependency(hazard.lastWriter, compiledPass.passIndex, QueueDependencyScope::ResourceOwnership);
                    for (RGPassID readerPass : hazard.activeReaders)
                        addInterQueueDependency(readerPass, compiledPass.passIndex, QueueDependencyScope::ResourceOwnership);
                    hazard.activeReaders.clear();
                    hazard.lastWriter = compiledPass.passIndex;
                }
            }
        }

        // FNV-1a Topologie-Schlüssel
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
        mix(static_cast<uint64_t>(m_sortedPasses.size()));
        for (RGPassID pid : m_sortedPasses)
        {
            if (pid >= m_passes.size()) continue;
            const RGPass& p = m_passes[pid];
            mix(static_cast<uint64_t>(p.type));
            for (const RGResourceAccess& a : p.accesses)
            {
                mix(static_cast<uint64_t>(a.resource));
                mix(static_cast<uint64_t>(a.type));
                mix(static_cast<uint64_t>(a.mode));
            }
        }
        outFrame.topologyKey = m_topologyKey != 0ull ? m_topologyKey : h;
    }

    // ---------------------------------------------------------------------------
    // Execute(CompiledFrame) - reine Übersetzung, keine Topologie-Logik
    // ---------------------------------------------------------------------------

    void RenderGraph::Execute(const CompiledFrame& frame, const RGExecContext& ctx) const
    {
        if (!frame.IsValid())
        {
            Debug::LogError("RenderGraph::Execute(CompiledFrame) - Frame ungueltig");
            return;
        }
        RGExecContext localCtx = ctx;
        localCtx.resources = &frame.resources;

        for (const CompiledPassEntry& entry : frame.passes)
        {
            if (entry.passIndex >= m_passes.size()) continue;
            const RGPass& pass = m_passes[entry.passIndex];
            if (!pass.enabled || !pass.executeFn) continue;

            ApplyCompiledTransitions(localCtx, entry.beginTransitions);
            pass.executeFn(localCtx);
            ApplyCompiledTransitions(localCtx, entry.endTransitions);
        }
    }

    void RenderGraph::ApplyCompiledTransitions(const RGExecContext& ctx,
        const std::vector<CompiledTransition>& transitions) const
    {
        if (!ctx.cmd || transitions.empty()) return;
        for (const CompiledTransition& t : transitions)
        {
            if (t.texture.IsValid())      ctx.cmd->TransitionResource(t.texture, t.before, t.after);
            else if (t.renderTarget.IsValid()) ctx.cmd->TransitionRenderTarget(t.renderTarget, t.before, t.after);
            else if (t.buffer.IsValid())       ctx.cmd->TransitionResource(t.buffer, t.before, t.after);
        }
    }

} // namespace engine::rendergraph

// =============================================================================
// History Resources - Ping-Pong
// =============================================================================

namespace engine::rendergraph {

    RenderGraph::HistoryPair RenderGraph::ImportHistoryPair(
        RenderTargetHandle curRT, TextureHandle curTex,
        RenderTargetHandle prevRT, TextureHandle prevTex,
        const char* name,
        uint32_t w, uint32_t h, renderer::Format fmt)
    {
        const std::string curName = std::string(name ? name : "") + "_Current";
        const std::string prevName = std::string(name ? name : "") + "_Prev";

        const RGResourceID cur = AddResource(curName.c_str(),
            RGResourceLifetime::Imported, RGResourceKind::HistoryBuffer,
            curTex, curRT, BufferHandle::Invalid(), w, h, fmt, false);

        const RGResourceID prev = AddResource(prevName.c_str(),
            RGResourceLifetime::Imported, RGResourceKind::HistoryBuffer,
            prevTex, prevRT, BufferHandle::Invalid(), w, h, fmt, false);

        m_resources[cur].historyPeer = prev;
        m_resources[cur].isHistoryCurrent = true;
        m_resources[prev].historyPeer = cur;
        m_resources[prev].isHistoryPrev = true;

        return { cur, prev };
    }

    void RenderGraph::SwapHistoryResources(RGResourceID current, RGResourceID prev)
    {
        if (current >= m_resources.size() || prev >= m_resources.size()) return;

        RGResourceDesc& c = m_resources[current];
        RGResourceDesc& p = m_resources[prev];

        // GPU-Handles tauschen
        std::swap(c.texture, p.texture);
        std::swap(c.renderTarget, p.renderTarget);
        std::swap(c.buffer, p.buffer);

        // isHistoryCurrent/Prev bleiben unverändert - die IDs bezeichnen
        // semantische Rollen, nicht physische Ressourcen
    }

    // =============================================================================
    // Barrier-Optimierung
    // =============================================================================

    BarrierStats RenderGraph::OptimizeBarriers(CompiledFrame& frame)
    {
        BarrierStats stats;

        for (CompiledPassEntry& entry : frame.passes)
        {
            auto optimize = [&](std::vector<CompiledTransition>& transitions)
                {
                    stats.totalTransitions += static_cast<uint32_t>(transitions.size());

                    // Schritt 1: No-Op-Transitions entfernen (before == after)
                    auto it = std::remove_if(transitions.begin(), transitions.end(),
                        [&](const CompiledTransition& t) -> bool {
                            if (t.before == t.after) {
                                ++stats.redundantEliminated;
                                return true;
                            }
                            return false;
                        });
                    transitions.erase(it, transitions.end());

                    // Schritt 2: Aufeinanderfolgende Transitions zur gleichen Ressource mergen.
                    // Wenn Ressource A: Common→RT, dann A: RT→ShaderRead
                    // → merge zu A: Common→ShaderRead
                    bool merged = true;
                    while (merged)
                    {
                        merged = false;
                        for (size_t i = 0; i + 1 < transitions.size(); ++i)
                        {
                            CompiledTransition& a = transitions[i];
                            CompiledTransition& b = transitions[i + 1];

                            // Gleiche Ressource? (Vergleich über Handle-Werte)
                            const bool sameTexture = a.texture.IsValid() && b.texture.IsValid()
                                && a.texture.value == b.texture.value;
                            const bool sameRT = a.renderTarget.IsValid() && b.renderTarget.IsValid()
                                && a.renderTarget.value == b.renderTarget.value;
                            const bool sameBuf = a.buffer.IsValid() && b.buffer.IsValid()
                                && a.buffer.value == b.buffer.value;

                            if ((sameTexture || sameRT || sameBuf) && a.after == b.before)
                            {
                                // Merge: a.before → b.after, b entfernen
                                a.after = b.after;
                                transitions.erase(transitions.begin() + static_cast<std::ptrdiff_t>(i + 1));
                                ++stats.mergedTransitions;
                                merged = true;
                                break;
                            }
                        }
                    }
                };

            optimize(entry.beginTransitions);
            optimize(entry.endTransitions);
        }

        // Gesamtzahl nach Optimierung
        for (const CompiledPassEntry& entry : frame.passes)
        {
            stats.finalTransitions += static_cast<uint32_t>(entry.beginTransitions.size());
            stats.finalTransitions += static_cast<uint32_t>(entry.endTransitions.size());
        }

        return stats;
    }

    // =============================================================================
    // Resource Versioning - Stale-Read-Erkennung
    // =============================================================================

    std::vector<std::string> RenderGraph::CheckResourceVersioning() const
    {
        std::vector<std::string> warnings;

        // Simuliere Write-Generationen entlang der Execution-Order
        std::vector<uint32_t> writeGen(m_resources.size(), 0u);

        // Importierte Ressourcen starten bei Generation 1
        for (const RGResourceDesc& r : m_resources)
            if (r.lifetime == RGResourceLifetime::Imported)
                writeGen[r.id] = 1u;

        for (RGPassID pid : m_sortedPasses)
        {
            if (pid >= m_passes.size()) continue;
            const RGPass& pass = m_passes[pid];
            if (!pass.enabled) continue;

            for (const RGResourceAccess& acc : pass.accesses)
            {
                if (acc.resource >= m_resources.size()) continue;
                const RGResourceDesc& res = m_resources[acc.resource];

                if (acc.IsRead())
                {
                    // Stale-Read: Ressource wurde noch nie geschrieben
                    if (writeGen[acc.resource] == 0u &&
                        res.lifetime != RGResourceLifetime::Imported &&
                        res.kind != RGResourceKind::HistoryBuffer)
                    {
                        warnings.push_back(
                            "Stale-Read: Pass '" + pass.debugName +
                            "' liest '" + res.debugName +
                            "' (writeGeneration=0, kein Producer)");
                    }
                }

                if (acc.IsWrite())
                {
                    ++writeGen[acc.resource];
                }
            }
        }

        // History-Ressourcen ohne Write im aktuellen Frame - Warnung wenn _Current nie beschrieben
        for (const RGResourceDesc& r : m_resources)
        {
            if (r.isHistoryCurrent && writeGen[r.id] <= 1u)
            {
                warnings.push_back(
                    "History-Ressource '" + r.debugName +
                    "' wurde in diesem Frame nie beschrieben (kein HistoryWrite-Pass)");
            }
        }

        return warnings;
    }

} // namespace engine::rendergraph
