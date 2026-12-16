#pragma once
// =============================================================================
// KROM Engine - ecs/World.hpp
// ECS-World: Entity-Verwaltung, Archetype-Migration, Query-Dispatch.
// Nicht-template-Methoden → src/ecs/World.cpp
// Template-Methoden (Add, Remove, Get, Has, View) bleiben im Header.
// =============================================================================
#include "ecs/Archetype.hpp"
#include <array>
#include <atomic>
#include <type_traits>
#include <unordered_map>
#include <memory>
#include <functional>
#include <utility>
#include <cassert>
#include <cstdint>

namespace engine::ecs {

struct EntityRecord
{
    Archetype* archetype  = nullptr;
    uint32_t   chunkIndex = 0u;
    uint32_t   slotIndex  = 0u;
};

class World
{
public:
    class ScopedReadPhase
    {
    public:
        explicit ScopedReadPhase(const World& world) noexcept
            : m_world(&world)
        {
            m_world->BeginReadPhase();
        }

        ~ScopedReadPhase()
        {
            if (m_world)
                m_world->EndReadPhase();
        }

        ScopedReadPhase(const ScopedReadPhase&)            = delete;
        ScopedReadPhase& operator=(const ScopedReadPhase&) = delete;

        ScopedReadPhase(ScopedReadPhase&& other) noexcept
            : m_world(other.m_world)
        {
            other.m_world = nullptr;
        }

        ScopedReadPhase& operator=(ScopedReadPhase&& other) noexcept
        {
            if (this == &other) return *this;

            if (m_world)
                m_world->EndReadPhase();

            m_world       = other.m_world;
            other.m_world = nullptr;
            return *this;
        }

    private:
        const World* m_world = nullptr;
    };

     explicit World(ComponentMetaRegistry& componentMetaRegistry);
    ~World() = default;
    World(const World&)            = delete;
    World& operator=(const World&) = delete;

    // -------------------------------------------------------------------------
    // Entity-Lifecycle (impl in World.cpp)
    // -------------------------------------------------------------------------
    [[nodiscard]] EntityID CreateEntity();
    void                   DestroyEntity(EntityID id);
    [[nodiscard]] bool     IsAlive(EntityID id) const noexcept;
    // Optional notification for the owner of the world. The ID is already dead.
    void SetEntityDestroyedCallback(std::function<void(EntityID)> callback)
    {
        m_entityDestroyedCallback = std::move(callback);
    }
    [[nodiscard]] size_t   EntityCount()        const noexcept { return m_aliveCount; }
    [[nodiscard]] uint64_t StructureVersion()   const noexcept { return m_structureVersion; }
    // Change tracking. Every write access (non-const Get<T>, a non-const View whose
    // function takes T by non-const reference, Add/Remove/Destroy) stamps a new
    // value of ChangeVersion() on the chunk and component it touches (see
    // Archetype::ChunkComponentVersion) and on the component type. Readers that
    // cache data across frames compare the stamps with the ones they saw last.
    [[nodiscard]] uint64_t ChangeVersion() const noexcept { return m_changeCounter.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t TypeChangeVersion(uint32_t typeId) const noexcept
    {
        return typeId < MAX_COMPONENT_TYPES ? m_typeVersions[typeId].load(std::memory_order_relaxed) : 0u;
    }
    // Change version of the last DestroyEntity (it also changes the parent
    // chains of the children of the destroyed entity).
    [[nodiscard]] uint64_t DestroyVersion() const noexcept { return m_destroyVersion; }
    // Unique per World object over the process lifetime (an address can be reused).
    [[nodiscard]] uint64_t InstanceId() const noexcept { return m_instanceId; }
    [[nodiscard]] size_t   ArchetypeCount()     const noexcept { return m_archetypes.size(); }
    [[nodiscard]] const ComponentMetaRegistry& GetComponentMetaRegistry() const noexcept { return *m_componentMetaRegistry; }
    [[nodiscard]] ComponentMetaRegistry& GetComponentMetaRegistry() noexcept { return *m_componentMetaRegistry; }

    void BeginReadPhase() const noexcept;
    void EndReadPhase() const noexcept;
    [[nodiscard]] bool IsReadPhaseActive() const noexcept { return m_readPhaseDepth != 0u; }
    [[nodiscard]] uint32_t ReadPhaseDepth() const noexcept { return m_readPhaseDepth; }
    [[nodiscard]] ScopedReadPhase ReadPhaseScope() const noexcept { return ScopedReadPhase(*this); }

    // Iteriert alle lebendigen Entities - unabhängig von Komponenten.
    // Wird vom Serializer genutzt um keine Entity zu überspringen.
    template<typename Func>
    void ForEachAlive(Func&& func) const
    {
        for (uint32_t i = 0u; i < static_cast<uint32_t>(m_alive.size()); ++i)
        {
            if (m_alive[i] == 0u) continue;
            const EntityID id = EntityID::Make(i, m_generations[i]);
            func(id);
        }
    }

    // -------------------------------------------------------------------------
    // Komponenten - template, bleibt im Header
    // -------------------------------------------------------------------------
    template<typename T, typename... Args>
    T& Add(EntityID id, Args&&... args)
    {
        AssertStructuralMutationAllowed("World::Add");
        assert(IsAlive(id) && "World::Add: entity not alive");
        ++m_structureVersion;
        const uint32_t typeId = ComponentTypeID<T>::Get();
        EntityRecord&  rec    = m_records[id.Index()];

        ComponentSignature oldSig = rec.archetype ? rec.archetype->GetSignature()
                                                  : ComponentSignature{};
        assert(!oldSig.Test(typeId) && "World::Add: component already present");

        ComponentSignature newSig  = oldSig.With(typeId);
        Archetype*         newArch = GetOrCreateArchetype(newSig);
        Archetype::Slot    newSlot = MigrateEntity(id, rec, oldSig, newArch);
        MarkType(typeId, NextChangeVersion());

        // Default-konstruierte Instanz mit übergebenen Werten überschreiben
        uint8_t* ptr = newArch->GetComponentPtr(newSlot.chunkIndex, newSlot.slotIndex, typeId);
        static_cast<T*>(static_cast<void*>(ptr))->~T();
        new(ptr) T(std::forward<Args>(args)...);

        rec.archetype  = newArch;
        rec.chunkIndex = newSlot.chunkIndex;
        rec.slotIndex  = newSlot.slotIndex;
        return *static_cast<T*>(static_cast<void*>(ptr));
    }

    template<typename T>
    void Remove(EntityID id) { Remove(id, ComponentTypeID<T>::Get()); }
    void Remove(EntityID id, uint32_t typeId);

    template<typename T>
    void SetComponent(EntityID id, T component)
    {
        if (auto* existing = Get<T>(id))
            *existing = std::move(component);
        else
            Add<T>(id, std::move(component));
    }

    [[nodiscard]] const void* Get(EntityID id, uint32_t typeId) const noexcept;

    // Write access: stamps the chunk and type (see ChangeVersion). Read through a
    // const World (or the const overload) when nothing is written.
    template<typename T>
    [[nodiscard]] T* Get(EntityID id) noexcept
    {
        if (!IsAlive(id)) return nullptr;
        const EntityRecord& rec = m_records[id.Index()];
        if (!rec.archetype) return nullptr;
        const uint32_t typeId = ComponentTypeID<T>::Get();
        uint8_t* p = rec.archetype->GetComponentPtr(rec.chunkIndex, rec.slotIndex, typeId);
        if (!p) return nullptr;
        MarkWrite(*rec.archetype, rec.chunkIndex, typeId);
        return static_cast<T*>(static_cast<void*>(p));
    }

    template<typename T>
    [[nodiscard]] const T* Get(EntityID id) const noexcept
    {
        if (!IsAlive(id)) return nullptr;
        const EntityRecord& rec = m_records[id.Index()];
        if (!rec.archetype) return nullptr;
        const uint8_t* p = rec.archetype->GetComponentPtr(
            rec.chunkIndex, rec.slotIndex, ComponentTypeID<T>::Get());
        return p ? static_cast<const T*>(static_cast<const void*>(p)) : nullptr;
    }

    template<typename T>
    [[nodiscard]] bool Has(EntityID id) const noexcept
    {
        if (!IsAlive(id)) return false;
        const EntityRecord& rec = m_records[id.Index()];
        return rec.archetype && rec.archetype->GetSignature().Test(ComponentTypeID<T>::Get());
    }

    // -------------------------------------------------------------------------
    // View<Ts...> - iteriert alle passenden Archetypes
    // -------------------------------------------------------------------------
    // Components the function takes by non-const reference count as written.
    template<typename... Ts, typename Func>
    void View(Func&& func)
    {
        ComponentSignature query{};
        (query.Set(ComponentTypeID<Ts>::Get()), ...);
        constexpr std::array<bool, sizeof...(Ts)> writes =
            ViewWrites<Func, Ts...>(std::index_sequence_for<Ts...>{});
        const uint32_t typeIds[] = {ComponentTypeID<Ts>::Get()...};
        for (auto& [sig, arch] : m_archetypes)
        {
            if (!sig.Contains(query))
                continue;
            for (size_t i = 0u; i < sizeof...(Ts); ++i)
                if (writes[i])
                    MarkWriteAllChunks(*arch, typeIds[i]);
            IterateArchetype<Ts...>(*arch, func);
        }
    }

    template<typename... Ts, typename Func>
    void View(Func&& func) const
    {
        ComponentSignature query{};
        (query.Set(ComponentTypeID<Ts>::Get()), ...);
        for (const auto& [sig, arch] : m_archetypes)
            if (sig.Contains(query))
                IterateArchetypeConst<Ts...>(*arch, func);
    }

    // Code that writes through a pointer it kept from an earlier Get (or an
    // Archetype it kept) must say so: the stamp is set at the access, not at
    // the write. Stamps the component of the entity as written.
    template<typename T>
    void MarkChanged(EntityID id) noexcept
    {
        if (!IsAlive(id)) return;
        const EntityRecord& rec = m_records[id.Index()];
        if (rec.archetype)
            MarkWrite(*rec.archetype, rec.chunkIndex, ComponentTypeID<T>::Get());
    }

    // Counts as a write of every component of sig in arch (all its chunks).
    void MarkArchetypeWritten(Archetype& arch, const ComponentSignature& sig) noexcept
    {
        for (const uint32_t typeId : arch.GetTypeIds())
            if (sig.Test(typeId))
                MarkWriteAllChunks(arch, typeId);
    }

    // Für QueryCache: iteriert alle Archetypes die die Signatur erfüllen.
    // Counts as a write of every component of sig in the matching archetypes.
    void ForEachMatchingArchetype(const ComponentSignature& sig,
                                   const std::function<void(Archetype&)>& fn)
    {
        for (auto& [s, arch] : m_archetypes)
        {
            if (!s.Contains(sig))
                continue;
            MarkArchetypeWritten(*arch, sig);
            fn(*arch);
        }
    }

    // Read-only archetype access, for readers that walk chunks themselves
    // (and compare the change versions).
    template<typename Func>
    void ForEachMatchingArchetypeRead(const ComponentSignature& sig, Func&& fn) const
    {
        for (const auto& [s, arch] : m_archetypes)
            if (s.Contains(sig))
                fn(static_cast<const Archetype&>(*arch));
    }

private:
    [[nodiscard]] uint64_t NextChangeVersion() noexcept
    {
        return m_changeCounter.fetch_add(1u, std::memory_order_relaxed) + 1u;
    }
    void MarkType(uint32_t typeId, uint64_t version) noexcept
    {
        if (typeId < MAX_COMPONENT_TYPES)
            m_typeVersions[typeId].store(version, std::memory_order_relaxed);
    }
    void MarkWrite(Archetype& arch, uint32_t chunk, uint32_t typeId) noexcept
    {
        const size_t index = arch.ComponentIndex(typeId);
        if (index == SIZE_MAX)
            return;
        const uint64_t version = NextChangeVersion();
        arch.MarkChunkComponent(chunk, index, version);
        MarkType(typeId, version);
    }
    void MarkWriteAllChunks(Archetype& arch, uint32_t typeId) noexcept
    {
        const size_t index = arch.ComponentIndex(typeId);
        if (index == SIZE_MAX || arch.EntityCount() == 0u)
            return;
        const uint64_t version = NextChangeVersion();
        for (uint32_t chunk = 0u; chunk < arch.ChunkCount(); ++chunk)
            if (arch.GetChunk(chunk)->count != 0u)
                arch.MarkChunkComponent(chunk, index, version);
        MarkType(typeId, version);
    }
    void MarkStructure(Archetype& arch, uint32_t chunk) noexcept
    {
        arch.MarkChunkStructure(chunk, NextChangeVersion());
    }

    // writes[i]: the function needs Ts[i] as non-const reference (it cannot be
    // called with a const one). A generic lambda (auto&) sees const and reads.
    template<typename Func, typename... Ts, size_t... Is>
    static constexpr std::array<bool, sizeof...(Ts)> ViewWrites(std::index_sequence<Is...>)
    {
        return { !ViewAcceptsConstAt<Func, Is, Ts...>(std::index_sequence_for<Ts...>{})... };
    }
    template<typename Func, size_t I, typename... Ts, size_t... Js>
    static constexpr bool ViewAcceptsConstAt(std::index_sequence<Js...>)
    {
        return std::is_invocable_v<Func&, EntityID, std::conditional_t<Js == I, const Ts&, Ts&>...>;
    }

    void AssertStructuralMutationAllowed(const char* operation) const noexcept;
    [[noreturn]] void FatalReadPhaseViolation(const char* operation, const char* detail) const noexcept;

    std::vector<EntityGeneration> m_generations;
    std::vector<uint8_t>          m_alive;
    std::vector<EntityRecord>     m_records;
    std::vector<EntityIndex>      m_freeList;
    std::function<void(EntityID)> m_entityDestroyedCallback;
    size_t                        m_aliveCount       = 0u;
    uint64_t                      m_structureVersion = 0ull;
    std::atomic<uint64_t>         m_changeCounter{0u};
    std::unique_ptr<std::atomic<uint64_t>[]> m_typeVersions;
    uint64_t                      m_instanceId = 0u;
    uint64_t                      m_destroyVersion = 0u;
    mutable uint32_t              m_readPhaseDepth   = 0u;
    ComponentMetaRegistry*        m_componentMetaRegistry = nullptr;

    std::unordered_map<ComponentSignature, std::unique_ptr<Archetype>> m_archetypes;

    // Non-template - deklariert, impl in World.cpp
    Archetype*      GetOrCreateArchetype(const ComponentSignature& sig);
    Archetype::Slot MigrateEntity(EntityID id, const EntityRecord& oldRec,
                                   const ComponentSignature& oldSig,
                                   Archetype* newArch,
                                   uint32_t skipTypeId = UINT32_MAX);
    void            FreeWithoutDestruct(const EntityRecord& rec,
                                         uint32_t skipTypeId);

    // -------------------------------------------------------------------------
    // Template-Iteration (muss im Header bleiben)
    // -------------------------------------------------------------------------
    template<typename... Ts, size_t... Is, typename Func>
    void IterateArchetypeImpl(Archetype& arch, std::index_sequence<Is...>, Func&& func)
    {
        const ChunkLayout& layout = arch.GetLayout();
        const size_t offsets[sizeof...(Ts)] = {
            layout.GetComponentOffset(ComponentTypeID<Ts>::Get())...
        };
        const uint32_t numChunks = arch.ChunkCount();
        for (uint32_t ci = 0; ci < numChunks; ++ci)
        {
            Chunk*         chunk = arch.GetChunk(ci);
            const uint32_t n     = chunk->count;
            EntityID*      ids   = chunk->EntityIDs(layout.entityIdOffset);
            for (uint32_t si = 0; si < n; ++si)
                func(ids[si], *GetSlot<Ts>(chunk, offsets[Is], si)...);
        }
    }

    template<typename... Ts, typename Func>
    void IterateArchetype(Archetype& arch, Func&& func)
    {
        IterateArchetypeImpl<Ts...>(arch,
            std::index_sequence_for<Ts...>{},
            func);
    }

    template<typename... Ts, size_t... Is, typename Func>
    void IterateArchetypeImplConst(const Archetype& arch, std::index_sequence<Is...>, Func&& func) const
    {
        const ChunkLayout& layout = arch.GetLayout();
        const size_t offsets[sizeof...(Ts)] = {
            layout.GetComponentOffset(ComponentTypeID<Ts>::Get())...
        };
        const uint32_t numChunks = arch.ChunkCount();
        for (uint32_t ci = 0; ci < numChunks; ++ci)
        {
            const Chunk*   chunk = arch.GetChunk(ci);
            const uint32_t n     = chunk->count;
            const EntityID* ids  = chunk->EntityIDs(layout.entityIdOffset);
            for (uint32_t si = 0; si < n; ++si)
                func(ids[si], *GetSlotConst<Ts>(chunk, offsets[Is], si)...);
        }
    }

    template<typename... Ts, typename Func>
    void IterateArchetypeConst(const Archetype& arch, Func&& func) const
    {
        IterateArchetypeImplConst<Ts...>(arch,
            std::index_sequence_for<Ts...>{},
            func);
    }

    template<typename T>
    static T* GetSlot(Chunk* chunk, size_t offset, uint32_t slot) noexcept
    {
        return reinterpret_cast<T*>(chunk->data + offset + slot * sizeof(T));
    }

    template<typename T>
    static const T* GetSlotConst(const Chunk* chunk, size_t offset, uint32_t slot) noexcept
    {
        return reinterpret_cast<const T*>(chunk->data + offset + slot * sizeof(T));
    }
};

} // namespace engine::ecs
