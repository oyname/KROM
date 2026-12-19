#include "addons/editor/EditorFeature.hpp"
#include "addons/editor/EditorUI.hpp"

#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/RenderLayers.hpp"
#include "renderer/RenderPipelineTypes.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "rendergraph/RenderGraph.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "renderer/GpuResourceRuntime.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include <cstring>
#include <algorithm>
#include <string>

namespace engine::renderer::addons::editor {
namespace {

constexpr const char* kEditorGizmoDepthExecutor   = "editor.gizmo_depth";
constexpr const char* kEditorGizmoOverlayExecutor = "editor.gizmo_overlay";

class EditorGizmoOverlayPass final : public IFramePass
{
public:
    uint32_t  GetContributorId() const noexcept override { return 0xED170001u; }
    PipelineCapabilities RequiredInputs() const noexcept override { return {.sceneColor = true}; }
    PassPhase GetPhase()         const noexcept override { return PassPhase::AfterPostProcess; }

    void BuildPass(const PassBuildContext& ctx) const override
    {
        const uint32_t w = ctx.frame.viewportWidth;
        const uint32_t h = ctx.frame.viewportHeight;
        // Display overlay: never feed gizmos through exposure, bloom or tonemapping.
        const std::string sceneColorTarget = ctx.frame.hasSceneOutput ? "EditorSceneView" : "Backbuffer";
        FrameRecipeResourceDesc depth{};
        depth.name = "EditorGizmoSceneDepth";
        depth.depthAttachmentOf = "HDRSceneColor";
        ctx.recipe.resources.push_back(std::move(depth));

        // Pass 1: Depth-getestete Gizmos (z.B. Kamera-Modell) — kein Depth-Clear,
        //         werden von normaler Szenengeometrie verdeckt.
        {
            FrameRecipePassDesc pass{};
            pass.name         = "EditorGizmoDepthPass";
            pass.executorName = kEditorGizmoDepthExecutor;
            pass.accesses.push_back({ sceneColorTarget, FrameRecipeAccessKind::WriteRenderTarget });
            pass.accesses.push_back({ "EditorGizmoSceneDepth", FrameRecipeAccessKind::WriteDepthStencil });
            pass.renderPass.depthTargetResourceName = "HDRSceneColor";
            pass.renderPass.enabled            = true;
            pass.renderPass.targetResourceName = sceneColorTarget;
            pass.renderPass.viewportWidth      = w;
            pass.renderPass.viewportHeight     = h;
            pass.renderPass.clearColor         = false;
            pass.renderPass.clearDepth         = false;
            ctx.recipe.passes.push_back(std::move(pass));
        }

        // Pass 2: Immer-sichtbare Gizmos (Transform-Pfeile, Licht-Icons usw.) —
        //         Depth-Buffer wird gecleared damit sie nie verdeckt werden.
        {
            FrameRecipePassDesc pass{};
            pass.name         = "EditorGizmoOverlayPass";
            pass.executorName = kEditorGizmoOverlayExecutor;
            pass.accesses.push_back({ sceneColorTarget, FrameRecipeAccessKind::WriteRenderTarget });
            pass.accesses.push_back({ "EditorGizmoSceneDepth", FrameRecipeAccessKind::WriteDepthStencil });
            pass.renderPass.depthTargetResourceName = "HDRSceneColor";
            pass.renderPass.enabled            = true;
            pass.renderPass.targetResourceName = sceneColorTarget;
            pass.renderPass.viewportWidth      = w;
            pass.renderPass.viewportHeight     = h;
            pass.renderPass.clearColor         = false;
            pass.renderPass.clearDepth         = true;
            ctx.recipe.passes.push_back(std::move(pass));
        }

        // Der Graph wird ueber Frames hinweg gecacht. Keine Snapshot-Zeiger
        // vom Build-Frame behalten (Lade- und Vorschau-Frames nutzen andere Stacks).
        auto bindings = ctx.frame.runtimeBindings;
        decltype(ctx.drawObjects) drawObjects = [draw = ctx.drawObjects, bindings, format = ctx.frame.outputColorFormat]
            (const DrawList& list, const rendergraph::RGExecContext& exec) {
                ShaderRuntime* runtime = bindings ? bindings->material.shaderRuntime : nullptr;
                const Format previous = runtime ? runtime->GetEditorGizmoColorFormat() : Format::Unknown;
                if (runtime) runtime->SetEditorGizmoColorFormat(format);
                if (draw) draw(list, exec);
                if (runtime) runtime->SetEditorGizmoColorFormat(previous);
            };

        // Gizmos are drawn over the finished image: with the camera as it is,
        // not with the sub-pixel offset temporal AA gave this frame's
        // projection (they would shake by up to a pixel every frame).
        decltype(ctx.drawObjects) drawSteady = [drawObjects, bindings]
            (const DrawList& list, const rendergraph::RGExecContext& exec) {
                const FrameConstants* frame = bindings ? bindings->scene.perFrameConstantsData : nullptr;
                const FrameConstants* overlay = bindings ? bindings->scene.overlayFrameConstantsData : nullptr;
                GpuResourceRuntime* gpu = bindings ? bindings->resources.gpuRuntime : nullptr;
                if (!frame || !overlay || !gpu ||
                    std::memcmp(frame->viewProjMatrix, overlay->viewProjMatrix, sizeof(frame->viewProjMatrix)) == 0)
                {
                    drawObjects(list, exec);
                    return;
                }
                const BufferHandle buffer = gpu->AllocateUploadBuffer(sizeof(FrameConstants), BufferType::Constant,
                                                                      "EditorGizmoFrameCB");
                if (!gpu->UploadBuffer(buffer, overlay, sizeof(FrameConstants)))
                {
                    drawObjects(list, exec);
                    return;
                }
                const BufferBinding previous = bindings->resources.perFrameBinding;
                bindings->resources.perFrameBinding = BufferBinding{ buffer, 0u, static_cast<uint32_t>(sizeof(FrameConstants)) };
                drawObjects(list, exec);
                bindings->resources.perFrameBinding = previous;
            };

        ctx.callbacks.Register(kEditorGizmoDepthExecutor,
            [bindings, drawObjects = drawSteady](const rendergraph::RGExecContext& exec)
            {
                const RenderQueue* renderQueue = bindings ? bindings->scene.renderQueue : nullptr;
                if (!exec.cmd || !renderQueue || !drawObjects)
                    return;

                DrawList list{};
                list.passId = StandardRenderPasses::EditorGizmo();
                list.sorted = true;

                for (const DrawList& dl : renderQueue->GetLists())
                {
                    if (dl.passId == StandardRenderPasses::Shadow())
                        continue;
                    for (const DrawItem& item : dl.items)
                    {
                        if ((item.layerMask & LAYER_EDITOR_GIZMO_DEPTH) == 0u)
                            continue;
                        list.items.push_back(item);
                    }
                }

                if (!list.items.empty())
                    drawObjects(list, exec);
            });

        ctx.callbacks.Register(kEditorGizmoOverlayExecutor,
            [bindings, drawObjects = drawSteady](const rendergraph::RGExecContext& exec)
            {
                const RenderQueue* renderQueue = bindings ? bindings->scene.renderQueue : nullptr;
                if (!exec.cmd || !renderQueue || !drawObjects)
                    return;

                DrawList overlay{};
                overlay.passId = StandardRenderPasses::EditorGizmo();
                overlay.sorted = true;

                for (const DrawList& dl : renderQueue->GetLists())
                {
                    if (dl.passId == StandardRenderPasses::Shadow())
                        continue;
                    for (const DrawItem& item : dl.items)
                    {
                        if ((item.layerMask & LAYER_EDITOR_GIZMO_OVERLAY_MASK) == 0u)
                            continue;
                        overlay.items.push_back(item);
                    }
                }

                if (!overlay.items.empty())
                    drawObjects(overlay, exec);
            });
    }
};

class EditorPass final : public IFramePass
{
public:
    explicit EditorPass(EditorBackendCallbacks callbacks)
        : m_callbacks(std::move(callbacks))
    {}

    uint32_t  GetContributorId() const noexcept override { return 0xED170000u; }
    PassPhase GetPhase()         const noexcept override { return PassPhase::AfterOpaque; }

    // Signalisiert ForwardFeature, dass der UI-Pass ins Rezept gehoert.
    // Entspricht StandardFrameResources::UIOverlay ("UIOverlay").
    bool DeclaresResource(std::string_view name) const noexcept override
    {
        return name == "UIOverlay";
    }

    void BuildPass(const PassBuildContext& ctx) const override
    {
        ctx.callbacks.Register("frame.ui", [this](const rendergraph::RGExecContext& exec) {
            ICommandList* cmd = exec.cmd;

            if (m_callbacks.newFrame)
                m_callbacks.newFrame();

            if (m_callbacks.getFrameContext)
            {
                if (EditorFrameContext* frameCtx = m_callbacks.getFrameContext())
                {
                    DrawEditorPanels(*frameCtx);

                    if (m_callbacks.drawUI)
                        m_callbacks.drawUI(*frameCtx);
                }
            }

            if (m_callbacks.renderDrawData && cmd)
                m_callbacks.renderDrawData(*cmd);
        });
    }

private:
    EditorBackendCallbacks m_callbacks;
};

class EditorFeature final : public IEngineFeature
{
public:
    explicit EditorFeature(EditorBackendCallbacks callbacks)
        : m_callbacks(std::move(callbacks))
        , m_gizmoOverlayPass(std::make_shared<EditorGizmoOverlayPass>())
        , m_pass(std::make_shared<EditorPass>(m_callbacks))
    {}

    std::string_view GetName() const noexcept override { return "krom-editor"; }
    FeatureID        GetID()   const noexcept override { return FeatureID::FromString("krom-editor"); }

    void Register(FeatureRegistrationContext& context) override
    {
        context.RegisterPassContributor(m_gizmoOverlayPass);
        context.RegisterPassContributor(m_pass);
    }

    bool Initialize(const FeatureInitializationContext& context) override
    {
        (void)context;
        return m_callbacks.init ? m_callbacks.init() : true;
    }

    void Shutdown(const FeatureShutdownContext& context) override
    {
        (void)context;
        if (m_callbacks.shutdown)
            m_callbacks.shutdown();
    }

private:
    EditorBackendCallbacks      m_callbacks;
    std::shared_ptr<EditorGizmoOverlayPass> m_gizmoOverlayPass;
    std::shared_ptr<EditorPass> m_pass;
};

} // namespace

std::unique_ptr<IEngineFeature> CreateEditorFeature(EditorBackendCallbacks callbacks)
{
    return std::make_unique<EditorFeature>(std::move(callbacks));
}

} // namespace engine::renderer::addons::editor
