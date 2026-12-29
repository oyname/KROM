#pragma once

#include "collision/SceneBvh.hpp"
#include "jobs/JobSystem.hpp"

namespace engine::renderer::addons::scene_bvh {

// Called between scene.Update and upload, with exclusive access to this scene.
// WideTlasNodes writes the top-level cache. WideInstances also refreshes the
// BLAS offsets, so those two caches must stay on the same worker. Both jobs
// only read the source geometry. All device calls stay on the render thread.
template<class PrepareInstances>
inline bool PrepareWideBvh(const collision::SceneBvh& scene, collision::SceneBvh::WideUpdate policy,
                           jobs::JobSystem& pool, PrepareInstances&& prepareInstances)
{
    const auto result = pool.ParallelFor(2u, [&](size_t begin, size_t end)
    {
        for (size_t job = begin; job < end; ++job)
        {
            if (job == 0u)
                (void)scene.WideTlasNodes(policy);
            else
                prepareInstances(scene.WideInstances());
        }
    }, 1u);
    return result.Succeeded();
}

} // namespace engine::renderer::addons::scene_bvh
