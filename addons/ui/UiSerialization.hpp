#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiSerialization.hpp
// JSON fields of UiLayoutComponent for scenes and prefabs.
// =============================================================================
#include "addons/ui/UiLayoutComponent.hpp"
#include "serialization/SceneSerializer.hpp"

namespace engine::addons::ui {

void WriteUiLayoutFields(serialization::JsonWriter& w, const UiLayoutComponent& c);
[[nodiscard]] UiLayoutComponent ReadUiLayoutFields(const serialization::JsonValue& v);

void RegisterUiSerializationHandlers(serialization::SceneSerializer& serializer);
void RegisterUiDeserializationHandlers(serialization::SceneDeserializer& deserializer);

} // namespace engine::addons::ui
