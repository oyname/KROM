#include "addons/script/ScriptSerialization.hpp"
#include <utility>
#include "addons/script/ScriptList.hpp"
#include "core/Debug.hpp"

#include <cmath>

namespace engine::script {
namespace {

EntityID FindEntityByGuid(ecs::World& world, const std::string& guid)
{
    if (guid.empty())
        return NULL_ENTITY;

    EntityID result = NULL_ENTITY;
    world.ForEachAlive([&](EntityID entity)
    {
        if (result.IsValid())
            return;
        const auto* component = std::as_const(world).Get<GuidComponent>(entity);
        if (component && component->guid == guid)
            result = entity;
    });
    return result;
}

void WriteFieldValue(serialization::JsonWriter& w, const std::string& name, const ScriptFieldValue& value)
{
    switch (value.type)
    {
        case ScriptFieldType::Float: w.WriteFloat(name, value.floatValue); break;
        case ScriptFieldType::Int:   w.WriteInt(name, value.intValue); break;
        case ScriptFieldType::Bool:  w.WriteBool(name, value.boolValue); break;
        case ScriptFieldType::Vec3:  w.WriteVec3(name, value.vec3Value); break;
        case ScriptFieldType::Entity:
        case ScriptFieldType::String:
        case ScriptFieldType::Prefab:
            w.WriteString(name, value.stringValue);
            break;
    }
}

bool ReadFieldValue(const serialization::JsonValue& node,
                    ScriptFieldType type,
                    ScriptFieldValue& outValue)
{
    outValue.type = type;
    switch (type)
    {
        case ScriptFieldType::Float:
            if (!node.IsNumber()) return false;
            outValue.floatValue = node.AsFloat();
            return true;
        case ScriptFieldType::Int:
            if (!node.IsNumber()) return false;
            outValue.intValue = node.AsInt();
            return true;
        case ScriptFieldType::Bool:
            if (!node.IsBool()) return false;
            outValue.boolValue = node.AsBool();
            return true;
        case ScriptFieldType::Vec3:
            if (!node.IsArray() || node.arrayVal.size() < 3u) return false;
            outValue.vec3Value = node.AsVec3();
            return true;
        case ScriptFieldType::String:
        case ScriptFieldType::Prefab:
        case ScriptFieldType::Entity:
            if (!node.IsString()) return false;
            outValue.stringValue = node.AsString();
            return true;
    }
    return false;
}

// Feldwert eines nicht registrierten Scripts: ohne Registry-Metadaten wird der
// Typ aus dem JSON abgeleitet. Das genuegt, um den Wert unveraendert zurueck-
// zuschreiben (Entity/Prefab/String werden alle als String gespeichert).
bool InferFieldValue(const serialization::JsonValue& node, ScriptFieldValue& outValue)
{
    if (node.IsBool())
    {
        outValue.type = ScriptFieldType::Bool;
        outValue.boolValue = node.AsBool();
        return true;
    }
    if (node.IsNumber())
    {
        const double number = node.numVal;
        if (std::floor(number) == number && std::fabs(number) <= 2147483647.0)
        {
            outValue.type = ScriptFieldType::Int;
            outValue.intValue = node.AsInt();
        }
        else
        {
            outValue.type = ScriptFieldType::Float;
            outValue.floatValue = node.AsFloat();
        }
        return true;
    }
    if (node.IsString())
    {
        outValue.type = ScriptFieldType::String;
        outValue.stringValue = node.AsString();
        return true;
    }
    if (node.IsArray() && node.arrayVal.size() == 3u &&
        node.arrayVal[0].IsNumber() && node.arrayVal[1].IsNumber() && node.arrayVal[2].IsNumber())
    {
        outValue.type = ScriptFieldType::Vec3;
        outValue.vec3Value = node.AsVec3();
        return true;
    }
    return false;
}

} // namespace

void RegisterScriptSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.RegisterSerializer<ScriptList>([](serialization::JsonWriter& w, const ScriptList& sl)
    {
        w.BeginObject();
        w.WriteString("type", "ScriptList");
        w.BeginArray("scripts");
        for (const auto& inst : sl.Instances())
        {
            w.BeginObject();
            w.WriteString("class", inst.className);
            if (inst.instanceName != inst.className)
                w.WriteString("name", inst.instanceName);
            if (!inst.enabled)
                w.WriteBool("enabled", false);
            if (!inst.fieldValues.empty())
            {
                w.BeginObject("fields");
                for (const auto& [name, value] : inst.fieldValues)
                    WriteFieldValue(w, name, value);
                w.EndObject();
            }
            w.EndObject();
        }
        w.EndArray();
        w.EndObject();
    });
}

void UnregisterScriptSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.UnregisterSerializer<ScriptList>();
}

void RegisterScriptDeserializationHandlers(serialization::SceneDeserializer& deserializer,
                                            ScriptRegistry*                   registry)
{
    deserializer.RegisterHandler("ScriptList",
        [registry](const serialization::JsonValue& v,
                   ecs::World&   w,
                   EntityID      id,
                   const std::unordered_map<uint32_t, EntityID>&)
        {
            const auto* scripts = v.Get("scripts");
            if (!scripts || !scripts->IsArray()) return;

            ScriptList sl;
            sl.SetOwnerEntity(id);

            for (const auto& entry : scripts->arrayVal)
            {
                const auto* cls = entry.Get("class");
                if (!cls) continue;
                const std::string& className = cls->AsString();
                const std::string  instName  = [&]() -> std::string {
                    const auto* n = entry.Get("name");
                    return n ? n->AsString() : className;
                }();
                if (registry && sl.Add(className, id, *registry))
                {
                    sl.Instances_Mutable().back().instanceName = instName;
                    ScriptInstance& inst = sl.Instances_Mutable().back();
                    if (const auto* fieldsNode = entry.Get("fields"))
                    {
                        if (const auto* metas = registry->GetFields(className))
                        {
                            for (const ScriptFieldMeta& meta : *metas)
                            {
                                const auto* valueNode = fieldsNode->Get(meta.name);
                                if (!valueNode) continue;
                                ScriptFieldValue value{};
                                if (ReadFieldValue(*valueNode, meta.type, value))
                                {
                                    if (meta.type == ScriptFieldType::Entity)
                                        value.entityValue = FindEntityByGuid(w, value.stringValue);
                                    inst.fieldValues[meta.name] = value;
                                }
                            }
                        }
                    }
                    sl.ApplyStoredFieldValues(sl.Count() - 1u, *registry);
                }
                else
                {
                    // Klasse unbekannt (Editor/Runtime ohne dieses Projekt-Script)
                    // oder keine Registry: als Platzhalter ohne Live-Instanz
                    // behalten, samt Feldwerten. Sonst ginge das Script beim
                    // naechsten Speichern verloren.
                    if (registry)
                        Debug::LogWarning("Script '%s' ist nicht registriert - wird als Platzhalter "
                                          "erhalten und unveraendert gespeichert.", className.c_str());
                    sl.AddNameOnly(className, instName);
                    ScriptInstance& inst = sl.Instances_Mutable().back();
                    if (const auto* fieldsNode = entry.Get("fields"); fieldsNode && fieldsNode->IsObject())
                    {
                        for (const auto& [fieldName, valueNode] : fieldsNode->objectVal)
                        {
                            ScriptFieldValue value{};
                            if (InferFieldValue(valueNode, value))
                                inst.fieldValues[fieldName] = value;
                        }
                    }
                }
                if (const auto* enabled = entry.Get("enabled"))
                    sl.Instances_Mutable().back().enabled = enabled->AsBool();
            }

            if (auto* existing = w.Get<ScriptList>(id))
                existing->DestroyAll(id);
            w.SetComponent(id, std::move(sl));
        });
}

void UnregisterScriptDeserializationHandlers(serialization::SceneDeserializer& deserializer)
{
    deserializer.UnregisterHandler("ScriptList");
}

void ResolveScriptEntityReferences(ecs::World& world, const ScriptRegistry& registry)
{
    world.ForEachAlive([&](EntityID entity)
    {
        auto* scripts = world.Get<ScriptList>(entity);
        if (!scripts)
            return;

        for (ScriptInstance& inst : scripts->Instances_Mutable())
        {
            if (!inst.script)
                continue;
            const auto* fields = registry.GetFields(inst.className);
            if (!fields)
                continue;

            for (const ScriptFieldMeta& field : *fields)
            {
                if (field.type != ScriptFieldType::Entity)
                    continue;
                auto valueIt = inst.fieldValues.find(field.name);
                if (valueIt == inst.fieldValues.end())
                    continue;
                ScriptFieldValue& value = valueIt->second;
                value.type = ScriptFieldType::Entity;
                value.entityValue = FindEntityByGuid(world, value.stringValue);
                (void)registry.WriteField(*inst.script, inst.className, field.name, value);
            }
        }
    });
}

} // namespace engine::script
