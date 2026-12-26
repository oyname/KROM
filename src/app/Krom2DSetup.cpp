// =============================================================================
// KROM Engine - src/app/Krom2DSetup.cpp
// =============================================================================
#include "src/app/Krom2DSetup.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Physics2D.hpp"
#include "addons/sprite2d/Sprite2DScriptService.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteSerialization.hpp"
#include "assets/AssetPipeline.hpp"

namespace Krom::internal {

namespace {

struct State2D
{
    engine::sprite2d::SpriteView view;
    engine::sprite2d::Sprite2DScriptService scripts;
    std::vector<engine::sprite2d::SpriteAnimEvent> animationEvents;   // of this frame
    engine::sprite2d::Collision2DWorld collisions;                     // pairs of this frame
    engine::sprite2d::Physics2DShapes physicsShapes;                   // Rigidbody2D for the physics
    const std::unique_ptr<engine::assets::AssetPipeline>* pipeline = nullptr;
};

State2D& Get2D()
{
    static State2D state;
    return state;
}

} // namespace

engine::sprite2d::SpriteView& SpriteView2D()
{
    State2D& state = Get2D();
    const Wrapper2DContext ctx = Get2DContext();
    // The pipeline lives in the wrapper State; bind it once it is known.
    if (ctx.assetPipeline && ctx.assetRegistry && state.pipeline != ctx.assetPipeline)
    {
        state.view.UseAssets(*ctx.assetPipeline, *ctx.assetRegistry);
        state.pipeline = ctx.assetPipeline;
    }
    return state.view;
}

const engine::sprite2d::Camera2DComponent* MainCamera2D(const engine::ecs::World& world, engine::EntityID* outCamera)
{
    return engine::sprite2d::FindMainCamera2D(world, outCamera);
}

void Register2DComponents(engine::ecs::ComponentMetaRegistry& registry)
{
    engine::sprite2d::RegisterSprite2DComponents(registry);
}

void Register2DDeserialization(engine::serialization::SceneDeserializer& deserializer)
{
    engine::sprite2d::RegisterSprite2DDeserializationHandlers(deserializer);
}

void Update2DCameras(engine::ecs::World& world, uint32_t viewportWidth, uint32_t viewportHeight)
{
    engine::sprite2d::UpdateCameras2D(world, viewportWidth, viewportHeight);
}

engine::sprite2d::SpritePictureLookup PictureLookup2D()
{
    engine::sprite2d::SpriteView& view = SpriteView2D();
    return [&view](const std::string& path) { return view.Picture(path); };
}

void Update2DAnimations(engine::ecs::World& world, float deltaSeconds)
{
    engine::sprite2d::UpdateSpriteAnimators(world, deltaSeconds, PictureLookup2D(), &Get2D().animationEvents);
}

void Update2DCollisions(const engine::ecs::World& world)
{
    Get2D().collisions.Update(world, PictureLookup2D());
}

const engine::sprite2d::Collision2DWorld& Collisions2D()
{
    return Get2D().collisions;
}

const std::vector<engine::sprite2d::SpriteAnimEvent>& AnimationEvents2D()
{
    return Get2D().animationEvents;
}

void Submit2D(const Wrapper2DContext& ctx, const engine::renderer::RenderView& view,
              engine::renderer::IDevice* device, engine::renderer::FramePipelineCallbacks& callbacks)
{
    if (!ctx.world)
        return;
    float snapUnit = 0.f;
    if (const auto* camera2d = MainCamera2D(*ctx.world); camera2d && camera2d->pixelSnap && camera2d->pixelsPerUnit > 0.f)
        snapUnit = 1.f / camera2d->pixelsPerUnit;
    (void)SpriteView2D().Submit(*ctx.world, view, device, callbacks, snapUnit);
}

engine::script::ISprite2DService* ScriptService2D(const Wrapper2DContext& ctx)
{
    engine::sprite2d::Sprite2DScriptService& service = Get2D().scripts;
    service.SetWorld(ctx.world);
    service.SetViewport(ctx.viewportWidth, ctx.viewportHeight);
    service.SetAnimationEvents(&Get2D().animationEvents);
    service.SetCollision(&Get2D().collisions, PictureLookup2D(), &SpriteView2D().Layers());
    service.SetPhysics(ctx.physics);
    return ctx.world ? &service : nullptr;
}

const engine::physics::IPhysicsShapeSource* PhysicsShapes2D()
{
    State2D& state = Get2D();
    state.physicsShapes.SetPictureLookup(PictureLookup2D());
    return &state.physicsShapes;
}

void Shutdown2DDevice() noexcept
{
    Get2D().view.OnDeviceShutdown();
}

void Reset2D()
{
    State2D& state = Get2D();
    state.view.Reset();
    state.animationEvents.clear();
    state.collisions.Clear();
    state.physicsShapes.ClearCache();
    state.pipeline = nullptr;
    ResetSprites2D();
}

} // namespace Krom::internal
