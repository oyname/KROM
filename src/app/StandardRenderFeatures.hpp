#pragma once
// Composition belongs to the hosts. Editor overlays and project settings stay
// in their respective hosts, while shared GPU resources are wired here once.
#include "addons/contact_shadow/ContactShadowFeature.hpp"
#include "addons/forward/ForwardFeature.hpp"
#include "addons/gtao/GtaoFeature.hpp"
#include "addons/lighting/LightingFeature.hpp"
#include "addons/mesh_renderer/MeshRendererFeature.hpp"
#include "addons/probes/ProbeFeature.hpp"
#include "addons/radiance_cascades/RadianceCascadesFeature.hpp"
#include "addons/shadow/ShadowFeature.hpp"
#include "addons/ssr/SsrFeature.hpp"
#include "addons/hiz/HiZFeature.hpp"
#include "addons/surface_cache/SurfaceCacheFeature.hpp"
#include "addons/scene_bvh/SceneBvhFeature.hpp"
#include "renderer/RenderSystem.hpp"

namespace engine::app {

struct StandardRenderResources
{
    std::shared_ptr<renderer::addons::scene_bvh::SceneBvhResources>& scene;
    std::shared_ptr<renderer::addons::gtao::GtaoGpuResources>& gtao;
    std::shared_ptr<renderer::addons::contact_shadow::ContactShadowGpuResources>& contacts;
    std::shared_ptr<renderer::addons::surface_cache::SurfaceCacheGpuResources>& cache;
    std::shared_ptr<renderer::addons::radiance_cascades::RadianceCascadesResources>& cascades;
    std::shared_ptr<renderer::addons::hiz::HiZResources>& hiz;
    std::shared_ptr<renderer::addons::ssr::SsrGpuResources>& ssr;
    std::shared_ptr<addons::probes::ProbeRuntime>& probes;
};

inline bool RegisterStandardRenderFeatures(renderer::RenderSystem& system,
                                           renderer::addons::forward::ForwardFeatureConfig forward,
                                           addons::shadow::ShadowFeatureConfig shadow,
                                           StandardRenderResources resources,
                                           bool gtao, bool contacts, bool gi)
{
    namespace features = renderer::addons;
#ifndef KROM_NO_SCENE_BVH
    resources.scene = std::make_shared<features::scene_bvh::SceneBvhResources>();
    shadow.sceneBvh = resources.scene;
#endif
#ifndef KROM_NO_HIZ
    if (!resources.hiz)
        resources.hiz = std::make_shared<features::hiz::HiZResources>();
    forward.hizResources = resources.hiz;
#else
    resources.hiz.reset();
    forward.hizResources.reset();
#endif

    if (!system.RegisterFeature(addons::mesh_renderer::CreateMeshRendererFeature()) ||
        !system.RegisterFeature(addons::lighting::CreateLightingFeature()) ||
#ifndef KROM_NO_SHADOWS
        !system.RegisterFeature(addons::shadow::CreateShadowFeature(shadow)) ||
#endif
        !system.RegisterFeature(features::forward::CreateForwardFeature(forward)))
        return false;
#ifndef KROM_NO_GTAO
    if (gtao && !system.RegisterFeature(features::gtao::CreateGtaoFeature(&resources.gtao)))
        return false;
#endif
#ifndef KROM_NO_SCENE_BVH
    if (!system.RegisterFeature(features::scene_bvh::CreateSceneBvhFeature(resources.scene)))
        return false;
#endif
#ifndef KROM_NO_CONTACT_SHADOWS
    if (contacts && !system.RegisterFeature(features::contact_shadow::CreateContactShadowFeature(
            &resources.contacts, resources.scene)))
        return false;
#endif
#ifndef KROM_NO_SURFACE_CACHE
    if (gi && !system.RegisterFeature(features::surface_cache::CreateSurfaceCacheFeature(
            &resources.cache, resources.scene)))
        return false;
#endif
#ifndef KROM_NO_RADIANCE_CASCADES
    if (gi && resources.cache && !system.RegisterFeature(features::radiance_cascades::CreateRadianceCascadesFeature(
            resources.cache, &resources.cascades)))
        return false;
#endif
#ifndef KROM_NO_HIZ
    if (!system.RegisterFeature(features::hiz::CreateHiZFeature(&resources.hiz)))
        return false;
#endif
#ifndef KROM_NO_SSR
    if (!system.RegisterFeature(features::ssr::CreateSsrFeature(&resources.ssr)))
        return false;
    if (resources.ssr)
    {
        resources.ssr->hiz = resources.hiz;
        resources.ssr->scene = resources.scene;
        resources.ssr->cache = resources.cache;
    }
#endif
#ifndef KROM_NO_PROBES
    return system.RegisterFeature(addons::probes::CreateProbeFeature(&resources.probes));
#else
    return true;
#endif
}

} // namespace engine::app
