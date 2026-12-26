// =============================================================================
// KROM Engine - src/app/Krom2DSprites.cpp
// Krom:: pictures and sprite entities (krom2d.h). A LPSPRITE names what a
// SpriteComponent shows: a picture path, a .sprite path, or for
// LoadAnimSprite a sheet that exists only in memory ("path#WxH[xN]").
// =============================================================================
#include "krom2d.h"
#include "KromEntityApi.hpp"
#include "src/app/Krom2DSetup.hpp"

#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "addons/sprite2d/SpriteSheet.hpp"
#include "core/Debug.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace Krom {

namespace {

using engine::sprite2d::Camera2DComponent;
using engine::sprite2d::SpriteComponent;
using engine::sprite2d::SpriteSheet;

struct SpriteRecord
{
    std::string name;   // SpriteComponent::image
    SpriteSheet sheet;  // as resolved, with the changes of SpriteSmooth/Pivot/ColorKey
    bool defined = false;   // the sheet is defined in memory under name
};

struct SpriteRegistry
{
    std::vector<SpriteRecord> records;   // id - 1
    std::unordered_map<std::string, uint32_t> byName;
};

SpriteRegistry& Sprites()
{
    static SpriteRegistry registry;
    return registry;
}

SpriteRecord* Record(LPSPRITE sprite)
{
    SpriteRegistry& registry = Sprites();
    if (!sprite.IsValid() || sprite.id > registry.records.size())
        return nullptr;
    return &registry.records[sprite.id - 1u];
}

LPSPRITE AddRecord(SpriteRecord record)
{
    SpriteRegistry& registry = Sprites();
    if (const auto it = registry.byName.find(record.name); it != registry.byName.end())
    {
        registry.records[it->second - 1u] = std::move(record);
        return LPSPRITE{it->second};
    }
    registry.records.push_back(std::move(record));
    const uint32_t id = static_cast<uint32_t>(registry.records.size());
    registry.byName[registry.records.back().name] = id;
    return LPSPRITE{id};
}

// The sheet of a record changed: it is used from memory from now on.
bool Redefine(SpriteRecord& record)
{
    record.defined = true;
    internal::SpriteView2D().DefineSheet(record.name, record.sheet);
    return true;
}

// Size of frame 0 of a sprite; false if the picture cannot be loaded.
bool FrameSize(LPSPRITE sprite, uint32_t& width, uint32_t& height, uint32_t* frames = nullptr)
{
    const SpriteRecord* record = Record(sprite);
    if (!record)
        return false;
    const auto picture = internal::SpriteView2D().Picture(record->name);
    if (!picture)
        return false;
    engine::sprite2d::SpriteFrameRect rect;
    if (!engine::sprite2d::SpriteFrame(picture->sheet, picture->width, picture->height, 0u, rect))
        return false;
    width = rect.width;
    height = rect.height;
    if (frames)
        *frames = engine::sprite2d::SpriteFrameCount(picture->sheet, picture->width, picture->height);
    return true;
}

Camera2DComponent ActiveCamera2D(const engine::ecs::World& world)
{
    if (const Camera2DComponent* camera = internal::MainCamera2D(world))
        return *camera;
    return Camera2DComponent{};   // 100 pixels per unit
}

engine::ecs::World* LiveWorld()
{
    return internal::Get2DContext().world;
}

SpriteComponent* SpriteOf(LPENTITY entity)
{
    engine::ecs::World* world = LiveWorld();
    if (!world || !world->IsAlive(entity))
        return nullptr;
    return world->Get<SpriteComponent>(entity);
}

engine::TransformComponent* TransformOf(LPENTITY entity)
{
    engine::ecs::World* world = LiveWorld();
    if (!world || !world->IsAlive(entity))
        return nullptr;
    return world->Get<engine::TransformComponent>(entity);
}

} // namespace

// --- Pictures ----------------------------------------------------------------

LPSPRITE LoadSprite(const char* path)
{
    if (!path || path[0] == '\0' || !LiveWorld())
    {
        engine::Debug::LogWarning("krom2d.h: LoadSprite needs a path and Graphics() first");
        return NULL_SPRITE;
    }
    SpriteRecord record;
    record.name = path;
    // A path loaded again starts from its file.
    if (const auto it = Sprites().byName.find(record.name); it != Sprites().byName.end())
        if (Sprites().records[it->second - 1u].defined)
            internal::SpriteView2D().Reload(record.name);
    const auto picture = internal::SpriteView2D().Picture(record.name);
    if (!picture)
        return NULL_SPRITE;   // logged by the view
    record.sheet = picture->sheet;
    // One picture pixel is one virtual pixel of the camera.
    const float ppu = ActiveCamera2D(*LiveWorld()).pixelsPerUnit;
    if (ppu > 0.f && record.sheet.pixelsPerUnit != ppu)
    {
        record.sheet.pixelsPerUnit = ppu;
        Redefine(record);
    }
    return AddRecord(std::move(record));
}

LPSPRITE LoadAnimSprite(const char* path, int frameWidth, int frameHeight, int frames)
{
    if (!path || path[0] == '\0' || frameWidth <= 0 || frameHeight <= 0 || frames < 0 || !LiveWorld())
    {
        engine::Debug::LogWarning("krom2d.h: LoadAnimSprite needs a path, a frame size and Graphics() first");
        return NULL_SPRITE;
    }
    SpriteRecord record;
    record.name = std::string(path) + "#" + std::to_string(frameWidth) + "x" + std::to_string(frameHeight);
    if (frames > 0)
        record.name += "x" + std::to_string(frames);
    record.sheet.image = path;
    record.sheet.frameWidth = static_cast<uint32_t>(frameWidth);
    record.sheet.frameHeight = static_cast<uint32_t>(frameHeight);
    record.sheet.frameCount = static_cast<uint32_t>(frames);
    if (const float ppu = ActiveCamera2D(*LiveWorld()).pixelsPerUnit; ppu > 0.f)
        record.sheet.pixelsPerUnit = ppu;
    Redefine(record);
    if (!internal::SpriteView2D().Picture(record.name))
        return NULL_SPRITE;
    return AddRecord(std::move(record));
}

int SpriteWidth(LPSPRITE sprite)
{
    uint32_t width = 0u, height = 0u;
    return FrameSize(sprite, width, height) ? static_cast<int>(width) : 0;
}

int SpriteHeight(LPSPRITE sprite)
{
    uint32_t width = 0u, height = 0u;
    return FrameSize(sprite, width, height) ? static_cast<int>(height) : 0;
}

int SpriteFrameCount(LPSPRITE sprite)
{
    uint32_t width = 0u, height = 0u, frames = 0u;
    return FrameSize(sprite, width, height, &frames) ? static_cast<int>(frames) : 0;
}

bool SpriteSmooth(LPSPRITE sprite, bool smooth)
{
    SpriteRecord* record = Record(sprite);
    if (!record)
        return false;
    record->sheet.filter = smooth ? engine::sprite2d::SpriteFilter::Linear : engine::sprite2d::SpriteFilter::Point;
    return Redefine(*record);
}

bool SpritePivot(LPSPRITE sprite, float x, float y)
{
    SpriteRecord* record = Record(sprite);
    if (!record || !std::isfinite(x) || !std::isfinite(y))
        return false;
    record->sheet.pivot = {x, y};
    return Redefine(*record);
}

bool SpriteColorKey(LPSPRITE sprite, int r, int g, int b)
{
    SpriteRecord* record = Record(sprite);
    if (!record)
        return false;
    record->sheet.useColorKey = true;
    record->sheet.colorKey[0] = static_cast<uint8_t>(std::clamp(r, 0, 255));
    record->sheet.colorKey[1] = static_cast<uint8_t>(std::clamp(g, 0, 255));
    record->sheet.colorKey[2] = static_cast<uint8_t>(std::clamp(b, 0, 255));
    return Redefine(*record);
}

// --- Clips -------------------------------------------------------------------

bool DefineSpriteClip(LPSPRITE sprite, const char* name, int firstFrame, int lastFrame, float fps, bool loop)
{
    SpriteRecord* record = Record(sprite);
    if (!record || !name || name[0] == '\0' || firstFrame < 0 || lastFrame < 0 || !std::isfinite(fps) || fps <= 0.f)
        return false;
    engine::sprite2d::SpriteClip clip;
    clip.name = name;
    clip.fps = fps;
    clip.loop = loop;
    const int step = lastFrame >= firstFrame ? 1 : -1;
    for (int frame = firstFrame;; frame += step)
    {
        clip.frames.push_back(static_cast<uint32_t>(frame));
        if (frame == lastFrame)
            break;
    }
    auto& clips = record->sheet.clips;
    const auto it = std::find_if(clips.begin(), clips.end(), [&](const auto& c) { return c.name == clip.name; });
    if (it != clips.end())
        *it = std::move(clip);
    else
        clips.push_back(std::move(clip));
    return Redefine(*record);
}

bool SpriteClipEvent(LPSPRITE sprite, const char* clip, int step, const char* event)
{
    SpriteRecord* record = Record(sprite);
    if (!record || !clip || !event || event[0] == '\0' || step < 0)
        return false;
    auto& clips = record->sheet.clips;
    const auto it = std::find_if(clips.begin(), clips.end(), [&](const auto& c) { return c.name == clip; });
    if (it == clips.end())
        return false;
    it->events.push_back({static_cast<uint32_t>(step), event});
    return Redefine(*record);
}

// --- Sprite entities -----------------------------------------------------------

LPENTITY CreateSprite(LPSPRITE sprite, float x, float y, const char* name)
{
    engine::ecs::World* world = LiveWorld();
    const SpriteRecord* record = Record(sprite);
    if (!world || !record)
        return NULL_LPENTITY;
    const LPENTITY entity = internal::CreateEntity(world, name);
    if (!entity.IsValid())
        return NULL_LPENTITY;
    SpriteComponent component;
    component.image = record->name;
    world->Add<SpriteComponent>(entity, component);
    (void)internal::SetPosition(world, entity, engine::sprite2d::VirtualToWorld(ActiveCamera2D(*world), x, y));
    return entity;
}

bool SetSprite(LPENTITY entity, LPSPRITE sprite)
{
    engine::ecs::World* world = LiveWorld();
    const SpriteRecord* record = Record(sprite);
    if (!world || !record || !world->IsAlive(entity))
        return false;
    if (SpriteComponent* component = world->Get<SpriteComponent>(entity))
    {
        component->image = record->name;
        return true;
    }
    SpriteComponent component;
    component.image = record->name;
    world->Add<SpriteComponent>(entity, component);
    return true;
}

bool SpriteFrame(LPENTITY entity, int frame)
{
    SpriteComponent* component = SpriteOf(entity);
    if (!component)
        return false;
    component->frame = static_cast<uint32_t>(std::max(frame, 0));
    return true;
}

int GetSpriteFrame(LPENTITY entity)
{
    const SpriteComponent* component = SpriteOf(entity);
    return component ? static_cast<int>(component->frame) : 0;
}

bool SpriteColor(LPENTITY entity, float r, float g, float b, float a)
{
    SpriteComponent* component = SpriteOf(entity);
    if (!component)
        return false;
    component->color = {std::clamp(r, 0.f, 1.f), std::clamp(g, 0.f, 1.f), std::clamp(b, 0.f, 1.f),
                        std::clamp(a, 0.f, 1.f)};
    return true;
}

bool SpriteAlpha(LPENTITY entity, float alpha)
{
    SpriteComponent* component = SpriteOf(entity);
    if (!component)
        return false;
    component->color.w = std::clamp(alpha, 0.f, 1.f);
    return true;
}

bool SpriteBlend(LPENTITY entity, int blend)
{
    SpriteComponent* component = SpriteOf(entity);
    if (!component || blend < 0 || blend >= static_cast<int>(engine::sprite2d::kSpriteBlendCount))
        return false;
    component->blend = static_cast<engine::sprite2d::SpriteBlend>(blend);
    return true;
}

bool SpriteFlip(LPENTITY entity, bool flipX, bool flipY)
{
    SpriteComponent* component = SpriteOf(entity);
    if (!component)
        return false;
    component->flipX = flipX;
    component->flipY = flipY;
    return true;
}

bool SpriteOrder(LPENTITY entity, const char* layer, int order)
{
    SpriteComponent* component = SpriteOf(entity);
    if (!component)
        return false;
    component->sortingLayer = (layer && layer[0] != '\0') ? layer : "Default";
    component->order = order;
    return true;
}

bool PositionSprite(LPENTITY entity, float x, float y)
{
    engine::ecs::World* world = LiveWorld();
    const engine::TransformComponent* transform = TransformOf(entity);
    if (!transform)
        return false;
    const float z = transform->localPosition.z;
    return internal::SetPosition(world, entity, engine::sprite2d::VirtualToWorld(ActiveCamera2D(*world), x, y, z));
}

bool MoveSprite(LPENTITY entity, float dx, float dy)
{
    engine::ecs::World* world = LiveWorld();
    const engine::TransformComponent* transform = TransformOf(entity);
    if (!transform)
        return false;
    const Camera2DComponent camera = ActiveCamera2D(*world);
    const engine::math::Vec2 at = engine::sprite2d::WorldToVirtual(camera, transform->localPosition);
    return internal::SetPosition(
        world, entity, engine::sprite2d::VirtualToWorld(camera, at.x + dx, at.y + dy, transform->localPosition.z));
}

float SpriteX(LPENTITY entity)
{
    const engine::TransformComponent* transform = TransformOf(entity);
    return transform ? engine::sprite2d::WorldToVirtual(ActiveCamera2D(*LiveWorld()), transform->localPosition).x : 0.f;
}

float SpriteY(LPENTITY entity)
{
    const engine::TransformComponent* transform = TransformOf(entity);
    return transform ? engine::sprite2d::WorldToVirtual(ActiveCamera2D(*LiveWorld()), transform->localPosition).y : 0.f;
}

bool RotateSprite(LPENTITY entity, float degrees)
{
    // Screen y points down, world y up: clockwise on screen is a negative turn about +z.
    return internal::SetRotationEulerDeg(LiveWorld(), entity, 0.f, 0.f, -degrees);
}

bool ScaleSprite(LPENTITY entity, float sx, float sy)
{
    const engine::TransformComponent* transform = TransformOf(entity);
    if (!transform)
        return false;
    return internal::SetScale(LiveWorld(), entity, {sx, sy, transform->localScale.z});
}

bool DefineSortingLayer(const char* name, bool ySort)
{
    if (!name || name[0] == '\0')
        return false;
    engine::sprite2d::SpriteView& view = internal::SpriteView2D();
    engine::sprite2d::SpriteLayers layers = view.Layers();
    auto& list = layers.layers;
    const auto it = std::find_if(list.begin(), list.end(), [&](const auto& layer) { return layer.name == name; });
    if (it != list.end())
    {
        // Defined again: moves to the front (end of the list).
        engine::sprite2d::SpriteLayer layer = *it;
        layer.ySort = ySort;
        list.erase(it);
        list.push_back(std::move(layer));
    }
    else
    {
        list.push_back(engine::sprite2d::SpriteLayer{name, ySort});
    }
    view.SetLayers(std::move(layers));
    return true;
}

bool SortingLayerLit(const char* name, bool lit)
{
    if (!name || name[0] == '\0')
        return false;
    engine::sprite2d::SpriteView& view = internal::SpriteView2D();
    engine::sprite2d::SpriteLayers layers = view.Layers();
    const auto it = std::find_if(layers.layers.begin(), layers.layers.end(),
                                 [&](const auto& layer) { return layer.name == name; });
    if (it == layers.layers.end())
        return false;
    it->lit = lit;
    view.SetLayers(std::move(layers));
    return true;
}

// --- 9-slice and normal maps ------------------------------------------------

bool SpriteSlice(LPSPRITE sprite, int left, int top, int right, int bottom)
{
    SpriteRecord* record = Record(sprite);
    if (!record || left < 0 || top < 0 || right < 0 || bottom < 0)
        return false;
    record->sheet.sliceLeft = static_cast<uint32_t>(left);
    record->sheet.sliceTop = static_cast<uint32_t>(top);
    record->sheet.sliceRight = static_cast<uint32_t>(right);
    record->sheet.sliceBottom = static_cast<uint32_t>(bottom);
    return Redefine(*record);
}

bool TileSolid(LPSPRITE tileset, int tile, bool solid)
{
    SpriteRecord* record = Record(tileset);
    if (!record || tile < 0)
        return false;
    engine::sprite2d::EditTileInfo(record->sheet, static_cast<uint32_t>(tile)).solid = solid;
    engine::sprite2d::PruneTileInfos(record->sheet);
    return Redefine(*record);
}

bool TileAnimation(LPSPRITE tileset, int tile, const int* frames, int count, float fps)
{
    SpriteRecord* record = Record(tileset);
    if (!record || tile < 0 || count < 0 || (count > 0 && !frames) || !std::isfinite(fps))
        return false;
    engine::sprite2d::SpriteTileInfo& info = engine::sprite2d::EditTileInfo(record->sheet, static_cast<uint32_t>(tile));
    info.animation.clear();
    for (int i = 0; i < count; ++i)
        if (frames[i] >= 0)
            info.animation.push_back(static_cast<uint32_t>(frames[i]));
    info.fps = fps > 0.f ? fps : 4.f;
    engine::sprite2d::PruneTileInfos(record->sheet);
    return Redefine(*record);
}

bool TileTerrain(LPSPRITE tileset, const char* terrain, int neighbours, int tile)
{
    SpriteRecord* record = Record(tileset);
    if (!record || !terrain || !*terrain || neighbours < 0 || neighbours > 15)
        return false;
    auto& terrains = record->sheet.terrains;
    auto it = std::find_if(terrains.begin(), terrains.end(),
                           [&](const engine::sprite2d::SpriteTerrain& t) { return t.name == terrain; });
    if (it == terrains.end())
    {
        engine::sprite2d::SpriteTerrain added;
        added.name = terrain;
        terrains.push_back(added);
        it = terrains.end() - 1;
    }
    it->tiles[static_cast<size_t>(neighbours)] = tile < 0 ? -1 : tile;
    return Redefine(*record);
}

bool SpriteNormalMap(LPSPRITE sprite, const char* path)
{
    SpriteRecord* record = Record(sprite);
    if (!record)
        return false;
    record->sheet.normalMap = path ? path : "";
    return Redefine(*record);
}

bool SpriteSize(LPENTITY entity, float width, float height)
{
    SpriteComponent* component = SpriteOf(entity);
    if (!component || !std::isfinite(width) || !std::isfinite(height))
        return false;
    if (width <= 0.f && height <= 0.f)
    {
        component->drawMode = engine::sprite2d::SpriteDrawMode::Simple;
        return true;
    }
    const float ppu = ActiveCamera2D(*LiveWorld()).pixelsPerUnit;
    component->drawMode = engine::sprite2d::SpriteDrawMode::Sliced;
    component->size = {std::max(width, 0.f) / ppu, std::max(height, 0.f) / ppu};
    return true;
}

namespace internal {

void ResetSprites2D()
{
    Sprites() = SpriteRegistry{};
}

const std::string* SpriteName2D(LPSPRITE sprite)
{
    const SpriteRecord* record = Record(sprite);
    return record ? &record->name : nullptr;
}

} // namespace internal

} // namespace Krom
