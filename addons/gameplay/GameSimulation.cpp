// =============================================================================
// KROM Engine - addons/gameplay/GameSimulation.cpp
// Uebernommen aus der Runtime-Schleife (src/app/KromWrapper.cpp, Run()).
// =============================================================================
#include "addons/gameplay/GameSimulation.hpp"
#include <utility>
#include "addons/animation/AnimationSystem.hpp"
#include "addons/animation/AnimationScriptService.hpp"
#include "scene/BoundsSystem.hpp"
#include "scene/TransformSystem.hpp"
#include "addons/particles/ParticleScriptService.hpp"
#include "addons/physics/PhysicsComponents.hpp"
#include "ecs/Components.hpp"
#include "addons/script/ITextService.hpp"
#include "addons/script/IUiService.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <optional>
#include <cmath>

#ifndef KROM_GAMEPLAY_HAS_PHYSICS
#define KROM_GAMEPLAY_HAS_PHYSICS 0
#endif
#ifndef KROM_GAMEPLAY_HAS_AUDIO
#define KROM_GAMEPLAY_HAS_AUDIO 0
#endif

#if KROM_GAMEPLAY_HAS_PHYSICS
#include "addons/physics/PhysicsWorld.hpp"
#include "addons/script/IPhysicsService.hpp"
#endif
#if KROM_GAMEPLAY_HAS_AUDIO
#include "addons/audio/AudioSystem.hpp"
#include "addons/script/IAudioService.hpp"
#endif

namespace engine::gameplay {

namespace {

// Verbindet die Script-Schnittstelle mit dem Text-Overlay.
class TextScriptService final : public script::ITextService
{
public:
    explicit TextScriptService(addons::text::TextRenderer& text) noexcept : m_text(text) {}

    void Draw(std::string_view text, float x, float y, float size, const math::Vec4& color) override
    { m_text.Draw(text, x, y, size, color); }
    math::Vec2 Measure(std::string_view text, float size) override { return m_text.Measure(text, size); }
    math::Vec2 ScreenSize() const override { return m_text.ViewportSize(); }

private:
    addons::text::TextRenderer& m_text;
};

// Connects the script interface to the UI layouts.
class UiScriptService final : public script::IUiService
{
public:
    UiScriptService(addons::ui::UiSystem& ui, addons::ui::UiMenuControl& menu, ecs::World& world) noexcept
        : m_ui(ui), m_menu(menu), m_world(world) {}

    bool Set(EntityID entity, std::string_view name, script::UiValue kind, const math::Vec2& value) override
    {
        if (kind == script::UiValue::Focus)
        {
            std::string error;
            if (!m_menu.Focus(m_ui, m_world, entity, name, error))
                m_ui.WarnOnce("UI: FocusUi: " + error);
            return error.empty();
        }
        addons::ui::UiElement* element = Find(entity, name, kind);
        if (!element)
            return false;
        if (!std::isfinite(value.x) || !std::isfinite(value.y))
            return false;
        using addons::ui::UiSizeMode;
        const auto write = [&](auto& target, auto next) {
            if (target == next)
                return;
            target = next;
            m_ui.Changed(entity);
        };
        switch (kind)
        {
        case script::UiValue::Value:   write(element->bar.value, std::clamp(value.x, 0.f, 1.f)); break;
        case script::UiValue::Visible: write(element->visible, value.x != 0.f); break;
        case script::UiValue::Enabled: write(element->button.enabled, value.x != 0.f); break;
        case script::UiValue::Opacity: write(element->opacity, std::clamp(value.x, 0.f, 1.f)); break;
        case script::UiValue::Offset:
            write(element->x.offset, value.x);
            write(element->y.offset, value.y);
            break;
        case script::UiValue::Focus: break;
        case script::UiValue::Size:
        {
            const auto sized = [](const addons::ui::UiAxis& axis) { return axis.mode == UiSizeMode::Fixed || axis.mode == UiSizeMode::Percent; };
            if (!sized(element->x) && !sized(element->y))
                m_ui.WarnOnce("UI: the size of '" + std::string(name) + "' comes from its content or parent, SetUiSize has no effect");
            write(element->x.size, std::max(value.x, 0.f));
            write(element->y.size, std::max(value.y, 0.f));
            break;
        }
        }
        return true;
    }

    bool Get(EntityID entity, std::string_view name, script::UiValue kind, math::Vec2& out) override
    {
        const addons::ui::UiElement* element = Find(entity, name, kind);
        if (!element)
            return false;
        switch (kind)
        {
        case script::UiValue::Value:   out = {element->bar.value, 0.f}; break;
        case script::UiValue::Visible: out = {element->visible ? 1.f : 0.f, 0.f}; break;
        case script::UiValue::Enabled: out = {element->button.enabled ? 1.f : 0.f, 0.f}; break;
        case script::UiValue::Opacity: out = {element->opacity, 0.f}; break;
        case script::UiValue::Offset:  out = {element->x.offset, element->y.offset}; break;
        case script::UiValue::Size:    out = {element->x.size, element->y.size}; break;
        case script::UiValue::Focus:   return false;
        }
        return true;
    }

    bool SetString(EntityID entity, std::string_view name, script::UiString kind, std::string_view value) override
    {
        std::string* target = FindString(entity, name, kind);
        if (!target)
            return false;
        if (*target != value)
        {
            *target = value;
            m_ui.Changed(entity);
        }
        return true;
    }

    bool GetString(EntityID entity, std::string_view name, script::UiString kind, std::string& out) override
    {
        const std::string* source = FindString(entity, name, kind);
        if (source)
            out = *source;
        return source != nullptr;
    }

    bool SetColors(EntityID entity, std::string_view name, const std::array<math::Vec4, 4>& corners) override
    {
        addons::ui::UiFill* fill = FindFill(entity, name);
        if (!fill)
            return false;
        if (!Same(fill->Corners(), corners))
        {
            const std::array<math::Vec4, 4> one{corners[0], corners[0], corners[0], corners[0]};
            fill->mode = Same(one, corners) ? addons::ui::UiFillMode::Solid : addons::ui::UiFillMode::Corners;
            fill->colors = corners;
            m_ui.Changed(entity);
        }
        return true;
    }

    bool GetColors(EntityID entity, std::string_view name, std::array<math::Vec4, 4>& corners) override
    {
        const addons::ui::UiFill* fill = FindFill(entity, name);
        if (fill)
            corners = fill->Corners();
        return fill != nullptr;
    }

    bool SetShown(EntityID entity, bool shown) override
    {
        UiLayoutComponent* component = Component(entity);
        if (component)
            component->visible = shown;
        return component != nullptr;
    }

    bool IsShown(EntityID entity) override
    {
        const UiLayoutComponent* component = Component(entity);
        return component && component->visible;
    }

private:
    static bool Same(const std::array<math::Vec4, 4>& a, const std::array<math::Vec4, 4>& b)
    {
        return std::equal(a.begin(), a.end(), b.begin(), [](const math::Vec4& p, const math::Vec4& q) {
            return p.x == q.x && p.y == q.y && p.z == q.z && p.w == q.w;
        });
    }
    addons::ui::UiElement* WithValue(addons::ui::UiElement* element, std::string_view name, bool has, const char* what)
    {
        if (element && !has)
        {
            m_ui.WarnOnce("UI: '" + std::string(name) + "' has no " + what);
            return nullptr;
        }
        return element;
    }
    addons::ui::UiElement* Find(EntityID entity, std::string_view name, script::UiValue kind)
    {
        using addons::ui::UiElementType;
        addons::ui::UiElement* element = m_ui.Element(m_world, entity, name);
        if (element && kind == script::UiValue::Value)
            return WithValue(element, name, element->type == UiElementType::Bar, "value, it is no bar");
        if (element && kind == script::UiValue::Enabled)
            return WithValue(element, name, addons::ui::UiIsControl(element->type), "'enabled', it is no button or text field");
        return element;
    }
    std::string* FindString(EntityID entity, std::string_view name, script::UiString kind)
    {
        addons::ui::UiElement* element = m_ui.Element(m_world, entity, name);
        if (!element)
            return nullptr;
        const bool text = kind == script::UiString::Text;
        element = WithValue(element, name, text ? addons::ui::UiHasText(element->type) : addons::ui::UiHasImage(element->type),
                            text ? "text" : "picture");
        return !element ? nullptr : text ? &element->text.text : &element->image.path;
    }
    addons::ui::UiFill* FindFill(EntityID entity, std::string_view name)
    {
        addons::ui::UiElement* element = m_ui.Element(m_world, entity, name);
        return !element ? nullptr : element->type == addons::ui::UiElementType::Bar ? &element->bar.fill : &element->fill;
    }
    UiLayoutComponent* Component(EntityID entity)
    {
        UiLayoutComponent* component = m_world.IsAlive(entity) ? m_world.Get<UiLayoutComponent>(entity) : nullptr;
        if (!component)
            m_ui.WarnOnce("UI: a script shows or hides the UI layout of an object that has none");
        return component;
    }

    addons::ui::UiSystem&      m_ui;
    addons::ui::UiMenuControl& m_menu;
    ecs::World&                m_world;
};

#if KROM_GAMEPLAY_HAS_AUDIO
// Verbindet die Script-Schnittstelle mit der Wiedergabe — engine_script kennt
// das Audio-Addon nicht.
class AudioScriptService final : public script::IAudioService
{
public:
    explicit AudioScriptService(audio::AudioSystem& audio) noexcept : m_audio(audio) {}

    bool Play(EntityID entity) override { return m_audio.Play(entity); }
    bool Stop(EntityID entity) override { return m_audio.Stop(entity); }
    bool IsPlaying(EntityID entity) const override { return m_audio.IsPlaying(entity); }
    bool PlayOneShot(std::string_view clipPath, float volume) override
    { return m_audio.PlayOneShot(clipPath, volume); }
    bool PlayOneShotAt(std::string_view clipPath, const math::Vec3& position, float volume) override
    { return m_audio.PlayOneShotAt(clipPath, position, volume); }

private:
    audio::AudioSystem& m_audio;
};
#endif

#if KROM_GAMEPLAY_HAS_PHYSICS
// Verbindet die Script-Schnittstelle mit der Simulation — engine_script kennt
// das Physics-Addon nicht.
void InitializePhysics(physics::PhysicsWorld& physicsWorld, const ProjectSettings& project)
{
    if (physicsWorld.IsInitialized())
        return;
    physics::PhysicsSettings settings;
    settings.gravity = project.gravity;
    settings.collisionMask = project.collisionMask;
    physicsWorld.Initialize(settings);
}

class PhysicsScriptService final : public script::IPhysicsService
{
public:
    explicit PhysicsScriptService(physics::PhysicsWorld& physics) noexcept : m_physics(physics) {}

    bool AddForce(EntityID entity, const math::Vec3& force) override
    { return m_physics.AddForce(entity, force); }
    bool AddImpulse(EntityID entity, const math::Vec3& impulse) override
    { return m_physics.AddImpulse(entity, impulse); }
    bool SetLinearVelocity(EntityID entity, const math::Vec3& velocity) override
    { return m_physics.SetLinearVelocity(entity, velocity); }
    bool GetLinearVelocity(EntityID entity, math::Vec3& outVelocity) const override
    { return m_physics.GetLinearVelocity(entity, outVelocity); }
    bool SetGravity(const math::Vec3& gravity) override
    { return m_physics.SetGravity(gravity); }
    [[nodiscard]] math::Vec3 GetGravity() const override
    { return m_physics.Gravity(); }
    bool SetCharacterMove(EntityID entity, const math::Vec3& velocity) override
    { return m_physics.SetCharacterMove(entity, velocity); }
    bool CharacterJump(EntityID entity, float speed) override
    { return m_physics.CharacterJump(entity, speed); }
    bool IsCharacterGrounded(EntityID entity) const override
    { return m_physics.IsCharacterGrounded(entity); }
    bool Raycast(const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                 collision::RaycastHit& outHit, EntityID ignoreEntity) const override
    { return m_physics.Raycast(origin, direction, maxDistance, outHit, ignoreEntity); }

private:
    physics::PhysicsWorld& m_physics;
};

// The ground for foot placement — engine_animation does not know the physics addon.
class PhysicsFootGround final : public addons::animation::IFootGroundQuery
{
public:
    PhysicsFootGround(const ecs::World& world, const physics::PhysicsWorld& physics) noexcept
        : m_world(world), m_physics(physics) {}

    bool Raycast(EntityID figure, const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                 addons::animation::FootGroundHit& out) const override
    {
        // The figure's own body (character or rigid body, on it or above it) is no ground.
        bool character = false;
        const EntityID body = BodyOf(figure, character);
        collision::RaycastHit hit;
        if (!m_physics.Raycast(origin, direction, maxDistance, hit, body.IsValid() ? body : figure))
            return false;
        out.position = hit.position;
        out.normal = hit.normal;
        return true;
    }

    bool IsAirborne(EntityID figure) const override
    {
        bool character = false;
        const EntityID body = BodyOf(figure, character);
        return character && m_physics.HasCharacter(body) && !m_physics.IsCharacterGrounded(body);
    }

private:
    EntityID BodyOf(EntityID figure, bool& character) const
    {
        character = false;
        for (EntityID current = figure; current.IsValid() && m_world.IsAlive(current);)
        {
            if (const auto* cc = m_world.Get<CharacterControllerComponent>(current); cc && cc->enabled)
            {
                character = true;
                return current;
            }
            if (const auto* rb = m_world.Get<RigidBodyComponent>(current); rb && rb->enabled)
                return current;
            const auto* parent = m_world.Get<ParentComponent>(current);
            current = parent ? parent->parent : NULL_ENTITY;
        }
        return NULL_ENTITY;
    }

    const ecs::World&            m_world;
    const physics::PhysicsWorld& m_physics;
};
#endif

} // namespace

struct GameSimulation::Backends
{
#if KROM_GAMEPLAY_HAS_PHYSICS
    physics::PhysicsWorld physics;
    std::optional<PhysicsScriptService> service;   // PhysicsService() for hosts
    // Kollisions-Events des letzten Physikschritts; zugestellt in der naechsten
    // Script-Phase (dort wirken Destroy/LoadScene aus Callbacks).
    std::vector<physics::CollisionEvent> pendingCollisions;
#endif
#if KROM_GAMEPLAY_HAS_AUDIO
    audio::AudioSystem audio;
#endif
};

script::IPhysicsService* GameSimulation::PhysicsService()
{
#if KROM_GAMEPLAY_HAS_PHYSICS
    InitializePhysics(m_backends->physics, m_projectSettings);
    if (!m_backends->service)
        m_backends->service.emplace(m_backends->physics);
    return &*m_backends->service;
#else
    return nullptr;
#endif
}

GameSimulation::GameSimulation()
    : m_backends(std::make_unique<Backends>())
{
    m_particles.SetPauseUnseen(true);
}

GameSimulation::~GameSimulation()
{
    Shutdown();
}

void GameSimulation::SetProjectSettings(const ProjectSettings& settings)
{
    m_projectSettings = settings;
    m_ui.SetReferenceSize(static_cast<float>(settings.uiReferenceWidth), static_cast<float>(settings.uiReferenceHeight));
    m_actionStates.assign(settings.actions.size(), {});
#if KROM_GAMEPLAY_HAS_PHYSICS
    m_backends->physics.Shutdown();
    m_backends->pendingCollisions.clear();
    m_fixedStepConfigured = false;
#endif
}

bool GameSimulation::ActionDown(std::string_view name) const
{
    for (size_t i = 0; i < m_actionStates.size(); ++i)
        if (m_projectSettings.actions[i].name == name)
            return m_actionStates[i].down;
    return false;
}

bool GameSimulation::ActionHit(std::string_view name) const
{
    for (size_t i = 0; i < m_actionStates.size(); ++i)
        if (m_projectSettings.actions[i].name == name)
            return m_actionStates[i].hit;
    return false;
}

void GameSimulation::SetAssetRoot(const std::filesystem::path& assetRoot)
{
    m_assetRoot = assetRoot;
    m_ui.SetAssetRoot(assetRoot);
#if KROM_GAMEPLAY_HAS_AUDIO
    m_backends->audio.SetAssetRoot(assetRoot);
#endif
}

float GameSimulation::BeginFrame(float measuredDeltaSeconds)
{
    const float unscaledDeltaSeconds = m_frameClock.Next(measuredDeltaSeconds);
    // Spielzeit: alles Gameplay (Scripts, Physik, Animation) laeuft mit dem
    // skalierten Delta; TimeScale aus dem letzten Frame.
    m_deltaSeconds = unscaledDeltaSeconds * m_clock.timeScale;
    m_clock.unscaledDeltaTime = unscaledDeltaSeconds;
    m_clock.deltaTime         = m_deltaSeconds;
    m_clock.time             += m_deltaSeconds;
    m_clock.unscaledTime     += unscaledDeltaSeconds;
    ++m_clock.frameCount;
    // Bildschirmtext gilt pro Frame.
    m_text.Clear();
    return m_deltaSeconds;
}

float GameSimulation::RunFrame(ecs::World& world, float unscaledDeltaSeconds,
                              const platform::IInput* input, const GameSimulationHooks& hooks,
                              const GameFrameSteps& steps)
{
    const float deltaSeconds = BeginFrame(unscaledDeltaSeconds);
    UpdateUiInput(world, input, steps.mouseArea);
    input = m_menu.GameInput();
    if (steps.beforeScripts)
        steps.beforeScripts(deltaSeconds);

    m_animation = steps.animation;
    UpdateScripts(world, input, hooks);

    // Animation after physics write-back: both write TransformComponent, the
    // animated pose wins for animated nodes.
    if (steps.animation)
    {
        steps.animation->Update(world, deltaSeconds);
        // Clip events reach OnEvent of the animator's scripts with the next script
        // update (after OnUpdate), like collision events.
        for (const addons::animation::FiredAnimationEvent& fired : steps.animation->FiredEvents())
            m_pendingEvents.push_back({fired.event->name, fired.entity, fired.entity, fired.event->value,
                                       math::Vec3{0.f, 0.f, 0.f}, fired.event->text});
        ApplyRootMotion(world, deltaSeconds);
        // Aim constraints, foot placement and IK change bones on top of the
        // animated pose, once the figures stand where root motion put them. Foot
        // placement asks the physics for the ground under the feet.
#if KROM_GAMEPLAY_HAS_PHYSICS
        if (m_backends->physics.IsInitialized())
        {
            const PhysicsFootGround ground(world, m_backends->physics);
            steps.animation->ApplyPoseCorrections(world, deltaSeconds, &ground);
        }
        else
#endif
            steps.animation->ApplyPoseCorrections(world, deltaSeconds);
    }

    // Nach Physik und Animation: Kameras folgen der Pose dieses Frames.
    LateUpdateScripts(world, input, hooks);

    if (steps.beforeTransforms)
        steps.beforeTransforms();

    if (steps.transforms)
        steps.transforms->Update(world);
    if (steps.bounds)
        steps.bounds->Update(world);

    UpdateLate(world, hooks);
    return deltaSeconds;
}

void GameSimulation::UpdateUiInput(ecs::World& world, const platform::IInput* input,
                                   const addons::ui::UiMouseArea& mouseArea)
{
    const math::Vec2 screen = m_text.ViewportSize();
    (void)m_ui.Update(world, static_cast<uint32_t>(screen.x), static_cast<uint32_t>(screen.y));
    m_uiEvents.clear();
    m_menu.Update(m_ui, input, mouseArea, m_uiEvents);
    // Reach OnEvent of the layout's object in this frame, also while time stands still.
    for (addons::ui::UiEvent& event : m_uiEvents)
        m_pendingEvents.push_back({std::move(event.name), event.entity, event.entity, 0.f,
                                   math::Vec3{0.f, 0.f, 0.f}, std::move(event.element)});
}

void GameSimulation::ApplyRootMotion(ecs::World& world, float deltaSeconds)
{
    m_rootMotionBodiesNow.clear();
    world.View<AnimationPlayerComponent>([&](EntityID entity, AnimationPlayerComponent& player) {
        if (!player.applyRootMotion || !player.hasRootMotion)
            return;
        auto* tf = world.Get<TransformComponent>(entity);
        if (!tf)
            return;
        const math::Vec3 scaled{player.rootMotionPosition.x * tf->localScale.x, player.rootMotionPosition.y * tf->localScale.y,
                                player.rootMotionPosition.z * tf->localScale.z};
        const math::Quat turn = player.rootMotionRotation;
        // World rotation from the local transforms (current this frame).
        const auto worldRotation = [&](EntityID id) {
            math::Quat rotation = math::Quat::Identity();
            for (uint32_t depth = 0u; id.IsValid() && depth < 1024u; ++depth)
            {
                if (const auto* t = std::as_const(world).Get<TransformComponent>(id))
                    rotation = t->localRotation * rotation;
                const auto* parent = std::as_const(world).Get<ParentComponent>(id);
                id = parent ? parent->parent : NULL_ENTITY;
            }
            return rotation.Normalized();
        };
        // The turn is about the animator's up axis; `target` is the animator or a body above it.
        const auto rotate = [&](EntityID target) {
            auto* targetTf = world.Get<TransformComponent>(target);
            if (!targetTf || std::abs(turn.w) >= 1.f - 1e-7f)
                return;
            if (target == entity)
                targetTf->localRotation = (targetTf->localRotation * turn).Normalized();
            else
            {
                const math::Quat animatorWorld = worldRotation(entity);
                const math::Quat worldTurn = animatorWorld * turn * animatorWorld.Conjugate();
                const auto* parent = std::as_const(world).Get<ParentComponent>(target);
                const math::Quat parentWorld = parent ? worldRotation(parent->parent) : math::Quat::Identity();
                targetTf->localRotation =
                    (parentWorld.Conjugate() * worldTurn * parentWorld * targetTf->localRotation).Normalized();
            }
            targetTf->dirty = true;
            ++targetTf->localVersion;
        };

#if KROM_GAMEPLAY_HAS_PHYSICS
        // A character or dynamic body on the object or above it is moved by the
        // physics: the motion becomes its velocity for the next physics step.
        EntityID body = NULL_ENTITY;
        bool character = false;
        for (EntityID current = entity; current.IsValid() && !body.IsValid();)
        {
            if (const auto* cc = std::as_const(world).Get<CharacterControllerComponent>(current); cc && cc->enabled)
            {
                body = current;
                character = true;
            }
            else if (const auto* rb = std::as_const(world).Get<RigidBodyComponent>(current);
                     rb && rb->enabled && rb->type == RigidBodyType::Dynamic)
                body = current;
            const auto* parent = std::as_const(world).Get<ParentComponent>(current);
            current = parent ? parent->parent : NULL_ENTITY;
        }
        physics::PhysicsWorld& physicsWorld = m_backends->physics;
        if (body.IsValid() && physicsWorld.IsInitialized())
        {
            if (!(deltaSeconds > 0.f))
                return;
            // World-space motion: the animator's world rotation/scale of the last transform update.
            math::Vec3 move = tf->localRotation.Rotate(scaled);
            if (const auto* parent = std::as_const(world).Get<ParentComponent>(entity); parent && parent->parent.IsValid())
                if (const auto* parentWorld = std::as_const(world).Get<WorldTransformComponent>(parent->parent))
                    move = parentWorld->matrix.TransformDirection(move);
            const math::Vec3 velocity = move * (1.f / deltaSeconds);
            if (character)
                (void)physicsWorld.SetCharacterMove(body, velocity);
            else
            {
                math::Vec3 current{};
                (void)physicsWorld.GetLinearVelocity(body, current);
                (void)physicsWorld.SetLinearVelocity(body, {velocity.x, current.y, velocity.z});
            }
            rotate(body);
            m_rootMotionBodiesNow.push_back(body);
            return;
        }
#endif
        tf->localPosition += tf->localRotation.Rotate(scaled);
        tf->dirty = true;
        ++tf->localVersion;
        rotate(entity);
    });

#if KROM_GAMEPLAY_HAS_PHYSICS
    // Root motion ended (clip without it, animator off): stop the horizontal move once.
    physics::PhysicsWorld& physicsWorld = m_backends->physics;
    for (const EntityID body : m_rootMotionBodies)
    {
        if (std::find(m_rootMotionBodiesNow.begin(), m_rootMotionBodiesNow.end(), body) != m_rootMotionBodiesNow.end() ||
            !world.IsAlive(body) || !physicsWorld.IsInitialized())
            continue;
        if (physicsWorld.HasCharacter(body))
            (void)physicsWorld.SetCharacterMove(body, {});
        else
        {
            math::Vec3 current{};
            if (physicsWorld.GetLinearVelocity(body, current))
                (void)physicsWorld.SetLinearVelocity(body, {0.f, current.y, 0.f});
        }
    }
#endif
    m_rootMotionBodies.swap(m_rootMotionBodiesNow);
}

template<typename Fn>
void GameSimulation::WithScriptServices(ecs::World& world, const platform::IInput* input,
                                        const GameSimulationHooks& hooks, Fn&& fn)
{
    const std::function<bool(std::string_view, bool)> action = [this](std::string_view name, bool hit) {
        return hit ? ActionHit(name) : ActionDown(name);
    };

    script::ScriptServices services{};
    services.world              = &world;
    services.input              = input;
    services.action             = &action;
    services.instantiatePrefab  = hooks.instantiatePrefab;
    services.prefabInstantiated = hooks.prefabInstantiated;
    services.pendingDestroy     = &m_pendingDestroy;
    services.sceneQueries       = &m_sceneQueries;
    services.pendingSceneLoad   = &m_pendingSceneLoad;
    services.pendingEvents      = &m_pendingEvents;
    services.pendingQuit        = &m_pendingQuit;
    services.clock              = &m_clock;
    services.jobs               = hooks.jobs;
    services.renderSettings     = hooks.renderSettings;
    TextScriptService textService(m_text);
    services.text               = &textService;
    UiScriptService uiService(m_ui, m_menu, world);
    services.ui                 = &uiService;
    services.sprites2d          = hooks.sprites2d;
    particles::ParticleScriptService particleService(m_particles, world);
    services.particles          = &particleService;
    std::optional<addons::animation::AnimationScriptService> animationService;
    if (m_animation)
    {
        animationService.emplace(*m_animation, world);
        services.animation = &*animationService;
    }
    std::optional<MaterialScriptService> materialService;
    if (hooks.materials)
    {
        materialService.emplace(m_materialInstances, *hooks.materials, world);
        services.materials = &*materialService;
    }
#if KROM_GAMEPLAY_HAS_PHYSICS
    physics::PhysicsWorld& physicsWorld = m_backends->physics;
    // Vor den Scripts initialisieren, damit AddForce & Co. im ersten Frame greifen.
    InitializePhysics(physicsWorld, m_projectSettings);
    physicsWorld.SetShapeSource(hooks.physicsShapes);
    PhysicsScriptService physicsService(physicsWorld);
    services.physics = &physicsService;
#endif
#if KROM_GAMEPLAY_HAS_AUDIO
    audio::AudioSystem& audioSystem = m_backends->audio;
    if (!audioSystem.IsInitialized())
    {
        audioSystem.SetAssetRoot(m_assetRoot);
        audio::AudioSettings audioSettings{};
        audioSettings.noDevice = !m_audioDevice;
        audioSystem.Initialize(audioSettings);
    }
    AudioScriptService audioService(audioSystem);
    services.audio = &audioService;
#endif
    fn(services);
}

void GameSimulation::UpdateScripts(ecs::World& world, const platform::IInput* input,
                                   const GameSimulationHooks& hooks)
{
    const float deltaSeconds = m_deltaSeconds;

    for (size_t i = 0; i < m_actionStates.size(); ++i)
    {
        auto& state = m_actionStates[i];
        const auto& binding = m_projectSettings.actions[i];
        const bool keyBound = input && binding.key != platform::Key::Unknown;
        const bool down = (keyBound && input->KeyDown(binding.key)) ||
                          (input && binding.button != platform::GamepadButton::None && input->GamepadDown(binding.button));
        state.hit = !state.down && (down || (keyBound && input->KeyHit(binding.key)));
        state.down = down;
    }
    m_materialInstances.CollectDestroyed(world);

    WithScriptServices(world, input, hooks, [&](script::ScriptServices& services) {
#if KROM_GAMEPLAY_HAS_PHYSICS
        physics::PhysicsWorld& physicsWorld = m_backends->physics;
        if (!m_fixedStepConfigured)
            m_fixedStep.Configure(physicsWorld.FixedTimeStep(), physicsWorld.MaxSubSteps());
#endif
        m_fixedStepConfigured = true;
        m_clock.fixedDeltaTime = m_fixedStep.Step();

        m_scriptEntities.clear();
        world.ForEachAlive([&](EntityID id)
        {
            if (world.Has<script::ScriptList>(id))
                m_scriptEntities.push_back(id);
        });
        // Kollisionssicht fuer Raycast/Overlap — Stand: Transforms/Bounds des letzten Frames.
        if (!m_scriptEntities.empty())
            m_sceneQueries.BuildColliders(world);
        for (const EntityID id : m_scriptEntities)
        {
            if (!world.IsAlive(id))
                continue;
            if (auto* scripts = world.Get<script::ScriptList>(id))
                scripts->Update(deltaSeconds, id, services);
        }
        // Events aus OnUpdate zustellen (neu entstehende Events: naechster Frame).
        script::DispatchScriptEvents(world, services);
        m_triggers.Update(world, services);
#if KROM_GAMEPLAY_HAS_PHYSICS
        {
            const std::vector<physics::CollisionEvent> collisions = std::move(m_backends->pendingCollisions);
            m_backends->pendingCollisions.clear();
            for (const physics::CollisionEvent& event : collisions)
                script::DispatchCollision(world, event.enter, event.a, event.b, services);
        }
#endif
        // Destroy()/LoadScene() aus Scripts erst nach allen Updates ausfuehren —
        // sonst wuerden ScriptLists zerstoert, waehrend andere Scripts noch auf sie
        // zugreifen. Laeuft nach OnUpdate und nochmals nach OnFixedUpdate.
        ApplyScriptRequests(world, hooks);

        // Feste Schritte: pro Schritt OnFixedUpdate, dann ein Physikschritt.
        // Nach Scripts/Destroy/Szenenwechsel, vor dem TransformSystem: Sync liest
        // die von Scripts gesetzten Transforms, WriteBack markiert sie dirty.
        const uint32_t fixedSteps = m_fixedStep.Advance(deltaSeconds);
        // Only scripts that override OnFixedUpdate need the per-step write-back and
        // sync around it; without any the steps run as when there are no scripts.
        // Decided after OnUpdate (scripts are started) and before the first step: a
        // script that has none cannot add one during the steps.
        bool fixedScripts = false;
        for (const EntityID id : m_scriptEntities)
        {
            if (!world.IsAlive(id))
                continue;
            if (const auto* scripts = std::as_const(world).Get<script::ScriptList>(id); scripts && scripts->NeedsFixedUpdate(world, id))
            {
                fixedScripts = true;
                break;
            }
        }
#if KROM_GAMEPLAY_HAS_PHYSICS
        physicsWorld.Sync(world);
#endif
        for (uint32_t step = 0; step < fixedSteps; ++step)
        {
            if (fixedScripts)
            {
#if KROM_GAMEPLAY_HAS_PHYSICS
                // OnFixedUpdate sieht die echte Physik-Pose, nicht die interpolierte.
                if (step > 0u || m_clock.physicsInterpolation)
                    physicsWorld.WriteBack(world);
#endif
                for (const EntityID id : m_scriptEntities)
                {
                    if (!world.IsAlive(id))
                        continue;
                    if (auto* scripts = world.Get<script::ScriptList>(id))
                        scripts->FixedUpdate(m_clock.fixedDeltaTime, id, services);
                }
#if KROM_GAMEPLAY_HAS_PHYSICS
                physicsWorld.Sync(world);
#endif
            }
#if KROM_GAMEPLAY_HAS_PHYSICS
            physicsWorld.StepFixed(fixedSteps - step);
#endif
        }
#if KROM_GAMEPLAY_HAS_PHYSICS
        physicsWorld.WriteBack(world, m_clock.physicsInterpolation ? m_fixedStep.Alpha() : 1.f);
        {
            std::vector<physics::CollisionEvent> collisions = physicsWorld.TakeCollisionEvents();
            m_backends->pendingCollisions.insert(m_backends->pendingCollisions.end(),
                                                 collisions.begin(), collisions.end());
        }
#endif
        // Events aus OnFixedUpdate kommen mit der naechsten Zustellung (naechster Frame).
        ApplyScriptRequests(world, hooks);
    });
}

void GameSimulation::LateUpdateScripts(ecs::World& world, const platform::IInput* input,
                                       const GameSimulationHooks& hooks)
{
    if (m_scriptEntities.empty())
        return;
    WithScriptServices(world, input, hooks, [&](script::ScriptServices& services) {
        for (const EntityID id : m_scriptEntities)
        {
            if (!world.IsAlive(id))
                continue;
            if (auto* scripts = world.Get<script::ScriptList>(id))
                scripts->LateUpdate(m_deltaSeconds, id, services);
        }
        ApplyScriptRequests(world, hooks);
    });
}

void GameSimulation::UpdateLate(ecs::World& world, const GameSimulationHooks& hooks)
{
#if KROM_GAMEPLAY_HAS_AUDIO
    // Nach dem TransformSystem: Quellen und Listener an der aktuellen Pose.
    m_backends->audio.Update(world);
#endif
    // Nach dem TransformSystem: Partikel entstehen an der aktuellen Pose.
    m_particles.Update(world, m_deltaSeconds);
    // Per SpawnEffect gestartete Effekte entfernen, wenn sie fertig sind.
    std::vector<EntityID> finishedEffects;
    m_particles.CollectFinishedEffects(world, finishedEffects);
    for (const EntityID id : finishedEffects)
        if (hooks.destroyEntity)
            hooks.destroyEntity(id);
}

void GameSimulation::ApplyScriptRequests(ecs::World& world, const GameSimulationHooks& hooks)
{
    for (const EntityID id : m_pendingDestroy)
    {
        if (!world.IsAlive(id))
            continue;
        if (hooks.destroyEntity)
            hooks.destroyEntity(id);
    }
    m_pendingDestroy.clear();
    if (m_pendingSceneLoad)
    {
        const script::SceneLoadRequest request = *m_pendingSceneLoad;
        m_pendingSceneLoad.reset();
        if (hooks.loadScene && (!request.path.empty() || request.index > 0))
            hooks.loadScene(request);
    }
    if (m_pendingQuit)
    {
        m_pendingQuit = false;
        if (hooks.quit)
            hooks.quit();
    }
}

void GameSimulation::ResetForSceneChange()
{
    m_rootMotionBodies.clear();
    m_materialInstances.Release();
    // Trigger-Kontakte der alten Szene ohne Exit-Callbacks verwerfen.
    m_triggers.Reset();
    m_pendingEvents.clear();
    m_ui.ResetValues();
    m_menu.CloseMenu();
#if KROM_GAMEPLAY_HAS_PHYSICS
    // Koerper der alten Szene verwerfen; der naechste Sync baut neu auf.
    m_backends->physics.Reset();
    m_backends->pendingCollisions.clear();
#endif
#if KROM_GAMEPLAY_HAS_AUDIO
    m_backends->audio.StopAll();
#endif
    m_particles.Clear();
}

void GameSimulation::Shutdown()
{
    m_rootMotionBodies.clear();
    m_materialInstances.Release();
    m_triggers.Reset();
    m_pendingEvents.clear();
    m_ui.ResetValues();
    m_menu.Reset();
    m_pendingDestroy.clear();
    m_pendingSceneLoad.reset();
    m_pendingQuit = false;
    m_scriptEntities.clear();
#if KROM_GAMEPLAY_HAS_PHYSICS
    m_backends->physics.Shutdown();
    m_backends->pendingCollisions.clear();
#endif
#if KROM_GAMEPLAY_HAS_AUDIO
    m_backends->audio.Shutdown();
#endif
    m_particles.Clear();
    m_text.Clear();
    m_fixedStep.Reset();
    m_fixedStepConfigured = false;
    m_frameClock.Reset();
    m_clock = script::ScriptClock{};
    m_deltaSeconds = 0.f;
}

} // namespace engine::gameplay
