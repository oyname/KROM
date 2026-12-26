#include "addons/script/IScriptContext.hpp"
#include <utility>
#include "core/Debug.hpp"
#include "scene/TransformSystem.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <vector>

namespace engine::script {

TransformComponent* IScriptContext::EditTransform(EntityID entity)
{
    TransformComponent* transform = Get<TransformComponent>(entity);
    if (transform)
    {
        transform->dirty = true;
        ++transform->localVersion;
    }
    return transform;
}

EntityID IScriptContext::FindEntity(std::string_view name)
{
    ecs::World* world = GetWorld();
    if (!world)
        return NULL_ENTITY;

    EntityID found = NULL_ENTITY;
    world->ForEachAlive([&](EntityID id)
    {
        if (found.IsValid())
            return;
        if (const auto* n = std::as_const(*world).Get<NameComponent>(id); n && n->name == name)
            found = id;
    });
    return found;
}

EntityID IScriptContext::FindChild(std::string_view name, EntityID parent)
{
    ecs::World* world = GetWorld();
    if (!world)
        return NULL_ENTITY;
    // Breitensuche: direkte Kinder zuerst.
    std::vector<EntityID> pending{Resolve(parent)};
    for (size_t i = 0u; i < pending.size() && i < 4096u; ++i)
    {
        const auto* children = std::as_const(*world).Get<ChildrenComponent>(pending[i]);
        if (!children)
            continue;
        for (const EntityID child : children->children)
        {
            if (!world->IsAlive(child))
                continue;
            if (const auto* n = std::as_const(*world).Get<NameComponent>(child); n && n->name == name)
                return child;
            pending.push_back(child);
        }
    }
    return NULL_ENTITY;
}

EntityID IScriptContext::GetRoot(EntityID entity)
{
    ecs::World* world = GetWorld();
    EntityID cursor = Resolve(entity);
    if (!world)
        return cursor;

    for (uint32_t depth = 0; depth < 1024u && world->IsAlive(cursor); ++depth)
    {
        const auto* parent = std::as_const(*world).Get<ParentComponent>(cursor);
        if (!parent || !world->IsAlive(parent->parent))
            break;
        cursor = parent->parent;
    }
    return cursor;
}

std::vector<EntityID> IScriptContext::FilterRoots(const std::vector<EntityID>& entities, bool ignoreSelf)
{
    const EntityID selfRoot = ignoreSelf ? GetRoot() : NULL_ENTITY;
    std::vector<EntityID> roots;
    for (const EntityID e : entities)
    {
        const EntityID root = GetRoot(e);
        if (ignoreSelf && root == selfRoot)
            continue;
        if (std::find(roots.begin(), roots.end(), root) == roots.end())
            roots.push_back(root);
    }
    return roots;
}

// ── Kollisionsabfragen ───────────────────────────────────────────────────────

bool IScriptContext::Raycast(const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                             collision::RaycastHit& outHit, bool ignoreSelf)
{
    const collision::SceneQueries* queries = GetSceneQueries();
    if (!queries || direction.LengthSq() <= math::EPSILON)
        return false;

    const collision::Ray ray{origin, direction.Normalized()};
    const EntityID selfRoot = ignoreSelf ? GetRoot() : NULL_ENTITY;
    // Kandidaten sind nach Distanz sortiert — erster Treffer ausserhalb der eigenen Hierarchie gewinnt.
    for (const collision::RaycastCandidate& candidate : queries->CollectRaycastCandidates(ray, maxDistance))
    {
        const EntityID root = GetRoot(candidate.entity);
        if (ignoreSelf && root == selfRoot)
            continue;
        outHit.entity   = root;
        outHit.distance = candidate.boundsDistance;
        outHit.position = ray.origin + ray.direction * candidate.boundsDistance;
        outHit.normal   = (outHit.position - candidate.sphere.center).Normalized();
        return true;
    }
    return false;
}

std::vector<EntityID> IScriptContext::OverlapSphere(const math::Vec3& center, float radius, bool ignoreSelf)
{
    const collision::SceneQueries* queries = GetSceneQueries();
    if (!queries)
        return {};
    return FilterRoots(queries->OverlapSphere({center, radius}), ignoreSelf);
}

std::vector<EntityID> IScriptContext::OverlapBox(const math::Vec3& center, const math::Vec3& halfExtents,
                                                 bool ignoreSelf)
{
    const collision::SceneQueries* queries = GetSceneQueries();
    if (!queries)
        return {};
    return FilterRoots(queries->OverlapAABB({center - halfExtents, center + halfExtents}), ignoreSelf);
}

// ── Physik ───────────────────────────────────────────────────────────────────

void IScriptContext::SetTimeScale(float scale) noexcept
{
    if (ScriptClock* clock = GetClock())
        clock->timeScale = (scale > 0.f) ? std::min(scale, 100.f) : 0.f;   // auch NaN → 0
}

bool IScriptContext::AddForce(const math::Vec3& force, EntityID entity)
{
    IPhysicsService* physics = GetPhysics();
    if (!physics)
        return false;
    if (IsFixedStep())
        return physics->AddForce(Resolve(entity), force);
    // Frame-Takt: Jolt sammelt Kraefte bis zum naechsten Schritt — bei mehreren
    // Frames pro Schritt summierten sie sich. Als Impuls F*dt bleibt der
    // Gesamtimpuls unabhaengig von der Framerate.
    const ScriptClock* clock = GetClock();
    const float dt = clock ? clock->deltaTime : DeltaTime();
    return physics->AddImpulse(Resolve(entity), force * dt);
}

bool IScriptContext::AddImpulse(const math::Vec3& impulse, EntityID entity)
{
    IPhysicsService* physics = GetPhysics();
    return physics && physics->AddImpulse(Resolve(entity), impulse);
}

bool IScriptContext::SetVelocity(const math::Vec3& velocity, EntityID entity)
{
    IPhysicsService* physics = GetPhysics();
    return physics && physics->SetLinearVelocity(Resolve(entity), velocity);
}

math::Vec3 IScriptContext::GetVelocity(EntityID entity)
{
    math::Vec3 velocity{0.f, 0.f, 0.f};
    if (IPhysicsService* physics = GetPhysics())
        (void)physics->GetLinearVelocity(Resolve(entity), velocity);
    return velocity;
}

bool IScriptContext::SetMoveVelocity(const math::Vec3& velocity, EntityID entity)
{
    IPhysicsService* physics = GetPhysics();
    return physics && physics->SetCharacterMove(Resolve(entity), velocity);
}

bool IScriptContext::Jump(float speed, EntityID entity)
{
    IPhysicsService* physics = GetPhysics();
    return physics && physics->CharacterJump(Resolve(entity), speed);
}

bool IScriptContext::IsGrounded(EntityID entity)
{
    IPhysicsService* physics = GetPhysics();
    return physics && physics->IsCharacterGrounded(Resolve(entity));
}

// ── Audio ────────────────────────────────────────────────────────────────────

bool IScriptContext::PlayAudio(EntityID entity)
{
    IAudioService* audio = GetAudio();
    return audio && audio->Play(Resolve(entity));
}

bool IScriptContext::StopAudio(EntityID entity)
{
    IAudioService* audio = GetAudio();
    return audio && audio->Stop(Resolve(entity));
}

bool IScriptContext::IsAudioPlaying(EntityID entity)
{
    IAudioService* audio = GetAudio();
    return audio && audio->IsPlaying(Resolve(entity));
}

bool IScriptContext::PlayOneShot(std::string_view clipPath, float volume)
{
    IAudioService* audio = GetAudio();
    return audio && audio->PlayOneShot(clipPath, volume);
}

bool IScriptContext::PlayOneShotAt(std::string_view clipPath, const math::Vec3& position, float volume)
{
    IAudioService* audio = GetAudio();
    return audio && audio->PlayOneShotAt(clipPath, position, volume);
}

// ── Animation ────────────────────────────────────────────────────────────────

namespace {

// Parameter by name with the expected kind; -1 when missing or of another kind.
int32_t AnimationParameterOfKind(IAnimationService* animation, EntityID entity, std::string_view name,
                                 std::initializer_list<AnimationParameterKind> kinds)
{
    if (!animation)
        return -1;
    const int32_t index = animation->FindParameter(entity, name);
    AnimationParameterKind kind{};
    if (index < 0 || !animation->GetParameterKind(entity, index, kind))
        return -1;
    for (const AnimationParameterKind allowed : kinds)
        if (kind == allowed)
            return index;
    static const char* const kNames[] = {"Float", "Int", "Bool", "Trigger"};
    const std::string text(name);
    Debug::LogWarning("IScriptContext: animation parameter '%s' is a %s parameter", text.c_str(),
                      kNames[static_cast<int>(kind)]);
    return -1;
}

} // namespace

int32_t IScriptContext::FindAnimationParameter(std::string_view name, EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation ? animation->FindParameter(Resolve(entity), name) : -1;
}

bool IScriptContext::SetAnimationFloat(std::string_view name, float value, EntityID entity)
{
    const EntityID id = Resolve(entity);
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name, {AnimationParameterKind::Float, AnimationParameterKind::Int});
    return index >= 0 && GetAnimation()->SetParameter(id, index, value);
}

bool IScriptContext::SetAnimationInt(std::string_view name, int value, EntityID entity)
{
    const EntityID id = Resolve(entity);
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name, {AnimationParameterKind::Int, AnimationParameterKind::Float});
    return index >= 0 && GetAnimation()->SetParameter(id, index, static_cast<float>(value));
}

bool IScriptContext::SetAnimationBool(std::string_view name, bool value, EntityID entity)
{
    const EntityID id = Resolve(entity);
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name, {AnimationParameterKind::Bool});
    return index >= 0 && GetAnimation()->SetParameter(id, index, value ? 1.f : 0.f);
}

bool IScriptContext::SetAnimationTrigger(std::string_view name, EntityID entity)
{
    const EntityID id = Resolve(entity);
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name, {AnimationParameterKind::Trigger});
    return index >= 0 && GetAnimation()->SetParameter(id, index, 1.f);
}

bool IScriptContext::ResetAnimationTrigger(std::string_view name, EntityID entity)
{
    const EntityID id = Resolve(entity);
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name, {AnimationParameterKind::Trigger});
    return index >= 0 && GetAnimation()->SetParameter(id, index, 0.f);
}

bool IScriptContext::SetAnimationParameter(int32_t index, float value, EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetParameter(Resolve(entity), index, value);
}

float IScriptContext::GetAnimationFloat(std::string_view name, EntityID entity)
{
    const EntityID id = Resolve(entity);
    float value = 0.f;
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name, {AnimationParameterKind::Float, AnimationParameterKind::Int});
    return index >= 0 && GetAnimation()->GetParameter(id, index, value) ? value : 0.f;
}

int IScriptContext::GetAnimationInt(std::string_view name, EntityID entity)
{
    const EntityID id = Resolve(entity);
    float value = 0.f;
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name, {AnimationParameterKind::Int, AnimationParameterKind::Float});
    return index >= 0 && GetAnimation()->GetParameter(id, index, value) ? static_cast<int>(std::lround(value)) : 0;
}

bool IScriptContext::GetAnimationBool(std::string_view name, EntityID entity)
{
    const EntityID id = Resolve(entity);
    float value = 0.f;
    const int32_t index = AnimationParameterOfKind(GetAnimation(), id, name,
                                                   {AnimationParameterKind::Bool, AnimationParameterKind::Trigger});
    return index >= 0 && GetAnimation()->GetParameter(id, index, value) && value != 0.f;
}

std::string_view IScriptContext::GetAnimationState(EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation ? animation->GetCurrentState(Resolve(entity)) : std::string_view{};
}

bool IScriptContext::IsAnimationState(std::string_view state, EntityID entity)
{
    return GetAnimationState(entity) == state;
}

float IScriptContext::GetAnimationNormalizedTime(EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation ? animation->GetNormalizedTime(Resolve(entity)) : 0.f;
}

bool IScriptContext::IsAnimationInTransition(EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->IsInTransition(Resolve(entity));
}

bool IScriptContext::CrossFadeAnimation(std::string_view state, float blendSeconds, EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->CrossFade(Resolve(entity), state, blendSeconds);
}

bool IScriptContext::GetRootMotionDelta(math::Vec3& position, math::Quat& rotation, EntityID entity)
{
    position = {};
    rotation = math::Quat::Identity();
    IAnimationService* animation = GetAnimation();
    return animation && animation->GetRootMotion(Resolve(entity), position, rotation);
}

bool IScriptContext::SetRootMotionEnabled(bool enabled, EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetApplyRootMotion(Resolve(entity), enabled);
}

bool IScriptContext::IsRootMotionEnabled(EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->GetApplyRootMotion(Resolve(entity));
}

bool IScriptContext::SetAimTarget(EntityID target, EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetAimTarget(Resolve(constrained), target);
}

bool IScriptContext::SetAimPoint(const math::Vec3& point, EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetAimPoint(Resolve(constrained), point);
}

bool IScriptContext::SetAimWeight(float weight, EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetAimWeight(Resolve(constrained), weight);
}

float IScriptContext::GetAimWeight(EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    float weight = 0.f;
    return animation && animation->GetAimWeight(Resolve(constrained), weight) ? weight : 0.f;
}

bool IScriptContext::SetIkTarget(EntityID target, EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetIkTarget(Resolve(constrained), target);
}

bool IScriptContext::SetIkPoint(const math::Vec3& point, EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetIkPoint(Resolve(constrained), point);
}

bool IScriptContext::SetIkWeight(float weight, EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetIkWeight(Resolve(constrained), weight);
}

float IScriptContext::GetIkWeight(EntityID constrained)
{
    IAnimationService* animation = GetAnimation();
    float weight = 0.f;
    return animation && animation->GetIkWeight(Resolve(constrained), weight) ? weight : 0.f;
}

bool IScriptContext::SetFootPlacementWeight(float weight, EntityID figure)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetFootPlacementWeight(Resolve(figure), weight);
}

float IScriptContext::GetFootPlacementWeight(EntityID figure)
{
    IAnimationService* animation = GetAnimation();
    float weight = 0.f;
    return animation && animation->GetFootPlacementWeight(Resolve(figure), weight) ? weight : 0.f;
}

bool IScriptContext::SetAnimationLayerWeight(std::string_view layer, float weight, EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    return animation && animation->SetLayerWeight(Resolve(entity), layer, weight);
}

float IScriptContext::GetAnimationLayerWeight(std::string_view layer, EntityID entity)
{
    IAnimationService* animation = GetAnimation();
    float weight = 0.f;
    return animation && animation->GetLayerWeight(Resolve(entity), layer, weight) ? weight : 0.f;
}

// ── Partikel ─────────────────────────────────────────────────────────────────

bool IScriptContext::SetMaterialParameter(std::string_view name, float value, EntityID entity)
{
    return SetMaterialParameter(name, math::Vec3{value, value, value}, entity);
}

bool IScriptContext::SetMaterialParameter(std::string_view name, const math::Vec2& value, EntityID entity)
{
    return SetMaterialParameter(name, math::Vec3{value.x, value.y, 0.f}, entity);
}

bool IScriptContext::SetMaterialParameter(std::string_view name, const math::Vec3& value, EntityID entity)
{
    IMaterialService* materials = GetMaterials();
    return materials && materials->SetParameter(Resolve(entity), name, value);
}

bool IScriptContext::SetMaterialUV(EntityID entity, const math::Vec2& scale, const math::Vec2& offset)
{
    IMaterialService* materials = GetMaterials();
    return materials && materials->SetUV(Resolve(entity), scale, offset);
}

bool IScriptContext::PlayParticles(EntityID entity)
{
    IParticleService* particles = GetParticles();
    return particles && particles->Play(Resolve(entity));
}

bool IScriptContext::StopParticles(bool clear, EntityID entity)
{
    IParticleService* particles = GetParticles();
    return particles && particles->Stop(Resolve(entity), clear);
}

bool IScriptContext::AreParticlesPlaying(EntityID entity)
{
    IParticleService* particles = GetParticles();
    return particles && particles->IsPlaying(Resolve(entity));
}

bool IScriptContext::BurstParticles(uint32_t count, EntityID entity)
{
    IParticleService* particles = GetParticles();
    return particles && particles->Burst(Resolve(entity), count);
}

bool IScriptContext::EmitParticlesAt(EntityID templateEntity, const math::Vec3& position, uint32_t count)
{
    IParticleService* particles = GetParticles();
    return particles && particles->EmitAt(templateEntity, position, count);
}

uint32_t IScriptContext::GetParticleCount(EntityID entity)
{
    IParticleService* particles = GetParticles();
    return particles ? particles->ParticleCount(Resolve(entity)) : 0u;
}

bool IScriptContext::SetEmitterTexture(EntityID emitter, const std::string& texturePath)
{
    auto* service = GetParticles();
    return service ? service->SetEmitterTexture(emitter, texturePath) : false;
}

bool IScriptContext::SetEmitterAtlasGrid(EntityID emitter, uint32_t columns, uint32_t rows)
{
    auto* service = GetParticles();
    return service ? service->SetEmitterAtlasGrid(emitter, columns, rows) : false;
}

bool IScriptContext::SetEmitterFrames(EntityID emitter, std::span<const ParticleFrame> frames)
{
    auto* service = GetParticles();
    return service ? service->SetEmitterFrames(emitter, frames) : false;
}

uint32_t IScriptContext::GetEmitterFrameCount(EntityID emitter)
{
    auto* service = GetParticles();
    return service ? service->GetEmitterFrameCount(emitter) : 0u;
}

ParticleID IScriptContext::SpawnParticle(EntityID emitter, const math::Vec3& position)
{
    auto* service = GetParticles();
    return service ? service->SpawnParticle(emitter, position) : NULL_PARTICLE;
}

bool IScriptContext::SetParticlePosition(ParticleID particle, const math::Vec3& position)
{
    auto* service = GetParticles();
    return service ? service->SetParticlePosition(particle, position) : false;
}

bool IScriptContext::SetParticleVelocity(ParticleID particle, const math::Vec3& velocity)
{
    auto* service = GetParticles();
    return service ? service->SetParticleVelocity(particle, velocity) : false;
}

bool IScriptContext::SetParticleMotionEnabled(ParticleID particle, bool enabled)
{
    auto* service = GetParticles();
    return service ? service->SetParticleMotionEnabled(particle, enabled) : false;
}

bool IScriptContext::SetParticleSize(ParticleID particle, const math::Vec2& size)
{
    auto* service = GetParticles();
    return service ? service->SetParticleSize(particle, size) : false;
}

bool IScriptContext::SetParticleFrame(ParticleID particle, uint32_t frame)
{
    auto* service = GetParticles();
    return service ? service->SetParticleFrame(particle, frame) : false;
}

bool IScriptContext::PlayParticleFrames(ParticleID particle, uint32_t firstFrame, uint32_t lastFrame, float fps, bool loop)
{
    auto* service = GetParticles();
    return service ? service->PlayParticleFrames(particle, firstFrame, lastFrame, fps, loop) : false;
}

bool IScriptContext::PlayParticleFramesOverLifetime(ParticleID particle, uint32_t firstFrame, uint32_t lastFrame)
{
    auto* service = GetParticles();
    return service ? service->PlayParticleFramesOverLifetime(particle, firstFrame, lastFrame) : false;
}

bool IScriptContext::SetParticleFrameProgress(ParticleID particle, uint32_t firstFrame, uint32_t lastFrame, float progress)
{
    auto* service = GetParticles();
    return service ? service->SetParticleFrameProgress(particle, firstFrame, lastFrame, progress) : false;
}

bool IScriptContext::SetParticleAnimationPaused(ParticleID particle, bool paused)
{
    auto* service = GetParticles();
    return service ? service->SetParticleAnimationPaused(particle, paused) : false;
}

std::optional<uint32_t> IScriptContext::GetParticleFrame(ParticleID particle)
{
    auto* service = GetParticles();
    return service ? service->GetParticleFrame(particle) : std::nullopt;
}

bool IScriptContext::IsParticleAlive(ParticleID particle)
{
    auto* service = GetParticles();
    return service ? service->IsParticleAlive(particle) : false;
}

bool IScriptContext::RemoveParticle(ParticleID particle)
{
    auto* service = GetParticles();
    return service ? service->RemoveParticle(particle) : false;
}

bool IScriptContext::PlayParticleClip(ParticleID particle, std::string_view name)
{
    auto* service = GetParticles();
    return service && service->PlayParticleClip(particle, name);
}

std::optional<ParticleClip> IScriptContext::FindEmitterClip(EntityID emitter, std::string_view name)
{
    auto* service = GetParticles();
    return service ? service->FindEmitterClip(emitter, name) : std::nullopt;
}

EntityID IScriptContext::SpawnEffect(std::string_view prefabPath, const math::Vec3& position,
                                     const math::Quat& rotation)
{
    const EntityID root = InstantiatePrefab(prefabPath, position, rotation);
    if (IParticleService* particles = GetParticles(); particles && root.IsValid())
        particles->DestroyWhenFinished(root);
    return root;
}

void IScriptContext::DrawScreenText(std::string_view text, float x, float y, float size,
                                    const math::Vec4& color)
{
    if (ITextService* service = GetText())
        service->Draw(text, x, y, size, color);
}

math::Vec2 IScriptContext::MeasureScreenText(std::string_view text, float size)
{
    ITextService* service = GetText();
    return service ? service->Measure(text, size) : math::Vec2{0.f, 0.f};
}

namespace {

// Virtual pixels of the 2D main camera to screen pixels: screen = (virtual - origin) * scale.
// ScreenToVirtual is affine, so two of its points give the mapping.
struct VirtualScreenMap
{
    math::Vec2 origin{0.f, 0.f};   // the virtual pixel at screen 0,0
    float scale = 1.f;             // screen pixels per virtual pixel
};

VirtualScreenMap MapOfVirtual(ISprite2DService* service)
{
    VirtualScreenMap map;
    if (!service)
        return map;
    const math::Vec2 a = service->ScreenToVirtual({0.f, 0.f});
    const math::Vec2 b = service->ScreenToVirtual({100.f, 0.f});
    const float virtualPer100 = b.x - a.x;
    if (!(virtualPer100 > 1e-4f))
        return map;   // no 2D camera
    map.origin = a;
    map.scale = 100.f / virtualPer100;
    return map;
}

} // namespace

void IScriptContext::DrawText2D(std::string_view text, float x, float y, float size, const math::Vec4& color)
{
    ITextService* service = GetText();
    if (!service || size <= 0.f)
        return;
    const VirtualScreenMap map = MapOfVirtual(GetSprites2D());
    service->Draw(text, (x - map.origin.x) * map.scale, (y - map.origin.y) * map.scale, size * map.scale, color);
}

math::Vec2 IScriptContext::MeasureText2D(std::string_view text, float size)
{
    ITextService* service = GetText();
    if (!service || size <= 0.f)
        return {0.f, 0.f};
    const VirtualScreenMap map = MapOfVirtual(GetSprites2D());
    const math::Vec2 measured = service->Measure(text, size * map.scale);
    return {measured.x / map.scale, measured.y / map.scale};
}

math::Vec2 IScriptContext::GetScreenSize()
{
    ITextService* service = GetText();
    return service ? service->ScreenSize() : math::Vec2{0.f, 0.f};
}

bool IScriptContext::SetUiText(std::string_view element, std::string_view value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->SetString(Resolve(entity), element, UiString::Text, value);
}

std::string IScriptContext::GetUiText(std::string_view element, EntityID entity)
{
    std::string value;
    if (IUiService* service = GetUi())
        (void)service->GetString(Resolve(entity), element, UiString::Text, value);
    return value;
}

bool IScriptContext::SetUiImage(std::string_view element, std::string_view value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->SetString(Resolve(entity), element, UiString::Image, value);
}

std::string IScriptContext::GetUiImage(std::string_view element, EntityID entity)
{
    std::string value;
    if (IUiService* service = GetUi())
        (void)service->GetString(Resolve(entity), element, UiString::Image, value);
    return value;
}

bool IScriptContext::SetUiValue(std::string_view element, float value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->Set(Resolve(entity), element, UiValue::Value, {value, 0.f});
}

float IScriptContext::GetUiValue(std::string_view element, EntityID entity)
{
    IUiService* service = GetUi();
    math::Vec2 value{0.f, 0.f};
    if (service)
        (void)service->Get(Resolve(entity), element, UiValue::Value, value);
    return value.x;
}

bool IScriptContext::SetUiOpacity(std::string_view element, float value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->Set(Resolve(entity), element, UiValue::Opacity, {value, 0.f});
}

float IScriptContext::GetUiOpacity(std::string_view element, EntityID entity)
{
    IUiService* service = GetUi();
    math::Vec2 value{0.f, 0.f};
    if (service)
        (void)service->Get(Resolve(entity), element, UiValue::Opacity, value);
    return value.x;
}

bool IScriptContext::SetUiVisible(std::string_view element, bool value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->Set(Resolve(entity), element, UiValue::Visible, {value ? 1.f : 0.f, 0.f});
}

bool IScriptContext::GetUiVisible(std::string_view element, EntityID entity)
{
    IUiService* service = GetUi();
    math::Vec2 value{0.f, 0.f};
    if (service)
        (void)service->Get(Resolve(entity), element, UiValue::Visible, value);
    return value.x != 0.f;
}

bool IScriptContext::SetUiEnabled(std::string_view element, bool value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->Set(Resolve(entity), element, UiValue::Enabled, {value ? 1.f : 0.f, 0.f});
}

bool IScriptContext::GetUiEnabled(std::string_view element, EntityID entity)
{
    IUiService* service = GetUi();
    math::Vec2 value{0.f, 0.f};
    if (service)
        (void)service->Get(Resolve(entity), element, UiValue::Enabled, value);
    return value.x != 0.f;
}

bool IScriptContext::SetUiOffset(std::string_view element, const math::Vec2& value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->Set(Resolve(entity), element, UiValue::Offset, value);
}

math::Vec2 IScriptContext::GetUiOffset(std::string_view element, EntityID entity)
{
    IUiService* service = GetUi();
    math::Vec2 value{0.f, 0.f};
    if (service)
        (void)service->Get(Resolve(entity), element, UiValue::Offset, value);
    return value;
}

bool IScriptContext::SetUiSize(std::string_view element, const math::Vec2& value, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->Set(Resolve(entity), element, UiValue::Size, value);
}

math::Vec2 IScriptContext::GetUiSize(std::string_view element, EntityID entity)
{
    IUiService* service = GetUi();
    math::Vec2 value{0.f, 0.f};
    if (service)
        (void)service->Get(Resolve(entity), element, UiValue::Size, value);
    return value;
}

bool IScriptContext::SetUiColor(std::string_view element, const math::Vec4& color, EntityID entity)
{
    return SetUiColor(element, std::array<math::Vec4, 4>{color, color, color, color}, entity);
}

bool IScriptContext::SetUiColor(std::string_view element, const std::array<math::Vec4, 4>& corners, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->SetColors(Resolve(entity), element, corners);
}

math::Vec4 IScriptContext::GetUiColor(std::string_view element, EntityID entity)
{
    return GetUiColors(element, entity)[0];
}

std::array<math::Vec4, 4> IScriptContext::GetUiColors(std::string_view element, EntityID entity)
{
    std::array<math::Vec4, 4> corners;
    corners.fill(math::Vec4{0.f, 0.f, 0.f, 0.f});
    if (IUiService* service = GetUi())
        (void)service->GetColors(Resolve(entity), element, corners);
    return corners;
}

bool IScriptContext::ShowUi(bool show, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->SetShown(Resolve(entity), show);
}

bool IScriptContext::IsUiShown(EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->IsShown(Resolve(entity));
}

bool IScriptContext::FocusUi(std::string_view element, EntityID entity)
{
    IUiService* service = GetUi();
    return service && service->Set(Resolve(entity), element, UiValue::Focus, {1.f, 0.f});
}

bool IScriptContext::PhysicsRaycast(const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                                    collision::RaycastHit& outHit, bool ignoreSelf)
{
    IPhysicsService* physics = GetPhysics();
    if (!physics)
        return false;
    const EntityID ignore = ignoreSelf ? GetRoot() : NULL_ENTITY;
    return physics->Raycast(origin, direction, maxDistance, outHit, ignore);
}

// ── Transform ────────────────────────────────────────────────────────────────

math::Vec3 IScriptContext::GetPosition(EntityID entity)
{
    const TransformComponent* t = Get<TransformComponent>(entity);
    return t ? t->localPosition : math::Vec3::Zero();
}

void IScriptContext::SetPosition(const math::Vec3& position, EntityID entity)
{
    if (TransformComponent* t = EditTransform(entity))
        t->localPosition = position;
}

void IScriptContext::Translate(const math::Vec3& delta, Space space, EntityID entity)
{
    if (TransformComponent* t = EditTransform(entity))
        t->localPosition += (space == Space::Local) ? t->localRotation.Rotate(delta) : delta;
}

math::Quat IScriptContext::GetRotation(EntityID entity)
{
    const TransformComponent* t = Get<TransformComponent>(entity);
    return t ? t->localRotation : math::Quat::Identity();
}

void IScriptContext::SetRotation(const math::Quat& rotation, EntityID entity)
{
    if (TransformComponent* t = EditTransform(entity))
        t->localRotation = rotation.Normalized();
}

void IScriptContext::SetRotationEulerDeg(float pitch, float yaw, float roll, EntityID entity)
{
    if (TransformComponent* t = EditTransform(entity))
        t->SetEulerDeg(pitch, yaw, roll);
}

void IScriptContext::RotateEulerDeg(float pitch, float yaw, float roll, Space space, EntityID entity)
{
    TransformComponent* t = EditTransform(entity);
    if (!t)
        return;
    if (space == Space::Local)
        t->RotateLocalEulerDeg(pitch, yaw, roll);
    else
        t->RotateWorldEulerDeg(pitch, yaw, roll);
}

math::Vec3 IScriptContext::GetScale(EntityID entity)
{
    const TransformComponent* t = Get<TransformComponent>(entity);
    return t ? t->localScale : math::Vec3::One();
}

void IScriptContext::SetScale(const math::Vec3& scale, EntityID entity)
{
    if (TransformComponent* t = EditTransform(entity))
        t->localScale = scale;
}

math::Vec3 IScriptContext::Forward(EntityID entity)
{
    return GetRotation(entity).Rotate(math::Vec3::Forward());
}

math::Vec3 IScriptContext::Right(EntityID entity)
{
    return GetRotation(entity).Rotate(math::Vec3::Right());
}

math::Vec3 IScriptContext::Up(EntityID entity)
{
    return GetRotation(entity).Rotate(math::Vec3::Up());
}

math::Vec3 IScriptContext::GetWorldPosition(EntityID entity)
{
    if (const WorldTransformComponent* w = Get<WorldTransformComponent>(entity))
    {
        // Current also right after a setter in this frame (before the
        // TransformSystem update); without a local transform the stored value.
        if (Has<TransformComponent>(entity))
            return TransformSystem::ComputeCurrentWorldTransform(*GetWorld(), Resolve(entity)).position;
        return w->position;
    }
    return GetPosition(entity);
}

math::Quat IScriptContext::GetWorldRotation(EntityID entity)
{
    if (const WorldTransformComponent* w = Get<WorldTransformComponent>(entity))
    {
        if (Has<TransformComponent>(entity))
            return TransformSystem::ComputeCurrentWorldTransform(*GetWorld(), Resolve(entity)).rotation;
        return w->rotation;
    }
    return GetRotation(entity);
}

// ── Hierarchy ────────────────────────────────────────────────────────────────

EntityID IScriptContext::GetParent(EntityID entity)
{
    ecs::World* world = GetWorld();
    const ParentComponent* parent = Get<ParentComponent>(entity);
    return world && parent && world->IsAlive(parent->parent) ? parent->parent : NULL_ENTITY;
}

bool IScriptContext::SetParent(EntityID parent, bool keepWorldTransform, EntityID entity)
{
    ecs::World* world = GetWorld();
    const EntityID child = Resolve(entity);
    if (!world || !world->IsAlive(child) || (parent.IsValid() && !world->IsAlive(parent)) || parent == child)
        return false;
    // Never below itself: the hierarchy would become a ring.
    EntityID cursor = parent;
    for (uint32_t depth = 0; cursor.IsValid() && world->IsAlive(cursor) && depth < 1024u; ++depth)
    {
        if (cursor == child)
            return false;
        const auto* up = std::as_const(*world).Get<ParentComponent>(cursor);
        cursor = up ? up->parent : NULL_ENTITY;
    }
    if (GetParent(child) == parent)
        return true;

    const bool hasWorld = world->Has<TransformComponent>(child) && world->Has<WorldTransformComponent>(child);
    const WorldTransformComponent before =
        keepWorldTransform && hasWorld ? TransformSystem::ComputeCurrentWorldTransform(*world, child) : WorldTransformComponent{};

    if (const auto* old = std::as_const(*world).Get<ParentComponent>(child))
    {
        const EntityID oldParent = old->parent;
        if (world->IsAlive(oldParent))
            if (auto* siblings = world->Get<ChildrenComponent>(oldParent))
                siblings->Remove(child);
        world->Remove<ParentComponent>(child);
    }
    if (parent.IsValid())
    {
        world->Add<ParentComponent>(child, ParentComponent{parent});
        if (!world->Has<ChildrenComponent>(parent))
            world->Add<ChildrenComponent>(parent);
        world->Get<ChildrenComponent>(parent)->Add(child);
    }

    TransformComponent* transform = EditTransform(child);
    if (!transform || !keepWorldTransform || !hasWorld)
        return true;
    // Local values that give the same world pose below the new parent.
    const bool parentCounts = parent.IsValid() && world->Has<TransformComponent>(parent) &&
                              world->Has<WorldTransformComponent>(parent);
    if (!parentCounts)
    {
        transform->localPosition = before.position;
        transform->localRotation = before.rotation;
        transform->localScale = before.scale;
        return true;
    }
    const WorldTransformComponent above = TransformSystem::ComputeCurrentWorldTransform(*world, parent);
    const auto divide = [](float value, float by) { return std::abs(by) > math::EPSILON ? value / by : value; };
    const math::Quat inverseRotation = above.rotation.Conjugate().Normalized();
    math::Vec3 position = inverseRotation.Rotate(before.position - above.position);
    if (transform->inheritParentScale)
        position = {divide(position.x, above.scale.x), divide(position.y, above.scale.y), divide(position.z, above.scale.z)};
    transform->localPosition = position;
    transform->localRotation = (inverseRotation * before.rotation).Normalized();
    transform->localScale = transform->inheritParentScale
        ? math::Vec3{divide(before.scale.x, above.scale.x), divide(before.scale.y, above.scale.y), divide(before.scale.z, above.scale.z)}
        : before.scale;
    return true;
}

// ── Input────────────────────────────────────────────────────────────────────

bool IScriptContext::KeyDown(platform::Key key) const
{
    const platform::IInput* input = GetInput();
    return input && input->KeyDown(key);
}

bool IScriptContext::KeyHit(platform::Key key) const
{
    const platform::IInput* input = GetInput();
    return input && input->KeyHit(key);
}

bool IScriptContext::KeyReleased(platform::Key key) const
{
    const platform::IInput* input = GetInput();
    return input && input->KeyReleased(key);
}

bool IScriptContext::MouseButtonDown(platform::MouseButton button) const
{
    const platform::IInput* input = GetInput();
    return input && input->MouseButtonDown(button);
}

bool IScriptContext::MouseButtonHit(platform::MouseButton button) const
{
    const platform::IInput* input = GetInput();
    return input && input->MouseButtonHit(button);
}

math::Vec2 IScriptContext::MouseDelta() const
{
    const platform::IInput* input = GetInput();
    if (!input)
        return math::Vec2::Zero();
    return {static_cast<float>(input->MouseDeltaX()), static_cast<float>(input->MouseDeltaY())};
}

float IScriptContext::MouseScroll() const
{
    const platform::IInput* input = GetInput();
    return input ? input->MouseScrollDelta() : 0.f;
}

float IScriptContext::Axis(platform::Key negative, platform::Key positive) const
{
    float value = 0.f;
    if (KeyDown(negative)) value -= 1.f;
    if (KeyDown(positive)) value += 1.f;
    return value;
}

// ── 2D ──────────────────────────────────────────────────────────────────────

bool IScriptContext::Set2DMode(EntityID camera, uint32_t virtualWidth, uint32_t virtualHeight, int stretch,
                               float pixelsPerUnit)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->Set2DMode(Resolve(camera), virtualWidth, virtualHeight, stretch, pixelsPerUnit);
}

bool IScriptContext::Set3DMode(EntityID camera, float fovYDeg)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->Set3DMode(Resolve(camera), fovYDeg);
}

bool IScriptContext::Is2DMode(EntityID camera)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->Is2DMode(Resolve(camera));
}

bool IScriptContext::SetCamera2DPosition(EntityID camera, const math::Vec2& topLeft)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetCamera2DPosition(Resolve(camera), topLeft);
}

math::Vec2 IScriptContext::ScreenToVirtual(const math::Vec2& windowPixel)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->ScreenToVirtual(windowPixel) : math::Vec2::Zero();
}

bool IScriptContext::SetSpriteFrame(uint32_t frame, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetFrame(Resolve(entity), frame);
}

uint32_t IScriptContext::GetSpriteFrame(EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->GetFrame(Resolve(entity)) : 0u;
}

bool IScriptContext::SetSpriteImage(std::string_view path, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetImage(Resolve(entity), path);
}

std::string IScriptContext::GetSpriteImage(EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->GetImage(Resolve(entity)) : std::string{};
}

bool IScriptContext::SetSpriteColor(const math::Vec4& srgb, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetColor(Resolve(entity), srgb);
}

bool IScriptContext::SetSpriteFlip(bool flipX, bool flipY, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetFlip(Resolve(entity), flipX, flipY);
}

bool IScriptContext::SetSpriteOrder(std::string_view layer, int order, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetOrder(Resolve(entity), layer, order);
}

bool IScriptContext::SetSpriteVisible(bool visible, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetVisible(Resolve(entity), visible);
}

bool IScriptContext::SetSpritePosition(const math::Vec2& pixels, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetPosition(Resolve(entity), pixels);
}

math::Vec2 IScriptContext::GetSpritePosition(EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->GetPosition(Resolve(entity)) : math::Vec2::Zero();
}

bool IScriptContext::PlaySpriteAnimation(std::string_view clip, bool restart, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->PlayAnimation(Resolve(entity), clip, restart);
}

bool IScriptContext::StopSpriteAnimation(EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->StopAnimation(Resolve(entity));
}

bool IScriptContext::IsSpriteAnimationPlaying(EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->IsAnimationPlaying(Resolve(entity));
}

bool IScriptContext::SetSpriteAnimationSpeed(float speed, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetAnimationSpeed(Resolve(entity), speed);
}

bool IScriptContext::SpriteAnimationEvent(std::string_view event, EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->AnimationEvent(Resolve(entity), event);
}

bool IScriptContext::SpriteOverlaps(EntityID other, EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->Overlaps(Resolve(entity), other);
}

bool IScriptContext::SpritePixelsTouch(EntityID other, EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->PixelsTouch(Resolve(entity), other);
}

bool IScriptContext::CollisionEntered2D(EntityID other, EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->CollisionEntered(Resolve(entity), other);
}

bool IScriptContext::CollisionExited2D(EntityID other, EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->CollisionExited(Resolve(entity), other);
}

bool IScriptContext::IsTouching2D(EntityID other, EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->IsTouching(Resolve(entity), other);
}

EntityID IScriptContext::ColliderAt2D(const math::Vec2& pixels)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->ColliderAt(pixels) : NULL_ENTITY;
}

EntityID IScriptContext::Raycast2D(const math::Vec2& from, const math::Vec2& direction, float maxPixels,
                                   math::Vec2* hit, EntityID ignore)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->Raycast(from, direction, maxPixels, Resolve(ignore), hit) : NULL_ENTITY;
}

bool IScriptContext::SetVelocity2D(const math::Vec2& pixelsPerSecond, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetVelocity2D(Resolve(entity), pixelsPerSecond);
}

math::Vec2 IScriptContext::GetVelocity2D(EntityID entity)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->GetVelocity2D(Resolve(entity)) : math::Vec2{};
}

bool IScriptContext::AddImpulse2D(const math::Vec2& impulse, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->AddImpulse2D(Resolve(entity), impulse);
}

bool IScriptContext::AddForce2D(const math::Vec2& force, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->AddForce2D(Resolve(entity), force);
}

bool IScriptContext::SetGravity2D(const math::Vec2& pixelsPerSecond2)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetGravity2D(pixelsPerSecond2);
}

bool IScriptContext::SetTile2D(uint32_t column, uint32_t row, int tile, EntityID map)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetTile(Resolve(map), column, row, tile);
}

int IScriptContext::GetTile2D(uint32_t column, uint32_t row, EntityID map)
{
    const ISprite2DService* service = GetSprites2D();
    return service ? service->GetTile(Resolve(map), column, row) : -1;
}

bool IScriptContext::TileAt2D(const math::Vec2& pixels, uint32_t& column, uint32_t& row, EntityID map)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->TileAt(Resolve(map), pixels, column, row);
}

bool IScriptContext::SetSpriteSize2D(const math::Vec2& pixels, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetSpriteSize(Resolve(entity), pixels);
}

bool IScriptContext::SetLight2D(const math::Vec3& color, float intensity, float radiusPixels, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetLight2D(Resolve(entity), color, intensity, radiusPixels);
}

bool IScriptContext::SetLight2DEnabled(bool enabled, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetLight2DEnabled(Resolve(entity), enabled);
}

bool IScriptContext::FillTiles2D(uint32_t column0, uint32_t row0, uint32_t column1, uint32_t row1, int tile, EntityID map)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->FillTiles(Resolve(map), column0, row0, column1, row1, tile);
}

bool IScriptContext::PaintTerrain2D(uint32_t column, uint32_t row, const char* terrain, EntityID map)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->PaintTerrain(Resolve(map), column, row, terrain);
}

bool IScriptContext::IsTileSolid2D(uint32_t column, uint32_t row, EntityID map)
{
    const ISprite2DService* service = GetSprites2D();
    return service && service->IsTileSolid(Resolve(map), column, row);
}

bool IScriptContext::SetLight2DShadows(bool enabled, float strength, EntityID light)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetLight2DShadows(Resolve(light), enabled, strength);
}

bool IScriptContext::SetShadowCaster2D(bool enabled, bool selfShadow, EntityID entity)
{
    ISprite2DService* service = GetSprites2D();
    return service && service->SetShadowCaster2D(Resolve(entity), enabled, selfShadow);
}

} // namespace engine::script
