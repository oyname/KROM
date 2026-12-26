#pragma once
#include "renderer/RenderFeatureInterfaces.hpp"
#include "addons/contact_shadow/ContactShadowPass.hpp"
#include "addons/lighting/LightingFrameData.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include <memory>
#include <vector>

namespace engine::renderer::addons::contact_shadow {

// outResources receives the shared GPU resources so callers can update settings at runtime.
// sceneBvh: the shared scene BVH for ContactShadowMode Hybrid / Ray (null: screen space only).
[[nodiscard]] std::unique_ptr<IEngineFeature> CreateContactShadowFeature(
    std::shared_ptr<ContactShadowGpuResources>* outResources = nullptr,
    std::shared_ptr<scene_bvh::SceneBvhResources> sceneBvh = nullptr);

struct ContactHistory
{
    struct Slot { uint32_t entity = 0; float weight = 0.f; };
    std::array<Slot, kMaxLocalContacts> slots{};
    bool initialized = false;
};
[[nodiscard]] LocalContactParams SelectLocalContacts(
    const std::vector<engine::addons::lighting::ExtractedLight>& lights,
    const RenderView& view, const ContactShadowSettings& settings, ContactHistory& history, float dt);

// The directional light that gets contact shadows: the first directional light that casts shadows
// and has ShadowSettings::contactShadows on. The index is the one of lights[] in the
// shaders (LightingFrameData::lights order). -1 when there is none.
[[nodiscard]] int SelectContactShadowLight(const std::vector<engine::addons::lighting::ExtractedLight>& lights) noexcept;

} // namespace engine::renderer::addons::contact_shadow
