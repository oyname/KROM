// =============================================================================
// KROM Engine - addons/sprite2d/SpriteBatch.cpp
// =============================================================================
#include "addons/sprite2d/SpriteBatch.hpp"
#include "addons/sprite2d/Shadow2D.hpp"

#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cmath>

namespace engine::sprite2d {

uint32_t SpriteLayers::IndexOf(const std::string& name) const noexcept
{
    for (uint32_t i = 0; i < layers.size(); ++i)
        if (layers[i].name == name)
            return i;
    return 0u;
}

std::string WriteSpriteLayers(const SpriteLayers& layers)
{
    serialization::JsonWriter w(true);
    w.BeginObject();
    w.WriteString("type", "SortingLayers");
    w.WriteInt("version", 1);
    w.BeginArray("layers");
    for (const SpriteLayer& layer : layers.layers)
    {
        w.BeginObject();
        w.WriteString("name", layer.name);
        w.WriteBool("ySort", layer.ySort);
        w.WriteBool("lit", layer.lit);
        w.EndObject();
    }
    w.EndArray();
    w.BeginArray("collisionLayers");
    for (size_t i = 0; i < layers.collisionNames.size(); ++i)
    {
        if (layers.collisionNames[i].empty())
            continue;
        w.BeginObject();
        w.WriteUint("index", static_cast<uint32_t>(i));
        w.WriteString("name", layers.collisionNames[i]);
        w.EndObject();
    }
    w.EndArray();
    w.EndObject();
    return w.GetString();
}

std::optional<SpriteLayers> ReadSpriteLayers(const std::string& json, std::string* error)
{
    std::string parseError;
    const serialization::JsonValue root = serialization::JsonParser::Parse(json, parseError);
    const serialization::JsonValue* list = parseError.empty() && root.IsObject() ? root.Get("layers") : nullptr;
    if (!list || !list->IsArray())
    {
        if (error)
            *error = parseError.empty() ? std::string("no \"layers\"") : parseError;
        return std::nullopt;
    }
    SpriteLayers layers;
    layers.layers.clear();
    for (const serialization::JsonValue& entry : list->arrayVal)
    {
        const serialization::JsonValue* name = entry.IsObject() ? entry.Get("name") : nullptr;
        if (!name || !name->IsString() || name->AsString().empty())
            continue;
        SpriteLayer layer;
        layer.name = name->AsString();
        if (std::any_of(layers.layers.begin(), layers.layers.end(), [&](const SpriteLayer& l) { return l.name == layer.name; }))
            continue;
        if (const auto* v = entry.Get("ySort"); v && v->IsBool()) layer.ySort = v->AsBool();
        if (const auto* v = entry.Get("lit"); v && v->IsBool()) layer.lit = v->AsBool();
        layers.layers.push_back(std::move(layer));
    }
    if (layers.layers.empty())
        layers.layers.push_back(SpriteLayer{"Default"});
    if (const serialization::JsonValue* names = root.Get("collisionLayers"); names && names->IsArray())
    {
        layers.collisionNames = {};
        for (const serialization::JsonValue& entry : names->arrayVal)
        {
            const auto* index = entry.IsObject() ? entry.Get("index") : nullptr;
            const auto* name = entry.IsObject() ? entry.Get("name") : nullptr;
            if (!index || !index->IsNumber() || !name || !name->IsString())
                continue;
            const double i = index->numVal;
            if (i >= 0.0 && i < static_cast<double>(layers.collisionNames.size()))
                layers.collisionNames[static_cast<size_t>(i)] = name->AsString();
        }
    }
    return layers;
}

math::Vec4 SpriteColorToLinear(const math::Vec4& c) noexcept
{
    const auto linear = [](float v) {
        v = std::clamp(v, 0.f, 1.f);
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    return {linear(c.x), linear(c.y), linear(c.z), std::clamp(c.w, 0.f, 1.f)};
}

SpriteAlphaMask BuildSpriteAlphaMask(uint32_t width, uint32_t height, const uint8_t* rgba, const uint8_t* colorKey,
                                     uint8_t threshold)
{
    SpriteAlphaMask mask;
    if (!rgba || width == 0u || height == 0u)
        return mask;
    mask.width = width;
    mask.height = height;
    const size_t count = static_cast<size_t>(width) * height;
    mask.bits.assign((count + 63u) / 64u, 0u);
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t* p = rgba + i * 4u;
        if (p[3] < threshold)
            continue;
        if (colorKey && p[0] == colorKey[0] && p[1] == colorKey[1] && p[2] == colorKey[2])
            continue;
        mask.bits[i >> 6u] |= uint64_t{1} << (i & 63u);
    }
    return mask;
}

math::Vec2 SpritePlacement2D::Apply(const math::Vec2& local) const noexcept
{
    const float c = std::cos(angle), sn = std::sin(angle);
    const float lx = local.x * scaleX, ly = local.y * scaleY;
    return {x + c * lx - sn * ly, y + sn * lx + c * ly};
}

math::Vec2 SpritePlacement2D::Inverse(const math::Vec2& world) const noexcept
{
    const float c = std::cos(angle), sn = std::sin(angle);
    const float dx = world.x - x, dy = world.y - y;
    const float lx = c * dx + sn * dy, ly = -sn * dx + c * dy;
    return {std::abs(scaleX) > 1e-12f ? lx / scaleX : 0.f, std::abs(scaleY) > 1e-12f ? ly / scaleY : 0.f};
}

SpritePlacement2D SpritePlacement(const math::Mat4& world) noexcept
{
    // A sprite is flat on the 2D plane (z = 0) whatever its transform says: only
    // the position in x/y, the turn around z and the scale in x/y count. Tilts and
    // z from the editor, a script or the wrapper cannot lift it out of the plane.
    SpritePlacement2D out;
    const math::Vec3 axisX{world.m[0][0], world.m[0][1], world.m[0][2]};
    const math::Vec3 axisY{world.m[1][0], world.m[1][1], world.m[1][2]};
    out.scaleX = axisX.Length();
    out.scaleY = axisY.Length();
    if (axisX.x * axisY.y - axisX.y * axisY.x < 0.f)
        out.scaleY = -out.scaleY;   // mirrored with a negative scale
    // Turn around z: the twist of the rotation about z (the same whichever order
    // the tilts were applied in).
    if (out.scaleX > 1e-12f && std::abs(out.scaleY) > 1e-12f)
    {
        const math::Vec3 x = axisX * (1.f / out.scaleX);
        const math::Vec3 y = axisY * (1.f / std::abs(out.scaleY));
        const math::Vec3 z = math::Vec3::Cross(x, y);
        // Quaternion of the rotation matrix [x y z]; only w and z are needed.
        const float trace = x.x + y.y + z.z;
        float qz = 0.f, qw = 1.f;
        if (trace > 0.f)
        {
            const float r = std::sqrt(1.f + trace) * 2.f;
            qw = 0.25f * r;
            qz = (x.y - y.x) / r;
        }
        else if (x.x > y.y && x.x > z.z)
        {
            const float r = std::sqrt(1.f + x.x - y.y - z.z) * 2.f;
            qw = (y.z - z.y) / r;
            qz = (z.x + x.z) / r;
        }
        else if (y.y > z.z)
        {
            const float r = std::sqrt(1.f + y.y - x.x - z.z) * 2.f;
            qw = (z.x - x.z) / r;
            qz = (y.z + z.y) / r;
        }
        else
        {
            const float r = std::sqrt(1.f + z.z - x.x - y.y) * 2.f;
            qw = (x.y - y.x) / r;
            qz = 0.25f * r;
        }
        out.angle = 2.f * std::atan2(qz, qw);
    }
    out.x = world.m[3][0];
    out.y = world.m[3][1];
    return out;
}

math::Vec2 SpriteLocalSize(const SpriteComponent& sprite, const SpritePicture& picture,
                           const SpriteFrameRect& frame) noexcept
{
    if (sprite.drawMode == SpriteDrawMode::Sliced)
        return {std::abs(sprite.size.x), std::abs(sprite.size.y)};
    const float ppu = picture.sheet.pixelsPerUnit > 0.f ? picture.sheet.pixelsPerUnit : 100.f;
    return {static_cast<float>(frame.width) / ppu, static_cast<float>(frame.height) / ppu};
}

math::Vec2 TileSize2D(const SpritePicture& tileset) noexcept
{
    SpriteFrameRect frame;
    if (!SpriteFrame(tileset.sheet, tileset.width, tileset.height, 0u, frame))
        return {};
    const float ppu = tileset.sheet.pixelsPerUnit > 0.f ? tileset.sheet.pixelsPerUnit : 100.f;
    return {static_cast<float>(frame.width) / ppu, static_cast<float>(frame.height) / ppu};
}

namespace {

// Corners of a local rectangle (left, top, width, height; y up) placed in the world.
void PlaceQuad(const SpritePlacement2D& placement, float left, float top, float width, float height,
               math::Vec3 (&corners)[4]) noexcept
{
    const math::Vec2 local[4] = {{left, top}, {left + width, top}, {left, top - height}, {left + width, top - height}};
    for (int i = 0; i < 4; ++i)
    {
        const math::Vec2 p = placement.Apply(local[i]);
        corners[i] = {p.x, p.y, 0.f};
    }
}

// Moves corners so that anchor lands on a whole multiple of snapUnit: size and turn stay.
math::Vec3 SnapShift(const math::Vec3& anchor, float snapUnit) noexcept
{
    if (snapUnit <= 0.f)
        return {};
    return {std::round(anchor.x / snapUnit) * snapUnit - anchor.x, std::round(anchor.y / snapUnit) * snapUnit - anchor.y, 0.f};
}

} // namespace

bool BuildSpriteQuad(const SpriteComponent& sprite, const SpritePicture& picture,
                     const math::Mat4& world, float snapUnit, SpriteQuad& out) noexcept
{
    if (!SpriteFrame(picture.sheet, picture.width, picture.height, sprite.frame, out.frame))
        return false;
    const math::Vec2 size = SpriteLocalSize(sprite, picture, out.frame);
    // Pivot: 0,0 top left of the frame, y of the world points up.
    PlaceQuad(SpritePlacement(world), -picture.sheet.pivot.x * size.x, picture.sheet.pivot.y * size.y, size.x, size.y,
              out.corners);
    const math::Vec3 shift = SnapShift(out.corners[0], snapUnit);
    for (auto& corner : out.corners)
        corner = corner + shift;
    if (sprite.flipX)
        std::swap(out.frame.u0, out.frame.u1);
    if (sprite.flipY)
        std::swap(out.frame.v0, out.frame.v1);
    return true;
}

bool BuildSlicedQuads(const SpriteComponent& sprite, const SpritePicture& picture,
                      const math::Mat4& world, float snapUnit, std::array<SpriteQuad, 9>& out) noexcept
{
    SpriteFrameRect frame;
    if (!SpriteFrame(picture.sheet, picture.width, picture.height, sprite.frame, frame) || frame.width == 0u ||
        frame.height == 0u)
        return false;
    const SpriteSheet& sheet = picture.sheet;
    const float ppu = sheet.pixelsPerUnit > 0.f ? sheet.pixelsPerUnit : 100.f;
    const math::Vec2 size{std::abs(sprite.size.x), std::abs(sprite.size.y)};
    // Borders in pixels of the frame, then in local units; flipped sprites show
    // the right border of the picture on the left.
    float bl = static_cast<float>(std::min(sheet.sliceLeft, frame.width));
    float br = static_cast<float>(std::min(sheet.sliceRight, frame.width - static_cast<uint32_t>(bl)));
    float bt = static_cast<float>(std::min(sheet.sliceTop, frame.height));
    float bb = static_cast<float>(std::min(sheet.sliceBottom, frame.height - static_cast<uint32_t>(bt)));
    const float fw = static_cast<float>(frame.width), fh = static_cast<float>(frame.height);
    // Uv breakpoints of the picture (left to right, top to bottom).
    const float us[4] = {frame.u0, frame.u0 + (frame.u1 - frame.u0) * bl / fw, frame.u1 - (frame.u1 - frame.u0) * br / fw, frame.u1};
    const float vs[4] = {frame.v0, frame.v0 + (frame.v1 - frame.v0) * bt / fh, frame.v1 - (frame.v1 - frame.v0) * bb / fh, frame.v1};
    float u[4] = {us[0], us[1], us[2], us[3]}, v[4] = {vs[0], vs[1], vs[2], vs[3]};
    if (sprite.flipX)
    {
        std::swap(bl, br);
        for (int i = 0; i < 4; ++i) u[i] = us[3 - i];
    }
    if (sprite.flipY)
    {
        std::swap(bt, bb);
        for (int i = 0; i < 4; ++i) v[i] = vs[3 - i];
    }
    float lx = bl / ppu, rx = br / ppu, ty = bt / ppu, by = bb / ppu;
    // Borders wider than the sprite shrink together.
    if (lx + rx > size.x && lx + rx > 0.f) { const float k = size.x / (lx + rx); lx *= k; rx *= k; }
    if (ty + by > size.y && ty + by > 0.f) { const float k = size.y / (ty + by); ty *= k; by *= k; }
    const float left = -sheet.pivot.x * size.x, top = sheet.pivot.y * size.y;
    const float xs[4] = {left, left + lx, left + size.x - rx, left + size.x};
    const float ys[4] = {top, top - ty, top - size.y + by, top - size.y};
    const SpritePlacement2D placement = SpritePlacement(world);
    math::Vec3 outer[4];
    PlaceQuad(placement, left, top, size.x, size.y, outer);
    const math::Vec3 shift = SnapShift(outer[0], snapUnit);
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
        {
            SpriteQuad& quad = out[static_cast<size_t>(row * 3 + column)];
            PlaceQuad(placement, xs[column], ys[row], xs[column + 1] - xs[column], ys[row] - ys[row + 1], quad.corners);
            for (auto& corner : quad.corners)
                corner = corner + shift;
            quad.frame = frame;
            quad.frame.u0 = u[column];
            quad.frame.u1 = u[column + 1];
            quad.frame.v0 = v[row];
            quad.frame.v1 = v[row + 1];
        }
    return true;
}

namespace {

struct Item
{
    uint32_t layer = 0u;
    float    yKey = 0.f;      // 0 without Y-Sort
    int32_t  order = 0;
    uint32_t entity = 0u;
    uint32_t part = 0u;       // slice or tile of one entity, in drawing order
    SpriteQuad quad;
    math::Vec4 color;
    math::Vec4 axes{1.f, 0.f, 0.f, 1.f};
    size_t   picture = 0u;     // index into the pictures of this build
    SpriteBlend blend = SpriteBlend::Alpha;
    bool     lit = false;
    float    caster = 0.f;     // SpriteVertex::caster
};

math::Vec4 QuadAxes(const SpriteQuad& quad, bool flipX, bool flipY) noexcept
{
    math::Vec2 right{quad.corners[1].x - quad.corners[0].x, quad.corners[1].y - quad.corners[0].y};
    math::Vec2 up{quad.corners[0].x - quad.corners[2].x, quad.corners[0].y - quad.corners[2].y};
    const float lr = std::sqrt(right.x * right.x + right.y * right.y);
    const float lu = std::sqrt(up.x * up.x + up.y * up.y);
    right = lr > 1e-12f ? right * ((flipX ? -1.f : 1.f) / lr) : math::Vec2{1.f, 0.f};
    up = lu > 1e-12f ? up * ((flipY ? -1.f : 1.f) / lu) : math::Vec2{0.f, 1.f};
    return {right.x, right.y, up.x, up.y};
}

void CollectLights(const ecs::World& world, SpriteDrawList& out)
{
    struct Candidate { SpriteLight light; float strength; uint32_t entity; };
    std::vector<Candidate> points;
    world.View<Light2DComponent, WorldTransformComponent>(
        [&](EntityID id, const Light2DComponent& light, const WorldTransformComponent& transform) {
            if (!light.enabled || !IsEntityActiveInHierarchy(world, id))
                return;
            out.lighting = true;
            const math::Vec4 c = SpriteColorToLinear(light.color);
            const float intensity = std::max(light.intensity, 0.f);
            const math::Vec3 color{c.x * intensity, c.y * intensity, c.z * intensity};
            if (light.type == Light2DType::Global)
            {
                out.ambient = out.ambient + color;
                return;
            }
            if (light.radius <= 0.f || intensity <= 0.f)
                return;
            const SpritePlacement2D placement = SpritePlacement(transform.matrix);
            const float scale = std::max(std::abs(placement.scaleX), std::abs(placement.scaleY));
            Candidate candidate;
            candidate.light.position = {placement.x, placement.y};
            candidate.light.radius = light.radius * (scale > 0.f ? scale : 1.f);
            candidate.light.falloff = std::max(light.falloff, 0.01f);
            candidate.light.color = color;
            candidate.light.height = std::max(light.height, 0.f);
            candidate.light.shadows = light.shadows && light.shadowStrength > 0.f;
            candidate.light.shadowStrength = std::clamp(light.shadowStrength, 0.f, 1.f);
            candidate.strength = candidate.light.radius * intensity;
            candidate.entity = id.value;
            points.push_back(candidate);
        });
    // The strongest lights, then the entity id: the same lights win every frame (no flicker).
    std::sort(points.begin(), points.end(), [](const Candidate& a, const Candidate& b) {
        if (a.strength != b.strength) return a.strength > b.strength;
        return a.entity < b.entity;
    });
    for (size_t i = 0; i < points.size() && i < kMaxSpriteLights; ++i)
        out.lights.push_back(points[i].light);
}

} // namespace

void BuildSpriteDrawList(const ecs::World& world, const SpriteLayers& layers, const SpritePictureLookup& lookup,
                         const SpriteBuildOptions& options, SpriteDrawList& out)
{
    out.Clear();
    if (!lookup)
        return;
    CollectLights(world, out);
    // Shadows: the edges of the casters each shadow light needs (strongest light first).
    std::vector<std::pair<uint32_t, float>> casterOf;   // entity id -> SpriteVertex::caster
    if (std::any_of(out.lights.begin(), out.lights.end(), [](const SpriteLight& l) { return l.shadows; }))
    {
        const std::vector<ShadowCaster2D> casters = CollectShadowCasters2D(world, lookup);
        for (SpriteLight& light : out.lights)
        {
            if (!light.shadows)
                continue;
            light.shadowFirst = static_cast<uint32_t>(out.shadowSegments.size());
            light.shadowCount = AppendShadowSegments2D(casters, light.position, light.radius, out.shadowSegments);
        }
        for (const ShadowCaster2D& caster : casters)
            if (!caster.selfShadow)
                casterOf.emplace_back(caster.entity.value, static_cast<float>(caster.id));
    }
    const auto casterIdOf = [&](EntityID id) {
        for (const auto& [entity, caster] : casterOf)
            if (entity == id.value)
                return caster;
        return 0.f;
    };
    std::vector<Item> items;
    std::vector<std::optional<SpritePicture>> pictures;
    std::vector<std::pair<std::string, size_t>> known;
    const auto pictureIndex = [&](const std::string& path) {
        for (const auto& [known_path, at] : known)
            if (known_path == path)
                return at;
        const size_t index = pictures.size();
        pictures.push_back(lookup(path));
        known.emplace_back(path, index);
        return index;
    };
    const auto layerLit = [&](uint32_t layer) {
        return out.lighting && (layer >= layers.layers.size() || layers.layers[layer].lit);
    };

    world.View<SpriteComponent, WorldTransformComponent>(
        [&](EntityID id, const SpriteComponent& sprite, const WorldTransformComponent& transform) {
            if (!sprite.visible || sprite.image.empty() || sprite.color.w <= 0.f)
                return;
            if (!IsEntityActiveInHierarchy(world, id) || !IsEntityVisibleInHierarchy(world, id))
                return;
            const size_t index = pictureIndex(sprite.image);
            if (!pictures[index])
                return;
            Item item;
            item.layer = layers.IndexOf(sprite.sortingLayer);
            item.order = sprite.order;
            item.entity = id.value;
            item.blend = sprite.blend;
            item.color = SpriteColorToLinear(sprite.color);
            item.picture = index;
            item.lit = layerLit(item.layer) && sprite.blend != SpriteBlend::Additive;
            item.caster = casterOf.empty() ? 0.f : casterIdOf(id);
            if (item.layer < layers.layers.size() && layers.layers[item.layer].ySort)
                item.yKey = -transform.position.y;   // higher up = further back = drawn first
            if (sprite.drawMode == SpriteDrawMode::Sliced)
            {
                std::array<SpriteQuad, 9> parts;
                if (!BuildSlicedQuads(sprite, *pictures[index], transform.matrix, options.snapUnit, parts))
                    return;
                for (uint32_t i = 0; i < 9u; ++i)
                {
                    item.part = i;
                    item.quad = parts[i];
                    item.axes = QuadAxes(parts[i], sprite.flipX, sprite.flipY);
                    items.push_back(item);
                }
            }
            else
            {
                if (!BuildSpriteQuad(sprite, *pictures[index], transform.matrix, options.snapUnit, item.quad))
                    return;
                item.axes = QuadAxes(item.quad, sprite.flipX, sprite.flipY);
                items.push_back(item);
            }
            ++out.spriteCount;
        });

    world.View<TilemapComponent, WorldTransformComponent>(
        [&](EntityID id, const TilemapComponent& map, const WorldTransformComponent& transform) {
            if (!map.visible || map.tileset.empty() || map.color.w <= 0.f || map.tiles.empty())
                return;
            if (!IsEntityActiveInHierarchy(world, id) || !IsEntityVisibleInHierarchy(world, id))
                return;
            const size_t index = pictureIndex(map.tileset);
            if (!pictures[index])
                return;
            const SpritePicture& tileset = *pictures[index];
            const math::Vec2 tile = TileSize2D(tileset);
            if (tile.x <= 0.f || tile.y <= 0.f)
                return;
            const uint32_t frames = SpriteFrameCount(tileset.sheet, tileset.width, tileset.height);
            const SpritePlacement2D placement = SpritePlacement(transform.matrix);
            Item item;
            item.layer = layers.IndexOf(map.sortingLayer);
            item.order = map.order;
            item.entity = id.value;
            item.color = SpriteColorToLinear(map.color);
            item.picture = index;
            item.lit = layerLit(item.layer);
            item.caster = casterOf.empty() ? 0.f : casterIdOf(id);
            const bool ySort = item.layer < layers.layers.size() && layers.layers[item.layer].ySort;
            // One shift for the whole map: tiles keep their seams closed.
            math::Vec3 shift{};
            if (options.snapUnit > 0.f)
            {
                math::Vec3 origin[4];
                PlaceQuad(placement, 0.f, 0.f, tile.x, tile.y, origin);
                shift = SnapShift(origin[0], options.snapUnit);
            }
            bool any = false;
            for (uint32_t row = 0; row < map.rows; ++row)
                for (uint32_t column = 0; column < map.columns; ++column)
                {
                    const int32_t t = AnimatedTile(tileset.sheet, map.At(column, row), options.time);
                    if (t < 0 || static_cast<uint32_t>(t) >= frames)
                        continue;
                    if (!SpriteFrame(tileset.sheet, tileset.width, tileset.height, static_cast<uint32_t>(t), item.quad.frame))
                        continue;
                    PlaceQuad(placement, static_cast<float>(column) * tile.x, -static_cast<float>(row) * tile.y, tile.x,
                              tile.y, item.quad.corners);
                    for (auto& corner : item.quad.corners)
                        corner = corner + shift;
                    item.part = row * map.columns + column;
                    item.axes = QuadAxes(item.quad, false, false);
                    if (ySort)
                        item.yKey = -(item.quad.corners[2].y + item.quad.corners[3].y) * 0.5f;
                    items.push_back(item);
                    any = true;
                }
            if (any)
                ++out.spriteCount;
        });

    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.layer != b.layer) return a.layer < b.layer;
        if (a.yKey != b.yKey) return a.yKey < b.yKey;
        if (a.order != b.order) return a.order < b.order;
        if (a.entity != b.entity) return a.entity < b.entity;
        return a.part < b.part;
    });

    out.vertices.reserve(items.size() * 6u);
    for (const Item& item : items)
    {
        const SpriteSheet& sheet = pictures[item.picture]->sheet;
        const std::string& normalMap = item.lit ? sheet.normalMap : std::string();
        if (out.batches.empty() || out.batches.back().texture != sheet.image ||
            out.batches.back().filter != sheet.filter || out.batches.back().blend != item.blend ||
            out.batches.back().lit != item.lit || out.batches.back().normalMap != normalMap)
        {
            SpriteBatch batch;
            batch.texture = sheet.image;
            batch.normalMap = normalMap;
            batch.filter = sheet.filter;
            batch.blend = item.blend;
            batch.lit = item.lit;
            batch.firstVertex = static_cast<uint32_t>(out.vertices.size());
            out.batches.push_back(std::move(batch));
        }
        const SpriteFrameRect& f = item.quad.frame;
        // The frame half a texel inside: the shader clamps to it, so a pixel at the
        // edge of a quad never shows the neighbouring frame of the sheet (no seams
        // between tiles and 9-slice parts).
        const SpritePicture& picture = *pictures[item.picture];
        const float hu = picture.width ? 0.5f / static_cast<float>(picture.width) : 0.f;
        const float hv = picture.height ? 0.5f / static_cast<float>(picture.height) : 0.f;
        const float u0 = std::min(f.u0, f.u1), u1 = std::max(f.u0, f.u1);
        const float v0 = std::min(f.v0, f.v1), v1 = std::max(f.v0, f.v1);
        const math::Vec4 clamp{std::min(u0 + hu, 0.5f * (u0 + u1)), std::min(v0 + hv, 0.5f * (v0 + v1)),
                               std::max(u1 - hu, 0.5f * (u0 + u1)), std::max(v1 - hv, 0.5f * (v0 + v1))};
        const float uv[4][2] = {{f.u0, f.v0}, {f.u1, f.v0}, {f.u0, f.v1}, {f.u1, f.v1}};
        for (const int corner : {0, 2, 1, 1, 2, 3})
            out.vertices.push_back(
                {item.quad.corners[corner], uv[corner][0], uv[corner][1], item.color, item.axes, clamp, item.caster});
        out.batches.back().vertexCount += 6u;
        ++out.quadCount;
    }
}

} // namespace engine::sprite2d
