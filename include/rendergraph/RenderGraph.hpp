#pragma once
// =============================================================================
// KROM Engine - rendergraph/RenderGraph.hpp
// RenderGraph: Deklaration. Implementierung: src/rendergraph/RenderGraph.cpp
// =============================================================================
#include "renderer/IDevice.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "core/Debug.hpp"
#include <vector>
#include <string>
#include <functional>
#include <unordered_map>

namespace engine::rendergraph {

using namespace renderer;

// ---------------------------------------------------------------------------
// Resource-Handles
// ---------------------------------------------------------------------------
using RGResourceID = uint32_t;
using RGPassID     = uint32_t;
static constexpr RGResourceID RG_INVALID_RESOURCE = UINT32_MAX;
static constexpr RGPassID     RG_INVALID_PASS      = UINT32_MAX;

enum class RGResourceLifetime : uint8_t { Imported, Transient };
enum class RGResourceKind     : uint8_t
{
    Unknown, Backbuffer, ColorTexture, RenderTarget,
    DepthStencil, Buffer, StorageBuffer, ShadowMap, HistoryBuffer,
};

struct RGResourceDesc
{
    RGResourceID       id            = RG_INVALID_RESOURCE;
    std::string        debugName;
    RGResourceLifetime lifetime      = RGResourceLifetime::Transient;
    RGResourceKind     kind          = RGResourceKind::Unknown;
    bool               externalOutput = false;

    TextureHandle      texture        = TextureHandle::Invalid();
    RenderTargetHandle renderTarget   = RenderTargetHandle::Invalid();
    BufferHandle       buffer         = BufferHandle::Invalid();

    uint32_t           width          = 0u;
    uint32_t           height         = 0u;
    Format             format         = Format::Unknown;
    uint32_t           sampleCount    = 1u;   // > 1: multisampled transient target
    RGResourceID       depthAttachmentOf = RG_INVALID_RESOURCE;

    RGPassID    producerPass          = RG_INVALID_PASS;
    RGPassID    firstUsePass          = RG_INVALID_PASS;
    RGPassID    lastUsePass           = RG_INVALID_PASS;
    // Span of passes, as positions in the execution order, during which a
    // transient target holds this resource; a depth attachment counts towards
    // the target it belongs to. Two resources whose spans do not overlap can
    // share a target. UINT32_MAX: not used by any pass. Set by Compile().
    uint32_t    firstUseOrder         = UINT32_MAX;
    uint32_t    lastUseOrder          = UINT32_MAX;
    ResourceState plannedInitialState = ResourceState::Common;
    ResourceState plannedFinalState   = ResourceState::Common;

    // -------------------------------------------------------------------------
    // Resource Versioning
    // Jeder Write-Zugriff erhöht writeGeneration.
    // Ein Read der auf writeGeneration=0 zeigt bevor ein Producer geschrieben hat
    // wird vom Validator als Stale-Read gewertet (Fehler).
    // -------------------------------------------------------------------------
    uint32_t writeGeneration = 0u;

    // -------------------------------------------------------------------------
    // History / Ping-Pong
    // historyPeer: optionale Ressource die in der nächsten Frame-Instanz
    //              die "current"-Rolle übernimmt (Ping-Pong-Swap).
    // Wird von ImportHistoryResource() gesetzt.
    // -------------------------------------------------------------------------
    RGResourceID historyPeer = RG_INVALID_RESOURCE;
    bool         isHistoryCurrent = false;  // true = aktuelle Frame-Seite
    bool         isHistoryPrev    = false;  // true = vorherige Frame-Seite
};

// ---------------------------------------------------------------------------
// Zugriffs-Deklaration
// ---------------------------------------------------------------------------
enum class RGAccessMode : uint8_t { Read, Write, ReadWrite };
enum class RGAccessType : uint8_t
{
    RenderTarget, DepthWrite, DepthRead, ShaderResource,
    UnorderedAccess, CopySource, CopyDest, Present,
    HistoryRead, HistoryWrite,
};

ResourceState AccessTypeToResourceState(RGAccessType type) noexcept;

struct RGResourceAccess
{
    RGResourceID resource = RG_INVALID_RESOURCE;
    RGAccessType type     = RGAccessType::ShaderResource;
    RGAccessMode mode     = RGAccessMode::Read;

    [[nodiscard]] bool IsRead()  const noexcept { return mode == RGAccessMode::Read  || mode == RGAccessMode::ReadWrite; }
    [[nodiscard]] bool IsWrite() const noexcept { return mode == RGAccessMode::Write || mode == RGAccessMode::ReadWrite; }
};

struct RGPlannedTransition
{
    RGResourceID  resource = RG_INVALID_RESOURCE;
    ResourceState before   = ResourceState::Unknown;
    ResourceState after    = ResourceState::Unknown;
};

// ---------------------------------------------------------------------------
// Ausführungskontext
// ---------------------------------------------------------------------------
struct RGPass;

// What the render pipeline bound for an external scene pass (e.g. particles),
// on the slots of ShaderBindingModel.hpp. False = the shader must not read it.
struct RGSceneInputs
{
    bool frameConstants = false;   // PerFrame block (b0), scene samplers
    bool shadowMap      = false;   // TexSlots::ShadowMap
    bool lightTiles     = false;   // Forward+ lights, tile headers, indices and shadow buffers
    bool environment    = false;   // TexSlots::IBLIrradiance and the local probes
    TextureHandle depth = TextureHandle::Invalid();   // scene depth, readable while it is attached; not bound
    TextureHandle environmentSpecular = TextureHandle::Invalid();   // prefiltered cube of the environment; not bound
};

struct RGExecContext
{
    IDevice*      device    = nullptr;
    ICommandList* cmd       = nullptr;

    // Wird von Execute(CompiledFrame) gesetzt - zeigt auf frame.resources
    const std::vector<CompiledResourceSnapshot>* resources = nullptr;

    // Optional: the pass being executed and the graph's resources. When set,
    // GetTexture/GetRenderTarget warn (once per pass and resource) about a
    // transient resource the pass did not declare: the pool may hand its target
    // to another resource outside the declared span.
    const RGPass*                      pass          = nullptr;
    const std::vector<RGResourceDesc>* resourceDescs = nullptr;

    // Set while GPU pass timing is on. An executor can time parts of its pass
    // with BeginGpuPart/EndGpuPart; the profiler lists them below the pass as
    // "<pass>.<part>" and leaves them out of the frame total.
    std::function<void(const char* part, uint32_t beginIndex, uint32_t endIndex)> recordGpuPart;

    [[nodiscard]] uint32_t BeginGpuPart() const
    {
        return (recordGpuPart && cmd) ? cmd->WriteGpuTimestamp() : kInvalidGpuTimestamp;
    }
    void EndGpuPart(const char* part, uint32_t beginIndex) const
    {
        if (recordGpuPart && cmd && beginIndex != kInvalidGpuTimestamp)
            recordGpuPart(part, beginIndex, cmd->WriteGpuTimestamp());
    }

    [[nodiscard]] TextureHandle      GetTexture(RGResourceID id)      const noexcept;
    [[nodiscard]] RenderTargetHandle GetRenderTarget(RGResourceID id) const noexcept;
    [[nodiscard]] BufferHandle       GetBuffer(RGResourceID id)       const noexcept;

private:
    void CheckDeclared(RGResourceID id) const noexcept;

public:
    RGSceneInputs sceneInputs{};
};

// ---------------------------------------------------------------------------
// Pass
// ---------------------------------------------------------------------------
enum class RGPassType : uint8_t { Graphics, Compute, Transfer };

struct RGPass
{
    RGPassID     id         = RG_INVALID_PASS;
    std::string  debugName;
    RGPassType   type       = RGPassType::Graphics;
    bool         enabled    = true;

    std::vector<RGResourceAccess>    accesses;
    std::vector<RGPassID>            dependencies;
    std::vector<RGPlannedTransition> beginTransitions;
    std::vector<RGPlannedTransition> endTransitions;
    // Transient targets this pass is the first to use (their firstUseOrder).
    // A pooled target may have been used before, by an earlier view or frame or
    // by an earlier resource of this graph; see ICommandList::BeginTransientReuse.
    std::vector<RGResourceID>        transientFirstUses;
    // Resources the pass touches without an access of its own (a depth target
    // bound with another resource's colour, a texture an executor looks up).
    // They only keep the resource's target for this pass; no barriers.
    std::vector<RGResourceID>        keepAlive;

    std::function<void(const RGExecContext&)> executeFn;

    void ReadRT(RGResourceID r)      { accesses.push_back({r, RGAccessType::RenderTarget,    RGAccessMode::Read});  }
    void WriteRT(RGResourceID r)     { accesses.push_back({r, RGAccessType::RenderTarget,    RGAccessMode::Write}); }
    void WriteDepth(RGResourceID r)  { accesses.push_back({r, RGAccessType::DepthWrite,      RGAccessMode::Write}); }
    void ReadDepth(RGResourceID r)   { accesses.push_back({r, RGAccessType::DepthRead,       RGAccessMode::Read});  }
    void ReadSRV(RGResourceID r)     { accesses.push_back({r, RGAccessType::ShaderResource,  RGAccessMode::Read});  }
    void WriteUAV(RGResourceID r)    { accesses.push_back({r, RGAccessType::UnorderedAccess, RGAccessMode::Write}); }
    void WritePresent(RGResourceID r){ accesses.push_back({r, RGAccessType::Present,         RGAccessMode::Read});  }
    void ReadHistory(RGResourceID r) { accesses.push_back({r, RGAccessType::HistoryRead,     RGAccessMode::Read});  }
    void WriteHistory(RGResourceID r){ accesses.push_back({r, RGAccessType::HistoryWrite,    RGAccessMode::Write}); }
};

// ---------------------------------------------------------------------------
// RGPassBuilder - Fluent-API für Pass-Konfiguration
// ---------------------------------------------------------------------------
class RGPassBuilder
{
public:
    explicit RGPassBuilder(RGPass& pass) : m_pass(pass) {}

    RGPassBuilder& ReadRenderTarget(RGResourceID r)  { m_pass.ReadRT(r);      return *this; }
    RGPassBuilder& WriteRenderTarget(RGResourceID r) { m_pass.WriteRT(r);     return *this; }
    RGPassBuilder& WriteDepthStencil(RGResourceID r) { m_pass.WriteDepth(r);  return *this; }
    RGPassBuilder& ReadDepthStencil(RGResourceID r)  { m_pass.ReadDepth(r);   return *this; }
    RGPassBuilder& ReadTexture(RGResourceID r)       { m_pass.ReadSRV(r);     return *this; }
    RGPassBuilder& WriteStorageBuffer(RGResourceID r){ m_pass.WriteUAV(r);    return *this; }
    RGPassBuilder& Present(RGResourceID r)           { m_pass.WritePresent(r);return *this; }
    RGPassBuilder& ReadHistoryBuffer(RGResourceID r) { m_pass.ReadHistory(r); return *this; }
    RGPassBuilder& WriteHistoryBuffer(RGResourceID r){ m_pass.WriteHistory(r);return *this; }
    RGPassBuilder& KeepAlive(RGResourceID r)         { if (r != RG_INVALID_RESOURCE) m_pass.keepAlive.push_back(r); return *this; }

    RGPassBuilder& Execute(std::function<void(const RGExecContext&)> fn);
    RGPassBuilder& SetEnabled(bool enabled);

private:
    RGPass& m_pass;
};

// ---------------------------------------------------------------------------
// RenderGraph
// ---------------------------------------------------------------------------
class RenderGraph
{
public:
    RenderGraph()  = default;
    ~RenderGraph() = default;

    void Reset();

    // --- Ressourcen registrieren ---
    RGResourceID ImportRenderTarget(RenderTargetHandle rt, TextureHandle tex,
                                     const char* name,
                                     uint32_t w = 0u, uint32_t h = 0u,
                                     Format fmt = Format::Unknown,
                                     bool externalOutput = false,
                                     RGResourceKind kind = RGResourceKind::RenderTarget);
    RGResourceID ImportTexture(TextureHandle tex, const char* name,
                                uint32_t w = 0u, uint32_t h = 0u,
                                Format fmt = Format::Unknown);
    RGResourceID ImportBackbuffer(RenderTargetHandle rt, TextureHandle tex,
                                   uint32_t w, uint32_t h);
    // A resource read after this frame (by the next one): its producers are not
    // culled, it ends in ShaderRead and is not shared with other resources.
    void MarkExternalOutput(RGResourceID id) noexcept
    {
        if (id < m_resources.size())
            m_resources[id].externalOutput = true;
    }

    RGResourceID CreateTransientRenderTarget(const char* name,
                                             uint32_t w, uint32_t h,
                                             Format fmt,
                                             RGResourceKind kind = RGResourceKind::RenderTarget,
                                             uint32_t sampleCount = 1u);

    // Separate graph lifetime and access tracking for an existing target's depth texture.
    RGResourceID UseDepthAttachment(RGResourceID target, const char* name);

    // -------------------------------------------------------------------------
    // History Resources - Ping-Pong zwischen Frames
    //
    // Registriert ein Ressourcen-Paar: (current, prev).
    //   current: wird in diesem Frame beschrieben (HistoryWrite)
    //   prev:    enthält das Ergebnis des letzten Frames (HistoryRead)
    //
    // Am Frame-Ende: SwapHistoryResources(current, prev) aufrufen um die
    // Handles für den nächsten Frame zu tauschen.
    //
    // Beispiel (TAA, SSR, GTAO-Akkumulation):
    //   auto [cur, prev] = rg.ImportHistoryPair(curRT, curTex, prevRT, prevTex,
    //                                            "GTAO", 1280, 720, Format::R8_UNORM);
    //   rg.AddPass("GTAO").WriteHistoryBuffer(cur).ReadHistoryBuffer(prev)...
    // -------------------------------------------------------------------------
    struct HistoryPair { RGResourceID current; RGResourceID prev; };

    HistoryPair ImportHistoryPair(
        RenderTargetHandle curRT,  TextureHandle curTex,
        RenderTargetHandle prevRT, TextureHandle prevTex,
        const char* name,
        uint32_t w, uint32_t h, Format fmt);

    // Tauscht die GPU-Handles zweier History-Ressourcen.
    // Muss nach Execute() und vor dem nächsten Compile() aufgerufen werden.
    void SwapHistoryResources(RGResourceID current, RGResourceID prev);

    // --- Passes ---
    RGPassBuilder AddPass(const char* name, RGPassType type = RGPassType::Graphics);

    // --- Kompilierung und Ausführung ---

    // Alte API (für Tests und bestehenden Code)
    bool Compile();
    void Execute(const RGExecContext& ctx) const;

    // Neue API - Compile produziert einen expliziten Frame-Plan.
    // Execute iteriert den CompiledFrame ohne eigene Topologie-Logik.
    // topologyKey erlaubt Compile() zu überspringen wenn Topologie konstant ist.
    bool Compile(CompiledFrame& outFrame);
    void Execute(const CompiledFrame& frame, const RGExecContext& ctx) const;

    // Barrier-Optimierung - public damit Tests direkt synthetische Frames testen können
    static BarrierStats OptimizeBarriers(CompiledFrame& frame);

    // --- Ressourcenbindungen aktualisieren / aufloesen ---
    void SetTransientRenderTarget(RGResourceID id, RenderTargetHandle rt, TextureHandle tex);
    void SetResourceBinding(RGResourceID id, RenderTargetHandle rt, TextureHandle tex, BufferHandle buf = BufferHandle::Invalid());
    void ClearTransientResourceBindings();

    void SyncImportedResourceStates(const renderer::IDevice& device);
    bool ResolveCompiledFrame(CompiledFrame& outFrame) const;

    // --- Diagnose ---
    void PrintGraph() const;
    [[nodiscard]] bool IsValid() const noexcept { return m_valid; }
    [[nodiscard]] const std::vector<RGPass>&         GetPasses()       const { return m_passes; }
    [[nodiscard]] const std::vector<RGResourceDesc>& GetResources()    const { return m_resources; }
    [[nodiscard]] const std::vector<RGPassID>&        GetSortedPasses() const { return m_sortedPasses; }

private:
    std::vector<RGResourceDesc> m_resources;
    std::vector<RGPass>         m_passes;
    std::vector<RGPassID>       m_sortedPasses;
    bool                        m_valid = false;
    uint64_t                    m_topologyKey = 0ull;

    RGResourceID AddResource(const char* name,
                              RGResourceLifetime lifetime,
                              RGResourceKind kind,
                              TextureHandle tex,
                              RenderTargetHandle rt,
                              BufferHandle buf,
                              uint32_t w, uint32_t h,
                              Format fmt,
                              bool externalOutput);

    void BuildDependencies();
    void ComputeLifetimes();
    void PlanResourceStates();
    void CullDeadPasses();
    bool TopologicalSort();
    bool Validate() const;

    void MaterializeFrame(CompiledFrame& outFrame) const;

    // Resource Versioning
    std::vector<std::string> CheckResourceVersioning() const;

    static uint64_t ComputeTopologyKey(const std::vector<RGPass>& passes,
                                        const std::vector<RGPassID>& sorted) noexcept;
    void ApplyCompiledTransitions(const RGExecContext& ctx,
                                   const std::vector<CompiledTransition>& transitions) const;
    void ApplyTransitions(const RGExecContext& ctx,
                           const std::vector<RGPlannedTransition>& transitions) const;
};

} // namespace engine::rendergraph
