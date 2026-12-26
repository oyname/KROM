// =============================================================================
// KROM Engine - addons/sprite2d/SpriteSerialization.cpp
// =============================================================================
#include "addons/sprite2d/SpriteSerialization.hpp"

#include "addons/sprite2d/SpriteComponents.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace engine::sprite2d {

namespace {

const char* BlendName(SpriteBlend blend) noexcept
{
    switch (blend)
    {
    case SpriteBlend::Additive: return "additive";
    case SpriteBlend::Multiply: return "multiply";
    default:                    return "alpha";
    }
}

SpriteBlend BlendFromName(const std::string& name) noexcept
{
    if (name == "additive") return SpriteBlend::Additive;
    if (name == "multiply") return SpriteBlend::Multiply;
    return SpriteBlend::Alpha;
}

const char* StretchName(Stretch2D stretch) noexcept
{
    switch (stretch)
    {
    case Stretch2D::Pixel:  return "pixel";
    case Stretch2D::Expand: return "expand";
    default:                return "fit";
    }
}

Stretch2D StretchFromName(const std::string& name) noexcept
{
    if (name == "pixel") return Stretch2D::Pixel;
    if (name == "expand") return Stretch2D::Expand;
    return Stretch2D::Fit;
}

const char* ShapeName(Collider2DShapeType type) noexcept
{
    switch (type)
    {
    case Collider2DShapeType::Circle:  return "circle";
    case Collider2DShapeType::Polygon: return "polygon";
    case Collider2DShapeType::Pixel:   return "pixel";
    default:                           return "rect";
    }
}

Collider2DShapeType ShapeFromName(const std::string& name) noexcept
{
    if (name == "circle") return Collider2DShapeType::Circle;
    if (name == "polygon") return Collider2DShapeType::Polygon;
    if (name == "pixel") return Collider2DShapeType::Pixel;
    return Collider2DShapeType::Rect;
}

void WriteVec2(serialization::JsonWriter& w, const char* key, const math::Vec2& v)
{
    w.BeginArray(key);
    w.WriteFloat("", v.x);
    w.WriteFloat("", v.y);
    w.EndArray();
}

bool ReadVec2(const serialization::JsonValue* v, math::Vec2& out)
{
    if (!v || !v->IsArray() || v->arrayVal.size() < 2u || !v->At(0).IsNumber() || !v->At(1).IsNumber())
        return false;
    const float x = v->At(0).AsFloat(), y = v->At(1).AsFloat();
    if (!std::isfinite(x) || !std::isfinite(y))
        return false;
    out = {x, y};
    return true;
}

} // namespace

void WriteCollider2DFields(serialization::JsonWriter& w, const Collider2DComponent& c)
{
    w.WriteBool("trigger", c.trigger);
    w.WriteUint("layer", c.layer);
    w.WriteUint("mask", c.mask);
    w.BeginArray("shapes");
    for (const Collider2DShape& shape : c.shapes)
    {
        w.BeginObject();
        w.WriteString("shape", ShapeName(shape.type));
        WriteVec2(w, "offset", shape.offset);
        if (shape.type == Collider2DShapeType::Rect)
            WriteVec2(w, "size", shape.size);
        if (shape.type == Collider2DShapeType::Circle)
            w.WriteFloat("radius", shape.radius);
        if (shape.type == Collider2DShapeType::Polygon)
        {
            w.BeginArray("points");
            for (const math::Vec2& p : shape.points)
            {
                w.BeginArray("");
                w.WriteFloat("", p.x);
                w.WriteFloat("", p.y);
                w.EndArray();
            }
            w.EndArray();
        }
        w.EndObject();
    }
    w.EndArray();
}

void ReadCollider2DFields(const serialization::JsonValue& v, Collider2DComponent& c)
{
    if (const auto* x = v.Get("trigger"); x && x->IsBool()) c.trigger = x->AsBool();
    if (const auto* x = v.Get("layer"); x && x->IsNumber() && x->numVal >= 0.0)
        c.layer = std::min(x->AsUint(), kCollider2DLayerCount - 1u);
    if (const auto* x = v.Get("mask"); x && x->IsNumber() && x->numVal >= 0.0)
        c.mask = static_cast<uint32_t>(std::min(x->numVal, 4294967295.0));
    if (const auto* shapes = v.Get("shapes"); shapes && shapes->IsArray())
        for (const serialization::JsonValue& item : shapes->arrayVal)
        {
            if (!item.IsObject())
                continue;
            Collider2DShape shape;
            if (const auto* x = item.Get("shape"); x && x->IsString()) shape.type = ShapeFromName(x->AsString());
            (void)ReadVec2(item.Get("offset"), shape.offset);
            if (math::Vec2 size; ReadVec2(item.Get("size"), size))
                shape.size = {std::abs(size.x), std::abs(size.y)};
            if (const auto* x = item.Get("radius"); x && x->IsNumber() && x->numVal >= 0.0) shape.radius = x->AsFloat();
            if (const auto* points = item.Get("points"); points && points->IsArray())
                for (const serialization::JsonValue& p : points->arrayVal)
                    if (math::Vec2 point; shape.points.size() < kCollider2DMaxPoints && ReadVec2(&p, point))
                        shape.points.push_back(point);
            if (shape.type == Collider2DShapeType::Polygon && shape.points.size() < 3u)
                continue;   // not a polygon
            c.shapes.push_back(std::move(shape));
        }
}

void WriteSpriteFields(serialization::JsonWriter& w, const SpriteComponent& c)
{
    w.WriteString("image", c.image);
    w.WriteUint("frame", c.frame);
    w.BeginArray("color");
    for (const float v : {c.color.x, c.color.y, c.color.z, c.color.w})
        w.WriteFloat("", v);
    w.EndArray();
    w.WriteBool("flipX", c.flipX);
    w.WriteBool("flipY", c.flipY);
    w.WriteString("blend", BlendName(c.blend));
    w.WriteString("sortingLayer", c.sortingLayer);
    w.WriteInt("order", c.order);
    w.WriteBool("visible", c.visible);
    if (c.drawMode == SpriteDrawMode::Sliced)
    {
        w.WriteString("drawMode", "sliced");
        WriteVec2(w, "size", c.size);
    }
}

void ReadSpriteFields(const serialization::JsonValue& v, SpriteComponent& c)
{
    if (const auto* x = v.Get("image"); x && x->IsString()) c.image = x->AsString();
    if (const auto* x = v.Get("frame"); x && x->IsNumber() && x->numVal >= 0.0) c.frame = x->AsUint();
    if (const auto* x = v.Get("color"); x && x->IsArray() && x->arrayVal.size() >= 4u)
        c.color = {x->At(0).AsFloat(), x->At(1).AsFloat(), x->At(2).AsFloat(), x->At(3).AsFloat()};
    if (const auto* x = v.Get("flipX"); x && x->IsBool()) c.flipX = x->AsBool();
    if (const auto* x = v.Get("flipY"); x && x->IsBool()) c.flipY = x->AsBool();
    if (const auto* x = v.Get("blend"); x && x->IsString()) c.blend = BlendFromName(x->AsString());
    if (const auto* x = v.Get("sortingLayer"); x && x->IsString()) c.sortingLayer = x->AsString();
    if (const auto* x = v.Get("order"); x && x->IsNumber()) c.order = x->AsInt();
    if (const auto* x = v.Get("visible"); x && x->IsBool()) c.visible = x->AsBool();
    if (const auto* x = v.Get("drawMode"); x && x->IsString())
        c.drawMode = x->AsString() == "sliced" ? SpriteDrawMode::Sliced : SpriteDrawMode::Simple;
    if (math::Vec2 size; ReadVec2(v.Get("size"), size))
        c.size = {std::max(size.x, 0.f), std::max(size.y, 0.f)};
}

void WriteTilemapFields(serialization::JsonWriter& w, const TilemapComponent& c)
{
    w.WriteString("tileset", c.tileset);
    w.WriteUint("columns", c.columns);
    w.WriteUint("rows", c.rows);
    // One text per row, cells by commas, "-" for an empty cell: short and readable.
    w.BeginArray("tiles");
    for (uint32_t r = 0; r < c.rows; ++r)
    {
        std::string row;
        for (uint32_t col = 0; col < c.columns; ++col)
        {
            if (col)
                row += ',';
            const int32_t t = c.At(col, r);
            row += t < 0 ? std::string("-") : std::to_string(t);
        }
        w.WriteString("", row);
    }
    w.EndArray();
    w.BeginArray("color");
    for (const float v : {c.color.x, c.color.y, c.color.z, c.color.w})
        w.WriteFloat("", v);
    w.EndArray();
    w.WriteString("sortingLayer", c.sortingLayer);
    w.WriteInt("order", c.order);
    w.WriteBool("visible", c.visible);
}

void ReadTilemapFields(const serialization::JsonValue& v, TilemapComponent& c)
{
    if (const auto* x = v.Get("tileset"); x && x->IsString()) c.tileset = x->AsString();
    uint32_t columns = c.columns, rows = c.rows;
    if (const auto* x = v.Get("columns"); x && x->IsNumber() && x->numVal >= 1.0)
        columns = std::min(x->AsUint(), kTilemapMaxCells);
    if (const auto* x = v.Get("rows"); x && x->IsNumber() && x->numVal >= 1.0)
        rows = std::min(x->AsUint(), kTilemapMaxCells);
    c.columns = columns;
    c.rows = rows;
    c.tiles.assign(static_cast<size_t>(columns) * rows, kTileEmpty);
    if (const auto* x = v.Get("tiles"); x && x->IsArray())
        for (uint32_t r = 0; r < rows && r < x->arrayVal.size(); ++r)
        {
            const serialization::JsonValue& line = x->arrayVal[r];
            if (!line.IsString())
                continue;
            const std::string& text = line.AsString();
            uint32_t col = 0;
            size_t at = 0;
            while (at <= text.size() && col < columns)
            {
                const size_t comma = std::min(text.find(',', at), text.size());
                const std::string cell = text.substr(at, comma - at);
                int32_t tile = kTileEmpty;
                if (!cell.empty() && cell != "-")
                {
                    char* end = nullptr;
                    const long value = std::strtol(cell.c_str(), &end, 10);
                    if (end && *end == '\0' && value >= 0 && value < (1L << 24))
                        tile = static_cast<int32_t>(value);
                }
                c.Set(col++, r, tile);
                at = comma + 1u;
            }
        }
    if (const auto* x = v.Get("color"); x && x->IsArray() && x->arrayVal.size() >= 4u)
        c.color = {x->At(0).AsFloat(), x->At(1).AsFloat(), x->At(2).AsFloat(), x->At(3).AsFloat()};
    if (const auto* x = v.Get("sortingLayer"); x && x->IsString()) c.sortingLayer = x->AsString();
    if (const auto* x = v.Get("order"); x && x->IsNumber()) c.order = x->AsInt();
    if (const auto* x = v.Get("visible"); x && x->IsBool()) c.visible = x->AsBool();
}

void WriteLight2DFields(serialization::JsonWriter& w, const Light2DComponent& c)
{
    w.WriteString("lightType", c.type == Light2DType::Global ? "global" : "point");
    w.BeginArray("color");
    for (const float v : {c.color.x, c.color.y, c.color.z})
        w.WriteFloat("", v);
    w.EndArray();
    w.WriteFloat("intensity", c.intensity);
    w.WriteFloat("radius", c.radius);
    w.WriteFloat("falloff", c.falloff);
    w.WriteFloat("height", c.height);
    w.WriteBool("enabled", c.enabled);
    w.WriteBool("shadows", c.shadows);
    w.WriteFloat("shadowStrength", c.shadowStrength);
}

void WriteShadowCaster2DFields(serialization::JsonWriter& w, const ShadowCaster2DComponent& c)
{
    w.WriteBool("enabled", c.enabled);
    w.WriteBool("selfShadow", c.selfShadow);
}

void ReadShadowCaster2DFields(const serialization::JsonValue& v, ShadowCaster2DComponent& c)
{
    if (const auto* x = v.Get("enabled"); x && x->IsBool()) c.enabled = x->AsBool();
    if (const auto* x = v.Get("selfShadow"); x && x->IsBool()) c.selfShadow = x->AsBool();
}

void ReadLight2DFields(const serialization::JsonValue& v, Light2DComponent& c)
{
    if (const auto* x = v.Get("lightType"); x && x->IsString())
        c.type = x->AsString() == "global" ? Light2DType::Global : Light2DType::Point;
    if (const auto* x = v.Get("color"); x && x->IsArray() && x->arrayVal.size() >= 3u)
        c.color = {x->At(0).AsFloat(), x->At(1).AsFloat(), x->At(2).AsFloat(), 1.f};
    if (const auto* x = v.Get("intensity"); x && x->IsNumber() && x->numVal >= 0.0) c.intensity = x->AsFloat();
    if (const auto* x = v.Get("radius"); x && x->IsNumber() && x->numVal >= 0.0) c.radius = x->AsFloat();
    if (const auto* x = v.Get("falloff"); x && x->IsNumber() && x->numVal > 0.0) c.falloff = x->AsFloat();
    if (const auto* x = v.Get("height"); x && x->IsNumber() && x->numVal >= 0.0) c.height = x->AsFloat();
    if (const auto* x = v.Get("enabled"); x && x->IsBool()) c.enabled = x->AsBool();
    if (const auto* x = v.Get("shadows"); x && x->IsBool()) c.shadows = x->AsBool();
    if (const auto* x = v.Get("shadowStrength"); x && x->IsNumber())
        c.shadowStrength = std::clamp(x->AsFloat(), 0.f, 1.f);
}

void WriteCamera2DFields(serialization::JsonWriter& w, const Camera2DComponent& c)
{
    w.WriteUint("virtualWidth", c.virtualWidth);
    w.WriteUint("virtualHeight", c.virtualHeight);
    w.WriteString("stretch", StretchName(c.stretch));
    w.WriteFloat("pixelsPerUnit", c.pixelsPerUnit);
    w.WriteBool("pixelSnap", c.pixelSnap);
}

void ReadCamera2DFields(const serialization::JsonValue& v, Camera2DComponent& c)
{
    if (const auto* x = v.Get("virtualWidth"); x && x->IsNumber() && x->numVal >= 1.0) c.virtualWidth = x->AsUint();
    if (const auto* x = v.Get("virtualHeight"); x && x->IsNumber() && x->numVal >= 1.0) c.virtualHeight = x->AsUint();
    if (const auto* x = v.Get("stretch"); x && x->IsString()) c.stretch = StretchFromName(x->AsString());
    if (const auto* x = v.Get("pixelsPerUnit"); x && x->IsNumber() && x->numVal > 0.0) c.pixelsPerUnit = x->AsFloat();
    if (const auto* x = v.Get("pixelSnap"); x && x->IsBool()) c.pixelSnap = x->AsBool();
}

void WriteSpriteAnimatorFields(serialization::JsonWriter& w, const SpriteAnimatorComponent& c)
{
    w.WriteString("clip", c.clip);
    w.WriteBool("playOnStart", c.playOnStart);
    w.WriteFloat("speed", c.speed);
}

void ReadSpriteAnimatorFields(const serialization::JsonValue& v, SpriteAnimatorComponent& c)
{
    if (const auto* x = v.Get("clip"); x && x->IsString()) c.clip = x->AsString();
    if (const auto* x = v.Get("playOnStart"); x && x->IsBool()) c.playOnStart = x->AsBool();
    if (const auto* x = v.Get("speed"); x && x->IsNumber() && x->numVal >= 0.0) c.speed = x->AsFloat();
}

void WriteRigidbody2DFields(serialization::JsonWriter& w, const Rigidbody2DComponent& c)
{
    const char* types[] = {"static", "dynamic", "kinematic"};
    w.WriteString("bodyType", types[std::min<uint32_t>(static_cast<uint32_t>(c.type), 2u)]);
    w.WriteBool("enabled", c.enabled);
    w.WriteFloat("mass", c.mass);
    w.WriteFloat("friction", c.friction);
    w.WriteFloat("restitution", c.restitution);
    w.WriteFloat("linearDamping", c.linearDamping);
    w.WriteFloat("angularDamping", c.angularDamping);
    w.WriteFloat("gravityScale", c.gravityScale);
    w.WriteBool("fixedRotation", c.fixedRotation);
}

void ReadRigidbody2DFields(const serialization::JsonValue& v, Rigidbody2DComponent& c)
{
    if (const auto* x = v.Get("bodyType"); x && x->IsString())
    {
        const std::string& t = x->AsString();
        c.type = t == "static" ? Body2DType::Static : t == "kinematic" ? Body2DType::Kinematic : Body2DType::Dynamic;
    }
    if (const auto* x = v.Get("enabled"); x && x->IsBool()) c.enabled = x->AsBool();
    if (const auto* x = v.Get("mass"); x && x->IsNumber() && x->numVal > 0.0) c.mass = x->AsFloat();
    if (const auto* x = v.Get("friction"); x && x->IsNumber() && x->numVal >= 0.0) c.friction = x->AsFloat();
    if (const auto* x = v.Get("restitution"); x && x->IsNumber())
        c.restitution = std::clamp(x->AsFloat(), 0.f, 1.f);
    if (const auto* x = v.Get("linearDamping"); x && x->IsNumber() && x->numVal >= 0.0) c.linearDamping = x->AsFloat();
    if (const auto* x = v.Get("angularDamping"); x && x->IsNumber() && x->numVal >= 0.0) c.angularDamping = x->AsFloat();
    if (const auto* x = v.Get("gravityScale"); x && x->IsNumber()) c.gravityScale = x->AsFloat();
    if (const auto* x = v.Get("fixedRotation"); x && x->IsBool()) c.fixedRotation = x->AsBool();
}

void RegisterSprite2DSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.RegisterSerializer<TilemapComponent>([](serialization::JsonWriter& w, const TilemapComponent& c) {
        w.BeginObject();
        w.WriteString("type", "TilemapComponent");
        WriteTilemapFields(w, c);
        w.EndObject();
    });
    serializer.RegisterSerializer<Light2DComponent>([](serialization::JsonWriter& w, const Light2DComponent& c) {
        w.BeginObject();
        w.WriteString("type", "Light2DComponent");
        WriteLight2DFields(w, c);
        w.EndObject();
    });
    serializer.RegisterSerializer<ShadowCaster2DComponent>(
        [](serialization::JsonWriter& w, const ShadowCaster2DComponent& c) {
            w.BeginObject();
            w.WriteString("type", "ShadowCaster2DComponent");
            WriteShadowCaster2DFields(w, c);
            w.EndObject();
        });
    serializer.RegisterSerializer<Rigidbody2DComponent>([](serialization::JsonWriter& w, const Rigidbody2DComponent& c) {
        w.BeginObject();
        w.WriteString("type", "Rigidbody2DComponent");
        WriteRigidbody2DFields(w, c);
        w.EndObject();
    });
    serializer.RegisterSerializer<Collider2DComponent>([](serialization::JsonWriter& w, const Collider2DComponent& c) {
        w.BeginObject();
        w.WriteString("type", "Collider2DComponent");
        WriteCollider2DFields(w, c);
        w.EndObject();
    });
    serializer.RegisterSerializer<SpriteAnimatorComponent>(
        [](serialization::JsonWriter& w, const SpriteAnimatorComponent& c) {
            w.BeginObject();
            w.WriteString("type", "SpriteAnimatorComponent");
            WriteSpriteAnimatorFields(w, c);
            w.EndObject();
        });
    serializer.RegisterSerializer<SpriteComponent>([](serialization::JsonWriter& w, const SpriteComponent& c) {
        w.BeginObject();
        w.WriteString("type", "SpriteComponent");
        WriteSpriteFields(w, c);
        w.EndObject();
    });
    serializer.RegisterSerializer<Camera2DComponent>([](serialization::JsonWriter& w, const Camera2DComponent& c) {
        w.BeginObject();
        w.WriteString("type", "Camera2DComponent");
        WriteCamera2DFields(w, c);
        w.EndObject();
    });
}

void RegisterSprite2DDeserializationHandlers(serialization::SceneDeserializer& deserializer)
{
    deserializer.RegisterHandler<TilemapComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            TilemapComponent c;
            ReadTilemapFields(v, c);
            w.SetComponent(id, std::move(c));
        });
    deserializer.RegisterHandler<Light2DComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            Light2DComponent c;
            ReadLight2DFields(v, c);
            w.SetComponent(id, c);
        });
    deserializer.RegisterHandler<ShadowCaster2DComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            ShadowCaster2DComponent c;
            ReadShadowCaster2DFields(v, c);
            w.SetComponent(id, c);
        });
    deserializer.RegisterHandler<Rigidbody2DComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            Rigidbody2DComponent c;
            ReadRigidbody2DFields(v, c);
            w.SetComponent(id, std::move(c));
        });
    deserializer.RegisterHandler<Collider2DComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            Collider2DComponent c;
            ReadCollider2DFields(v, c);
            w.SetComponent(id, std::move(c));
        });
    deserializer.RegisterHandler<SpriteAnimatorComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            SpriteAnimatorComponent c;
            ReadSpriteAnimatorFields(v, c);
            w.SetComponent(id, std::move(c));
        });
    deserializer.RegisterHandler<SpriteComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            SpriteComponent c;
            ReadSpriteFields(v, c);
            w.SetComponent(id, std::move(c));
        });
    deserializer.RegisterHandler<Camera2DComponent>(
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id) {
            Camera2DComponent c;
            ReadCamera2DFields(v, c);
            w.SetComponent(id, c);
        });
}

} // namespace engine::sprite2d
