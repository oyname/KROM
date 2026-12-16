#pragma once
// =============================================================================
// KROM Engine - addons/forward/StandardFramePipeline.hpp
// Standard-Rezept fuer die Forward-Rendering-Frame-Abfolge.
// Lebt im Forward-Addon, nicht im Core.
// =============================================================================
#include "core/Debug.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>

namespace engine::renderer {

    enum class StandardFrameExecutorID : uint8_t
    {
        Shadow = 0,
        Sky,
        Opaque,
        Transparent,
        BloomExtract,
        BloomBlurH,
        BloomBlurV,
        Tonemap,
        UI,
        Present,
        DebugDraw,
        Particles,
        DepthPrepass,
        PostAA,
        SmaaEdges,
        SmaaWeights,
        AutoExposure,
        Taa,
        GameUI,
        BeforeUI,
    };

    enum class StandardFrameResourceID : uint8_t
    {
        Backbuffer = 0,
        ShadowMap,
        HDRSceneColor,
        BloomExtracted,
        BloomBlurH,
        BloomBlurV,
        Tonemapped,
        UIOverlay,
        SmaaEdges,
        SmaaWeights,
    };

    enum class StandardFramePassID : uint8_t
    {
        Shadow = 0,
        Sky,
        MainOpaque,
        Transparent,
        BloomExtract,
        BloomBlurH,
        BloomBlurV,
        Tonemap,
        UI,
        Present,
        DebugDraw,
        Particles,
        DepthPrepass,
        PostAA,
        SmaaEdges,
        SmaaWeights,
        Taa,
        GameUI,
    };

    namespace StandardFrameExecutors {

        [[nodiscard]] inline constexpr std::string_view Name(StandardFrameExecutorID id) noexcept
        {
            switch (id)
            {
            case StandardFrameExecutorID::DepthPrepass: return "frame.depth_prepass";
            case StandardFrameExecutorID::Shadow:       return "frame.shadow";
            case StandardFrameExecutorID::Sky:          return "frame.sky";
            case StandardFrameExecutorID::Opaque:       return "frame.opaque";
            case StandardFrameExecutorID::Transparent:  return "frame.transparent";
            case StandardFrameExecutorID::DebugDraw:    return "frame.debug_draw";
            case StandardFrameExecutorID::Particles:    return "frame.particles";
            case StandardFrameExecutorID::BloomExtract: return "frame.bloom_extract";
            case StandardFrameExecutorID::BloomBlurH:   return "frame.bloom_blur_h";
            case StandardFrameExecutorID::BloomBlurV:   return "frame.bloom_blur_v";
            case StandardFrameExecutorID::Tonemap:      return "frame.tonemap";
            case StandardFrameExecutorID::UI:           return "frame.ui";
            case StandardFrameExecutorID::Present:      return "frame.present";
            case StandardFrameExecutorID::PostAA:       return "frame.post_aa";
            case StandardFrameExecutorID::SmaaEdges:    return "frame.smaa_edges";
            case StandardFrameExecutorID::SmaaWeights:  return "frame.smaa_weights";
            case StandardFrameExecutorID::AutoExposure: return "frame.auto_exposure";
            case StandardFrameExecutorID::Taa:          return "frame.taa";
            case StandardFrameExecutorID::GameUI:       return "frame.game_ui";
            case StandardFrameExecutorID::BeforeUI:     return "frame.before_ui";
            }
            return {};
        }

        inline constexpr std::string_view DepthPrepass = Name(StandardFrameExecutorID::DepthPrepass);
        inline constexpr std::string_view Shadow       = Name(StandardFrameExecutorID::Shadow);
        inline constexpr std::string_view Sky          = Name(StandardFrameExecutorID::Sky);
        inline constexpr std::string_view Opaque       = Name(StandardFrameExecutorID::Opaque);
        inline constexpr std::string_view Transparent  = Name(StandardFrameExecutorID::Transparent);
        inline constexpr std::string_view DebugDraw    = Name(StandardFrameExecutorID::DebugDraw);
        inline constexpr std::string_view Particles    = Name(StandardFrameExecutorID::Particles);
        inline constexpr std::string_view BloomExtract = Name(StandardFrameExecutorID::BloomExtract);
        inline constexpr std::string_view BloomBlurH   = Name(StandardFrameExecutorID::BloomBlurH);
        inline constexpr std::string_view BloomBlurV   = Name(StandardFrameExecutorID::BloomBlurV);
        inline constexpr std::string_view Tonemap      = Name(StandardFrameExecutorID::Tonemap);
        inline constexpr std::string_view UI           = Name(StandardFrameExecutorID::UI);
        inline constexpr std::string_view Present      = Name(StandardFrameExecutorID::Present);
        inline constexpr std::string_view PostAA       = Name(StandardFrameExecutorID::PostAA);
        inline constexpr std::string_view SmaaEdges    = Name(StandardFrameExecutorID::SmaaEdges);
        inline constexpr std::string_view SmaaWeights  = Name(StandardFrameExecutorID::SmaaWeights);
        inline constexpr std::string_view AutoExposure = Name(StandardFrameExecutorID::AutoExposure);
        inline constexpr std::string_view Taa          = Name(StandardFrameExecutorID::Taa);
        // UI of the game, drawn into the finished picture of the view (the game tab
        // in the editor, the backbuffer in a game).
        inline constexpr std::string_view GameUI       = Name(StandardFrameExecutorID::GameUI);
        // Runs before the render pass of the UI pass, for pictures the UI shows
        // (own targets, own render passes).
        inline constexpr std::string_view BeforeUI     = Name(StandardFrameExecutorID::BeforeUI);

    } // namespace StandardFrameExecutors

    namespace StandardFrameResources {

        [[nodiscard]] inline constexpr std::string_view Name(StandardFrameResourceID id) noexcept
        {
            switch (id)
            {
            case StandardFrameResourceID::Backbuffer:    return "Backbuffer";
            case StandardFrameResourceID::ShadowMap:     return "ShadowMap";
            case StandardFrameResourceID::HDRSceneColor: return "HDRSceneColor";
            case StandardFrameResourceID::BloomExtracted:return "BloomExtracted";
            case StandardFrameResourceID::BloomBlurH:    return "BloomBlurH";
            case StandardFrameResourceID::BloomBlurV:    return "BloomBlurV";
            case StandardFrameResourceID::Tonemapped:    return "Tonemapped";
            case StandardFrameResourceID::UIOverlay:     return "UIOverlay";
            case StandardFrameResourceID::SmaaEdges:     return "SmaaEdges";
            case StandardFrameResourceID::SmaaWeights:   return "SmaaWeights";
            }
            return {};
        }

        inline constexpr std::string_view Backbuffer    = Name(StandardFrameResourceID::Backbuffer);
        inline constexpr std::string_view ShadowMap     = Name(StandardFrameResourceID::ShadowMap);
        inline constexpr std::string_view HDRSceneColor = Name(StandardFrameResourceID::HDRSceneColor);
        inline constexpr std::string_view BloomExtracted= Name(StandardFrameResourceID::BloomExtracted);
        inline constexpr std::string_view BloomBlurH    = Name(StandardFrameResourceID::BloomBlurH);
        inline constexpr std::string_view BloomBlurV    = Name(StandardFrameResourceID::BloomBlurV);
        inline constexpr std::string_view Tonemapped    = Name(StandardFrameResourceID::Tonemapped);
        inline constexpr std::string_view UIOverlay     = Name(StandardFrameResourceID::UIOverlay);
        inline constexpr std::string_view SmaaEdges     = Name(StandardFrameResourceID::SmaaEdges);
        inline constexpr std::string_view SmaaWeights   = Name(StandardFrameResourceID::SmaaWeights);

    } // namespace StandardFrameResources

    namespace StandardFramePassNames {

        [[nodiscard]] inline constexpr std::string_view Name(StandardFramePassID id) noexcept
        {
            switch (id)
            {
            case StandardFramePassID::DepthPrepass: return "DepthPrepass";
            case StandardFramePassID::Shadow:      return "ShadowPass";
            case StandardFramePassID::Sky:         return "SkyPass";
            case StandardFramePassID::MainOpaque:  return "MainOpaquePass";
            case StandardFramePassID::Transparent: return "TransparentPass";
            case StandardFramePassID::DebugDraw:   return "DebugDrawPass";
            case StandardFramePassID::Particles:   return "ParticlePass";
            case StandardFramePassID::BloomExtract:return "BloomExtractPass";
            case StandardFramePassID::BloomBlurH:  return "BloomBlurPassH";
            case StandardFramePassID::BloomBlurV:  return "BloomBlurPassV";
            case StandardFramePassID::Tonemap:     return "TonemapPass";
            case StandardFramePassID::UI:          return "UIPass";
            case StandardFramePassID::Present:     return "PresentPass";
            case StandardFramePassID::PostAA:      return "PostAAPass";
            case StandardFramePassID::SmaaEdges:   return "SmaaEdgePass";
            case StandardFramePassID::SmaaWeights: return "SmaaWeightPass";
            case StandardFramePassID::Taa:         return "TaaPass";
            case StandardFramePassID::GameUI:      return "GameUIPass";
            }
            return {};
        }

        inline constexpr std::string_view DepthPrepass = Name(StandardFramePassID::DepthPrepass);
        inline constexpr std::string_view Shadow      = Name(StandardFramePassID::Shadow);
        inline constexpr std::string_view Sky         = Name(StandardFramePassID::Sky);
        inline constexpr std::string_view MainOpaque  = Name(StandardFramePassID::MainOpaque);
        inline constexpr std::string_view Transparent = Name(StandardFramePassID::Transparent);
        inline constexpr std::string_view DebugDraw   = Name(StandardFramePassID::DebugDraw);
        inline constexpr std::string_view Particles   = Name(StandardFramePassID::Particles);
        inline constexpr std::string_view BloomExtract= Name(StandardFramePassID::BloomExtract);
        inline constexpr std::string_view BloomBlurH  = Name(StandardFramePassID::BloomBlurH);
        inline constexpr std::string_view BloomBlurV  = Name(StandardFramePassID::BloomBlurV);
        inline constexpr std::string_view Tonemap     = Name(StandardFramePassID::Tonemap);
        inline constexpr std::string_view UI          = Name(StandardFramePassID::UI);
        inline constexpr std::string_view Present     = Name(StandardFramePassID::Present);
        inline constexpr std::string_view PostAA      = Name(StandardFramePassID::PostAA);
        inline constexpr std::string_view SmaaEdges   = Name(StandardFramePassID::SmaaEdges);
        inline constexpr std::string_view SmaaWeights = Name(StandardFramePassID::SmaaWeights);
        inline constexpr std::string_view Taa         = Name(StandardFramePassID::Taa);
        inline constexpr std::string_view GameUI      = Name(StandardFramePassID::GameUI);

    } // namespace StandardFramePassNames

    struct StandardFrameBuildResult
    {
        rendergraph::RGResourceID backbuffer     = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID shadowMap      = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID hdrSceneColor  = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID bloomInput     = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID bloomExtracted = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID bloomBlurH     = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID bloomBlurV     = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID tonemapped     = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID uiOverlay      = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID smaaEdges      = rendergraph::RG_INVALID_RESOURCE;
        rendergraph::RGResourceID smaaWeights    = rendergraph::RG_INVALID_RESOURCE;
        // Inputs of the opaque pass (FrameRecipe::opaqueInputs), resolved to
        // graph resources; the opaque executor binds them on their slots.
        struct OpaqueInputBinding
        {
            uint32_t textureSlot = 0u;
            rendergraph::RGResourceID resource = rendergraph::RG_INVALID_RESOURCE;
        };
        std::vector<OpaqueInputBinding> opaqueInputs;
        // Populated when a GTAO or SSR contributor declares "GTAOComposite"
        rendergraph::RGResourceID gtaoComposite  = rendergraph::RG_INVALID_RESOURCE;
    };

    class StandardFrameRecipeBuilder
    {
    public:
        struct BuildParams
        {
            uint32_t viewportWidth  = 1280u;
            uint32_t viewportHeight = 720u;
            uint32_t shadowMapSize  = 2048u;
            uint32_t bloomWidth     = 640u;
            uint32_t bloomHeight    = 360u;

            RenderTargetHandle backbufferRT;
            TextureHandle      backbufferTex;

            bool presentEnabled    = true;
            bool shadowEnabled      = false;
            // Contributor besitzt den Shadow-Pass; Pipeline liest nur den Atlas.
            bool shadowReadEnabled  = false;
            bool skyEnabled         = false;
            bool bloomEnabled       = false;
            bool transparentEnabled = false;
            bool debugDrawEnabled   = false;
            // Partikel-Addon: Billboards nach Transparent, gegen die Szenentiefe getestet.
            bool particlesEnabled   = false;
            bool gameUiEnabled      = false;   // after post-AA, no clear
            bool uiEnabled          = false;
            bool beforeUiEnabled    = false;
            bool depthPrepassEnabled = false;
            // GPU occlusion culling (GpuOcclusion.hpp), needs the depth prepass:
            // phase 1 compute, prepass of the instances visible last frame,
            // phase 2 compute (pyramid of that depth, test of the rest), late
            // prepass of the newly visible ones; the opaque pass draws both.
            bool gpuOcclusionEnabled = false;
            bool sceneCompositeEnabled = false;
            // MSAA resolves opaque colour and depth before screen-space reflections.
            // The legacy path also draws transparent geometry before resolving.
            uint32_t msaaSamples    = 1u;
            [[nodiscard]] bool MsaaEnabled() const noexcept { return msaaSamples > 1u; }
            // Post-process AA: the tonemap pass writes "Tonemapped" in this format
            // (the one the tonemap pipeline was built for), the PostAA pass reads it
            // and writes the former tonemap target. With postAASmaa, SmaaEdgePass
            // (-> SmaaEdges, RG8) and SmaaWeightPass (-> SmaaWeights, RGBA8) run in
            // between and PostAA is SMAA's neighborhood blending; otherwise FXAA.
            bool   postAAEnabled = false;
            bool   postAASmaa    = false;
            Format postAAFormat  = Format::RGBA8_UNORM_SRGB;
            // Temporal AA: "TaaPass" resolves the finished scene colour with the
            // history of the view right before bloom and tonemapping.
            bool   taaEnabled = false;
            // Auto-exposure: the tonemap pass runs the "frame.auto_exposure" executor
            // (luminance histogram and adaptation, compute) before its render pass.
            bool   autoExposureEnabled = false;

            std::array<float, 4> clearColorValue = { 0.3f, 0.3f, 0.3f, 1.f };

            // Editor-Viewport: Tonemap schreibt in dieses Ziel (viewportWidth x viewportHeight),
            // der UI-Pass loescht den Backbuffer (backbufferWidth x backbufferHeight) und liest es.
            RenderTargetHandle sceneOutputRT;
            TextureHandle      sceneOutputTex;
            uint32_t backbufferWidth  = 0u;
            uint32_t backbufferHeight = 0u;

            [[nodiscard]] bool HasSceneOutput() const noexcept
            {
                return uiEnabled && (sceneOutputRT.IsValid() || sceneOutputTex.IsValid());
            }
            [[nodiscard]] uint32_t OutputWidth() const noexcept
            {
                return HasSceneOutput() && backbufferWidth > 0u ? backbufferWidth : viewportWidth;
            }
            [[nodiscard]] uint32_t OutputHeight() const noexcept
            {
                return HasSceneOutput() && backbufferHeight > 0u ? backbufferHeight : viewportHeight;
            }
        };

        static constexpr const char* kEditorSceneViewResource = "EditorSceneView";
        static constexpr const char* kHDRSceneColorMSResource = "HDRSceneColorMS";
        static constexpr const char* kOpaqueDepthResource    = "OpaqueDepth";
        static constexpr const char* kGpuCullPhase1Pass      = "GpuCullPhase1";
        static constexpr const char* kGpuCullPhase2Pass      = "GpuCullPhase2";
        static constexpr const char* kDepthPrepassLatePass   = "DepthPrepassLate";
        static constexpr const char* kGpuCullPhase1Executor  = "frame.gpu_cull_phase1";
        static constexpr const char* kGpuCullPhase2Executor  = "frame.gpu_cull_phase2";
        static constexpr const char* kDepthPrepassLateExecutor = "frame.depth_prepass_late";
        static constexpr const char* kGpuCullToken1Resource  = "GpuCullPhase1Token";
        static constexpr const char* kGpuCullToken2Resource  = "GpuCullPhase2Token";
        static constexpr const char* kSceneCompositeResource  = "GTAOComposite";
        static constexpr const char* kMsaaResolvePass         = "MsaaResolve";
        static constexpr const char* kMsaaResolveExecutor     = "MsaaResolve";

        [[nodiscard]] static FrameRecipe BuildRecipe(const BuildParams& p,
            const FrameRecipe* prePasses = nullptr,
            const FrameRecipe* postPasses = nullptr,
            const FrameRecipe* afterDepthPasses = nullptr,
            size_t beforeTransparentCount = 0u,
            const FrameRecipe* overlayPasses = nullptr)
        {
            FrameRecipe recipe{};
            AppendCoreResources(recipe, p);
            AppendOptionalResources(recipe, p);

            for (const FrameRecipe* contributor : {prePasses, afterDepthPasses, postPasses, overlayPasses})
            {
                if (contributor)
                    recipe.resources.insert(recipe.resources.end(),
                        contributor->resources.begin(), contributor->resources.end());
            }
            if (prePasses)
                recipe.passes.insert(recipe.passes.end(), prePasses->passes.begin(), prePasses->passes.end());
            AppendOpaqueSetup(recipe, p);
            if (afterDepthPasses)
                recipe.passes.insert(recipe.passes.end(), afterDepthPasses->passes.begin(),
                                     afterDepthPasses->passes.end());
            AppendOpaquePass(recipe, p, afterDepthPasses);
            for (const FrameRecipe* contributor : {prePasses, afterDepthPasses, postPasses})
            {
                if (contributor)
                    AttachSceneOutputs(recipe, contributor->sceneOutputs);
            }

            if (p.sceneCompositeEnabled && p.MsaaEnabled())
                AppendMsaaResolve(recipe, p);
            if (postPasses)
            {
                const auto end = postPasses->passes.begin() +
                    std::min(beforeTransparentCount, postPasses->passes.size());
                recipe.passes.insert(recipe.passes.end(), postPasses->passes.begin(), end);
            }
            AppendLateScenePasses(recipe, p);
            if (postPasses)
            {
                const auto begin = postPasses->passes.begin() +
                    std::min(beforeTransparentCount, postPasses->passes.size());
                recipe.passes.insert(recipe.passes.end(), begin, postPasses->passes.end());
            }
            AppendPostProcessStage(recipe, p, overlayPasses);
            return recipe;
        }

        static StandardFrameBuildResult Build(RenderGraph& rg,
            const BuildParams& p,
            const FramePipelineCallbacks& executors,
            const FrameRecipe* prePasses = nullptr,
            const FrameRecipe* postPasses = nullptr,
            const FrameRecipe* afterDepthPasses = nullptr,
            size_t beforeTransparentCount = 0u,
            const FrameRecipe* overlayPasses = nullptr)
        {
            const FrameRecipe recipe = BuildRecipe(p, prePasses, postPasses, afterDepthPasses,
                                                   beforeTransparentCount, overlayPasses);
            const FrameRecipeCompileParams params{ p.backbufferRT, p.backbufferTex };
            const auto materialized = FrameRecipeCompiler::Build(rg, params, recipe, executors);
            StandardFrameBuildResult result = AssembleResources(materialized);
            if (p.depthPrepassEnabled && afterDepthPasses)
            {
                for (const FrameRecipeOpaqueInput& input : afterDepthPasses->opaqueInputs)
                {
                    const auto it = materialized.find(input.resourceName);
                    if (it == materialized.end())
                    {
                        Debug::LogError("StandardFramePipeline: opaque input '%s' is not declared",
                                        input.resourceName.c_str());
                        continue;
                    }
                    result.opaqueInputs.push_back({ input.textureSlot, it->second });
                }
            }

            Debug::LogVerbose("StandardFramePipeline: recipe built - "
                "shadow=%d shadowRead=%d transparent=%d particles=%d debugDraw=%d bloom=%d ui=%d passes=%zu res=%zu",
                p.shadowEnabled, p.shadowReadEnabled,
                p.transparentEnabled, p.particlesEnabled, p.debugDrawEnabled, p.bloomEnabled,
                p.uiEnabled, recipe.passes.size(), recipe.resources.size());
            return result;
        }

        // Opaque scene pass writes these as extra colour targets (MRT) behind
        // the scene colour; cleared every frame, independent of the sky.
        static void AttachSceneOutputs(FrameRecipe& opaqueRecipe,
                                       const std::vector<FrameRecipeSceneOutput>& outputs)
        {
            if (outputs.empty())
                return;
            const std::string opaqueName(StandardFramePassNames::Name(StandardFramePassID::MainOpaque));
            for (FrameRecipePassDesc& pass : opaqueRecipe.passes)
            {
                if (pass.name != opaqueName)
                    continue;
                for (const FrameRecipeSceneOutput& output : outputs)
                {
                    if (pass.renderPass.extraColorTargets.size() >= kMaxExtraColorTargets)
                    {
                        Debug::LogError("StandardFramePipeline: too many opaque scene outputs, '%s' dropped",
                                        output.resourceName.c_str());
                        break;
                    }
                    pass.accesses.push_back(FrameRecipeResourceAccess{
                        output.resourceName, FrameRecipeAccessKind::WriteRenderTarget });
                    pass.renderPass.extraColorTargets.push_back({ output.resourceName, output.clearColorValue });
                }
                pass.renderPass.clearExtraColors = true;
            }
        }

    private:
        [[nodiscard]] static StandardFrameBuildResult AssembleResources(
            const std::unordered_map<std::string, rendergraph::RGResourceID>& mat)
        {
            const auto lookup = [&](std::string_view name) -> rendergraph::RGResourceID {
                const auto it = mat.find(std::string(name));
                return it != mat.end() ? it->second : rendergraph::RG_INVALID_RESOURCE;
            };

            StandardFrameBuildResult res{};
            res.backbuffer     = lookup(StandardFrameResources::Backbuffer);
            res.shadowMap      = lookup(StandardFrameResources::ShadowMap);
            res.hdrSceneColor  = lookup(StandardFrameResources::HDRSceneColor);
            res.gtaoComposite  = lookup(kSceneCompositeResource);
            res.bloomInput     = res.gtaoComposite != rendergraph::RG_INVALID_RESOURCE
                ? res.gtaoComposite : res.hdrSceneColor;
            res.bloomExtracted = lookup(StandardFrameResources::BloomExtracted);
            res.bloomBlurH     = lookup(StandardFrameResources::BloomBlurH);
            res.bloomBlurV     = lookup(StandardFrameResources::BloomBlurV);
            res.tonemapped     = lookup(StandardFrameResources::Tonemapped);
            res.smaaEdges      = lookup(StandardFrameResources::SmaaEdges);
            res.smaaWeights    = lookup(StandardFrameResources::SmaaWeights);
            return res;
        }

        [[nodiscard]] static FrameRecipeResourceDesc MakeResource(StandardFrameResourceID id,
            bool importedBackbuffer,
            uint32_t width,
            uint32_t height,
            Format format,
            RGResourceKind kind)
        {
            return FrameRecipeResourceDesc{
                std::string(StandardFrameResources::Name(id)),
                importedBackbuffer,
                width,
                height,
                format,
                kind
            };
        }

        [[nodiscard]] static FrameRecipePassDesc MakePass(StandardFramePassID passId,
            StandardFrameExecutorID executorId)
        {
            FrameRecipePassDesc pass{};
            pass.name         = std::string(StandardFramePassNames::Name(passId));
            pass.executorName = std::string(StandardFrameExecutors::Name(executorId));
            return pass;
        }

        static void AddAccess(FrameRecipePassDesc& pass,
            StandardFrameResourceID resourceId,
            FrameRecipeAccessKind access)
        {
            pass.accesses.push_back(FrameRecipeResourceAccess{
                std::string(StandardFrameResources::Name(resourceId)),
                access
            });
        }

        // Scene colour target of Sky/Opaque/Transparent: multisampled when MSAA is on.
        [[nodiscard]] static std::string SceneTargetName(const BuildParams& p)
        {
            return p.MsaaEnabled() ? std::string(kHDRSceneColorMSResource)
                                   : std::string(StandardFrameResources::Name(StandardFrameResourceID::HDRSceneColor));
        }

        static void UseSceneTarget(FrameRecipePassDesc& pass, const BuildParams& p)
        {
            if (!p.MsaaEnabled())
                return;
            const std::string single(StandardFrameResources::Name(StandardFrameResourceID::HDRSceneColor));
            for (FrameRecipeResourceAccess& access : pass.accesses)
                if (access.resourceName == single)
                    access.resourceName = kHDRSceneColorMSResource;
            if (pass.renderPass.targetResourceName == single)
                pass.renderPass.targetResourceName = kHDRSceneColorMSResource;
        }

        static void AppendMsaaResolve(FrameRecipe& recipe, const BuildParams& p)
        {
            FrameRecipePassDesc resolve{};
            resolve.name         = kMsaaResolvePass;
            resolve.executorName = kMsaaResolveExecutor;
            resolve.accesses.push_back(FrameRecipeResourceAccess{ kHDRSceneColorMSResource, FrameRecipeAccessKind::ReadTexture });
            AddAccess(resolve, StandardFrameResourceID::HDRSceneColor, FrameRecipeAccessKind::WriteRenderTarget);
            // No graph-managed render pass: the executor first moves the MS depth
            // to a shader-readable state (barriers are not allowed inside a Vulkan
            // render pass instance) and then opens the render pass itself.
            (void)p;
            recipe.passes.push_back(std::move(resolve));
        }

        static void ConfigureRenderPass(FrameRecipePassDesc& pass,
            StandardFrameResourceID targetId,
            uint32_t width,
            uint32_t height,
            bool clearColor = false,
            bool clearDepth = false,
            std::array<float, 4> clearColorValue = { 0.f, 0.f, 0.f, 0.f })
        {
            pass.renderPass.enabled            = true;
            pass.renderPass.targetResourceName = std::string(StandardFrameResources::Name(targetId));
            pass.renderPass.viewportWidth      = width;
            pass.renderPass.viewportHeight     = height;
            pass.renderPass.clearColor         = clearColor;
            pass.renderPass.clearDepth         = clearDepth;
            pass.renderPass.clearColorValue    = clearColorValue;
        }

        static void AppendCoreResources(FrameRecipe& recipe, const BuildParams& p)
        {
            recipe.resources.push_back(MakeResource(StandardFrameResourceID::Backbuffer,
                true, p.OutputWidth(), p.OutputHeight(), Format::RGBA8_UNORM_SRGB, RGResourceKind::Backbuffer));
            recipe.resources.push_back(MakeResource(StandardFrameResourceID::HDRSceneColor,
                false, p.viewportWidth, p.viewportHeight, Format::RGBA16_FLOAT, RGResourceKind::RenderTarget));
            if (p.MsaaEnabled())
            {
                FrameRecipeResourceDesc ms{};
                ms.name        = kHDRSceneColorMSResource;
                ms.width       = p.viewportWidth;
                ms.height      = p.viewportHeight;
                ms.format      = Format::RGBA16_FLOAT;
                ms.kind        = RGResourceKind::RenderTarget;   // with D24S8 depth, same samples
                ms.sampleCount = p.msaaSamples;
                recipe.resources.push_back(std::move(ms));
            }
            if (p.depthPrepassEnabled)
            {
                FrameRecipeResourceDesc depth{};
                depth.name = kOpaqueDepthResource;
                depth.depthAttachmentOf = p.MsaaEnabled()
                    ? kHDRSceneColorMSResource : StandardFrameResources::HDRSceneColor;
                recipe.resources.push_back(std::move(depth));
            }
            if (p.HasSceneOutput())
            {
                FrameRecipeResourceDesc sceneView{};
                sceneView.name                 = kEditorSceneViewResource;
                sceneView.width                = p.viewportWidth;
                sceneView.height               = p.viewportHeight;
                sceneView.format               = Format::RGBA8_UNORM_SRGB;
                sceneView.kind                 = RGResourceKind::RenderTarget;
                sceneView.importedRenderTarget = p.sceneOutputRT;
                sceneView.importedTexture      = p.sceneOutputTex;
                recipe.resources.push_back(std::move(sceneView));
            }
        }

        static void AppendOptionalResources(FrameRecipe& recipe, const BuildParams& p)
        {
            if (p.shadowEnabled)
            {
                recipe.resources.push_back(MakeResource(StandardFrameResourceID::ShadowMap,
                    false, p.shadowMapSize, p.shadowMapSize, Format::D32_FLOAT, RGResourceKind::ShadowMap));
            }

            if (p.bloomEnabled)
            {
                recipe.resources.push_back(MakeResource(StandardFrameResourceID::BloomExtracted, false, p.bloomWidth,      p.bloomHeight,      Format::RGBA16_FLOAT,       RGResourceKind::ColorTexture));
                recipe.resources.push_back(MakeResource(StandardFrameResourceID::BloomBlurH,     false, p.bloomWidth,      p.bloomHeight,      Format::RGBA16_FLOAT,       RGResourceKind::ColorTexture));
                recipe.resources.push_back(MakeResource(StandardFrameResourceID::BloomBlurV,     false, p.bloomWidth,      p.bloomHeight,      Format::RGBA16_FLOAT,       RGResourceKind::ColorTexture));
            }

            if (p.postAAEnabled)
            {
                recipe.resources.push_back(MakeResource(StandardFrameResourceID::Tonemapped,
                    false, p.viewportWidth, p.viewportHeight, p.postAAFormat, RGResourceKind::ColorTexture));
                if (p.postAASmaa)
                {
                    recipe.resources.push_back(MakeResource(StandardFrameResourceID::SmaaEdges,
                        false, p.viewportWidth, p.viewportHeight, Format::RG8_UNORM, RGResourceKind::ColorTexture));
                    recipe.resources.push_back(MakeResource(StandardFrameResourceID::SmaaWeights,
                        false, p.viewportWidth, p.viewportHeight, Format::RGBA8_UNORM, RGResourceKind::ColorTexture));
                }
            }

            // UIOverlay: kein separater Puffer noetig. UI-Pass schreibt direkt auf Backbuffer.
        }

        static void AppendOpaqueSetup(FrameRecipe& recipe, const BuildParams& p)
        {
            if (p.shadowEnabled)
            {
                FrameRecipePassDesc shadow = MakePass(StandardFramePassID::Shadow, StandardFrameExecutorID::Shadow);
                AddAccess(shadow, StandardFrameResourceID::ShadowMap, FrameRecipeAccessKind::WriteDepthStencil);
                ConfigureRenderPass(shadow, StandardFrameResourceID::ShadowMap, p.shadowMapSize, p.shadowMapSize, false, true);
                shadow.renderPass.reversedZ = false; // shadow maps keep normal depth
                recipe.passes.push_back(std::move(shadow));
            }

            if (p.skyEnabled)
            {
                FrameRecipePassDesc sky = MakePass(StandardFramePassID::Sky, StandardFrameExecutorID::Sky);
                AddAccess(sky, StandardFrameResourceID::HDRSceneColor, FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(sky, StandardFrameResourceID::HDRSceneColor,
                    p.viewportWidth, p.viewportHeight, true, false, p.clearColorValue);
                UseSceneTarget(sky, p);
                recipe.passes.push_back(std::move(sky));
            }

            if (p.depthPrepassEnabled)
            {
                const bool occlusion = p.gpuOcclusionEnabled;
                if (occlusion)
                {
                    // Compute only; the 1x1 tokens order the passes.
                    for (const char* token : { kGpuCullToken1Resource, kGpuCullToken2Resource })
                    {
                        FrameRecipeResourceDesc r{};
                        r.name = token;
                        r.width = 1u;
                        r.height = 1u;
                        r.format = Format::R8_UNORM;
                        r.kind = RGResourceKind::ColorTexture;
                        recipe.resources.push_back(std::move(r));
                    }
                    FrameRecipePassDesc phase1{};
                    phase1.name = kGpuCullPhase1Pass;
                    phase1.executorName = kGpuCullPhase1Executor;
                    phase1.accesses.push_back({kGpuCullToken1Resource, FrameRecipeAccessKind::WriteRenderTarget});
                    phase1.renderPass.enabled = false;
                    recipe.passes.push_back(std::move(phase1));
                }

                auto depth = MakePass(StandardFramePassID::DepthPrepass, StandardFrameExecutorID::DepthPrepass);
                depth.accesses.push_back({kOpaqueDepthResource, FrameRecipeAccessKind::WriteDepthStencil});
                if (occlusion)
                    depth.accesses.push_back({kGpuCullToken1Resource, FrameRecipeAccessKind::ReadTexture});
                ConfigureRenderPass(depth, StandardFrameResourceID::HDRSceneColor,
                    p.viewportWidth, p.viewportHeight, false, true);
                depth.renderPass.depthOnly = true;
                UseSceneTarget(depth, p);
                recipe.passes.push_back(std::move(depth));

                if (occlusion)
                {
                    FrameRecipePassDesc phase2{};
                    phase2.name = kGpuCullPhase2Pass;
                    phase2.executorName = kGpuCullPhase2Executor;
                    // Declared as a write: the late prepass writes the depth again and
                    // the graph allows no write after a read. The executor makes the
                    // depth readable for the pyramid and returns it to DepthWrite.
                    phase2.accesses.push_back({kOpaqueDepthResource, FrameRecipeAccessKind::WriteDepthStencil});
                    phase2.accesses.push_back({kGpuCullToken2Resource, FrameRecipeAccessKind::WriteRenderTarget});
                    phase2.renderPass.enabled = false;
                    recipe.passes.push_back(std::move(phase2));

                    FrameRecipePassDesc late{};
                    late.name = kDepthPrepassLatePass;
                    late.executorName = kDepthPrepassLateExecutor;
                    late.accesses.push_back({kOpaqueDepthResource, FrameRecipeAccessKind::WriteDepthStencil});
                    late.accesses.push_back({kGpuCullToken2Resource, FrameRecipeAccessKind::ReadTexture});
                    ConfigureRenderPass(late, StandardFrameResourceID::HDRSceneColor,
                        p.viewportWidth, p.viewportHeight, false, false);
                    late.renderPass.depthOnly = true;
                    UseSceneTarget(late, p);
                    recipe.passes.push_back(std::move(late));
                }
            }
        }

        static void AppendOpaquePass(FrameRecipe& recipe, const BuildParams& p,
                                     const FrameRecipe* afterDepthPasses)
        {
            FrameRecipePassDesc opaque = MakePass(StandardFramePassID::MainOpaque, StandardFrameExecutorID::Opaque);
            AddAccess(opaque, StandardFrameResourceID::HDRSceneColor, FrameRecipeAccessKind::WriteRenderTarget);
            if (p.shadowEnabled || p.shadowReadEnabled)
                AddAccess(opaque, StandardFrameResourceID::ShadowMap, FrameRecipeAccessKind::ReadDepthStencil);
            ConfigureRenderPass(opaque, StandardFrameResourceID::HDRSceneColor,
                p.viewportWidth, p.viewportHeight, !p.skyEnabled, !p.depthPrepassEnabled, p.clearColorValue);
            if (p.depthPrepassEnabled)
            {
                opaque.accesses.push_back({kOpaqueDepthResource, FrameRecipeAccessKind::ReadDepthStencil});
                if (afterDepthPasses)
                    for (const FrameRecipeOpaqueInput& input : afterDepthPasses->opaqueInputs)
                        opaque.accesses.push_back({input.resourceName, FrameRecipeAccessKind::ReadTexture});
                opaque.renderPass.readOnlyDepth = true;
            }
            UseSceneTarget(opaque, p);
            recipe.passes.push_back(std::move(opaque));
        }

        static void UseCompositeTarget(FrameRecipePassDesc& pass)
        {
            for (auto& access : pass.accesses)
                if (access.resourceName == StandardFrameResources::HDRSceneColor &&
                    access.access == FrameRecipeAccessKind::WriteRenderTarget)
                    access.resourceName = kSceneCompositeResource;
            pass.renderPass.targetResourceName = kSceneCompositeResource;
            pass.renderPass.depthTargetResourceName = StandardFrameResources::HDRSceneColor;
        }

        static void AppendLateScenePasses(FrameRecipe& recipe, const BuildParams& p)
        {
            if (p.transparentEnabled)
            {
                FrameRecipePassDesc transparent = MakePass(StandardFramePassID::Transparent, StandardFrameExecutorID::Transparent);
                AddAccess(transparent, StandardFrameResourceID::HDRSceneColor, FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(transparent, StandardFrameResourceID::HDRSceneColor, p.viewportWidth, p.viewportHeight);
                if (p.sceneCompositeEnabled)
                    UseCompositeTarget(transparent);
                else
                    UseSceneTarget(transparent, p);
                recipe.passes.push_back(std::move(transparent));
            }

            // Particles, DebugDraw and every later pass work on the resolved
            // single-sample HDRSceneColor (and its resolved depth).
            if (!p.sceneCompositeEnabled && p.MsaaEnabled())
                AppendMsaaResolve(recipe, p);

            if (p.particlesEnabled)
            {
                FrameRecipePassDesc particles = MakePass(StandardFramePassID::Particles, StandardFrameExecutorID::Particles);
                AddAccess(particles, StandardFrameResourceID::HDRSceneColor, FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(particles, StandardFrameResourceID::HDRSceneColor, p.viewportWidth, p.viewportHeight);
                if (p.sceneCompositeEnabled)
                    UseCompositeTarget(particles);
                recipe.passes.push_back(std::move(particles));
            }

            if (p.debugDrawEnabled)
            {
                FrameRecipePassDesc debugDraw = MakePass(StandardFramePassID::DebugDraw, StandardFrameExecutorID::DebugDraw);
                AddAccess(debugDraw, StandardFrameResourceID::HDRSceneColor, FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(debugDraw, StandardFrameResourceID::HDRSceneColor, p.viewportWidth, p.viewportHeight);
                if (p.sceneCompositeEnabled)
                    UseCompositeTarget(debugDraw);
                recipe.passes.push_back(std::move(debugDraw));
            }
        }

        // Post-Process-Stufe: Bloom → Tonemap → UI → Present
        // Muss immer NACH der Opaque-Stufe und NACH AfterOpaque-Contributors stehen,
        // damit der RenderGraph keine Zyklen erzeugt (kein "future writer"-Problem).
        static void AppendPostProcessStage(FrameRecipe& recipe, const BuildParams& p,
                                           const FrameRecipe* overlayPasses)
        {
            if (p.taaEnabled)
            {
                // Declared as writer of the scene colour only: the executor
                // reads it into its history first (own barriers and render
                // passes) and then writes the result back.
                FrameRecipePassDesc taa = MakePass(StandardFramePassID::Taa, StandardFrameExecutorID::Taa);
                taa.accesses.push_back({
                    p.sceneCompositeEnabled ? kSceneCompositeResource : std::string(StandardFrameResources::HDRSceneColor),
                    FrameRecipeAccessKind::WriteRenderTarget});
                if (p.sceneCompositeEnabled)   // reads the depth of HDRSceneColor
                    taa.keepAlive.push_back(std::string(StandardFrameResources::HDRSceneColor));
                recipe.passes.push_back(std::move(taa));
            }

            if (p.bloomEnabled)
            {
                FrameRecipePassDesc bloomExtract = MakePass(StandardFramePassID::BloomExtract, StandardFrameExecutorID::BloomExtract);
                bloomExtract.accesses.push_back({
                    p.sceneCompositeEnabled ? kSceneCompositeResource : std::string(StandardFrameResources::HDRSceneColor),
                    FrameRecipeAccessKind::ReadTexture});
                AddAccess(bloomExtract, StandardFrameResourceID::BloomExtracted, FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(bloomExtract, StandardFrameResourceID::BloomExtracted, p.bloomWidth, p.bloomHeight, true, false);
                recipe.passes.push_back(std::move(bloomExtract));

                FrameRecipePassDesc bloomBlurH = MakePass(StandardFramePassID::BloomBlurH, StandardFrameExecutorID::BloomBlurH);
                AddAccess(bloomBlurH, StandardFrameResourceID::BloomExtracted, FrameRecipeAccessKind::ReadTexture);
                AddAccess(bloomBlurH, StandardFrameResourceID::BloomBlurH,     FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(bloomBlurH, StandardFrameResourceID::BloomBlurH, p.bloomWidth, p.bloomHeight, true, false);
                recipe.passes.push_back(std::move(bloomBlurH));

                FrameRecipePassDesc bloomBlurV = MakePass(StandardFramePassID::BloomBlurV, StandardFrameExecutorID::BloomBlurV);
                AddAccess(bloomBlurV, StandardFrameResourceID::BloomBlurH, FrameRecipeAccessKind::ReadTexture);
                AddAccess(bloomBlurV, StandardFrameResourceID::BloomBlurV, FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(bloomBlurV, StandardFrameResourceID::BloomBlurV, p.bloomWidth, p.bloomHeight, true, false);
                recipe.passes.push_back(std::move(bloomBlurV));
            }

            FrameRecipePassDesc tonemap = MakePass(StandardFramePassID::Tonemap, StandardFrameExecutorID::Tonemap);
            if (p.sceneCompositeEnabled)
            {
                tonemap.accesses.push_back({kSceneCompositeResource, FrameRecipeAccessKind::ReadTexture});
            }
            else
            {
                AddAccess(tonemap, StandardFrameResourceID::HDRSceneColor, FrameRecipeAccessKind::ReadTexture);
            }
            if (p.bloomEnabled)
                AddAccess(tonemap, StandardFrameResourceID::BloomBlurV,  FrameRecipeAccessKind::ReadTexture);
            if (p.autoExposureEnabled)
                tonemap.preRenderPassExecutorName = std::string(StandardFrameExecutors::AutoExposure);

            // The last scene pass (tonemap, or PostAA behind it) writes the view output.
            const auto writeSceneOutput = [&p](FrameRecipePassDesc& pass, bool clearColor = true)
            {
                if (p.HasSceneOutput())
                {
                    pass.accesses.push_back(FrameRecipeResourceAccess{
                        kEditorSceneViewResource, FrameRecipeAccessKind::WriteRenderTarget });
                    pass.renderPass.enabled            = true;
                    pass.renderPass.targetResourceName = kEditorSceneViewResource;
                    pass.renderPass.viewportWidth      = p.viewportWidth;
                    pass.renderPass.viewportHeight     = p.viewportHeight;
                    pass.renderPass.clearColor         = clearColor;
                    pass.renderPass.clearDepth         = false;
                }
                else
                {
                    AddAccess(pass, StandardFrameResourceID::Backbuffer, FrameRecipeAccessKind::WriteRenderTarget);
                    ConfigureRenderPass(pass, StandardFrameResourceID::Backbuffer, p.viewportWidth, p.viewportHeight, clearColor, false);
                }
            };
            if (p.postAAEnabled)
            {
                AddAccess(tonemap, StandardFrameResourceID::Tonemapped, FrameRecipeAccessKind::WriteRenderTarget);
                ConfigureRenderPass(tonemap, StandardFrameResourceID::Tonemapped, p.viewportWidth, p.viewportHeight, false, false);
                recipe.passes.push_back(std::move(tonemap));

                FrameRecipePassDesc postAA = MakePass(StandardFramePassID::PostAA, StandardFrameExecutorID::PostAA);
                AddAccess(postAA, StandardFrameResourceID::Tonemapped, FrameRecipeAccessKind::ReadTexture);
                if (p.postAASmaa)
                {
                    // Both SMAA targets are cleared to 0: the edge pass discards
                    // pixels without an edge, and 0 weights mean "keep the pixel".
                    FrameRecipePassDesc edges = MakePass(StandardFramePassID::SmaaEdges, StandardFrameExecutorID::SmaaEdges);
                    AddAccess(edges, StandardFrameResourceID::Tonemapped, FrameRecipeAccessKind::ReadTexture);
                    AddAccess(edges, StandardFrameResourceID::SmaaEdges, FrameRecipeAccessKind::WriteRenderTarget);
                    ConfigureRenderPass(edges, StandardFrameResourceID::SmaaEdges, p.viewportWidth, p.viewportHeight, true, false);
                    recipe.passes.push_back(std::move(edges));

                    FrameRecipePassDesc weights = MakePass(StandardFramePassID::SmaaWeights, StandardFrameExecutorID::SmaaWeights);
                    AddAccess(weights, StandardFrameResourceID::SmaaEdges, FrameRecipeAccessKind::ReadTexture);
                    AddAccess(weights, StandardFrameResourceID::SmaaWeights, FrameRecipeAccessKind::WriteRenderTarget);
                    ConfigureRenderPass(weights, StandardFrameResourceID::SmaaWeights, p.viewportWidth, p.viewportHeight, true, false);
                    recipe.passes.push_back(std::move(weights));

                    AddAccess(postAA, StandardFrameResourceID::SmaaWeights, FrameRecipeAccessKind::ReadTexture);
                }
                writeSceneOutput(postAA);
                recipe.passes.push_back(std::move(postAA));
            }
            else
            {
                writeSceneOutput(tonemap);
                recipe.passes.push_back(std::move(tonemap));
            }

            if (p.gameUiEnabled)
            {
                FrameRecipePassDesc gameUi = MakePass(StandardFramePassID::GameUI, StandardFrameExecutorID::GameUI);
                writeSceneOutput(gameUi, false);
                recipe.passes.push_back(std::move(gameUi));
            }

            if (overlayPasses)
                recipe.passes.insert(recipe.passes.end(), overlayPasses->passes.begin(), overlayPasses->passes.end());

            if (p.uiEnabled)
            {
                FrameRecipePassDesc ui = MakePass(StandardFramePassID::UI, StandardFrameExecutorID::UI);
                if (p.beforeUiEnabled)
                    ui.preRenderPassExecutorName = std::string(StandardFrameExecutors::BeforeUI);
                if (p.HasSceneOutput())
                {
                    // Szene liegt im eigenen Ziel: UI loescht den Backbuffer und zeigt das Ziel als Textur.
                    ui.accesses.push_back(FrameRecipeResourceAccess{
                        kEditorSceneViewResource, FrameRecipeAccessKind::ReadTexture });
                    AddAccess(ui, StandardFrameResourceID::Backbuffer, FrameRecipeAccessKind::WriteRenderTarget);
                    ConfigureRenderPass(ui, StandardFrameResourceID::Backbuffer, p.OutputWidth(), p.OutputHeight(), true, false);
                    ui.renderPass.clearColorValue = { 0.06f, 0.07f, 0.09f, 1.f };
                }
                else
                {
                    // UI rendert direkt auf Backbuffer (no-clear, kein separates UIOverlay).
                    AddAccess(ui, StandardFrameResourceID::Backbuffer, FrameRecipeAccessKind::WriteRenderTarget);
                    ConfigureRenderPass(ui, StandardFrameResourceID::Backbuffer, p.viewportWidth, p.viewportHeight, false, false);
                }
                recipe.passes.push_back(std::move(ui));
            }

            if (p.presentEnabled)
            {
                FrameRecipePassDesc present = MakePass(StandardFramePassID::Present, StandardFrameExecutorID::Present);
                AddAccess(present, StandardFrameResourceID::Backbuffer, FrameRecipeAccessKind::Present);
                recipe.passes.push_back(std::move(present));
            }
            else
            {
                FrameRecipePassDesc ready = MakePass(StandardFramePassID::Present, StandardFrameExecutorID::Present);
                ready.name = "BackbufferShaderRead";
                AddAccess(ready, StandardFrameResourceID::Backbuffer, FrameRecipeAccessKind::ReadTexture);
                recipe.passes.push_back(std::move(ready));
            }
        }

    };

} // namespace engine::renderer
