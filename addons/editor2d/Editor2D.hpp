#pragma once
// =============================================================================
// KROM Engine - addons/editor2d/Editor2D.hpp
// The 2D part of the editor as an editor extension (addons/editor/EditorExtension.hpp):
// inspector cards for sprites and 2D cameras, the sprite editor (.sprite),
// sorting layers, sprites in the viewport and the Game panel, picking, the
// frame of the virtual screen, and 2D for scripts during Play.
//
// The editor knows nothing of it: the editor app calls RegisterEditor2D() once
// before it registers components (only in builds with KROM_WITH_2D).
// =============================================================================

namespace engine::renderer::addons::editor {

// Registers the 2D extension; calling it again does nothing.
void RegisterEditor2D();

} // namespace engine::renderer::addons::editor
