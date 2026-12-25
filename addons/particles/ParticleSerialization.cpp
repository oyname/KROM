#include "addons/particles/ParticleSerialization.hpp"
#include "addons/particles/ParticleComponents.hpp"

#include <algorithm>
#include <limits>
#include <cmath>

namespace engine::particles {
namespace {

void ReadFloat(const serialization::JsonValue& v, const char* key, float& out)
{
    if (const auto* n = v.Get(key); n && n->IsNumber())
        out = n->AsFloat();
}

void ReadUint(const serialization::JsonValue& v, const char* key, uint32_t& out)
{
    if (const auto* n = v.Get(key); n && n->IsNumber() && std::isfinite(n->numVal) &&
        n->numVal >= 0. && n->numVal <= std::numeric_limits<uint32_t>::max() && std::floor(n->numVal) == n->numVal)
        out = n->AsUint();
}

void ReadBool(const serialization::JsonValue& v, const char* key, bool& out)
{
    if (const auto* n = v.Get(key); n && n->IsBool())
        out = n->AsBool();
}

void ReadVec3(const serialization::JsonValue& v, const char* key, math::Vec3& out)
{
    if (const auto* n = v.Get(key); n && n->IsArray())
        out = n->AsVec3();
}

// Farbe als rgb-Array plus eigenem Alpha-Feld (der Writer kennt kein Vec4).
void WriteColor(serialization::JsonWriter& w, const char* key, const char* alphaKey, const math::Vec4& c)
{
    w.WriteVec3(key, math::Vec3{c.x, c.y, c.z});
    w.WriteFloat(alphaKey, c.w);
}

void ReadColor(const serialization::JsonValue& v, const char* key, const char* alphaKey, math::Vec4& out)
{
    math::Vec3 rgb{out.x, out.y, out.z};
    ReadVec3(v, key, rgb);
    out = math::Vec4{rgb, out.w};
    ReadFloat(v, alphaKey, out.w);
}

constexpr size_t kMaxCurveKeys = 64u;

void WriteCurve(serialization::JsonWriter& w, const char* key, const std::vector<ParticleCurveKey>& keys)
{
    w.BeginArray(key);
    for (const auto& k : keys)
    {
        w.BeginObject();
        w.WriteFloat("time", k.time);
        w.WriteFloat("value", k.value);
        w.EndObject();
    }
    w.EndArray();
}

void WriteGradient(serialization::JsonWriter& w, const char* key, const std::vector<ParticleColorKey>& keys)
{
    w.BeginArray(key);
    for (const auto& k : keys)
    {
        w.BeginObject();
        w.WriteFloat("time", k.time);
        w.WriteVec3("color", k.color);
        w.EndObject();
    }
    w.EndArray();
}

// A list without one usable point keeps the current curve (returns false).
bool ReadCurve(const serialization::JsonValue& v, const char* key, std::vector<ParticleCurveKey>& out)
{
    const auto* list = v.Get(key);
    if (!list || !list->IsArray())
        return false;
    std::vector<ParticleCurveKey> keys;
    for (const auto& item : list->arrayVal)
    {
        if (!item.IsObject() || keys.size() >= kMaxCurveKeys)
            continue;
        ParticleCurveKey k{std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
        ReadFloat(item, "time", k.time);
        ReadFloat(item, "value", k.value);
        if (std::isfinite(k.time) && std::isfinite(k.value))
            keys.push_back(k);
    }
    if (keys.empty())
        return false;
    SortParticleCurve(keys);
    out = std::move(keys);
    return true;
}

// Color points; a point that still carries "alpha" (one list for both) also
// gives an opacity point into alphaOut.
bool ReadGradient(const serialization::JsonValue& v, const char* key, std::vector<ParticleColorKey>& out,
                  std::vector<ParticleCurveKey>* alphaOut = nullptr)
{
    const auto* list = v.Get(key);
    if (!list || !list->IsArray())
        return false;
    std::vector<ParticleColorKey> keys;
    std::vector<ParticleCurveKey> alphas;
    for (const auto& item : list->arrayVal)
    {
        if (!item.IsObject() || keys.size() >= kMaxCurveKeys)
            continue;
        ParticleColorKey k{std::numeric_limits<float>::quiet_NaN()};
        ReadFloat(item, "time", k.time);
        ReadVec3(item, "color", k.color);
        if (!std::isfinite(k.time) || !std::isfinite(k.color.x) || !std::isfinite(k.color.y) || !std::isfinite(k.color.z))
            continue;
        keys.push_back(k);
        float alpha = std::numeric_limits<float>::quiet_NaN();
        ReadFloat(item, "alpha", alpha);
        if (std::isfinite(alpha))
            alphas.push_back({k.time, alpha});
    }
    if (keys.empty())
        return false;
    SortParticleCurve(keys);
    out = std::move(keys);
    if (alphaOut && !alphas.empty())
    {
        SortParticleCurve(alphas);
        *alphaOut = std::move(alphas);
    }
    return true;
}

const char* FrameAnimationName(ParticleFrameAnimation mode)
{
    switch (mode)
    {
    case ParticleFrameAnimation::Rate: return "rate";
    case ParticleFrameAnimation::Fixed: return "fixed";
    case ParticleFrameAnimation::Random: return "random";
    default: return "overLifetime";
    }
}

const char* BlendModeName(ParticleBlendMode mode)
{
    switch (mode)
    {
    case ParticleBlendMode::Additive: return "additive";
    case ParticleBlendMode::Premultiplied: return "premultiplied";
    case ParticleBlendMode::Multiply: return "multiply";
    default: return "alpha";
    }
}

const char* RenderModeName(ParticleRenderMode mode)
{
    return mode == ParticleRenderMode::Model ? "model" : "image";
}

ParticleRenderMode ReadRenderMode(const std::string& name)
{
    return name == "model" || name == "sphere" ? ParticleRenderMode::Model : ParticleRenderMode::Image;
}

const char* AlignmentName(ParticleAlignment alignment)
{
    switch (alignment)
    {
    case ParticleAlignment::Flight: return "flight";
    case ParticleAlignment::Upright: return "upright";
    case ParticleAlignment::Flat: return "flat";
    default: return "camera";
    }
}

ParticleAlignment ReadAlignment(const std::string& name)
{
    for (const auto alignment : {ParticleAlignment::Flight, ParticleAlignment::Upright, ParticleAlignment::Flat})
        if (name == AlignmentName(alignment))
            return alignment;
    return ParticleAlignment::Camera;
}

ParticleBlendMode ReadBlendMode(const std::string& name)
{
    for (const auto mode : {ParticleBlendMode::Additive, ParticleBlendMode::Premultiplied, ParticleBlendMode::Multiply})
        if (name == BlendModeName(mode))
            return mode;
    return ParticleBlendMode::Alpha;
}

// Like ReadFloat, but a value that is not finite keeps the current one.
void ReadFinite(const serialization::JsonValue& v, const char* key, float& out, float minimum, float maximum)
{
    float value = out;
    ReadFloat(v, key, value);
    if (std::isfinite(value))
        out = std::clamp(value, minimum, maximum);
}

const char* SpawnShapeName(ParticleSpawnShape shape)
{
    switch (shape)
    {
    case ParticleSpawnShape::Box: return "box";
    case ParticleSpawnShape::Torus: return "torus";
    case ParticleSpawnShape::Plane: return "plane";
    default: return "sphere";
    }
}

ParticleSpawnShape ReadSpawnShape(const serialization::JsonValue& value)
{
    if (const auto* shape = value.Get("spawnShape"); shape && shape->IsString())
    {
        const auto& name = shape->AsString();
        if (name == "box") return ParticleSpawnShape::Box;
        if (name == "torus") return ParticleSpawnShape::Torus;
        if (name == "plane") return ParticleSpawnShape::Plane;
    }
    return ParticleSpawnShape::Sphere;
}

void ReadFrameAnimation(const serialization::JsonValue& value, ParticleEmitterComponent& emitter)
{
    emitter.frameAnimation = ParticleFrameAnimation::OverLifetime;
    if (const auto* mode = value.Get("frameAnimation"))
    {
        if (mode->IsString())
        {
            if (mode->AsString() == "rate") emitter.frameAnimation = ParticleFrameAnimation::Rate;
            else if (mode->AsString() == "fixed") emitter.frameAnimation = ParticleFrameAnimation::Fixed;
            else if (mode->AsString() == "random") emitter.frameAnimation = ParticleFrameAnimation::Random;
        }
    }
    else if (const auto* legacy = value.Get("flipbookRandomFrame"); legacy && legacy->IsBool() && legacy->AsBool())
        emitter.frameAnimation = ParticleFrameAnimation::Random;
    emitter.frameFirst = 0u;
    emitter.frameLast = kLastParticleFrame;
    emitter.frameFps = 12.f;
    emitter.frameLoop = true;
    emitter.frameRandomStart = false;
    ReadUint(value, "frameFirst", emitter.frameFirst);
    ReadUint(value, "frameLast", emitter.frameLast);
    ReadFloat(value, "frameFps", emitter.frameFps);
    ReadBool(value, "frameLoop", emitter.frameLoop);
    ReadBool(value, "frameRandomStart", emitter.frameRandomStart);
    ReadBool(value, "frameBlend", emitter.frameBlend);
    if (!std::isfinite(emitter.frameFps) || emitter.frameFps <= 0.f) emitter.frameFps = 12.f;
    emitter.clips.clear();
    if (const auto* clips = value.Get("clips"); clips && clips->IsArray())
    {
        for (const auto& source : clips->arrayVal)
        {
            if (!source.IsObject()) continue;
            ParticleClip clip;
            if (const auto* name = source.Get("name"); name && name->IsString()) clip.name = name->AsString();
            ReadUint(source, "first", clip.first);
            ReadUint(source, "last", clip.last);
            if (const auto* timing = source.Get("timing"); timing && timing->IsString() && timing->AsString() == "overLifetime")
                clip.timing = ParticleClipTiming::OverLifetime;
            ReadFloat(source, "fps", clip.fps);
            ReadBool(source, "loop", clip.loop);
            if (!std::isfinite(clip.fps) || clip.fps <= 0.f) clip.fps = 12.f;
            emitter.clips.push_back(std::move(clip));
        }
    }
}

} // namespace

void WriteParticleEmitterFields(serialization::JsonWriter& w, const ParticleEmitterComponent& c)
{
    w.WriteUint ("maxParticles",     c.maxParticles);
    w.WriteFloat("emitRate",         c.emitRate);
    w.WriteUint ("burstCount",       c.burstCount);
    w.WriteUint ("burstCountMax",    c.burstCountMax);
    w.WriteFloat("particleLifetime", c.particleLifetime);
    w.WriteFloat("lifetimeRandom",   c.lifetimeRandom);
    w.WriteFloat("emitterRadius",    c.emitterRadius);
    w.WriteString("spawnShape",      SpawnShapeName(c.spawnShape));
    w.WriteVec3 ("spawnOffset",      c.spawnOffset);
    w.WriteVec3 ("boxSize",          c.boxSize);
    w.WriteFloat("torusRadius",      c.torusRadius);
    w.WriteFloat("torusTubeRadius",  c.torusTubeRadius);
    w.WriteFloat("planeWidth",       c.planeWidth);
    w.WriteFloat("planeDepth",       c.planeDepth);
    w.WriteVec3 ("initialVelocity",  c.initialVelocity);
    w.WriteVec3 ("velocityRandom",   c.velocityRandom);
    w.WriteVec3 ("gravity",          c.gravity);
    w.WriteFloat("drag",             c.drag);
    w.WriteFloat("noiseStrength",    c.noiseStrength);
    w.WriteFloat("noiseFrequency",   c.noiseFrequency);
    w.WriteFloat("noiseScroll",      c.noiseScroll);
    w.WriteFloat("startSize",        c.startSize);
    WriteCurve(w, "sizeOverLifetime", c.sizeOverLifetime);
    WriteGradient(w, "colorOverLifetime", c.colorOverLifetime);
    WriteCurve(w, "alphaOverLifetime", c.alphaOverLifetime);
    WriteCurve(w, "speedOverLifetime", c.speedOverLifetime);
    w.WriteFloat("intensity",        c.intensity);
    w.WriteString("blendMode",       BlendModeName(c.blendMode));
    w.WriteFloat("sizeRandom",       c.sizeRandom);
    w.WriteVec3 ("tint",             c.tint);
    w.WriteVec3 ("colorVariation",   c.colorVariation);
    w.WriteString("alignment",       AlignmentName(c.alignment));
    w.WriteFloat("startRotation",    c.startRotation);
    w.WriteFloat("rotationRandom",   c.rotationRandom);
    w.WriteFloat("rotationSpeed",    c.rotationSpeed);
    w.WriteFloat("rotationSpeedRandom", c.rotationSpeedRandom);
    w.WriteFloat("velocityStretch",  c.velocityStretch);
    w.WriteBool ("localSpace",       c.localSpace);
    w.WriteFloat("softDistance",     c.softDistance);
    w.WriteBool ("lit",              c.lit);
    w.WriteString("renderMode",      RenderModeName(c.renderMode));
    w.BeginArray("models");
    for (const ParticleModel& model : c.models)
    {
        w.BeginObject();
        w.WriteString("path", model.path);
        w.WriteFloat("weight", model.weight);
        w.EndObject();
    }
    w.EndArray();
    w.WriteBool ("tumble",           c.tumble);
    w.WriteFloat("startDelay",       c.startDelay);
    w.WriteString("materialPath",    c.materialPath);
    w.BeginArray("materialValues");
    for (const ParticleMaterialValue& value : c.materialValues)
    {
        w.BeginObject();
        w.WriteString("name", value.name);
        w.WriteFloat("value", value.value);
        w.EndObject();
    }
    w.EndArray();
    w.WriteString("texturePath",     c.texturePath);
    w.WriteUint ("flipbookColumns",  c.flipbookColumns);
    w.WriteUint ("flipbookRows",     c.flipbookRows);
    w.WriteString("frameAnimation", FrameAnimationName(c.frameAnimation));
    w.WriteUint("frameFirst", c.frameFirst);
    w.WriteUint("frameLast", c.frameLast);
    w.WriteFloat("frameFps", c.frameFps);
    w.WriteBool("frameLoop", c.frameLoop);
    w.WriteBool("frameRandomStart", c.frameRandomStart);
    w.WriteBool("frameBlend", c.frameBlend);
    if (!c.clips.empty())
    {
        w.BeginArray("clips");
        for (const auto& clip : c.clips)
        {
            w.BeginObject();
            w.WriteString("name", clip.name);
            w.WriteUint("first", clip.first);
            w.WriteUint("last", clip.last);
            w.WriteString("timing", clip.timing == ParticleClipTiming::OverLifetime ? "overLifetime" : "rate");
            w.WriteFloat("fps", clip.fps);
            w.WriteBool("loop", clip.loop);
            w.EndObject();
        }
        w.EndArray();
    }
    if (!c.frames.empty())
    {
        w.BeginArray("frames");
        for (const auto& frame : c.frames)
        {
            w.BeginObject();
            w.WriteUint("x", frame.x);
            w.WriteUint("y", frame.y);
            w.WriteUint("width", frame.width);
            w.WriteUint("height", frame.height);
            w.WriteFloat("pivotX", frame.pivotX);
            w.WriteFloat("pivotY", frame.pivotY);
            w.EndObject();
        }
        w.EndArray();
    }
    w.WriteBool ("collideWithFloor", c.collideWithFloor);
    w.WriteFloat("floorHeight",      c.floorHeight);
    w.WriteBool ("floorRelative",    c.floorRelative);
    w.WriteFloat("bounce",           c.bounce);
    w.WriteFloat("floorFriction",    c.floorFriction);
    w.WriteBool ("dieOnFloor",       c.dieOnFloor);
    w.WriteBool ("looping",          c.looping);
    w.WriteFloat("duration",         c.duration);
    w.WriteBool ("playing",          c.playing);
    w.WriteBool ("prewarm",          c.prewarm);
}

void ReadParticleEmitterFields(const serialization::JsonValue& v, ParticleEmitterComponent& c)
{
    ReadUint (v, "maxParticles",     c.maxParticles);
    ReadFloat(v, "emitRate",         c.emitRate);
    ReadUint (v, "burstCount",       c.burstCount);
    ReadUint (v, "burstCountMax",    c.burstCountMax);
    ReadFloat(v, "particleLifetime", c.particleLifetime);
    ReadFloat(v, "lifetimeRandom",   c.lifetimeRandom);
    ReadFloat(v, "emitterRadius",    c.emitterRadius);
    c.spawnShape = ReadSpawnShape(v);
    ReadVec3 (v, "spawnOffset",      c.spawnOffset);
    ReadVec3 (v, "boxSize",          c.boxSize);
    ReadFloat(v, "torusRadius",      c.torusRadius);
    ReadFloat(v, "torusTubeRadius",  c.torusTubeRadius);
    ReadFloat(v, "planeWidth",       c.planeWidth);
    ReadFloat(v, "planeDepth",       c.planeDepth);
    ReadVec3 (v, "initialVelocity",  c.initialVelocity);
    ReadVec3 (v, "velocityRandom",   c.velocityRandom);
    ReadVec3 (v, "gravity",          c.gravity);
    ReadFloat(v, "drag",             c.drag);
    ReadFinite(v, "noiseStrength",   c.noiseStrength, 0.f, 1000.f);
    ReadFinite(v, "noiseFrequency",  c.noiseFrequency, 0.f, 100.f);
    ReadFinite(v, "noiseScroll",     c.noiseScroll, 0.f, 100.f);
    // Older files keep the size in meters: a start and an end value, or a curve without startSize.
    if (ReadCurve(v, "sizeOverLifetime", c.sizeOverLifetime))
    {
        if (v.Get("startSize"))
            ReadFinite(v, "startSize", c.startSize, 0.f, 100000.f);
        else
        {
            c.startSize = 1.f;
            NormalizeParticleSize(c);
        }
    }
    else if (v.Get("startSize") || v.Get("endSize"))
    {
        float start = c.startSize * EvaluateParticleCurve(c.sizeOverLifetime, 0.f, 0.f);
        float end = c.startSize * EvaluateParticleCurve(c.sizeOverLifetime, 1.f, 0.f);
        ReadFloat(v, "startSize", start);
        ReadFloat(v, "endSize", end);
        c.startSize = 1.f;
        c.sizeOverLifetime = {{0.f, start}, {1.f, end}};
        NormalizeParticleSize(c);
    }
    if (!ReadGradient(v, "colorOverLifetime", c.colorOverLifetime, &c.alphaOverLifetime) &&
        (v.Get("startColor") || v.Get("startAlpha") || v.Get("endColor") || v.Get("endAlpha")))
    {
        const math::Vec3 a = EvaluateParticleColor(c.colorOverLifetime, 0.f);
        const math::Vec3 b = EvaluateParticleColor(c.colorOverLifetime, 1.f);
        math::Vec4 start{a.x, a.y, a.z, EvaluateParticleCurve(c.alphaOverLifetime, 0.f, 1.f)};
        math::Vec4 end{b.x, b.y, b.z, EvaluateParticleCurve(c.alphaOverLifetime, 1.f, 1.f)};
        ReadColor(v, "startColor", "startAlpha", start);
        ReadColor(v, "endColor", "endAlpha", end);
        c.colorOverLifetime = {{0.f, {start.x, start.y, start.z}}, {1.f, {end.x, end.y, end.z}}};
        c.alphaOverLifetime = {{0.f, start.w}, {1.f, end.w}};
    }
    (void)ReadCurve(v, "alphaOverLifetime", c.alphaOverLifetime);
    (void)ReadCurve(v, "speedOverLifetime", c.speedOverLifetime);
    ReadFloat(v, "intensity",        c.intensity);
    if (const auto* n = v.Get("blendMode"); n && n->IsString())
        c.blendMode = ReadBlendMode(n->AsString());
    // Absent in older files: the defaults look as before.
    constexpr float kMaxAngle = 36000.f;
    ReadFinite(v, "sizeRandom",      c.sizeRandom, 0.f, 1.f);
    for (const auto& [key, color] : {std::pair{"tint", &c.tint}, std::pair{"colorVariation", &c.colorVariation}})
    {
        math::Vec3 read = *color;
        ReadVec3(v, key, read);
        if (std::isfinite(read.x) && std::isfinite(read.y) && std::isfinite(read.z))
            *color = read;
    }
    if (const auto* n = v.Get("alignment"); n && n->IsString())
        c.alignment = ReadAlignment(n->AsString());
    ReadFinite(v, "startRotation",   c.startRotation, -kMaxAngle, kMaxAngle);
    ReadFinite(v, "rotationRandom",  c.rotationRandom, 0.f, kMaxAngle);
    ReadFinite(v, "rotationSpeed",   c.rotationSpeed, -kMaxAngle, kMaxAngle);
    ReadFinite(v, "rotationSpeedRandom", c.rotationSpeedRandom, 0.f, kMaxAngle);
    ReadFinite(v, "velocityStretch", c.velocityStretch, 0.f, 10.f);
    ReadBool (v, "localSpace",       c.localSpace);
    ReadFinite(v, "softDistance",    c.softDistance, 0.f, 1000.f);
    ReadFinite(v, "startDelay",      c.startDelay, 0.f, 600.f);
    ReadBool (v, "lit",              c.lit);
    if (const auto* n = v.Get("renderMode"); n && n->IsString())
        c.renderMode = ReadRenderMode(n->AsString());
    c.models.clear();
    if (const auto* models = v.Get("models"); models && models->IsArray())
    {
        for (const auto& source : models->arrayVal)
        {
            const auto* path = source.IsObject() ? source.Get("path") : nullptr;
            if (!path || !path->IsString())
                continue;
            ParticleModel model;
            model.path = path->AsString();
            ReadFinite(source, "weight", model.weight, 0.f, kMaxParticleModelWeight);
            c.models.push_back(std::move(model));
        }
    }
    else if (const auto* n = v.Get("modelPath"); n && n->IsString() && !n->AsString().empty())   // older files: one model
        c.models.push_back({n->AsString()});
    // Older files: "sphere" was a mode of its own. Models chosen besides it were
    // not shown; they stay in the list with weight 0.
    if (const auto* n = v.Get("renderMode"); n && n->IsString() && n->AsString() == "sphere")
    {
        for (ParticleModel& model : c.models)
            model.weight = 0.f;
        c.models.insert(c.models.begin(), ParticleModel{kParticleSphereModel});
    }
    ReadBool (v, "tumble",           c.tumble);
    if (const auto* n = v.Get("materialPath"); n && n->IsString())
        c.materialPath = n->AsString();
    if (const auto* values = v.Get("materialValues"); values && values->IsArray())
    {
        c.materialValues.clear();
        for (const auto& source : values->arrayVal)
        {
            const auto* name = source.IsObject() ? source.Get("name") : nullptr;
            ParticleMaterialValue value{{}, std::numeric_limits<float>::quiet_NaN()};
            if (name && name->IsString())
                value.name = name->AsString();
            ReadFloat(source, "value", value.value);
            if (!value.name.empty() && std::isfinite(value.value))
                c.materialValues.push_back(std::move(value));
        }
    }
    if (const auto* n = v.Get("texturePath"); n && n->IsString())
        c.texturePath = n->AsString();
    ReadUint (v, "flipbookColumns",  c.flipbookColumns);
    ReadUint (v, "flipbookRows",     c.flipbookRows);
    c.flipbookColumns = std::max(c.flipbookColumns, 1u);
    c.flipbookRows    = std::max(c.flipbookRows, 1u);
    if (uint64_t(c.flipbookColumns) * c.flipbookRows > std::numeric_limits<uint32_t>::max())
        c.flipbookColumns = c.flipbookRows = 1u;
    ReadFrameAnimation(v, c);
    c.frames.clear();
    if (const auto* list = v.Get("frames"); list && list->IsArray())
    {
        std::vector<ParticleFrame> frames;
        for (const auto& value : list->arrayVal)
        {
            ParticleFrame frame;
            bool valid = value.IsObject();
            for (const auto* key : {"x", "y", "width", "height"})
            {
                const auto* number = value.Get(key);
                valid = valid && number && number->IsNumber() && std::isfinite(number->numVal) &&
                    number->numVal >= 0. && number->numVal <= std::numeric_limits<uint32_t>::max() &&
                    std::floor(number->numVal) == number->numVal;
            }
            ReadUint(value, "x", frame.x);
            ReadUint(value, "y", frame.y);
            ReadUint(value, "width", frame.width);
            ReadUint(value, "height", frame.height);
            ReadFloat(value, "pivotX", frame.pivotX);
            ReadFloat(value, "pivotY", frame.pivotY);
            if (!valid || !frame.IsValid())
            {
                frames.clear();
                break;
            }
            frames.push_back(frame);
        }
        c.frames = std::move(frames);
    }
    ReadBool (v, "collideWithFloor", c.collideWithFloor);
    ReadFloat(v, "floorHeight",      c.floorHeight);
    ReadBool (v, "floorRelative",    c.floorRelative);
    ReadFloat(v, "bounce",           c.bounce);
    ReadFloat(v, "floorFriction",    c.floorFriction);
    ReadBool (v, "dieOnFloor",       c.dieOnFloor);
    ReadBool (v, "looping",          c.looping);
    ReadFloat(v, "duration",         c.duration);
    ReadBool (v, "playing",          c.playing);
    ReadBool (v, "prewarm",          c.prewarm);
}

void RegisterParticleSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.RegisterSerializer<ParticleEmitterComponent>(
        [](serialization::JsonWriter& w, const ParticleEmitterComponent& c)
    {
        w.BeginObject();
        w.WriteString("type", "ParticleEmitterComponent");
        WriteParticleEmitterFields(w, c);
        w.EndObject();
    });
}

void UnregisterParticleSerializationHandlers(serialization::SceneSerializer& serializer)
{
    serializer.UnregisterSerializer<ParticleEmitterComponent>();
}

void RegisterParticleDeserializationHandlers(serialization::SceneDeserializer& deserializer)
{
    deserializer.RegisterHandler("ParticleEmitterComponent",
        [](const serialization::JsonValue& v, ecs::World& w, EntityID id,
           const std::unordered_map<uint32_t, EntityID>&)
    {
        ParticleEmitterComponent c{};
        ReadParticleEmitterFields(v, c);
        w.SetComponent<ParticleEmitterComponent>(id, c);
    });
}

void UnregisterParticleDeserializationHandlers(serialization::SceneDeserializer& deserializer)
{
    deserializer.UnregisterHandler("ParticleEmitterComponent");
}

} // namespace engine::particles
