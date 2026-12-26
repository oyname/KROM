#pragma once
// =============================================================================
// KROM Engine - src/app/Krom2DSetup.hpp
// The one hook between the Krom:: wrapper and the 2D addon. Built only with
// KROM_WITH_2D; KromWrapper.cpp, KromEngineSetup.cpp and KromSceneManager.cpp
// call these functions inside #ifdef KROM_WITH_2D and know nothing else of 2D.
// =============================================================================
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/SpriteAnimation.hpp"
#include "addons/sprite2d/SpriteView.hpp"
#include "ecs/ComponentMeta.hpp"
#include "ecs/World.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "serialization/SceneSerializer.hpp"

#include <memory>
#include <string>

struct KromSpriteHandle;

namespace engine::assets { class AssetPipeline; class AssetRegistry; }
namespace engine::script { class ISprite2DService; }
namespace engine::addons::text { class TextRenderer; }
namespace engine::script { class IPhysicsService; }
namespace engine::physics { class IPhysicsShapeSource; }

namespace Krom::internal {

// What the 2D files need from the wrapper State; built per call, never stored.
struct Wrapper2DContext
{
    engine::ecs::World* world = nullptr;   // null before Graphics()
    const std::unique_ptr<engine::assets::AssetPipeline>* assetPipeline = nullptr;
    const engine::assets::AssetRegistry* assetRegistry = nullptr;
    uint32_t viewportWidth = 0u;
    uint32_t viewportHeight = 0u;
    engine::addons::text::TextRenderer* text = nullptr;   // screen text of this frame
    engine::script::IPhysicsService* physics = nullptr;   // null in builds without physics
};
// Defined in KromWrapper.cpp.
[[nodiscard]] Wrapper2DContext Get2DContext();

// --- Called by the wrapper -------------------------------------------------
void Register2DComponents(engine::ecs::ComponentMetaRegistry& registry);
void Register2DDeserialization(engine::serialization::SceneDeserializer& deserializer);
// Before the render view is built: projection of the 2D cameras for this window.
void Update2DCameras(engine::ecs::World& world, uint32_t viewportWidth, uint32_t viewportHeight);
// Before the scripts: sprite clips advance by the game's delta time.
void Update2DAnimations(engine::ecs::World& world, float deltaSeconds);
[[nodiscard]] const std::vector<engine::sprite2d::SpriteAnimEvent>& AnimationEvents2D();
// After the animations, before the scripts: enter/exit of the 2D colliders.
void Update2DCollisions(const engine::ecs::World& world);
[[nodiscard]] const engine::sprite2d::Collision2DWorld& Collisions2D();
// After the particles: sprites into the late scene pass.
void Submit2D(const Wrapper2DContext& ctx, const engine::renderer::RenderView& view,
              engine::renderer::IDevice* device, engine::renderer::FramePipelineCallbacks& callbacks);
void Shutdown2DDevice() noexcept;
// Set2DMode, SetSpriteFrame ... of the scripts (GameSimulationHooks::sprites2d).
[[nodiscard]] engine::script::ISprite2DService* ScriptService2D(const Wrapper2DContext& ctx);
void Reset2D();
// Rigidbody2D bodies and their shapes for the game's physics (GameSimulationHooks::physicsShapes).
[[nodiscard]] const engine::physics::IPhysicsShapeSource* PhysicsShapes2D();

// --- Shared by the Krom2D*.cpp files ------------------------------------------
[[nodiscard]] engine::sprite2d::SpriteView& SpriteView2D();
// Pictures as the sprite view resolves them (collision shapes, pixel masks).
[[nodiscard]] engine::sprite2d::SpritePictureLookup PictureLookup2D();
// Camera2D of the main camera, if it has one.
[[nodiscard]] const engine::sprite2d::Camera2DComponent* MainCamera2D(const engine::ecs::World& world,
                                                                      engine::EntityID* outCamera = nullptr);
// Forgets every LPSPRITE (Krom2DSprites.cpp).
void ResetSprites2D();
// What a SpriteComponent / TilemapComponent names for a LPSPRITE; null when unknown.
[[nodiscard]] const std::string* SpriteName2D(KromSpriteHandle sprite);

} // namespace Krom::internal
