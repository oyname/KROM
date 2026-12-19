#pragma once
// Names shared by pipelines and pass contributors. The recipe and pass order
// belong to each pipeline. Preserve existing callback and graph resource IDs.
#include <cstdint>
#include <string_view>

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

        inline constexpr const char* OpaqueDepth = "OpaqueDepth";
        inline constexpr const char* SceneComposite = "GTAOComposite";
    } // namespace StandardFrameResources

} // namespace engine::renderer
