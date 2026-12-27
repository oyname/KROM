#pragma once
#include "Scene.hpp"
#include "rendergraph/RenderGraph.hpp"

namespace kromgpu
{
struct WebLightingSettings
{
    bool farShadows{}, autoExposure{};
    engine::math::Vec4 ssr{1.f, .6f, 30.f, .3f};
    engine::math::Vec4 adaptation{};
};
class QualityPipeline
{
public:
    virtual ~QualityPipeline() = default;
    virtual bool Prepare(const SceneInputs &, const engine::renderer::RenderView &) = 0;
    virtual uint64_t Structure() const = 0;
    virtual void Build(engine::rendergraph::RenderGraph &, uint32_t output) = 0;
};
std::unique_ptr<QualityPipeline> CreateQuality(engine::renderer::IDevice &);
}
