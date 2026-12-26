#pragma once
// =============================================================================
// KROM Engine - addons/gameplay/GameSimulation.hpp
// Gemeinsame Spielschleife ohne Fenster und Rendering: Spielzeit, Scripts,
// Events, Trigger, Physik (feste Schritte), Audio und Partikel. Die Runtime
// (krom.h) und Play im Editor benutzen dieselbe Instanz-Logik, damit sich ein
// Spiel im Editor wie im Export verhaelt.
//
// Frame order (single source of truth: RunFrame):
//   BeginFrame(dt)            advance game time, clear screen text
//   UpdateUiInput             an open menu takes the input, its buttons send events
//   steps.beforeScripts       caller hook (runtime: tick callback, user systems)
//   UpdateScripts(world, ...) OnUpdate, events, triggers, collisions,
//                             OnFixedUpdate + physics, Destroy/LoadScene
//   AnimationSystem           node/skeleton animation (optional)
//   ApplyRootMotion           root motion of the animators moves their objects
//                             (character/rigidbody: as velocity for the next step)
//   LateUpdateScripts         OnLateUpdate (cameras: pose of this frame)
//   steps.beforeTransforms    caller hook (local bounds, editor sync)
//   TransformSystem, BoundsSystem
//   UpdateLate(world, ...)    audio and particles at the current pose
// Runtime (krom.h) and editor play both call RunFrame, so the order cannot drift.
// =============================================================================
#include "addons/gameplay/MaterialParameterInstances.hpp"
#include "addons/particles/ParticleSystem.hpp"
#include "addons/script/ScriptList.hpp"
#include "addons/script/ScriptTriggers.hpp"
#include "addons/text/TextRenderer.hpp"
#include "addons/ui/UiMenuControl.hpp"
#include "addons/ui/UiSystem.hpp"
#include "collision/SceneQueries.hpp"
#include "core/FixedTimestep.hpp"
#include "core/FrameDeltaSmoother.hpp"
#include "core/ProjectSettings.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace engine::platform { class IInput; }
namespace engine { class TransformSystem; class BoundsSystem; }
namespace engine::addons::animation { class AnimationSystem; }
namespace engine::physics { class IPhysicsShapeSource; }
namespace engine::script { class IPhysicsService; }

namespace engine::gameplay {

// Systems and caller-specific steps for RunFrame. RunFrame fixes where each
// step runs; the caller only decides what happens inside the hooks.
struct GameFrameSteps
{
    TransformSystem* transforms = nullptr;                    // required
    BoundsSystem*    bounds     = nullptr;                    // required
    addons::animation::AnimationSystem* animation = nullptr;  // optional
    // After BeginFrame, before scripts. Receives the scaled delta.
    std::function<void(float)> beforeScripts;
    // After scripts, physics and animation, before the TransformSystem.
    std::function<void()> beforeTransforms;
    // Where the picture of the game is in the window, for the mouse in menus.
    addons::ui::UiMouseArea mouseArea;
};

// Was je nach Aufrufer verschieden ist (Szenenverwaltung der Runtime bzw. des Editors).
struct GameSimulationHooks
{
    // Prefab-Spawn aus Scripts; null = nicht verfuegbar.
    const script::PrefabInstantiateFn* instantiatePrefab = nullptr;
    // Nach erfolgreichem Spawn (Zuordnung der neuen Root zur Szene des Aufrufers).
    const std::function<void(EntityID owner, EntityID root)>* prefabInstantiated = nullptr;
    // Zerstoert ein Objekt samt Kindern (Destroy aus Scripts, fertige Effekte).
    std::function<void(EntityID)> destroyEntity;
    // Szenenwechsel aus Scripts (LoadScene); leer = ignoriert.
    std::function<void(const script::SceneLoadRequest&)> loadScene;
    // QuitGame from scripts, called inside RunFrame; empty = ignored.
    std::function<void()> quit;
    // Fuer SetMaterialParameter der Scripts; null = nicht verfuegbar.
    renderer::MaterialSystem* materials = nullptr;
    // Worker pool of the engine for IScriptContext::GetJobSystem(); null = not available.
    jobs::JobSystem* jobs = nullptr;
    // For IScriptContext::GetRenderSettings(); null = not available.
    script::IRenderSettingsService* renderSettings = nullptr;
    // Sprites and 2D cameras for scripts, from the host (2D addon); null = no 2D.
    script::ISprite2DService* sprites2d = nullptr;
    // Bodies and shapes of another addon for the physics (2D rigidbodies); null = none.
    const physics::IPhysicsShapeSource* physicsShapes = nullptr;
};

class GameSimulation
{
public:
    GameSimulation();
    ~GameSimulation();
    GameSimulation(const GameSimulation&) = delete;
    GameSimulation& operator=(const GameSimulation&) = delete;

    // Vor dem ersten Frame: Basis fuer Audio-Clips, Ausgabe an/aus.
    void SetAssetRoot(const std::filesystem::path& assetRoot);
    void SetAudioDevice(bool enabled) noexcept { m_audioDevice = enabled; }
    void SetProjectSettings(const ProjectSettings& settings);
    [[nodiscard]] bool ActionDown(std::string_view name) const;
    [[nodiscard]] bool ActionHit(std::string_view name) const;

    // One full simulation frame in the fixed order described at the top of this
    // file. Returns the scaled delta. Prefer this over calling the steps below
    // one by one.
    float RunFrame(ecs::World& world, float unscaledDeltaSeconds, const platform::IInput* input,
                   const GameSimulationHooks& hooks, const GameFrameSteps& steps);

    // Spielzeit um das ungeskalierte Delta fortschreiben (TimeScale aus dem
    // letzten Frame) und den Bildschirmtext leeren. Liefert das skalierte Delta.
    // Das gemessene Delta wird an die Bildanzeige angepasst (FrameDeltaClock):
    // bei VSync rastet es auf ganze Bildperioden ein, sonst wird es geglaettet.
    // Das gemessene Frame-Delta schwankt bei VSync stark, obwohl die Bilder
    // gleichmaessig erscheinen - bewegte Objekte wuerden sonst zittern.
    float BeginFrame(float unscaledDeltaSeconds);

    // Bildwiederholrate des Monitors (Hz, <= 0 unbekannt) und ob mit VSync
    // praesentiert wird. Vor RunFrame setzen, gern jeden Frame (Monitorwechsel).
    void SetDisplay(double refreshHz, bool vsync) noexcept { m_frameClock.SetDisplay(refreshHz, vsync); }

    void UpdateScripts(ecs::World& world, const platform::IInput* input, const GameSimulationHooks& hooks);

    // OnLateUpdate der Scripts aus UpdateScripts: nach Physik und Animation,
    // vor dem TransformSystem (Kameras folgen der Pose dieses Frames).
    void LateUpdateScripts(ecs::World& world, const platform::IInput* input, const GameSimulationHooks& hooks);

    // Nach dem TransformSystem: Audio-Quellen/Listener und Partikel an der aktuellen Pose.
    void UpdateLate(ecs::World& world, const GameSimulationHooks& hooks);

    // Nicht-additiver Szenenwechsel: Trigger, Events, Physikkoerper, Klaenge und
    // Partikel der alten Szene verwerfen.
    void ResetForSceneChange();

    // Physik und Audio beenden, Spielzeit zuruecksetzen (Ende von Play im Editor).
    void Shutdown();

    [[nodiscard]] script::ScriptClock& Clock() noexcept { return m_clock; }
    [[nodiscard]] addons::text::TextRenderer& Text() noexcept { return m_text; }
    [[nodiscard]] particles::ParticleSystem& Particles() noexcept { return m_particles; }
    [[nodiscard]] addons::ui::UiSystem& Ui() noexcept { return m_ui; }
    [[nodiscard]] addons::ui::UiMenuControl& Menu() noexcept { return m_menu; }
    [[nodiscard]] float DeltaSeconds() const noexcept { return m_deltaSeconds; }
    // The physics of the game for hosts (Krom:: 2D wrapper), started on first use;
    // null in builds without physics.
    [[nodiscard]] script::IPhysicsService* PhysicsService();

private:
    struct Backends;   // Physik/Audio (optional gebaut, siehe CMake)

    void UpdateUiInput(ecs::World& world, const platform::IInput* input, const addons::ui::UiMouseArea& mouseArea);
    void ApplyScriptRequests(ecs::World& world, const GameSimulationHooks& hooks);
    // Root motion of the last animation update (AnimationPlayerComponent with
    // applyRootMotion): moves the transform, or drives a character controller /
    // dynamic rigidbody on the object or above it as velocity.
    void ApplyRootMotion(ecs::World& world, float deltaSeconds);
    // Baut die Dienste einer Script-Phase (Physik, Audio, Partikel, ...) und
    // ruft fn(services) auf; die Dienst-Adapter leben nur waehrenddessen.
    template<typename Fn>
    void WithScriptServices(ecs::World& world, const platform::IInput* input,
                            const GameSimulationHooks& hooks, Fn&& fn);

    std::unique_ptr<Backends>             m_backends;
    script::ScriptClock                   m_clock;
    FixedTimestep                         m_fixedStep;
    FrameDeltaClock                       m_frameClock;
    bool                                  m_fixedStepConfigured = false;
    bool                                  m_audioDevice = true;
    ProjectSettings                       m_projectSettings;
    struct ActionState { bool down = false; bool hit = false; };
    std::vector<ActionState>              m_actionStates;
    std::filesystem::path                 m_assetRoot;
    float                                 m_deltaSeconds = 0.f;
    collision::SceneQueries               m_sceneQueries;
    script::ScriptTriggerSystem           m_triggers;
    std::vector<script::ScriptEvent>      m_pendingEvents;
    std::vector<EntityID>                 m_pendingDestroy;
    std::optional<script::SceneLoadRequest> m_pendingSceneLoad;
    bool                                  m_pendingQuit = false;
    std::vector<EntityID>                 m_scriptEntities;
    addons::text::TextRenderer            m_text;
    particles::ParticleSystem             m_particles;
    addons::ui::UiSystem                  m_ui;
    addons::ui::UiMenuControl             m_menu;
    std::vector<addons::ui::UiEvent>      m_uiEvents;
    MaterialParameterInstances            m_materialInstances;
    // Animation system of the current frame (RunFrame); scripts reach controllers through it.
    addons::animation::AnimationSystem*   m_animation = nullptr;
    // Bodies root motion drove last frame (stopped once when it ends).
    std::vector<EntityID>                 m_rootMotionBodies;
    std::vector<EntityID>                 m_rootMotionBodiesNow;
};

} // namespace engine::gameplay
