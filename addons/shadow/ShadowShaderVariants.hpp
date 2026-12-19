#pragma once
#include "renderer/ShaderRuntime.hpp"

namespace engine::addons::shadow {

// Per renderer, reset by the constants contributor for each view. The mask
// only becomes available after its draw (or the denoiser resolve) succeeds.
class ShadowShaderVariants final : public renderer::IShaderVariantContributor
{
    using Flag = renderer::ShaderVariantFlag;
    using Pass = renderer::SceneVariantPass;

public:
    bool pcss = false;
    bool ray = false;
    bool mask = false;
    bool partial = false;
    bool unmaskedRay = false;
    bool unmaskedPcss = false;

    void SetMask(bool enabled, bool subset = false, bool trace = false, bool filter = false) noexcept
    {
        mask = enabled;
        partial = mask && subset;
        unmaskedRay = partial && trace;
        unmaskedPcss = partial && filter;
    }

    uint32_t Key(Pass pass) const noexcept override
    {
        const bool opaque = pass == Pass::Opaque;
        return (pcss ? 1u : 0u) | (opaque && mask ? 2u : 0u) |
               (pass != Pass::Other && ray ? 4u : 0u) | (opaque && partial ? 8u : 0u) |
               (opaque && unmaskedRay ? 16u : 0u) | (opaque && unmaskedPcss ? 32u : 0u);
    }

    Flag Supported(const assets::AssetRegistry* registry, ShaderHandle shader, Flag requested) const override
    {
        if (!registry || !shader.IsValid() || requested == Flag::None)
            return Flag::None;
        const auto* asset = registry->shaders.Get(shader);
        if (!asset || asset->sourceLanguage != assets::ShaderSourceLanguage::HLSL)
            return Flag::None;
        const auto& text = asset->sourceCode;
        Flag out = Flag::None;
        if (HasFlag(requested, Flag::ShadowMask) && text.find("KROM_SHADOW_MASK") != std::string::npos)
            out = out | Flag::ShadowMask | (requested & Flag::ShadowMaskPartial);
        if (HasFlag(requested, Flag::ShadowPcss) && text.find("KROM_SHADOW_PCSS") != std::string::npos)
            out = out | Flag::ShadowPcss;
        if (HasFlag(requested, Flag::ShadowRay) && text.find("KROM_SHADOW_RAY") != std::string::npos)
            out = out | Flag::ShadowRay;
        return out;
    }

    renderer::ShaderVariantCandidates Candidates(const assets::AssetRegistry* assets, ShaderHandle shader,
                                                  Pass pass) const override
    {
        renderer::ShaderVariantCandidates result;
        if (mask && pass == Pass::Opaque)
        {
            const Flag masked = Supported(assets, shader, Flag::ShadowMask |
                (partial ? Flag::ShadowMaskPartial : Flag::None) |
                (unmaskedRay ? Flag::ShadowRay : Flag::None) |
                (unmaskedPcss ? Flag::ShadowPcss : Flag::None));
            if (HasFlag(masked, Flag::ShadowMask))
                result.Add(masked);
        }
        // Transparent fragments and shaders without mask support shade directly.
        result.Add(Supported(assets, shader, (pcss ? Flag::ShadowPcss : Flag::None) |
                             (ray && pass != Pass::Other ? Flag::ShadowRay : Flag::None)));
        return result;
    }
};

} // namespace engine::addons::shadow
