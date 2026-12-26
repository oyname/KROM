#include "addons/contact_shadow/Bindings.hpp"
#include "ContactShadowFeature.hpp"
#include "ContactShadowPass.hpp"
#include "addons/lighting/LightingFrameData.hpp"
#include "addons/scene_bvh/SceneBvhFeature.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/IDevice.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <cmath>
#include <memory>
#include "platform/IPlatformTiming.hpp"

namespace engine::renderer::addons::contact_shadow {

int SelectContactShadowLight(const std::vector<engine::addons::lighting::ExtractedLight>& lights) noexcept
{
    for (size_t i = 0u; i < lights.size(); ++i)
    {
        const auto& light = lights[i];
        if (light.type == engine::addons::lighting::ExtractedLightType::Directional &&
            light.castShadows && light.contactShadows)
            return static_cast<int>(i);
    }
    return -1;
}

namespace {

// Support of a sphere or spherical spotlight sector against the six clip planes.
// A light behind the eye may still reach visible surfaces.
bool IntersectsView(const math::Mat4& vp, const engine::addons::lighting::ExtractedLight& light)
{
    using math::Vec3;
    const auto& m = vp.m;
    for (int plane = 0; plane < 6; ++plane)
    {
        const int axis = plane / 2;
        const float sign = (plane % 2 == 0) ? 1.f : -1.f;
        const float w = plane == 4 ? 0.f : 1.f; // 0 <= clip.z <= clip.w
        const auto coeff = [&](int col) { return w * m[col][3] + sign * m[col][axis]; };
        const Vec3 n{coeff(0), coeff(1), coeff(2)};
        const float d = Vec3::Dot(n, light.positionWorld) + coeff(3);
        if (d >= 0.f)
            continue;
        const float len = n.Length();
        float reach = light.range * len;
        if (light.type == engine::addons::lighting::ExtractedLightType::Spot && len > 1e-6f)
        {
            const float c = std::clamp(Vec3::Dot(n, light.directionWorld) / len, -1.f, 1.f);
            const float a = std::clamp(light.spotOuter, -1.f, 1.f);
            if (c < a)
                reach *= std::max(0.f, c * a + std::sqrt((1.f - c*c) * (1.f - a*a)));
        }
        if (d + reach < 0.f)
            return false;
    }
    return true;
}

} // namespace

LocalContactParams SelectLocalContacts(
    const std::vector<engine::addons::lighting::ExtractedLight>& lights,
    const RenderView& view, const ContactShadowSettings& s, ContactHistory& history, float dt)
{
    using engine::addons::lighting::ExtractedLightType;
    const uint32_t limit = std::min(s.localLimit, kMaxLocalContacts);
    if (!s.enabled || !limit || lights.empty())
    {
        history = {};
        return {};
    }
    const auto vp = view.projection * view.view;
    const float maxDist = std::clamp(s.localDistance, 1.f, 200.f);
    const float fadeStart = std::clamp(s.localFadeStart, 0.f, maxDist - 0.001f);
    struct Candidate { uint32_t index; float score; float fade; float oldWeight; };
    std::vector<Candidate> candidates;
    for (uint32_t i = 0; i < lights.size(); ++i)
    {
        const auto& l = lights[i];
        if (!l.castShadows || !l.contactShadows || l.type == ExtractedLightType::Directional ||
            !(l.range > 0.f && l.intensity > 0.f))
            continue;
        const float dist = (l.positionWorld - view.cameraPosition).Length();
        if (!(dist < maxDist) || !IntersectsView(vp, l))
            continue;

        float previous = 0.f;
        for (const auto& slot : history.slots)
            if (slot.entity == l.entity.value)
                previous = slot.weight;
        const float fade = std::min(1.f, (maxDist - dist) / (maxDist - fadeStart));
        const float area = std::min(1.f, l.range * l.range / (1.f + dist * dist));
        // Retain an incumbent across small camera jitters near the budget cutoff.
        const float score = l.intensity * area * fade * (previous > 0.f ? 1.15f : 1.f) / (1.f + dist * dist);
        candidates.push_back({i, score, fade, previous});
    }
    std::sort(candidates.begin(), candidates.end(), [&](const Candidate& a, const Candidate& b) {
        const auto& x = lights[a.index];
        const auto& y = lights[b.index];
        const auto rank = [](uint8_t priority) { return priority == 0u ? 2u : priority; };
        if (rank(x.contactPriority) != rank(y.contactPriority))
            return rank(x.contactPriority) > rank(y.contactPriority);
        if (a.score != b.score)
            return a.score > b.score;
        return x.entity.value < y.entity.value;
    });

    LocalContactParams result{};
    ContactHistory next{};
    next.initialized = true;
    const float step = dt > 0.f ? std::min(dt * 8.f, 1.f) : 1.f;
    uint32_t used = 0;
    const auto emit = [&](const Candidate& c, float weight) {
        if (used >= limit || weight <= 0.f)
            return;
        const auto& l = lights[c.index];
        const auto& p = l.positionWorld;
        const auto& d = l.directionWorld;
        const float outer = l.type == ExtractedLightType::Spot ? l.spotOuter : -2.f;
        result[used] = {{p.x, p.y, p.z, l.range}, {d.x, d.y, d.z, outer},
                        c.index + 1u, weight * c.fade, {}};
        next.slots[used++] = {l.entity.value, weight};
    };
    // Fade outgoing lights before reusing a slot. Disabled lights leave immediately.
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const auto& c = candidates[i];
        if (c.oldWeight > 0.f)
            emit(c, i < limit ? std::min(1.f, c.oldWeight + step) : c.oldWeight - step);
    }
    for (size_t i = 0; i < candidates.size() && i < limit; ++i)
        if (candidates[i].oldWeight == 0.f)
            emit(candidates[i], history.initialized ? step : 1.f);
    history = next;
    return result;
}

namespace {

class ContactShadowFrameConstantsContributor final : public renderer::IFrameConstantsContributor
{
public:
    explicit ContactShadowFrameConstantsContributor(std::shared_ptr<ContactShadowGpuResources> resources)
        : m_resources(std::move(resources))
    {}

    std::string_view GetName() const noexcept override { return "krom-contact-shadow-constants"; }

    void Contribute(const renderer::FrameConstantsContributionContext& ctx,
                    renderer::FrameConstants& fc) const override
    {
        ContactShadowFrameParams params{};
        const bool active = m_resources && m_resources->initialized && m_resources->settings.enabled &&
                            ctx.view.enableDepthPrepass && ctx.view.enableShadows;
        const auto* lighting = active ? ctx.GetFrameData<engine::addons::lighting::LightingFrameData>() : nullptr;
        const int lightIndex = lighting ? SelectContactShadowLight(lighting->lights) : -1;
        LocalContactParams locals{};
        if (lighting)
        {
            // Scene and game views must never borrow each other's light history.
            const auto key = ctx.view.sceneOutputRT.value;
            auto found = std::find_if(m_views.begin(), m_views.end(),
                                      [key](const ViewState& state) { return state.target == key; });
            if (found == m_views.end())
            {
                found = std::min_element(m_views.begin(), m_views.end(),
                    [](const ViewState& a, const ViewState& b) { return a.lastUse < b.lastUse; });
                *found = {key, {}, 0};
            }
            found->lastUse = ++m_lastUse;
            locals = SelectLocalContacts(lighting->lights, ctx.view, m_resources->settings,
                                         found->history, ctx.timing.GetDeltaSecondsF());
        }
        if (lightIndex >= 0)
        {
            // lights[].positionWS of a directional light holds its direction; the
            // shaders light along -direction.
            const math::Vec3 dir = lighting->lights[static_cast<size_t>(lightIndex)].directionWorld;
            const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
            if (len > 1e-6f)
            {
                params.lightDirWS[0] = -dir.x / len;
                params.lightDirWS[1] = -dir.y / len;
                params.lightDirWS[2] = -dir.z / len;
                params.lightIndexPlusOne = static_cast<uint32_t>(lightIndex) + 1u;
            }
        }
        if (params.lightIndexPlusOne || locals[0].indexPlusOne)
        {
            const auto& s = m_resources->settings;
            params.length    = std::clamp(s.length, kContactShadowLengthMin, kContactShadowLengthMax);
            params.thickness = std::clamp(s.thickness, kContactShadowThicknessMin, kContactShadowThicknessMax);
            params.intensity = std::clamp(s.intensity, 0.0f, 1.0f);
            params.steps     = std::clamp(s.steps, kContactShadowStepsMin, kContactShadowStepsMax);
        }
        renderer::WriteFrameParameterBlock(fc, kContactShadowFrameParameterBlock, params);
        renderer::WriteFrameParameterBlock(fc, kLocalContactBlock, locals);
    }

private:
    struct ViewState { uint32_t target = 0; ContactHistory history{}; uint64_t lastUse = 0; };
    mutable uint64_t m_lastUse = 0;
    mutable std::array<ViewState, 8> m_views{};
    std::shared_ptr<ContactShadowGpuResources> m_resources;
};

class ContactShadowFeature final : public IEngineFeature
{
public:
    explicit ContactShadowFeature(std::shared_ptr<scene_bvh::SceneBvhResources> sceneBvh)
        : m_resources(std::make_shared<ContactShadowGpuResources>())
        , m_pass(std::make_shared<ContactShadowPass>(0xC057u, m_resources))
        , m_contributor(std::make_shared<ContactShadowFrameConstantsContributor>(m_resources))
    {
        m_resources->sceneBvh = std::move(sceneBvh);
    }

    std::string_view GetName() const noexcept override { return "krom-contact-shadow"; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("krom-contact-shadow"); }
    std::vector<FeatureID> GetDependencies() const noexcept override
    {
        if (!m_resources || !m_resources->sceneBvh)
            return {};
        return { FeatureID::FromString("krom-scene-bvh") };
    }

    void Register(FeatureRegistrationContext& context) override
    {
        using namespace engine::renderer;
        context.RegisterSceneBinding({DescriptorType::ShaderResource, bindings::contact_shadow::kContactTexture});

        context.RegisterPassContributor(m_pass);
        if (context.RegisterFrameParameterBlock(kContactShadowFrameParameterBlock) &&
            context.RegisterFrameParameterBlock(kLocalContactBlock))
            context.RegisterFrameConstantsContributor(m_contributor);
    }

    bool Initialize(const FeatureInitializationContext& context) override
    {
        m_device = &context.device;
        if (!InitializeContactShadowResources(context.device, *m_resources))
            return false;
#ifndef KROM_NO_SCENE_BVH
        // The scene BVH is built only while a user asks; screen space needs none.
        if (m_resources->sceneBvh)
            m_resources->sceneBvh->RegisterUser(scene_bvh::User::Contacts, [weak = std::weak_ptr(m_resources)] {
                const auto res = weak.lock();
                return res && ContactShadowWantsSceneBvh(*res);
            });
#endif
        return true;
    }

    void Shutdown(const FeatureShutdownContext& /*context*/) override
    {
#ifndef KROM_NO_SCENE_BVH
        if (m_resources && m_resources->sceneBvh)
            m_resources->sceneBvh->UnregisterUser(scene_bvh::User::Contacts);
#endif
        if (m_device && m_resources && m_resources->initialized)
            DestroyContactShadowResources(*m_device, *m_resources);
        m_pass.reset();
        m_resources.reset();
        m_device = nullptr;
    }

    std::shared_ptr<ContactShadowGpuResources> GetResources() const noexcept { return m_resources; }

private:
    IDevice*                                   m_device = nullptr;
    std::shared_ptr<ContactShadowGpuResources> m_resources;
    std::shared_ptr<ContactShadowPass>         m_pass;
    std::shared_ptr<ContactShadowFrameConstantsContributor> m_contributor;
};

} // namespace

std::unique_ptr<IEngineFeature> CreateContactShadowFeature(std::shared_ptr<ContactShadowGpuResources>* outResources,
                                                           std::shared_ptr<scene_bvh::SceneBvhResources> sceneBvh)
{
    auto feature = std::make_unique<ContactShadowFeature>(std::move(sceneBvh));
    if (outResources)
        *outResources = feature->GetResources();
    return feature;
}

} // namespace engine::renderer::addons::contact_shadow
