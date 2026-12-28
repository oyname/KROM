#include "addons/lighting/LightingSerialization.hpp"

#include "addons/lighting/LightingComponents.hpp"

#include <algorithm>

namespace engine::addons::lighting {
namespace {

void SanitizeShadowSettings(LightComponent& light) noexcept
{
    ShadowSettings& settings = light.shadowSettings;
    settings.resolution = std::clamp(settings.resolution, 64u, 4096u);
    settings.maxDistance = std::max(settings.maxDistance, 0.1f);
    settings.strength = std::clamp(settings.strength, 0.0f, 1.0f);
    settings.cascadeLambda = std::clamp(settings.cascadeLambda, 0.0f, 1.0f);
    settings.lightSize = std::clamp(settings.lightSize, kShadowLightSizeMin, kShadowLightSizeMax);

    if (light.type == LightType::Directional)
    {
        settings.cascadeCount = std::clamp(settings.cascadeCount, 1u, 4u);
    }
    else
    {
        settings.cascadeCount = 1u;
    }
    settings.maxDistance = std::max(settings.maxDistance, 0.1f);

    const float minBias = light.type == LightType::Directional ? 0.0005f : 0.0001f;
    if (settings.bias <= 0.0f)
        settings.bias = minBias;
    settings.normalBias = std::clamp(settings.normalBias, kShadowNormalBiasMin, kShadowNormalBiasMax);
}

} // namespace

void WriteLightingFields(serialization::JsonWriter& w, const LightComponent& c)
{
    w.WriteUint("lightType", static_cast<uint32_t>(c.type));
    w.WriteVec3("color", c.color);
    w.WriteFloat("intensity", c.intensity);
    w.WriteFloat("range", c.range);
    w.WriteFloat("spotInnerDeg", c.spotInnerDeg);
    w.WriteFloat("spotOuterDeg", c.spotOuterDeg);
    if (c.type == LightType::Area || c.areaWidth != 1.f || c.areaHeight != 1.f || c.areaBeam != AreaBeam::Rectangle ||
        c.areaShadowScale != 0.1f || c.areaFeather != 0.18f || c.doorAngleDeg != 88.f || c.doorLength != 0.2f)
    {
        w.WriteFloat("areaWidth", c.areaWidth);
        w.WriteFloat("areaHeight", c.areaHeight);
        w.WriteUint("areaBeam", static_cast<uint32_t>(c.areaBeam));
        w.WriteFloat("doorAngleDeg", c.doorAngleDeg);
        w.WriteFloat("doorLength", c.doorLength);
        w.WriteFloat("areaShadowScale", c.areaShadowScale);
        w.WriteFloat("areaFeather", c.areaFeather);
    }
    w.WriteBool("castShadows", c.castShadows);
    w.WriteUint("layerMask", c.layerMask);
    w.WriteBool("shadowEnabled", c.shadowSettings.enabled);
    w.WriteUint("shadowFilter", static_cast<uint32_t>(c.shadowSettings.filter));
    w.WriteUint("shadowResolution", c.shadowSettings.resolution);
    w.WriteFloat("shadowBias", c.shadowSettings.bias);
    w.WriteFloat("shadowNormalBiasTexels", c.shadowSettings.normalBias);
    w.WriteFloat("shadowMaxDistance", c.shadowSettings.maxDistance);
    w.WriteFloat("shadowStrength", c.shadowSettings.strength);
    w.WriteUint("shadowCascadeCount", c.shadowSettings.cascadeCount);
    w.WriteFloat("shadowCascadeLambda", c.shadowSettings.cascadeLambda);
    w.WriteFloat("shadowLightSize", c.shadowSettings.lightSize);
    w.WriteBool("contactShadows", c.shadowSettings.contactShadows);
    w.WriteUint("contactPriority", c.shadowSettings.contactPriority);
    w.WriteUint("shadowMethod", static_cast<uint32_t>(c.shadowSettings.method));
}

LightComponent ReadLightingFields(const serialization::JsonValue& v)
{
    LightComponent lc{};
    if (const auto* t = v.Get("lightType")) lc.type = static_cast<LightType>(t->AsUint());
    if (const auto* c = v.Get("color")) lc.color = c->AsVec3();
    if (const auto* i = v.Get("intensity")) lc.intensity = i->AsFloat();
    if (const auto* r = v.Get("range")) lc.range = r->AsFloat();
    if (const auto* si = v.Get("spotInnerDeg")) lc.spotInnerDeg = si->AsFloat();
    if (const auto* so = v.Get("spotOuterDeg")) lc.spotOuterDeg = so->AsFloat();
    if (const auto* s = v.Get("castShadows")) lc.castShadows = s->AsBool();
    if (const auto* lm = v.Get("layerMask")) lc.layerMask = lm->AsUint();
    if (const auto* se = v.Get("shadowEnabled")) lc.shadowSettings.enabled = se->AsBool();
    if (const auto* sf = v.Get("shadowFilter"))
        lc.shadowSettings.filter = static_cast<ShadowFilter>(std::min<uint32_t>(sf->AsUint(), kShadowFilterMax));
    if (const auto* sr = v.Get("shadowResolution")) lc.shadowSettings.resolution = sr->AsUint();
    if (const auto* sb = v.Get("shadowBias")) lc.shadowSettings.bias = sb->AsFloat();
    // Texels since 2026-11-21. The old "shadowNormalBias" was in world units and
    // has no texel equivalent (it depends on the cascade); it is ignored and the
    // default of 1 texel applies.
    if (const auto* sn = v.Get("shadowNormalBiasTexels")) lc.shadowSettings.normalBias = sn->AsFloat();
    if (const auto* smd = v.Get("shadowMaxDistance")) lc.shadowSettings.maxDistance = smd->AsFloat();
    if (const auto* ss = v.Get("shadowStrength")) lc.shadowSettings.strength = ss->AsFloat();
    if (const auto* scc = v.Get("shadowCascadeCount")) lc.shadowSettings.cascadeCount = scc->AsUint();
    if (const auto* scl = v.Get("shadowCascadeLambda")) lc.shadowSettings.cascadeLambda = scl->AsFloat();
    if (const auto* sls = v.Get("shadowLightSize"))
        lc.shadowSettings.lightSize = std::clamp(sls->AsFloat(), kShadowLightSizeMin, kShadowLightSizeMax);
    if (const auto* cs = v.Get("contactShadows")) lc.shadowSettings.contactShadows = cs->AsBool();
    if (const auto* cp = v.Get("contactPriority"); cp && cp->IsNumber())
        lc.shadowSettings.contactPriority = static_cast<uint8_t>(std::min(cp->AsUint(), 3u));
    if (const auto* sm = v.Get("shadowMethod"); sm && sm->IsNumber())
        lc.shadowSettings.method = static_cast<ShadowMethod>(std::min<uint32_t>(sm->AsUint(), kShadowMethodMax));
    if (const auto* w = v.Get("areaWidth")) lc.areaWidth = std::clamp(w->AsFloat(), 0.01f, 100000.f);
    if (const auto* h = v.Get("areaHeight")) lc.areaHeight = std::clamp(h->AsFloat(), 0.01f, 100000.f);
    if (const auto* b = v.Get("areaBeam")) lc.areaBeam = static_cast<AreaBeam>(std::min(b->AsUint(), 2u));
    if (const auto* a = v.Get("doorAngleDeg")) lc.doorAngleDeg = std::clamp(a->AsFloat(), 0.f, 88.f);
    if (const auto* d = v.Get("doorLength")) lc.doorLength = std::clamp(d->AsFloat(), 0.f, 16.f);
    if (const auto* f = v.Get("areaShadowScale")) lc.areaShadowScale = std::clamp(f->AsFloat(), 0.f, 1.f);
    if (const auto* f = v.Get("areaFeather")) lc.areaFeather = std::clamp(f->AsFloat(), 0.f, 1.f);
    SanitizeShadowSettings(lc);
    return lc;
}

void RegisterLightingSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.RegisterSerializer<LightComponent>([](serialization::JsonWriter& w, const LightComponent& c) {
        w.BeginObject();
        w.WriteString("type", "LightComponent");
        WriteLightingFields(w, c);
        w.EndObject();
    });
}

void RegisterLightingDeserializationHandlers(serialization::SceneDeserializer& deserializer)
{
    deserializer.RegisterHandler<LightComponent>([](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
        w.SetComponent<LightComponent>(id, ReadLightingFields(v));
    });
}

void UnregisterLightingSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.UnregisterSerializer<LightComponent>();
}

void UnregisterLightingDeserializationHandlers(serialization::SceneDeserializer& deserializer)
{
    deserializer.UnregisterHandler("LightComponent");
}

void RegisterLightingAddon(ecs::ComponentMetaRegistry* components,
                            serialization::SceneSerializer* serializer,
                            serialization::SceneDeserializer* deserializer)
{
    if (components)  RegisterLightingComponents(*components);
    if (serializer)  RegisterLightingSerializationHandlers(*serializer);
    if (deserializer) RegisterLightingDeserializationHandlers(*deserializer);
}

void UnregisterLightingAddon(ecs::ComponentMetaRegistry* components,
                              serialization::SceneSerializer* serializer,
                              serialization::SceneDeserializer* deserializer)
{
    if (deserializer) UnregisterLightingDeserializationHandlers(*deserializer);
    if (serializer)  UnregisterLightingSerializationHandlers(*serializer);
    if (components)  components->Unregister<LightComponent>();
}

} // namespace engine::addons::lighting
