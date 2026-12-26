#pragma once
#include "addons/script/ScriptRegistry.hpp"
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine::script {

using PrefabInstantiateFn = std::function<EntityID(
    std::string_view prefabAssetPath,
    const math::Vec3& position,
    const math::Quat& rotation,
    const math::Vec3& scale)>;

struct ScriptInstance
{
    std::string                      className;     // unveränderlicher Klassen-ID
    std::string                      instanceName;  // frei wählbarer Anzeigename (default = className)
    std::unique_ptr<ComponentScript> script;
    std::unordered_map<std::string, ScriptFieldValue> fieldValues;
    bool                             started = false;
    // Off: no callbacks at all; OnStart runs once it is switched on (saved).
    bool                             enabled = true;
    // From the registry when created there; true (runs OnFixedUpdate) otherwise.
    bool                             hasFixedUpdate = true;

    ScriptInstance() = default;
    ScriptInstance(std::string cls, std::unique_ptr<ComponentScript> s)
        : className(cls), instanceName(cls), script(std::move(s)) {}
    ScriptInstance(std::string cls, std::string instName, std::unique_ptr<ComponentScript> s)
        : className(std::move(cls)), instanceName(std::move(instName)), script(std::move(s)) {}

    ScriptInstance(const ScriptInstance&)            = delete;
    ScriptInstance& operator=(const ScriptInstance&) = delete;
    ScriptInstance(ScriptInstance&&)                 = default;
    ScriptInstance& operator=(ScriptInstance&&)      = default;
};

// ─── Runtime-Dienste fuer Scripts ─────────────────────────────────────────────

// Was die Runtime den Scripts pro Frame bereitstellt. Alle Felder optional.
struct ScriptServices
{
    ecs::World*                world             = nullptr;
    const platform::IInput*    input             = nullptr;
    const PrefabInstantiateFn* instantiatePrefab = nullptr;
    // Nach erfolgreichem Spawn: Runtime ordnet die neue Root der Szene des
    // aufrufenden Objekts zu (auch bei additiv geladenen Szenen).
    const std::function<void(EntityID owner, EntityID root)>* prefabInstantiated = nullptr;
    // Ziel fuer IScriptContext::Destroy(); die Runtime zerstoert nach dem Script-Update.
    std::vector<EntityID>*     pendingDestroy    = nullptr;
    const collision::SceneQueries* sceneQueries  = nullptr;
    // Ziel fuer IScriptContext::LoadScene(); der letzte Request im Frame gewinnt.
    std::optional<SceneLoadRequest>* pendingSceneLoad = nullptr;
    // Physik (AddForce/AddImpulse/SetVelocity); null = Runtime ohne Physik.
    IPhysicsService*           physics           = nullptr;
    // Audio (PlayAudio/PlayOneShot); null = Runtime ohne Audio.
    IAudioService*             audio             = nullptr;
    // Bildschirmtext (DrawScreenText); null = Runtime ohne Text.
    ITextService*              text              = nullptr;
    // Partikel (PlayParticles/EmitParticlesAt); null = Runtime ohne Partikel.
    IParticleService*          particles         = nullptr;
    // Materialwerte pro Objekt (SetMaterialParameter); null = nicht verfuegbar.
    IMaterialService*          materials         = nullptr;
    // Animation-Controller (SetAnimationFloat/CrossFadeAnimation); null = nicht verfuegbar.
    IAnimationService*         animation         = nullptr;
    // Ziel fuer SendEvent/BroadcastEvent; die Runtime stellt per DispatchScriptEvents zu.
    std::vector<ScriptEvent>*  pendingEvents     = nullptr;
    // Zeitstand (Time/FrameCount/TimeScale); null = neutrale Werte.
    ScriptClock*               clock             = nullptr;
    const std::function<bool(std::string_view, bool)>* action = nullptr;
    // Worker pool of the engine (GetJobSystem); null = runtime without a pool.
    jobs::JobSystem*           jobs              = nullptr;
    // Render options (GetRenderSettings); null = not available.
    IRenderSettingsService*    renderSettings    = nullptr;
    // UI layouts (SetUiText/GetUiValue); null = not available.
    IUiService*                ui                = nullptr;
    // Sprites and 2D cameras (Set2DMode/SetSpriteFrame); null = runtime without 2D.
    ISprite2DService*          sprites2d         = nullptr;
    // Set by QuitGame; the runtime ends the game after the frame.
    bool*                      pendingQuit       = nullptr;
};

// ─── interner Frame-Kontext ───────────────────────────────────────────────────

class ScriptFrameContext final : public IScriptContext
{
public:
    ScriptFrameContext(float dt, EntityID entity, const ScriptServices& services = {},
                       bool fixedStep = false) noexcept
        : m_dt(dt), m_entity(entity), m_services(services), m_fixedStep(fixedStep) {}

    float    DeltaTime() const noexcept override { return m_dt;     }
    EntityID GetEntity() const noexcept override { return m_entity; }
    bool     IsFixedStep() const noexcept override { return m_fixedStep; }
    ScriptClock* GetClock() const noexcept override { return m_services.clock; }

    ecs::World*             GetWorld() noexcept override       { return m_services.world; }
    const platform::IInput* GetInput() const noexcept override { return m_services.input; }
    bool ActionDown(std::string_view name) const override { return m_services.action && (*m_services.action)(name, false); }
    bool ActionHit(std::string_view name) const override { return m_services.action && (*m_services.action)(name, true); }

    EntityID InstantiatePrefab(std::string_view prefabAssetPath,
                               const math::Vec3& position = {0.f, 0.f, 0.f},
                               const math::Quat& rotation = math::Quat::Identity(),
                               const math::Vec3& scale = {1.f, 1.f, 1.f}) override
    {
        const EntityID root = m_services.instantiatePrefab
            ? (*m_services.instantiatePrefab)(prefabAssetPath, position, rotation, scale)
            : NULL_ENTITY;
        if (root.IsValid() && m_services.prefabInstantiated)
            (*m_services.prefabInstantiated)(m_entity, root);
        return root;
    }

    void Destroy(EntityID entity = NULL_ENTITY) override
    {
        const EntityID id = entity.IsValid() ? entity : m_entity;
        if (m_services.pendingDestroy && id.IsValid())
            m_services.pendingDestroy->push_back(id);
    }

    const collision::SceneQueries* GetSceneQueries() const noexcept override { return m_services.sceneQueries; }

    void RequestSceneLoad(const SceneLoadRequest& request) override
    {
        if (m_services.pendingSceneLoad)
            *m_services.pendingSceneLoad = request;
    }

    IPhysicsService* GetPhysics() noexcept override { return m_services.physics; }
    IAudioService*   GetAudio() noexcept override   { return m_services.audio; }
    ITextService*    GetText() noexcept override    { return m_services.text; }
    IParticleService* GetParticles() noexcept override { return m_services.particles; }
    IMaterialService* GetMaterials() noexcept override { return m_services.materials; }
    IAnimationService* GetAnimation() noexcept override { return m_services.animation; }
    jobs::JobSystem* GetJobSystem() noexcept override { return m_services.jobs; }
    IRenderSettingsService* GetRenderSettings() noexcept override { return m_services.renderSettings; }
    IUiService* GetUi() noexcept override { return m_services.ui; }
    ISprite2DService* GetSprites2D() noexcept override { return m_services.sprites2d; }
    void RequestQuit() override
    {
        if (m_services.pendingQuit)
            *m_services.pendingQuit = true;
    }

    bool PostEvent(ScriptEvent event) override
    {
        if (!m_services.pendingEvents)
            return false;
        m_services.pendingEvents->push_back(std::move(event));
        return true;
    }

private:
    float          m_dt;
    EntityID       m_entity;
    ScriptServices m_services;
    bool           m_fixedStep = false;
};

// ─── ECS-Komponente ───────────────────────────────────────────────────────────

class ScriptList
{
public:
    ScriptList()                             = default;
    ScriptList(const ScriptList&)            = delete;
    ScriptList& operator=(const ScriptList&) = delete;
    ScriptList(ScriptList&&)                 = default;
    ScriptList& operator=(ScriptList&&)      = default;

    // Per Registry hinzufügen — gibt false zurück wenn className unbekannt.
    bool Add(const std::string& className, EntityID entity, const ScriptRegistry& registry);

    // Direkt hinzufügen (z.B. in Tests). script darf null sein (Editor-only).
    void Add(std::string className, std::unique_ptr<ComponentScript> script, EntityID entity);

    // Nur Klassen- und Instanzname eintragen, kein Live-Skript (Editor / Undo-Redo).
    // instanceName optional — Default = className.
    void AddNameOnly(std::string className, std::string instanceName = {});

    void ApplyStoredFieldValues(size_t index, const ScriptRegistry& registry);
    void DetachObjects(EntityID entity, const ScriptRegistry& registry, const ecs::World& world);
    void ReattachObjects(EntityID entity, const ScriptRegistry& registry);

    // OnStart (einmalig) + OnUpdate pro Frame.
    void Update(float deltaTime, EntityID entity, const ScriptServices& services = {});

    // OnFixedUpdate an alle gestarteten Scripts (ein fester Physikschritt).
    void FixedUpdate(float fixedDeltaTime, EntityID entity, const ScriptServices& services = {});
    // Whether FixedUpdate would call any OnFixedUpdate that does something: a started
    // script of a class that overrides it (or of unknown class), entity active.
    [[nodiscard]] bool NeedsFixedUpdate(const ecs::World& world, EntityID entity) const;
    // OnLateUpdate an alle gestarteten Scripts (nach Physik und Animation).
    void LateUpdate(float deltaTime, EntityID entity, const ScriptServices& services = {});

    // OnTriggerEnter/OnTriggerExit an alle gestarteten Scripts.
    void NotifyTrigger(bool enter, EntityID entity, EntityID other, const ScriptServices& services = {});

    // OnCollisionEnter/OnCollisionExit an alle gestarteten Scripts.
    void NotifyCollision(bool enter, EntityID entity, EntityID other, const ScriptServices& services = {});

    // OnEvent an alle gestarteten Scripts.
    void NotifyEvent(const ScriptEvent& event, EntityID entity, const ScriptServices& services = {});

    // OnDestroy in umgekehrter Reihenfolge; danach Liste leer.
    // entity muss die owning Entity sein; wird auch vom Destruktor benutzt.
    void DestroyAll(EntityID entity);

    // Entfernt eine einzelne Script-Instanz und ruft OnDestroy, falls sie gestartet wurde.
    bool RemoveAt(size_t index, EntityID entity);

    // Destruktor ruft DestroyAll mit gespeicherter Entity.
    // Setzt voraus, dass SetOwnerEntity() nach der Komponenten-Zuweisung aufgerufen wird.
    ~ScriptList() noexcept;

    void SetOwnerEntity(EntityID e) noexcept { m_ownerEntity = e; }

    [[nodiscard]] size_t Count()   const noexcept { return m_instances.size(); }
    [[nodiscard]] bool   IsEmpty() const noexcept { return m_instances.empty(); }
    [[nodiscard]] const std::vector<ScriptInstance>& Instances() const noexcept { return m_instances; }
    [[nodiscard]]       std::vector<ScriptInstance>& Instances_Mutable()        { return m_instances; }
    [[nodiscard]] EntityID OwnerEntity() const noexcept { return m_ownerEntity; }

private:
    std::vector<ScriptInstance> m_instances;
    EntityID                    m_ownerEntity = NULL_ENTITY;
};

// Erhalten Entities, Listen, Anzeigenamen und gespeicherte Felder beim Modultausch.
void DetachScriptObjects(ecs::World& world, const ScriptRegistry& registry);
void ReattachScriptObjects(ecs::World& world, const ScriptRegistry& registry);

} // namespace engine::script
