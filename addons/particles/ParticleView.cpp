#include "addons/particles/ParticleView.hpp"

#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"

#include <utility>

namespace engine::particles {

void ParticleView::SetTextureLoader(ParticleTextureLoader loader)
{
    m_renderer.SetTextureLoader(std::move(loader));
}

void ParticleView::UseAssetTextures(const std::unique_ptr<assets::AssetPipeline>& pipeline,
                                    const assets::AssetRegistry& registry)
{
    m_renderer.SetTextureLoader([&pipeline, &registry](const std::string& path, ParticleImage& image) {
        return pipeline && LoadParticleImage(*pipeline, registry, path, image);
    });
    m_renderer.SetMaterialSource(MakeAssetMaterialSource(pipeline, registry));
}

bool ParticleView::Submit(const ParticleSystem& system, const renderer::RenderView& view,
                          renderer::IDevice* device, renderer::FramePipelineCallbacks& callbacks)
{
    const ParticleFrustum frustum = ParticleFrustum::From(view.projection * view.view, &m_renderer);
    system.CollectBillboards(view.cameraPosition, m_alpha, m_additive, &frustum);
    if (m_alpha.empty() && m_additive.empty())
        return false;

    const math::Mat4 clipAdjustment = device ? device->GetClipSpaceAdjustment() : math::Mat4::Identity();
    const math::Mat4 projection = clipAdjustment * view.projection;
    m_renderer.SetCamera(projection * view.view, view.view, projection);
    m_renderer.Submit(m_alpha, m_additive);
    // Create textures outside the render pass.
    if (device)
        m_renderer.Prepare(*device);
    AddParticleCallback(callbacks, m_renderer);
    return true;
}

} // namespace engine::particles
