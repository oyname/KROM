#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/SpriteSerialization.hpp
// Scene handlers of the 2D components (scenes, prefabs, editor undo).
// =============================================================================
#include "serialization/SceneSerializer.hpp"

namespace engine::sprite2d {

struct SpriteComponent;
struct Camera2DComponent;
struct SpriteAnimatorComponent;
struct Collider2DComponent;
struct Rigidbody2DComponent;
struct TilemapComponent;
struct Light2DComponent;
struct ShadowCaster2DComponent;

void RegisterSprite2DSerializationHandlers(serialization::SceneSerializer& serializer);
void RegisterSprite2DDeserializationHandlers(serialization::SceneDeserializer& deserializer);

// Fields into or from the open JSON object.
void WriteSpriteFields(serialization::JsonWriter& w, const SpriteComponent& c);
void ReadSpriteFields(const serialization::JsonValue& v, SpriteComponent& c);
void WriteCamera2DFields(serialization::JsonWriter& w, const Camera2DComponent& c);
void ReadCamera2DFields(const serialization::JsonValue& v, Camera2DComponent& c);
void WriteSpriteAnimatorFields(serialization::JsonWriter& w, const SpriteAnimatorComponent& c);
void ReadSpriteAnimatorFields(const serialization::JsonValue& v, SpriteAnimatorComponent& c);
void WriteCollider2DFields(serialization::JsonWriter& w, const Collider2DComponent& c);
void ReadCollider2DFields(const serialization::JsonValue& v, Collider2DComponent& c);
void WriteRigidbody2DFields(serialization::JsonWriter& w, const Rigidbody2DComponent& c);
void ReadRigidbody2DFields(const serialization::JsonValue& v, Rigidbody2DComponent& c);
void WriteTilemapFields(serialization::JsonWriter& w, const TilemapComponent& c);
void ReadTilemapFields(const serialization::JsonValue& v, TilemapComponent& c);
void WriteLight2DFields(serialization::JsonWriter& w, const Light2DComponent& c);
void ReadLight2DFields(const serialization::JsonValue& v, Light2DComponent& c);
void WriteShadowCaster2DFields(serialization::JsonWriter& w, const ShadowCaster2DComponent& c);
void ReadShadowCaster2DFields(const serialization::JsonValue& v, ShadowCaster2DComponent& c);

} // namespace engine::sprite2d
