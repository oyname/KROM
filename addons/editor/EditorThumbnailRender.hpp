#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorThumbnailRender.hpp
// Decides what happens to an asset thumbnail after it was rendered: a material
// asks for its shader variants only while it is drawn, so a rendered image can
// be empty or incomplete.
// =============================================================================
#include "renderer/RenderSystem.hpp"

#include <cstdint>

namespace engine::renderer::addons::editor {

enum class ThumbnailOutcome : uint8_t
{
    Retry = 0,   // render again
    Complete,    // show and save
    Incomplete,  // show, but do not save: a part cannot be drawn
    Failed       // nothing can be drawn
};

// Renders without a pending shader compile that may miss objects. More than one:
// bounds and GPU uploads of new objects can arrive a frame later.
inline constexpr uint32_t kMaxIncompleteThumbnailRenders = 4u;

// expectsObjects: the asset has meshes (a prefab can be empty or hold only
// emitters). incompleteRenders belongs to the thumbnail, 0 at its first render.
// The pixels are not looked at: a black material is a valid image.
[[nodiscard]] inline ThumbnailOutcome EvaluateThumbnailRender(const OffscreenRenderResult& result,
                                                              bool expectsObjects,
                                                              uint32_t& incompleteRenders) noexcept
{
    // Not rendered: the window is minimized. Pending: every compile ends, and a
    // failed variant is not requested again.
    if (!result.rendered || result.shadersPending)
        return ThumbnailOutcome::Retry;
    const bool drawn = result.draws.drawn > 0u || !expectsObjects;
    if (drawn && result.draws.skipped == 0u)
        return ThumbnailOutcome::Complete;
    if (++incompleteRenders < kMaxIncompleteThumbnailRenders)
        return ThumbnailOutcome::Retry;
    return result.draws.drawn > 0u ? ThumbnailOutcome::Incomplete : ThumbnailOutcome::Failed;
}

} // namespace engine::renderer::addons::editor
