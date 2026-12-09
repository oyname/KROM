#include "addons/ui/UiSerialization.hpp"

#include <algorithm>
#include <cmath>

namespace engine::addons::ui {

void WriteUiLayoutFields(serialization::JsonWriter& w, const UiLayoutComponent& c)
{
    w.WriteString("layoutPath", c.layoutPath);
    w.WriteBool("visible", c.visible);
    w.WriteInt("order", c.order);
    w.WriteBool("menu", c.menu);
}

UiLayoutComponent ReadUiLayoutFields(const serialization::JsonValue& v)
{
    UiLayoutComponent c;
    if (const auto* path = v.Get("layoutPath"); path && path->IsString())
        c.layoutPath = path->AsString();
    if (const auto* visible = v.Get("visible"); visible && visible->IsBool())
        c.visible = visible->AsBool();
    if (const auto* order = v.Get("order"); order && order->IsNumber() && std::isfinite(order->numVal))
        c.order = static_cast<int32_t>(std::clamp(order->numVal, -100000.0, 100000.0));
    if (const auto* menu = v.Get("menu"); menu && menu->IsBool())
        c.menu = menu->AsBool();
    return c;
}

void RegisterUiSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.RegisterSerializer<UiLayoutComponent>(
        [](serialization::JsonWriter& w, const UiLayoutComponent& c) {
            w.BeginObject();
            w.WriteString("type", "UiLayoutComponent");
            WriteUiLayoutFields(w, c);
            w.EndObject();
        });
}

void RegisterUiDeserializationHandlers(serialization::SceneDeserializer& deserializer)
{
    deserializer.RegisterHandler("UiLayoutComponent",
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id,
           const std::unordered_map<uint32_t, EntityID>&) {
            w.SetComponent<UiLayoutComponent>(id, ReadUiLayoutFields(v));
        });
}

} // namespace engine::addons::ui
