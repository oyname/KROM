// =============================================================================
// KROM Engine - addons/sprite2d/SpriteSheet.cpp
// =============================================================================
#include "addons/sprite2d/SpriteSheet.hpp"

#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>

namespace engine::sprite2d {

bool SpriteSheet::operator==(const SpriteSheet& o) const noexcept
{
    return image == o.image && normalMap == o.normalMap && frameWidth == o.frameWidth &&
           frameHeight == o.frameHeight && frameCount == o.frameCount && columns == o.columns &&
           pixelsPerUnit == o.pixelsPerUnit && pivot.x == o.pivot.x && pivot.y == o.pivot.y &&
           filter == o.filter && useColorKey == o.useColorKey && colorKey[0] == o.colorKey[0] &&
           colorKey[1] == o.colorKey[1] && colorKey[2] == o.colorKey[2] && sliceLeft == o.sliceLeft && sliceTop == o.sliceTop &&
           sliceRight == o.sliceRight && sliceBottom == o.sliceBottom && clips == o.clips && tiles == o.tiles &&
           terrains == o.terrains;
}

const SpriteClip* FindSpriteClip(const SpriteSheet& sheet, const std::string& name) noexcept
{
    for (const SpriteClip& clip : sheet.clips)
        if (clip.name == name)
            return &clip;
    return nullptr;
}

const SpriteTileInfo* FindTileInfo(const SpriteSheet& sheet, uint32_t frame) noexcept
{
    for (const SpriteTileInfo& info : sheet.tiles)
        if (info.frame == frame)
            return &info;
    return nullptr;
}

SpriteTileInfo& EditTileInfo(SpriteSheet& sheet, uint32_t frame)
{
    for (SpriteTileInfo& info : sheet.tiles)
        if (info.frame == frame)
            return info;
    SpriteTileInfo info;
    info.frame = frame;
    // Sorted by frame: the file stays the same for the same tiles.
    const auto at = std::lower_bound(sheet.tiles.begin(), sheet.tiles.end(), frame,
                                     [](const SpriteTileInfo& a, uint32_t f) { return a.frame < f; });
    return *sheet.tiles.insert(at, std::move(info));
}

void PruneTileInfos(SpriteSheet& sheet)
{
    std::erase_if(sheet.tiles, [](const SpriteTileInfo& info) { return info.solid && info.animation.empty(); });
}

bool IsTileSolid(const SpriteSheet& sheet, int32_t tile, uint32_t available) noexcept
{
    if (tile < 0 || static_cast<uint32_t>(tile) >= available ||
        (sheet.frameCount && static_cast<uint32_t>(tile) >= sheet.frameCount))
        return false;
    const SpriteTileInfo* info = FindTileInfo(sheet, static_cast<uint32_t>(tile));
    return !info || info->solid;
}

int32_t AnimatedTile(const SpriteSheet& sheet, int32_t tile, float time) noexcept
{
    if (tile < 0)
        return tile;
    const SpriteTileInfo* info = FindTileInfo(sheet, static_cast<uint32_t>(tile));
    if (!info || info->animation.empty() || info->fps <= 0.f || time <= 0.f)
        return tile;
    const double steps = std::floor(static_cast<double>(time) * static_cast<double>(info->fps));
    const size_t step = static_cast<size_t>(std::fmod(steps, static_cast<double>(info->animation.size())));
    return static_cast<int32_t>(info->animation[std::min(step, info->animation.size() - 1u)]);
}

int32_t TerrainOf(const SpriteSheet& sheet, int32_t tile) noexcept
{
    if (tile < 0)
        return -1;
    for (size_t t = 0; t < sheet.terrains.size(); ++t)
        for (const int32_t candidate : sheet.terrains[t].tiles)
            if (candidate == tile)
                return static_cast<int32_t>(t);
    return -1;
}

int32_t TerrainTile(const SpriteTerrain& terrain, uint32_t mask) noexcept
{
    mask &= 15u;
    if (terrain.tiles[mask] >= 0)
        return terrain.tiles[mask];
    int32_t best = -1;
    int bestScore = -1;
    for (uint32_t m = 0; m < 16u; ++m)
    {
        if (terrain.tiles[m] < 0)
            continue;
        // Neighbours that agree; ties go to the fuller pattern (fewer open sides).
        const int score = 4 * (4 - std::popcount((m ^ mask) & 15u)) + std::popcount(m);
        if (score > bestScore)
        {
            bestScore = score;
            best = terrain.tiles[m];
        }
    }
    return best;
}

const SpriteTerrain* FindTerrain(const SpriteSheet& sheet, const std::string& name) noexcept
{
    for (const SpriteTerrain& terrain : sheet.terrains)
        if (terrain.name == name)
            return &terrain;
    return nullptr;
}

namespace {

struct Grid
{
    uint32_t cellWidth = 0u, cellHeight = 0u, columns = 0u, rows = 0u;
};

Grid MakeGrid(const SpriteSheet& sheet, uint32_t imageWidth, uint32_t imageHeight) noexcept
{
    Grid grid;
    grid.cellWidth = sheet.frameWidth == 0u ? imageWidth : std::min(sheet.frameWidth, imageWidth);
    grid.cellHeight = sheet.frameHeight == 0u ? imageHeight : std::min(sheet.frameHeight, imageHeight);
    if (grid.cellWidth == 0u || grid.cellHeight == 0u)
        return grid;
    const uint32_t fit = imageWidth / grid.cellWidth;
    grid.columns = sheet.columns == 0u ? fit : std::min(sheet.columns, fit);
    grid.columns = std::max(grid.columns, 1u);
    grid.rows = std::max(imageHeight / grid.cellHeight, 1u);
    return grid;
}

} // namespace

uint32_t SpriteFrameCount(const SpriteSheet& sheet, uint32_t imageWidth, uint32_t imageHeight) noexcept
{
    const Grid grid = MakeGrid(sheet, imageWidth, imageHeight);
    const uint32_t cells = grid.columns * grid.rows;
    if (cells == 0u)
        return 1u;
    return sheet.frameCount == 0u ? cells : std::clamp(sheet.frameCount, 1u, cells);
}

bool SpriteFrame(const SpriteSheet& sheet, uint32_t imageWidth, uint32_t imageHeight,
                 uint32_t frame, SpriteFrameRect& out) noexcept
{
    const Grid grid = MakeGrid(sheet, imageWidth, imageHeight);
    if (grid.cellWidth == 0u || grid.cellHeight == 0u)
        return false;
    frame = std::min(frame, SpriteFrameCount(sheet, imageWidth, imageHeight) - 1u);
    out.x = (frame % grid.columns) * grid.cellWidth;
    out.y = (frame / grid.columns) * grid.cellHeight;
    out.width = grid.cellWidth;
    out.height = grid.cellHeight;
    const float w = static_cast<float>(imageWidth), h = static_cast<float>(imageHeight);
    out.u0 = static_cast<float>(out.x) / w;
    out.v0 = static_cast<float>(out.y) / h;
    out.u1 = static_cast<float>(out.x + out.width) / w;
    out.v1 = static_cast<float>(out.y + out.height) / h;
    return true;
}

bool IsSpriteSheetPath(const std::string& path) noexcept
{
    constexpr std::string_view ext = ".sprite";
    if (path.size() < ext.size())
        return false;
    for (size_t i = 0; i < ext.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(path[path.size() - ext.size() + i])) != ext[i])
            return false;
    return true;
}

std::string WriteSpriteSheet(const SpriteSheet& sheet)
{
    serialization::JsonWriter w(true);
    w.BeginObject();
    w.WriteString("type", "SpriteSheet");
    w.WriteInt("version", 1);
    w.WriteString("image", sheet.image);
    if (!sheet.normalMap.empty())
        w.WriteString("normalMap", sheet.normalMap);
    w.WriteUint("frameWidth", sheet.frameWidth);
    w.WriteUint("frameHeight", sheet.frameHeight);
    w.WriteUint("frameCount", sheet.frameCount);
    w.WriteUint("columns", sheet.columns);
    w.WriteFloat("pixelsPerUnit", sheet.pixelsPerUnit);
    w.BeginArray("pivot");
    w.WriteFloat("", sheet.pivot.x);
    w.WriteFloat("", sheet.pivot.y);
    w.EndArray();
    w.WriteString("filter", sheet.filter == SpriteFilter::Linear ? "linear" : "point");
    if (sheet.useColorKey)
    {
        w.BeginArray("colorKey");
        for (const uint8_t c : sheet.colorKey)
            w.WriteUint("", c);
        w.EndArray();
    }
    if (sheet.sliceLeft || sheet.sliceTop || sheet.sliceRight || sheet.sliceBottom)
    {
        w.BeginArray("slice");   // left, top, right, bottom
        for (const uint32_t v : {sheet.sliceLeft, sheet.sliceTop, sheet.sliceRight, sheet.sliceBottom})
            w.WriteUint("", v);
        w.EndArray();
    }
    if (!sheet.clips.empty())
    {
        w.BeginArray("clips");
        for (const SpriteClip& clip : sheet.clips)
        {
            w.BeginObject();
            w.WriteString("name", clip.name);
            w.BeginArray("frames");
            for (const uint32_t frame : clip.frames)
                w.WriteUint("", frame);
            w.EndArray();
            w.WriteFloat("fps", clip.fps);
            w.WriteBool("loop", clip.loop);
            if (!clip.events.empty())
            {
                w.BeginArray("events");
                for (const SpriteClipEvent& event : clip.events)
                {
                    w.BeginObject();
                    w.WriteUint("step", event.step);
                    w.WriteString("name", event.name);
                    w.EndObject();
                }
                w.EndArray();
            }
            w.EndObject();
        }
        w.EndArray();
    }
    if (!sheet.tiles.empty())
    {
        w.BeginArray("tiles");
        for (const SpriteTileInfo& info : sheet.tiles)
        {
            if (info.solid && info.animation.empty())
                continue;
            w.BeginObject();
            w.WriteUint("frame", info.frame);
            if (!info.solid)
                w.WriteBool("solid", false);
            if (!info.animation.empty())
            {
                w.BeginArray("animation");
                for (const uint32_t frame : info.animation)
                    w.WriteUint("", frame);
                w.EndArray();
                w.WriteFloat("fps", info.fps);
            }
            w.EndObject();
        }
        w.EndArray();
    }
    if (!sheet.terrains.empty())
    {
        w.BeginArray("terrains");
        for (const SpriteTerrain& terrain : sheet.terrains)
        {
            w.BeginObject();
            w.WriteString("name", terrain.name);
            w.BeginArray("tiles");   // by neighbour pattern: north 1, east 2, south 4, west 8
            for (const int32_t tile : terrain.tiles)
                w.WriteInt("", tile);
            w.EndArray();
            w.EndObject();
        }
        w.EndArray();
    }
    w.EndObject();
    return w.GetString();
}

std::optional<SpriteSheet> ReadSpriteSheet(const std::string& json, std::string* error)
{
    std::string parseError;
    const serialization::JsonValue root = serialization::JsonParser::Parse(json, parseError);
    const auto fail = [&](const std::string& why) -> std::optional<SpriteSheet> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (!parseError.empty())
        return fail(parseError);
    const serialization::JsonValue* image = root.IsObject() ? root.Get("image") : nullptr;
    if (!image || !image->IsString())
        return fail("no \"image\"");
    SpriteSheet sheet;
    sheet.image = image->AsString();
    if (const auto* v = root.Get("normalMap"); v && v->IsString()) sheet.normalMap = v->AsString();
    const auto readUint = [&](const char* key, uint32_t& target) {
        if (const auto* v = root.Get(key); v && v->IsNumber() && v->numVal >= 0.0)
            target = v->AsUint();
    };
    readUint("frameWidth", sheet.frameWidth);
    readUint("frameHeight", sheet.frameHeight);
    readUint("frameCount", sheet.frameCount);
    readUint("columns", sheet.columns);
    if (const auto* v = root.Get("pixelsPerUnit"); v && v->IsNumber() && v->numVal > 0.0)
        sheet.pixelsPerUnit = v->AsFloat();
    if (const auto* v = root.Get("pivot"); v && v->IsArray() && v->arrayVal.size() >= 2u)
        sheet.pivot = {v->At(0).AsFloat(), v->At(1).AsFloat()};
    if (const auto* v = root.Get("filter"); v && v->IsString())
        sheet.filter = v->AsString() == "linear" ? SpriteFilter::Linear : SpriteFilter::Point;
    if (const auto* v = root.Get("colorKey"); v && v->IsArray() && v->arrayVal.size() >= 3u)
    {
        sheet.useColorKey = true;
        for (size_t i = 0; i < 3u; ++i)
            sheet.colorKey[i] = static_cast<uint8_t>(std::clamp(v->At(i).AsInt(), 0, 255));
    }
    if (const auto* v = root.Get("slice"); v && v->IsArray() && v->arrayVal.size() >= 4u)
    {
        uint32_t* targets[4] = {&sheet.sliceLeft, &sheet.sliceTop, &sheet.sliceRight, &sheet.sliceBottom};
        for (size_t i = 0; i < 4u; ++i)
            *targets[i] = static_cast<uint32_t>(std::max(v->At(i).AsInt(), 0));
    }
    if (const auto* v = root.Get("clips"); v && v->IsArray())
        for (const serialization::JsonValue& item : v->arrayVal)
        {
            const auto* name = item.IsObject() ? item.Get("name") : nullptr;
            if (!name || !name->IsString() || name->AsString().empty() || FindSpriteClip(sheet, name->AsString()))
                continue;   // clips without a name or with a taken one are dropped
            SpriteClip clip;
            clip.name = name->AsString();
            if (const auto* frames = item.Get("frames"); frames && frames->IsArray())
                for (const serialization::JsonValue& frame : frames->arrayVal)
                    if (frame.IsNumber() && frame.numVal >= 0.0)
                        clip.frames.push_back(frame.AsUint());
            if (const auto* fps = item.Get("fps"); fps && fps->IsNumber() && fps->numVal > 0.0)
                clip.fps = fps->AsFloat();
            if (const auto* loop = item.Get("loop"); loop && loop->IsBool())
                clip.loop = loop->AsBool();
            if (const auto* events = item.Get("events"); events && events->IsArray())
                for (const serialization::JsonValue& e : events->arrayVal)
                {
                    const auto* step = e.IsObject() ? e.Get("step") : nullptr;
                    const auto* eventName = e.IsObject() ? e.Get("name") : nullptr;
                    if (step && step->IsNumber() && step->numVal >= 0.0 && eventName && eventName->IsString() &&
                        !eventName->AsString().empty())
                        clip.events.push_back({step->AsUint(), eventName->AsString()});
                }
            sheet.clips.push_back(std::move(clip));
        }
    if (const auto* v = root.Get("tiles"); v && v->IsArray())
        for (const serialization::JsonValue& item : v->arrayVal)
        {
            const auto* frame = item.IsObject() ? item.Get("frame") : nullptr;
            if (!frame || !frame->IsNumber() || frame->numVal < 0.0)
                continue;
            SpriteTileInfo& info = EditTileInfo(sheet, frame->AsUint());
            if (const auto* solid = item.Get("solid"); solid && solid->IsBool())
                info.solid = solid->AsBool();
            if (const auto* animation = item.Get("animation"); animation && animation->IsArray())
                for (const serialization::JsonValue& f : animation->arrayVal)
                    if (f.IsNumber() && f.numVal >= 0.0)
                        info.animation.push_back(f.AsUint());
            if (const auto* fps = item.Get("fps"); fps && fps->IsNumber() && fps->numVal > 0.0)
                info.fps = fps->AsFloat();
        }
    PruneTileInfos(sheet);
    if (const auto* v = root.Get("terrains"); v && v->IsArray())
        for (const serialization::JsonValue& item : v->arrayVal)
        {
            const auto* name = item.IsObject() ? item.Get("name") : nullptr;
            if (!name || !name->IsString() || name->AsString().empty() || FindTerrain(sheet, name->AsString()))
                continue;
            SpriteTerrain terrain;
            terrain.name = name->AsString();
            if (const auto* tiles = item.Get("tiles"); tiles && tiles->IsArray())
                for (size_t i = 0; i < tiles->arrayVal.size() && i < terrain.tiles.size(); ++i)
                    if (tiles->At(i).IsNumber())
                        terrain.tiles[i] = std::max(tiles->At(i).AsInt(), -1);
            sheet.terrains.push_back(std::move(terrain));
        }
    return sheet;
}

} // namespace engine::sprite2d
