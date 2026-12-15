#include "addons/script/ScriptTriggers.hpp"
#include <utility>
#include "collision/SceneQueries.hpp"
#include "scene/BoundsSystem.hpp"
#include "scene/TransformSystem.hpp"

namespace engine::script {

namespace {

EntityID RootOf(const ecs::World& world, EntityID entity)
{
    EntityID cursor = entity;
    for (uint32_t depth = 0; depth < 1024u; ++depth)
    {
        const auto* parent = std::as_const(world).Get<ParentComponent>(cursor);
        if (!parent || !world.IsAlive(parent->parent))
            break;
        cursor = parent->parent;
    }
    return cursor;
}

struct Collider
{
    EntityID        root;
    collision::AABB aabb;
};

// Current world transform: entities with a local transform are computed from the
// local transforms of their parent chain (what this frame's TransformSystem::Update
// will write); entities with only a world transform keep the stored value.
WorldTransformComponent CurrentWorldTransform(const ecs::World& world, EntityID id,
                                              const WorldTransformComponent& stored)
{
    if (world.Has<TransformComponent>(id))
        return TransformSystem::ComputeCurrentWorldTransform(world, id);
    return stored;
}

void Notify(ecs::World& world, bool enter, EntityID self, EntityID other, const ScriptServices& services)
{
    if (!world.IsAlive(self))
        return;
    if (auto* scripts = world.Get<ScriptList>(self))
        scripts->NotifyTrigger(enter, self, other, services);
}

} // namespace

void ScriptTriggerSystem::Update(ecs::World& world, const ScriptServices& services)
{
    // Trigger-Volumen sammeln
    std::vector<std::pair<EntityID, collision::AABB>> triggers;
    world.View<OBBComponent>([&](EntityID id, const OBBComponent& obb) {
        if (!obb.isTrigger)
            return;
        if (const auto* transform = std::as_const(world).Get<WorldTransformComponent>(id))
            triggers.emplace_back(id, collision::ComputeWorldAABB(obb, CurrentWorldTransform(world, id, *transform)));
    });

    std::set<Contact, ContactLess> current;
    if (!triggers.empty())
    {
        // Gegenseite: Box-Kollisionen haben Vorrang vor Mesh-Bounds (wie SceneQueries::BuildColliders)
        std::vector<Collider> colliders;
        world.View<BoundsComponent>([&](EntityID id, const BoundsComponent&) {
            if (world.Has<OBBComponent>(id) || world.Has<ColliderComponent>(id))
                return;
            math::Vec3 center{};
            math::Vec3 extents{};
            if (BoundsSystem::ComputeCurrentWorldBounds(world, id, center, extents))
                colliders.push_back({RootOf(world, id), {center - extents, center + extents}});
        });
        world.View<OBBComponent>([&](EntityID id, const OBBComponent& obb) {
            if (obb.isTrigger)
                return;
            if (const auto* transform = std::as_const(world).Get<WorldTransformComponent>(id))
                colliders.push_back({RootOf(world, id),
                    collision::ComputeWorldAABB(obb, CurrentWorldTransform(world, id, *transform))});
        });
        world.View<ColliderComponent>([&](EntityID id, const ColliderComponent& collider) {
            const auto* transform = std::as_const(world).Get<WorldTransformComponent>(id);
            if (!transform)
                return;
            collision::AABB box{};
            if (collision::ComputeWorldAABB(collider, CurrentWorldTransform(world, id, *transform), box))
                colliders.push_back({RootOf(world, id), box});
        });

        for (const auto& [trigger, triggerBox] : triggers)
        {
            const EntityID triggerRoot = RootOf(world, trigger);
            for (const Collider& collider : colliders)
            {
                if (collider.root == triggerRoot)
                    continue;
                if (collision::SceneQueries::Intersects(triggerBox, collider.aabb))
                    current.insert({trigger, collider.root});
            }
        }
    }

    // Callbacks erst nach der Erkennung — Scripts duerfen dabei die World veraendern.
    for (const Contact& contact : current)
    {
        if (m_active.count(contact))
            continue;
        Notify(world, true, contact.first, contact.second, services);
        Notify(world, true, contact.second, contact.first, services);
    }
    for (const Contact& contact : m_active)
    {
        if (current.count(contact))
            continue;
        Notify(world, false, contact.first, contact.second, services);
        Notify(world, false, contact.second, contact.first, services);
    }
    m_active = std::move(current);
}

void DispatchScriptEvents(ecs::World& world, const ScriptServices& services)
{
    if (!services.pendingEvents || services.pendingEvents->empty())
        return;
    // Austauschen: Events aus OnEvent landen wieder in pendingEvents (naechster Frame).
    std::vector<ScriptEvent> events;
    events.swap(*services.pendingEvents);

    std::vector<EntityID> receivers;
    for (const ScriptEvent& event : events)
    {
        if (event.target.IsValid())
        {
            if (!world.IsAlive(event.target))
                continue;
            if (auto* scripts = world.Get<ScriptList>(event.target))
                scripts->NotifyEvent(event, event.target, services);
            continue;
        }
        // Broadcast: Empfaenger erst sammeln — OnEvent darf die Welt veraendern.
        receivers.clear();
        world.ForEachAlive([&](EntityID id) {
            if (world.Has<ScriptList>(id))
                receivers.push_back(id);
        });
        for (const EntityID id : receivers)
        {
            if (!world.IsAlive(id))
                continue;
            if (auto* scripts = world.Get<ScriptList>(id))
                scripts->NotifyEvent(event, id, services);
        }
    }
}

void DispatchCollision(ecs::World& world, bool enter, EntityID a, EntityID b,
                       const ScriptServices& services)
{
    auto notify = [&](EntityID self, EntityID other) {
        if (!world.IsAlive(self))
            return;
        const EntityID otherRoot = world.IsAlive(other) ? RootOf(world, other) : other;
        if (auto* scripts = world.Get<ScriptList>(self))
            scripts->NotifyCollision(enter, self, otherRoot, services);
    };
    notify(a, b);
    notify(b, a);
}

} // namespace engine::script
