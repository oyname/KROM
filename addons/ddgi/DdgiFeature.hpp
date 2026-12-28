#pragma once
#include "renderer/RenderFeatureInterfaces.hpp"
#include <memory>

namespace engine::renderer::addons {
namespace surface_cache { struct SurfaceCacheGpuResources; }
namespace ddgi {
std::unique_ptr<IEngineFeature> CreateDdgiFeature(
    const std::shared_ptr<surface_cache::SurfaceCacheGpuResources>& cache);
}
}
