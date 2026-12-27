#pragma once

#include "core/Types.hpp"
#include <string_view>

namespace engine::addons::editor {

// Draw a margin marker without submitting an item or changing the widget's ID.
void MarkOverride(EntityID entity, std::string_view property);

} // namespace engine::addons::editor
