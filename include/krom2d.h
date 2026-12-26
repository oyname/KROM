#pragma once
// =============================================================================
// KROM Engine - include/krom2d.h
// 2D commands of the Krom:: wrapper, in the style of giDX2D (loadimage,
// loadanimimage, drawanimimage ...). Needs a build with KROM_WITH_2D=ON.
//
// Coordinates are pixels of the virtual resolution of the 2D camera (y down,
// 0,0 = top left of the start view), like graphic(640, 480) in giDX2D. The
// engine scales them to the window (STRETCH_*). Without a 2D camera one pixel
// is 1/100 world unit.
//
// 2D and 3D mix: sprites are entities with a transform (all Krom:: entity
// functions work on them), and 3D models may stand in a 2D scene.
// =============================================================================
#include "krom.h"

#ifndef KROM_WITH_2D
#error "krom2d.h needs a KROM build with KROM_WITH_2D=ON"
#endif

struct KromSpriteHandle
{
    uint32_t id = 0u;
    [[nodiscard]] bool IsValid() const noexcept { return id != 0u; }
    bool operator==(const KromSpriteHandle&) const noexcept = default;
    bool operator!=(const KromSpriteHandle&) const noexcept = default;
};
using LPSPRITE = KromSpriteHandle;
inline const LPSPRITE NULL_SPRITE{};

namespace Krom {

inline constexpr int BLEND_ALPHA = 0;
inline constexpr int BLEND_ADD = 1;        // fire and light, black stays invisible (GXADD)
inline constexpr int BLEND_MULTIPLY = 2;

inline constexpr int STRETCH_PIXEL = 0;    // whole multiples, sharp pixel art
inline constexpr int STRETCH_FIT = 1;      // the whole virtual area is always visible
inline constexpr int STRETCH_EXPAND = 2;   // height fixed, wider windows show more

// --- Pictures ----------------------------------------------------------------
// A picture file (one frame) or a .sprite sheet. Null on error (logged).
LPSPRITE LoadSprite(const char* path);
// A picture cut into frames of frameWidth x frameHeight, row by row (loadanimimage).
// frames = 0: every cell. No file is written.
LPSPRITE LoadAnimSprite(const char* path, int frameWidth, int frameHeight, int frames = 0);
// Size of one frame in pixels and number of frames; 0 when not loaded.
int SpriteWidth(LPSPRITE sprite);
int SpriteHeight(LPSPRITE sprite);
int SpriteFrameCount(LPSPRITE sprite);
// Smooth scaling (true) or hard pixels for pixel art (false, the default).
bool SpriteSmooth(LPSPRITE sprite, bool smooth);
// Where x,y of a sprite lies in its frame: 0,0 top left, 0.5,0.5 centre (default).
bool SpritePivot(LPSPRITE sprite, float x, float y);
// Old pictures without alpha: this colour becomes transparent (colorkey).
bool SpriteColorKey(LPSPRITE sprite, int r, int g, int b);

// --- Sprite entities -----------------------------------------------------------
// New entity showing sprite at pixel x,y. Null before Graphics().
LPENTITY CreateSprite(LPSPRITE sprite, float x, float y, const char* name = nullptr);
bool SetSprite(LPENTITY entity, LPSPRITE sprite);
bool SpriteFrame(LPENTITY entity, int frame);          // 0 = first (drawanimimage)
int  GetSpriteFrame(LPENTITY entity);
bool SpriteColor(LPENTITY entity, float r, float g, float b, float a = 1.0f);   // 0..1, sRGB
bool SpriteAlpha(LPENTITY entity, float alpha);
bool SpriteBlend(LPENTITY entity, int blend);          // BLEND_*
bool SpriteFlip(LPENTITY entity, bool flipX, bool flipY);
// Sorting layer by name (DefineSortingLayer) and order within it; higher is in front.
bool SpriteOrder(LPENTITY entity, const char* layer, int order);
bool PositionSprite(LPENTITY entity, float x, float y);
bool MoveSprite(LPENTITY entity, float dx, float dy);
float SpriteX(LPENTITY entity);
float SpriteY(LPENTITY entity);
bool RotateSprite(LPENTITY entity, float degrees);     // around the screen axis
bool ScaleSprite(LPENTITY entity, float sx, float sy);

// --- Animation -----------------------------------------------------------------
// Clip of a sprite: frames firstFrame..lastFrame (0 = first; lastFrame < firstFrame
// plays backwards). Defined again under the same name: replaced.
bool DefineSpriteClip(LPSPRITE sprite, const char* name, int firstFrame, int lastFrame,
                      float fps = 8.0f, bool loop = true);
// Event that fires when the clip reaches that frame step (0 = first step of the clip).
bool SpriteClipEvent(LPSPRITE sprite, const char* clip, int step, const char* event);
// Plays a clip of the entity's sprite sheet (.sprite clips or DefineSpriteClip).
// restart = false: a clip that already runs goes on.
bool SpritePlay(LPENTITY entity, const char* clip, bool restart = false);
bool SpriteStop(LPENTITY entity);
bool SpritePlaying(LPENTITY entity);
bool SpriteAnimSpeed(LPENTITY entity, float speed);    // 1 = clip fps, 0 = halt
// Whether the event (or "end" of a clip without loop) fired in this frame.
bool SpriteEvent(LPENTITY entity, const char* event);

// --- Collision -----------------------------------------------------------------
// A collider (component "Collider 2D") in pixels around the sprite's position,
// y down; it turns, scales and flips with the sprite. Each call sets the one
// shape of the collider. Without a shape it is the rectangle of the frame.
bool SpriteCollider(LPENTITY entity);                                    // frame rectangle
bool SpriteColliderRect(LPENTITY entity, float width, float height, float offsetX = 0.0f, float offsetY = 0.0f);
bool SpriteColliderCircle(LPENTITY entity, float radius, float offsetX = 0.0f, float offsetY = 0.0f);
bool SpriteColliderPolygon(LPENTITY entity, const float* xy, int points);   // x0,y0, x1,y1 ... convex
bool SpriteColliderAuto(LPENTITY entity);    // polygon around the solid pixels of the frame
bool SpriteColliderPixel(LPENTITY entity);   // the solid pixels of the current frame
bool RemoveSpriteCollider(LPENTITY entity);
// Collision layer 0..31 and the layers it collides with (bit n = layer n).
bool SpriteCollisionLayer(LPENTITY entity, int layer, unsigned mask = 0xFFFFFFFFu);
bool SpriteTrigger(LPENTITY entity, bool trigger);   // reported, meant to walk through

// Now: the colliders of a and b touch. SpriteContact: how far b must move (pixels)
// to come out of a. SpriteCollide: the solid pixels touch (no collider needed).
bool SpriteOverlap(LPENTITY a, LPENTITY b);
bool SpriteContact(LPENTITY a, LPENTITY b, float* pushX, float* pushY);
bool SpriteCollide(LPENTITY a, LPENTITY b);
// Pairs of this frame (updated before the tick); other = NULL_LPENTITY: anyone.
bool SpriteHitEnter(LPENTITY entity, LPENTITY other = NULL_LPENTITY);
bool SpriteHitExit(LPENTITY entity, LPENTITY other = NULL_LPENTITY);
bool SpriteTouching(LPENTITY entity, LPENTITY other = NULL_LPENTITY);
// The collider at a pixel (front-most sprite), or along a ray (first one met).
LPENTITY SpriteAt(float x, float y);
LPENTITY SpriteRaycast(float x, float y, float dx, float dy, float maxLength, float* hitX = nullptr,
                       float* hitY = nullptr, LPENTITY ignore = NULL_LPENTITY);

// Sorting layers, back to front. "Default" always exists and is first unless
// it is defined again at another place. ySort: lower sprites in front (top-down).
bool DefineSortingLayer(const char* name, bool ySort = false);
// Whether 2D light reaches the layer (default on); off for backgrounds and HUD.
bool SortingLayerLit(const char* name, bool lit);

// --- 9-slice (panels, buttons, frames) -------------------------------------------
// Borders of the picture in pixels that keep their size; the middle stretches.
bool SpriteSlice(LPSPRITE sprite, int left, int top, int right, int bottom);
// Draws the sprite sliced at this size in virtual pixels; 0, 0 = normal again.
bool SpriteSize(LPENTITY entity, float width, float height);

// --- Tilemaps (Krom2DTiles.cpp) ----------------------------------------------------
// A grid of tiles: the frames of the sprite are the tiles (LoadAnimSprite with the
// tile size). x, y = top left in virtual pixels. Tiles are frame numbers, -1 = empty.
LPENTITY CreateTilemap(LPSPRITE tileset, int columns, int rows, float x = 0.0f, float y = 0.0f,
                       const char* name = nullptr);
bool SetTile(LPENTITY map, int column, int row, int tile);
int  GetTile(LPENTITY map, int column, int row);   // -1: empty or outside
bool FillTiles(LPENTITY map, int column, int row, int width, int height, int tile);
bool ResizeTilemap(LPENTITY map, int columns, int rows);   // keeps what fits
// The cell under a point in virtual pixels; false outside the map.
bool TileAt(LPENTITY map, float x, float y, int* column, int* row);
// Filled cells are solid for 2D collision (and with SpriteBody(map, BODY_STATIC) for physics).
bool TilemapCollision(LPENTITY map, bool solid);
bool TilemapOrder(LPENTITY map, const char* layer, int order);
bool TilemapColor(LPENTITY map, float r, float g, float b, float a = 1.0f);   // 0..1, sRGB
// Floods the joined cells that hold the same tile as column, row (like a paint bucket).
int  FloodFillTiles(LPENTITY map, int column, int row, int tile);   // cells changed
// Filled and not passable: what the tilemap collision counts.
bool IsTileSolid(LPENTITY map, int column, int row);
// Tile set (the sprite of the tilemaps): passable tiles (water, grass in front ...)
// are left out of collision and shadows; animated tiles cycle frames at fps.
bool TileSolid(LPSPRITE tileset, int tile, bool solid);
bool TileAnimation(LPSPRITE tileset, int tile, const int* frames, int count, float fps = 4.0f);   // count 0 = still
// Auto-tiles: the tile of a terrain for one pattern of neighbours of the same
// terrain (sum of TERRAIN_NORTH ... ; 0 = alone, 15 = surrounded).
inline constexpr int TERRAIN_NORTH = 1;
inline constexpr int TERRAIN_EAST = 2;
inline constexpr int TERRAIN_SOUTH = 4;
inline constexpr int TERRAIN_WEST = 8;
bool TileTerrain(LPSPRITE tileset, const char* terrain, int neighbours, int tile);
// Paints the terrain into a cell and fits it and its neighbours; nullptr or "" clears.
bool PaintTerrain(LPENTITY map, int column, int row, const char* terrain);

// --- 2D light (Krom2DLight.cpp) ----------------------------------------------------
// As soon as one light exists, sprites of lit layers are lit: global lights give
// the ambient (none = dark), point lights add around them. Additive sprites stay
// as they are. Colours 0..255, radius and height in virtual pixels.
inline constexpr int LIGHT_POINT = 0;
inline constexpr int LIGHT_GLOBAL = 1;
LPENTITY CreateLight2D(int type, float x, float y, float radius = 128.0f, int r = 255, int g = 255, int b = 255,
                       float intensity = 1.0f);
bool Light2DColor(LPENTITY light, int r, int g, int b, float intensity = 1.0f);
bool Light2DRadius(LPENTITY light, float radius, float falloff = 1.0f);   // falloff > 1: shorter core
bool Light2DHeight(LPENTITY light, float height);   // above the plane, for normal maps
bool Light2DEnable(LPENTITY light, bool enabled);
// Hard shadows of a point light behind shadow casters; strength 0..1 (1 = black).
bool Light2DShadows(LPENTITY light, bool enabled, float strength = 0.85f);
// The sprite or tilemap blocks light with shadows: its collider shapes, else its
// rectangle or solid tiles. selfShadow: its own picture darkens too.
bool ShadowCaster(LPENTITY entity, bool enabled = true, bool selfShadow = false);
// Normal map of a sprite (same frame grid as its picture): point lights shade its relief.
bool SpriteNormalMap(LPSPRITE sprite, const char* path);

// --- 2D camera ---------------------------------------------------------------
// Main camera showing virtualWidth x virtualHeight pixels, top left at 0,0.
LPENTITY Create2DCamera(int virtualWidth, int virtualHeight, int stretch = STRETCH_FIT,
                        float pixelsPerUnit = 100.0f, const char* name = "Camera2D");
// Switches a camera to 2D (orthographic, virtual pixels) and back to 3D.
bool Set2DMode(LPENTITY camera, int virtualWidth, int virtualHeight, int stretch = STRETCH_FIT,
               float pixelsPerUnit = 100.0f);
bool Set3DMode(LPENTITY camera, float fovYDeg = 60.0f);
bool Is2DMode(LPENTITY camera);
// Scrolling: the virtual pixel at the top left of the view.
bool Camera2DPosition(LPENTITY camera, float x, float y);
// A window pixel (mouse) to virtual pixels of the world; 0,0 without a 2D camera.
engine::math::Vec2 ScreenToVirtual(LPENTITY camera, float windowX, float windowY);
// The mouse in virtual pixels of the world (main 2D camera, with its scrolling).
float MouseX2D();
float MouseY2D();

// --- Physics (Krom2DPhysics.cpp, builds with physics: Jolt) ---------------------
// The sprite becomes a body that stays in the screen plane: it falls, bounces and
// pushes others (Rigidbody2D). Its solid collider shapes are its form; without a
// collider it gets the frame rectangle. Velocities in virtual pixels per second
// (y down), forces and impulses times the mass (kg).
inline constexpr int BODY_STATIC = 0;      // never moves (floor, walls)
inline constexpr int BODY_DYNAMIC = 1;     // gravity, forces, collisions
inline constexpr int BODY_KINEMATIC = 2;   // moved by the game, pushes dynamic bodies
bool SpriteBody(LPENTITY entity, int type = BODY_DYNAMIC, float mass = 1.0f);
bool RemoveSpriteBody(LPENTITY entity);
bool SpriteBodyMaterial(LPENTITY entity, float friction, float bounce);   // bounce 0..1
bool SpriteBodyDamping(LPENTITY entity, float linear, float angular);
bool SpriteGravityScale(LPENTITY entity, float scale);
bool SpriteFixedRotation(LPENTITY entity, bool fixed);                    // never turns
bool SpriteVelocity(LPENTITY entity, float vx, float vy);
bool SpriteGetVelocity(LPENTITY entity, float* vx, float* vy);
bool SpriteImpulse(LPENTITY entity, float ix, float iy);
bool SpriteForce(LPENTITY entity, float fx, float fy);   // for this physics step
// Gravity in pixels per second^2, y down (981 = earth at 100 pixels per unit).
bool Gravity2D(float gx, float gy);

// --- Screen (Krom2DScreen.cpp) --------------------------------------------------
// Background of the camera, 0..255 like color() + cls() in giDX2D.
bool CameraColor(LPENTITY camera, int r, int g, int b);
// Text for this frame on top of everything, like print(): x, y = top left in virtual
// pixels of the main 2D camera's view (it scales with the window), size = line height
// in virtual pixels, colour 0..255. Call it every frame the text is to be seen.
bool Text2D(float x, float y, const char* text, float size = 16.0f, int r = 255, int g = 255, int b = 255);
// Width of the text in virtual pixels.
float TextWidth2D(const char* text, float size = 16.0f);

} // namespace Krom
