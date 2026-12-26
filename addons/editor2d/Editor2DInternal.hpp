#pragma once
// =============================================================================
// KROM Engine - addons/editor2d/Editor2DInternal.hpp
// Shared by the files of the 2D editor extension; not for other addons.
// =============================================================================
#include "addons/editor/EditorExtension.hpp"
#include "addons/editor/EditorFeature.hpp"
#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/Physics2D.hpp"
#include "addons/sprite2d/Sprite2DScriptService.hpp"
#include "addons/sprite2d/SpriteAnimation.hpp"
#include "addons/sprite2d/SpriteBatch.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteSheet.hpp"
#include "addons/sprite2d/SpriteView.hpp"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>

namespace engine::assets { class AssetPipeline; class AssetRegistry; }

namespace engine::renderer::addons::editor::editor2d {

inline constexpr const char* kSpritePayload = "KROM_ASSET_SPRITE";
inline constexpr const char* kTexturePayload = "KROM_ASSET_TEXTURE";

// The sheet open in the sprite editor.
struct SheetDocument
{
    std::string path;                 // relative to the asset root; empty = none open
    sprite2d::SpriteSheet sheet;
    sprite2d::SpriteSheet saved;      // as on disk
    std::string error;                // could not be read
    int   selectedFrame = 0;
    int   selectedClip = -1;      // index into sheet.clips; -1 = whole sheet
    int   selectedStep = -1;      // step of the selected clip
    bool  playing = true;
    float fps = 8.f;
    float time = 0.f;
    float zoom = 0.f;                 // 0 = fit the preview
    int   selectedTerrain = 0;        // auto-tile terrain shown in the tile section
    std::string animationText;        // tile animation frames being typed ("5, 6, 7")
    int   animationTextFrame = -1;    // frame animationText belongs to
    [[nodiscard]] bool Dirty() const { return !path.empty() && !(sheet == saved); }
};

// The collider polygon whose points are edited in the scene view.
struct PolygonEdit
{
    EntityID entity;
    int shape = -1;
    int hover = -1;            // point under the mouse
    int drag = -1;             // point being dragged
    int rightPoint = -1;       // point the right button went down on
    math::Vec2 rightPress{};   // where (screen), to tell a click from a pan
};

// Painting tiles of a tilemap in the scene view.
enum class TileTool : uint8_t { Brush = 0, Rect = 1, Fill = 2 };
struct TilePaint
{
    EntityID entity;            // map being painted; invalid = not painting
    int tile = 0;               // chosen in the palette; -1 = eraser
    int terrain = -1;           // auto-tile terrain chosen in the palette (instead of tile)
    TileTool tool = TileTool::Brush;
    bool stroke = false;        // a button is held (one undo step)
    bool erase = false;         // the stroke erases (right button)
    int hoverColumn = -1, hoverRow = -1;
    int startColumn = -1, startRow = -1;   // rectangle: where the drag began
};

// Columns and rows typed in the tilemap card, applied when the field is let go.
struct TileGridEdit
{
    EntityID entity;
    int columns = 0, rows = 0;
    bool active = false;
};

struct State
{
    // One view per kind: each prepares its own vertex data per frame.
    sprite2d::SpriteView sceneView;
    sprite2d::SpriteView gameView;
    sprite2d::Sprite2DScriptService scripts;
    std::vector<sprite2d::SpriteAnimEvent> animationEvents;   // of the last Play frame
    sprite2d::Collision2DWorld collisions;                    // pairs of the last Play frame
    sprite2d::Physics2DShapes physicsShapes;                  // 2D bodies for the game's physics

    // Project the views and layers belong to (asset root); a change reloads all.
    std::filesystem::path assetRoot;
    assets::AssetPipeline* pipeline = nullptr;
    const assets::AssetRegistry* registry = nullptr;

    sprite2d::SpriteLayers layers;    // sorting_layers.json of the project
    std::string layersError;

    bool spriteEditorOpen = false;
    bool focusSpriteEditor = false;   // bring the window to the front next frame
    bool settingsOpen = false;
    EditorWindowPlacement spriteEditorPlacement;
    EditorWindowPlacement settingsPlacement;
    SheetDocument document;
    PolygonEdit polygonEdit;
    TilePaint tilePaint;
    TileGridEdit tileGridEdit;
};

[[nodiscard]] State& Get();

// Selected alone or in the multi selection.
[[nodiscard]] inline bool IsSelected2D(const EditorFrameContext& ctx, EntityID id)
{
    const auto& multi = ctx.state.multiSelection;
    return id == ctx.state.selectedEntity || std::find(multi.begin(), multi.end(), id) != multi.end();
}

// Binds the views to the asset pipeline of this frame; a new project reloads.
void SyncProject(EditorFrameContext& ctx);
// The resolved sheet and picture size of a sprite's image (scene view cache).
[[nodiscard]] std::optional<sprite2d::SpritePicture> PictureOf(const std::string& path);
// A sheet or picture changed on disk (sprite editor saved): read again.
void ReloadAsset(const std::string& path);

// Text of a file under the asset root; nullopt when missing.
[[nodiscard]] std::optional<std::string> ReadAssetText(const EditorFrameContext& ctx, const std::string& relativePath);
bool WriteAssetText(EditorFrameContext& ctx, const std::string& relativePath, const std::string& text);

// Sorting layers of the project: written at once on every change.
bool SaveLayers(EditorFrameContext& ctx);

[[nodiscard]] bool IsPicturePath(const std::filesystem::path& path);
// Opens a .sprite in the sprite editor (window comes to the front).
bool OpenSpriteSheet(EditorFrameContext& ctx, const std::string& relativePath);
// A new .sprite next to the picture (or in directory when picture is empty), opened
// in the sprite editor and selected for renaming; returns its relative path.
std::string CreateSpriteSheet(EditorFrameContext& ctx, const std::filesystem::path& directory,
                              const std::string& pictureRelative);

// Draws frame `frame` of a sheet (or of a plain picture) into the rectangle; false
// while the picture thumbnail is not loaded.
bool DrawSheetFrame(EditorFrameContext& ctx, const sprite2d::SpriteSheet& sheet, uint32_t frame,
                    const math::Vec2& min, const math::Vec2& size, bool keepAspect = true);
// The sheet of an image path: the .sprite file or a one-frame sheet of a picture.
[[nodiscard]] std::optional<sprite2d::SpriteSheet> SheetOf(const EditorFrameContext& ctx, const std::string& image);

void DrawSpriteSection(EditorFrameContext& ctx, EntityID entity);
void DrawSpriteAnimatorSection(EditorFrameContext& ctx, EntityID entity);
void DrawCamera2DSection(EditorFrameContext& ctx, EntityID entity);
void DrawCollider2DSection(EditorFrameContext& ctx, EntityID entity);
void DrawRigidbody2DSection(EditorFrameContext& ctx, EntityID entity);
// Points of a collider polygon in the scene view (Editor2DColliderEdit.cpp).
void BeginPolygonEdit(EditorFrameContext& ctx, EntityID entity, int shape);
void EndPolygonEdit(EditorFrameContext& ctx);
[[nodiscard]] bool IsPolygonEditing(EntityID entity, int shape);
bool UpdatePolygonEdit(EditorFrameContext& ctx);   // true = the mouse belongs to the edit
void DrawPolygonEdit(EditorFrameContext& ctx);
// Tilemaps (Editor2DTilemap.cpp): the card and painting in the scene view.
void DrawTilemapSection(EditorFrameContext& ctx, EntityID entity);
void BeginTilePaint(EditorFrameContext& ctx, EntityID entity);
void EndTilePaint(EditorFrameContext& ctx);
[[nodiscard]] bool IsTilePainting(EntityID entity);
bool UpdateTilePaint(EditorFrameContext& ctx);   // true = the mouse belongs to the brush
void DrawTilemapGizmos(EditorFrameContext& ctx);
// 2D light (Editor2DLightInspector.cpp).
void DrawLight2DSection(EditorFrameContext& ctx, EntityID entity);
void DrawLight2DGizmos(EditorFrameContext& ctx);
void DrawShadowCaster2DSection(EditorFrameContext& ctx, EntityID entity);
void DrawSpriteEditorWindow(EditorFrameContext& ctx);
void DrawSettingsWindow(EditorFrameContext& ctx);

// The camera becomes a 2D camera (and gets a camera if it has none), one undo step.
void Add2DCamera(EditorFrameContext& ctx, EntityID entity);

} // namespace engine::renderer::addons::editor::editor2d
