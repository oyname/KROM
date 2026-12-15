#include "addons/script/ScriptList.hpp"
#include <utility>
#include "core/Logger.hpp"
#include "ecs/World.hpp"
#include "ecs/Components.hpp"
#include "ecs/HierarchyState.hpp"
#include <cstdio>

namespace engine::script {

bool ScriptList::Add(const std::string& className,
                     EntityID           entity,
                     const ScriptRegistry& registry)
{
    auto script = registry.Create(className);
    if (!script)
    {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
            "ScriptList::Add: unbekannte Script-Klasse '%s' (Entity %u)",
            className.c_str(), entity.value);
        engine::GetDefaultLogger().Warning(buf);
        return false;
    }
    Add(className, std::move(script), entity);
    m_instances.back().hasFixedUpdate = registry.HasFixedUpdate(className);
    return true;
}

void ScriptList::Add(std::string                      className,
                     std::unique_ptr<ComponentScript> script,
                     EntityID                         entity)
{
    m_ownerEntity = entity;
    if (script) script->SetEntity(entity);
    m_instances.emplace_back(std::move(className), std::move(script));
}

void ScriptList::AddNameOnly(std::string className, std::string instanceName)
{
    const std::string& iname = instanceName.empty() ? className : instanceName;
    m_instances.emplace_back(className, iname, nullptr);
}

void ScriptList::ApplyStoredFieldValues(size_t index, const ScriptRegistry& registry)
{
    if (index >= m_instances.size())
        return;
    ScriptInstance& inst = m_instances[index];
    if (!inst.script)
        return;
    // Gespeicherte Werte koennen einen abgeleiteten Typ tragen (z. B. aus einem
    // Platzhalter-Script) - erst in den deklarierten Typ umrechnen, sonst lehnt
    // WriteField den Wert ab.
    const std::vector<ScriptFieldMeta>* metas = registry.GetFields(inst.className);
    for (auto& [name, value] : inst.fieldValues)
    {
        if (metas)
        {
            for (const ScriptFieldMeta& meta : *metas)
            {
                if (meta.name == name && meta.type != value.type)
                {
                    value = ConvertScriptFieldValue(value, meta.type);
                    break;
                }
            }
        }
        (void)registry.WriteField(*inst.script, inst.className, name, value);
    }
}

void ScriptList::DetachObjects(EntityID entity, const ScriptRegistry& registry, const ecs::World& world)
{
    // Werte vor OnDestroy sichern, damit dessen Seiteneffekte nicht gespeichert werden.
    for (auto& inst : m_instances)
    {
        if (!inst.script) continue;
        if (const auto* fields = registry.GetFields(inst.className))
            for (const auto& field : *fields)
            {
                ScriptFieldValue value;
                if (registry.ReadField(*inst.script, inst.className, field.name, value))
                {
                    if (value.type == ScriptFieldType::Entity)
                    {
                        // ReadField liefert den Laufzeit-Handle, nicht die gespeicherte
                        // GUID. Diese muss fuer ResolveScriptEntityReferences erhalten
                        // bleiben; bei einer geaenderten Referenz die neue GUID lesen.
                        const auto stored = inst.fieldValues.find(field.name);
                        if (stored != inst.fieldValues.end() && stored->second.entityValue == value.entityValue)
                            value.stringValue = stored->second.stringValue;
                        if (world.IsAlive(value.entityValue))
                            if (const auto* guid = std::as_const(world).Get<GuidComponent>(value.entityValue))
                                value.stringValue = guid->guid;
                    }
                    inst.fieldValues[field.name] = std::move(value);
                }
            }
    }
    ScriptFrameContext ctx{0.f, entity};
    for (auto it = m_instances.rbegin(); it != m_instances.rend(); ++it)
    {
        if (it->script && it->started)
            it->script->OnDestroy(ctx);
        it->script.reset();
        it->started = false;
    }
}

void ScriptList::ReattachObjects(EntityID entity, const ScriptRegistry& registry)
{
    m_ownerEntity = entity;
    for (size_t i = 0; i < m_instances.size(); ++i)
    {
        auto& inst = m_instances[i];
        if (inst.script) continue;
        inst.script = registry.Create(inst.className);
        inst.hasFixedUpdate = registry.HasFixedUpdate(inst.className);
        inst.started = false;
        if (inst.script)
        {
            inst.script->SetEntity(entity);
            ApplyStoredFieldValues(i, registry);
        }
    }
}

void DetachScriptObjects(ecs::World& world, const ScriptRegistry& registry)
{
    world.View<ScriptList>([&](EntityID entity, ScriptList& list) {
        list.DetachObjects(entity, registry, world);
    });
}

void ReattachScriptObjects(ecs::World& world, const ScriptRegistry& registry)
{
    world.View<ScriptList>([&](EntityID entity, ScriptList& list) {
        list.ReattachObjects(entity, registry);
    });
}

void ScriptList::Update(float deltaTime, EntityID entity, const ScriptServices& services)
{
    if (services.world && !IsEntityActiveInHierarchy(*services.world, entity))
        return;
    ScriptFrameContext ctx{ deltaTime, entity, services };
    for (auto& inst : m_instances)
    {
        if (!inst.script || !inst.enabled) continue;
        if (!inst.started)
        {
            inst.script->OnStart(ctx);
            inst.started = true;
        }
        inst.script->OnUpdate(ctx);
    }
}

void ScriptList::FixedUpdate(float fixedDeltaTime, EntityID entity, const ScriptServices& services)
{
    if (services.world && !IsEntityActiveInHierarchy(*services.world, entity))
        return;
    ScriptFrameContext ctx{ fixedDeltaTime, entity, services, true };
    for (auto& inst : m_instances)
    {
        if (!inst.script || !inst.enabled || !inst.started) continue;
        inst.script->OnFixedUpdate(ctx);
    }
}

bool ScriptList::NeedsFixedUpdate(const ecs::World& world, EntityID entity) const
{
    if (!IsEntityActiveInHierarchy(world, entity))
        return false;
    for (const auto& inst : m_instances)
        if (inst.script && inst.enabled && inst.started && inst.hasFixedUpdate)
            return true;
    return false;
}

void ScriptList::LateUpdate(float deltaTime, EntityID entity, const ScriptServices& services)
{
    if (services.world && !IsEntityActiveInHierarchy(*services.world, entity))
        return;
    ScriptFrameContext ctx{ deltaTime, entity, services };
    for (auto& inst : m_instances)
    {
        if (!inst.script || !inst.enabled || !inst.started) continue;
        inst.script->OnLateUpdate(ctx);
    }
}

void ScriptList::NotifyTrigger(bool enter, EntityID entity, EntityID other, const ScriptServices& services)
{
    ScriptFrameContext ctx{ 0.0f, entity, services };
    for (auto& inst : m_instances)
    {
        if (!inst.script || !inst.enabled || !inst.started) continue;
        if (enter) inst.script->OnTriggerEnter(ctx, other);
        else       inst.script->OnTriggerExit(ctx, other);
    }
}

void ScriptList::NotifyCollision(bool enter, EntityID entity, EntityID other, const ScriptServices& services)
{
    ScriptFrameContext ctx{ 0.0f, entity, services };
    for (auto& inst : m_instances)
    {
        if (!inst.script || !inst.enabled || !inst.started) continue;
        if (enter) inst.script->OnCollisionEnter(ctx, other);
        else       inst.script->OnCollisionExit(ctx, other);
    }
}

void ScriptList::NotifyEvent(const ScriptEvent& event, EntityID entity, const ScriptServices& services)
{
    ScriptFrameContext ctx{ 0.0f, entity, services };
    for (auto& inst : m_instances)
    {
        if (!inst.script || !inst.enabled || !inst.started) continue;
        inst.script->OnEvent(ctx, event);
    }
}

void ScriptList::DestroyAll(EntityID entity)
{
    if (m_instances.empty()) return;
    ScriptFrameContext ctx{ 0.0f, entity };
    for (auto it = m_instances.rbegin(); it != m_instances.rend(); ++it)
    {
        if (it->started && it->script)
            it->script->OnDestroy(ctx);
    }
    m_instances.clear();
}

bool ScriptList::RemoveAt(size_t index, EntityID entity)
{
    if (index >= m_instances.size())
        return false;

    ScriptInstance& inst = m_instances[index];
    if (inst.started && inst.script)
    {
        ScriptFrameContext ctx{ 0.0f, entity };
        inst.script->OnDestroy(ctx);
    }
    m_instances.erase(m_instances.begin() + static_cast<std::ptrdiff_t>(index));
    return true;
}

ScriptList::~ScriptList() noexcept
{
    DestroyAll(m_ownerEntity);
}

} // namespace engine::script
