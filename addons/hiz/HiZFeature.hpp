#pragma once
#include "HiZ.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include <memory>

namespace engine::renderer::addons::hiz {

// The Hi-Z feature (HiZ.hpp): builds the standard pyramid of each view from its
// final depth (PassPhase::BeforeTransparent, registered before its users) while
// a user requests it or the debug view is on, and draws the debug view
// (PassPhase::AfterPostProcess). Register it before the features that use the
// pyramid; within a phase passes run in registration order.
// *outResources: resources to use (made before, e.g. for the forward feature's
// occlusion culling) or null; receives the resources the feature uses.
std::unique_ptr<IEngineFeature> CreateHiZFeature(std::shared_ptr<HiZResources>* outResources = nullptr);

} // namespace engine::renderer::addons::hiz
