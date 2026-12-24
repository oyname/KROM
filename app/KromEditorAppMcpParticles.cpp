// =============================================================================
// KROM Engine - app/KromEditorAppMcpParticles.cpp
//
// Editor MCP tools for particle effects (doc/MCP.md): particle_get reads an effect
// prefab (objects, offsets, emitter values in the file format), particle_edit
// changes it in the particle window like the user does (one undo step per call),
// particle_preview opens it there, moves the playhead and returns the preview.
// =============================================================================
#include "app/KromEditorApp.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorParticleTemplates.hpp"
#include "addons/editor/EditorParticleWindow.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "addons/mcp/McpImage.hpp"
#include "addons/mcp/McpServer.hpp"
#include "addons/particles/ParticleSerialization.hpp"
#include "addons/prefab/Prefab.hpp"
#include "core/PathUtf8.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <unordered_set>

namespace engine::app {

namespace ed = engine::renderer::addons::editor;
namespace prefab = engine::addons::prefab;
using serialization::JsonValue;
using engine::mcp::JsonQuote;
using engine::mcp::McpCall;
using engine::mcp::McpToolResult;

namespace {

std::string Num(double value)
{
    if (!std::isfinite(value)) return "null";
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.6g", value);
    return buf;
}

struct ParticlePreviewState
{
    std::string path;
    bool setTime = false;
    float time = 0.f;
    uint32_t readyFrames = 0u;   // frames in a row with a drawn preview
};

// The preview target is square and stretched to the window: back to its shape.
void ResampleRgba(const std::vector<uint8_t>& source, uint32_t sw, uint32_t sh,
                  std::vector<uint8_t>& out, uint32_t dw, uint32_t dh)
{
    out.assign(size_t(dw) * dh * 4u, 0u);
    for (uint32_t y = 0; y < dh; ++y)
    {
        const uint32_t sy = std::min(sh - 1u, static_cast<uint32_t>((y + 0.5) * sh / dh));
        for (uint32_t x = 0; x < dw; ++x)
        {
            const uint32_t sx = std::min(sw - 1u, static_cast<uint32_t>((x + 0.5) * sw / dw));
            std::copy_n(&source[(size_t(sy) * sw + sx) * 4u], 4u, &out[(size_t(y) * dw + x) * 4u]);
        }
    }
}


std::string NormalPath(const std::string& path)
{
    return PathToGenericUtf8(PathFromUtf8(path).lexically_normal());
}

std::string Vec3Json(const math::Vec3& v)
{
    return "[" + Num(v.x) + "," + Num(v.y) + "," + Num(v.z) + "]";
}

std::string EmitterJson(const ParticleEmitterComponent& emitter)
{
    serialization::JsonWriter writer;
    writer.BeginObject();
    particles::WriteParticleEmitterFields(writer, emitter);
    writer.EndObject();
    return writer.GetString();
}

JsonValue EmitterValue(const ParticleEmitterComponent& emitter)
{
    std::string error;
    return serialization::JsonParser::Parse(EmitterJson(emitter), error);
}

bool NearlySame(const JsonValue& a, const JsonValue& b)
{
    if (a.IsNumber() && b.IsNumber())
        return std::abs(a.numVal - b.numVal) <= 1e-4 * std::max(1.0, std::abs(a.numVal));
    if (a.type != b.type)
        return false;
    if (a.IsString()) return a.strVal == b.strVal;
    if (a.IsBool()) return a.boolVal == b.boolVal;
    if (a.IsArray())
    {
        if (a.arrayVal.size() != b.arrayVal.size()) return false;
        for (size_t i = 0; i < a.arrayVal.size(); ++i)
            if (!NearlySame(a.arrayVal[i], b.arrayVal[i])) return false;
        return true;
    }
    if (a.IsObject())   // 'a' is the given value: what it leaves out (a key's alpha) is not compared
    {
        for (const auto& [key, value] : a.objectVal)
            if (const JsonValue* other = b.Get(key); !other || !NearlySame(value, *other)) return false;
        return true;
    }
    return true;
}

// Merges 'fields' (file format) into the emitter: the whole object is read again,
// so fields that are left out keep their values. Unknown names are an error;
// values the emitter did not take (out of range, wrong type) are reported.
bool MergeEmitterFields(ParticleEmitterComponent& emitter, const JsonValue& fields,
                        std::vector<std::string>& ignored, std::string& error)
{
    if (!fields.IsObject())
    {
        error = "'fields' must be an object";
        return false;
    }
    JsonValue current = EmitterValue(emitter);
    for (const auto& [key, value] : fields.objectVal)
    {
        const auto it = std::find_if(current.objectVal.begin(), current.objectVal.end(),
                                     [&](const auto& pair) { return pair.first == key; });
        if (it == current.objectVal.end())
        {
            error = "unknown emitter field '" + key + "' (particle_get lists them)";
            return false;
        }
        it->second = value;
    }
    ParticleEmitterComponent result;
    particles::ReadParticleEmitterFields(current, result);
    const JsonValue after = EmitterValue(result);
    for (const auto& [key, value] : fields.objectVal)
        if (const JsonValue* taken = after.Get(key); !taken || !NearlySame(value, *taken))
            ignored.push_back(key);
    emitter = std::move(result);
    return true;
}

float EffectLength(const prefab::PrefabAsset& asset)
{
    float length = 0.f;
    for (const auto& record : asset.records)
        if (record.particleEmitter)
        {
            const auto& e = *record.particleEmitter;
            const float lifetime = e.particleLifetime * (1.f + std::clamp(e.lifetimeRandom, 0.f, 1.f));
            length = std::max(length, std::max(e.duration, 0.f) + std::max(lifetime, 0.f));
        }
    return std::clamp(length, 0.5f, 600.f);
}

int DepthOf(const prefab::PrefabAsset& asset, size_t index)
{
    int depth = 0;
    for (int32_t parent = asset.records[index].parentIndex;
         parent >= 0 && static_cast<size_t>(parent) < asset.records.size() && depth <= static_cast<int>(asset.records.size());
         parent = asset.records[static_cast<size_t>(parent)].parentIndex)
        ++depth;
    return depth;
}

std::string EffectJson(const prefab::PrefabAsset& asset, const std::string& path, bool withValues)
{
    const std::string selected = ed::ParticleEffectSelected(path);
    std::string objects;
    for (size_t i = 0; i < asset.records.size(); ++i)
    {
        const auto& record = asset.records[i];
        const std::string id = ed::particle_effect::RecordId(asset, i);
        const int32_t parent = record.parentIndex;
        const bool hasParent = parent >= 0 && static_cast<size_t>(parent) < asset.records.size();
        const math::Quat& q = record.localRotation;
        objects += std::string(i > 0u ? "," : "") + "\n{\"index\":" + std::to_string(i) + ",\"id\":" + JsonQuote(id) +
            ",\"name\":" + JsonQuote(record.name) +
            ",\"parent\":" + (hasParent ? JsonQuote(asset.records[static_cast<size_t>(parent)].name) : std::string("null")) +
            ",\"depth\":" + std::to_string(DepthOf(asset, i)) +
            (i == asset.rootIndex ? ",\"root\":true" : "") +
            (id == selected ? ",\"selected\":true" : "") +
            (ed::ParticleEffectObjectHidden(path, id) ? ",\"hiddenInPreview\":true" : "") +
            ",\"position\":" + Vec3Json(record.localPosition) +
            ",\"rotation\":[" + Num(q.x) + "," + Num(q.y) + "," + Num(q.z) + "," + Num(q.w) + "]" +
            ",\"emitter\":" + (!record.particleEmitter ? std::string("null")
                                : withValues ? EmitterJson(*record.particleEmitter) : std::string("true")) + "}";
    }
    return "\"path\":" + JsonQuote(path) + ",\"name\":" + JsonQuote(asset.name) +
           ",\"length\":" + Num(EffectLength(asset)) +
           ",\"unsavedChanges\":" + (ed::ParticleEffectDirty(path) ? "true" : "false") +
           ",\"objects\":[" + objects + "]";
}

// An object by id, by name (only once in the effect) or by its index.
int FindObject(const prefab::PrefabAsset& asset, const JsonValue* ref, std::string& error)
{
    if (ref && ref->IsNumber())
    {
        const double index = ref->numVal;
        if (index >= 0.0 && index < static_cast<double>(asset.records.size()) && std::floor(index) == index)
            return static_cast<int>(index);
        error = "no object at index " + Num(index);
        return -1;
    }
    if (!ref || !ref->IsString() || ref->strVal.empty())
    {
        error = "'object' needs a name, an id or an index";
        return -1;
    }
    for (size_t i = 0; i < asset.records.size(); ++i)
        if (ed::particle_effect::RecordId(asset, i) == ref->strVal)
            return static_cast<int>(i);
    int found = -1;
    for (size_t i = 0; i < asset.records.size(); ++i)
        if (asset.records[i].name == ref->strVal)
        {
            if (found >= 0)
            {
                error = "'" + ref->strVal + "' names more than one object: use its id";
                return -1;
            }
            found = static_cast<int>(i);
        }
    if (found < 0)
        error = "no object '" + ref->strVal + "'";
    return found;
}

std::optional<ed::ParticleTemplate> TemplateByName(const std::string& name)
{
    if (name == "empty") return ed::ParticleTemplate::Empty;
    if (name == "fire") return ed::ParticleTemplate::Fire;
    if (name == "smoke") return ed::ParticleTemplate::Smoke;
    if (name == "sparks") return ed::ParticleTemplate::Sparks;
    if (name == "explosion") return ed::ParticleTemplate::Explosion;
    if (name == "rain") return ed::ParticleTemplate::Rain;
    return std::nullopt;
}

// Writes a missing effect file from a template under the asked name.
bool CreateEffectFile(ed::EditorFrameContext& ctx, const std::string& path, const std::string& templateName, std::string& error)
{
    const std::filesystem::path file = ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(path);
    std::error_code ec;
    if (std::filesystem::exists(file, ec))
        return true;
    if (!ed::GetEditorPreferences().mcpAllowSceneEdits)
    {
        error = "'create' needs 'Allow Scene Changes'";
        return false;
    }
    const auto kind = TemplateByName(templateName);
    if (!kind)
    {
        error = "unknown template '" + templateName + "' (empty, fire, smoke, sparks, explosion, rain)";
        return false;
    }
    if (file.extension() != ".prefab")
    {
        error = "an effect is a .prefab file";
        return false;
    }
    // Named as asked: the root of the effect carries the file's name.
    const std::string made = ed::CreateParticleEffectAsset(ctx, file.parent_path(), *kind, PathToUtf8(file.stem()));
    if (made.empty() || ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(made) != file)
    {
        error = "'" + path + "' could not be created";
        return false;
    }
    return true;
}

} // namespace

void KromEditorApp::RegisterMcpParticleTools(engine::mcp::McpServer& server)
{
    // -------------------------------------------------------- particle_preview
    server.AddTool({"particle_preview",
        "Opens a particle effect (an effect *.prefab, relative to Assets) in the particle window, or brings its "
        "tab to the front, and returns a PNG of the window's preview. With 'time' the playhead jumps there and "
        "the timeline pauses; the picture at a time is always the same (fixed seed and step). The result lists "
        "time, length, playing, the live particle count, the objects of the effect and unsaved changes. "
        "'create' makes the file first when it does not exist: empty (one emitter) or from a template.",
        R"j({"type":"object","required":["path"],"properties":{)j"
        R"j("path":{"type":"string","description":"Effect prefab relative to Assets, e.g. Effects/Fire.prefab"},)j"
        R"j("create":{"type":"string","enum":["empty","fire","smoke","sparks","explosion","rain"],"description":"Create the effect from this template if the file does not exist (needs Allow Scene Changes)"},)j"
        R"j("time":{"type":"number","description":"Seconds on the timeline; omitted: the timeline keeps playing"},)j"
        R"j("maxWidth":{"type":"integer","description":"Width of the image, default 960, 64 to 2048"}}})j",
        [this](McpCall& call) {
            if (!m_editorFrameCtx)
            {
                call.Fail("the editor is not ready");
                return true;
            }
            if (!call.state)
            {
                auto state = std::make_shared<ParticlePreviewState>();
                state->path = PathToGenericUtf8(PathFromUtf8(call.ArgString("path")).lexically_normal());
                if (const std::string create = call.ArgString("create"); !create.empty() && m_editorFrameCtx->assetPipeline)
                {
                    std::string error;
                    if (!CreateEffectFile(*m_editorFrameCtx, state->path, create, error))
                    {
                        call.Fail(error);
                        return true;
                    }
                }
                if (state->path.empty() || !ed::OpenParticleEffect(*m_editorFrameCtx, state->path))
                {
                    call.Fail(m_editorFrameCtx->lastFileMessage.empty()
                        ? "'" + state->path + "' cannot be opened as a particle effect"
                        : m_editorFrameCtx->lastFileMessage);
                    return true;
                }
                if (const auto* time = call.Args().Get("time"); time && time->IsNumber())
                {
                    state->setTime = true;
                    state->time = static_cast<float>(time->numVal);
                }
                call.state = state;
                return false;
            }
            auto& state = *static_cast<ParticlePreviewState*>(call.state.get());
            if (state.setTime && ed::ActiveParticleEffect() == state.path && ed::ParticleWindowSystem())
            {
                ed::SetParticleWindowTime(state.time);
                state.setTime = false;
                state.readyFrames = 0u;
            }
            const bool drawn = ed::ActiveParticleEffect() == state.path && ed::ParticleWindowSystem() &&
                               m_editorState.particlePreviewActive && m_particlePreviewRT.IsValid();
            state.readyFrames = drawn && !state.setTime ? state.readyFrames + 1u : 0u;
            if (state.readyFrames < 4u)
            {
                if (call.FramesWaited() > 240u)
                {
                    call.Fail("the particle window shows no preview (is it hidden behind another tab?)");
                    return true;
                }
                return false;
            }

            auto* device = m_renderLoop.GetRenderSystem().GetDevice();
            std::vector<uint8_t> rgba;
            uint32_t width = 0u, height = 0u;
            if (!device || !device->ReadTexturePixels(device->GetRenderTargetColorTexture(m_particlePreviewRT), rgba, width, height) ||
                rgba.size() != size_t(width) * height * 4u || width == 0u || height == 0u)
            {
                call.Fail("reading the preview back from the GPU failed");
                return true;
            }
            const float aspect = std::clamp(m_editorState.particlePreviewAspect, 0.1f, 10.f);
            const uint32_t maxWidth = static_cast<uint32_t>(std::clamp(call.ArgNumber("maxWidth", 960.0), 64.0, 2048.0));
            const uint32_t outWidth = maxWidth;
            const uint32_t outHeight = std::max(16u, static_cast<uint32_t>(std::round(outWidth / aspect)));
            std::vector<uint8_t> shaped;
            ResampleRgba(rgba, width, height, shaped, outWidth, outHeight);

            std::string objects;
            const std::vector<std::string> names = ed::ParticleWindowObjects();
            for (size_t i = 0; i < names.size(); ++i)
                objects += std::string(i > 0u ? "," : "") + JsonQuote(names[i]);
            // Materials the emitters cannot show; they are drawn with their normal look.
            std::string materialErrors;
            std::unordered_set<std::string> checked;
            if (const prefab::PrefabAsset* effect = ed::ParticleEffectWorkingCopy(*m_editorFrameCtx, state.path))
                for (const auto& record : effect->records)
                    if (record.particleEmitter && !record.particleEmitter->materialPath.empty() &&
                        checked.insert(record.particleEmitter->materialPath).second)
                        if (const std::string problem = m_particleWindowView.Renderer().MaterialError(record.particleEmitter->materialPath);
                            !problem.empty())
                            materialErrors += std::string(materialErrors.empty() ? "" : ",") + "{\"material\":" +
                                JsonQuote(record.particleEmitter->materialPath) + ",\"error\":" + JsonQuote(problem) + "}";
            McpToolResult result;
            result.text = "{\"path\":" + JsonQuote(state.path) +
                          ",\"time\":" + Num(ed::ParticleWindowTime()) +
                          ",\"length\":" + Num(ed::ParticleWindowLength()) +
                          ",\"playing\":" + (ed::ParticleWindowPlaying() ? "true" : "false") +
                          ",\"particles\":" + std::to_string(ed::ParticleWindowParticleCount()) +
                          ",\"materialErrors\":[" + materialErrors + "],\"objects\":[" + objects + "],\"selected\":" + std::to_string(ed::SelectedParticleWindowObject()) +
                          ",\"unsavedChanges\":" + (ed::ParticleEffectDirty(state.path) ? "true" : "false") +
                          ",\"width\":" + std::to_string(outWidth) + ",\"height\":" + std::to_string(outHeight) + "}";
            result.imagePngBase64 = engine::mcp::Base64Encode(engine::mcp::EncodePngRgb(shaped, outWidth, outHeight));
            call.Finish(std::move(result));
            return true;
        }});

    // ------------------------------------------------------------ particle_get
    server.AddTool({"particle_get",
        "Particle effects (effect *.prefab files), read only. Without path: the effect files in Assets and the "
        "effect shown in the particle window. With path: the effect's objects in list order with index, id, name, "
        "parent, depth, root, selected, hiddenInPreview, local position, rotation (quaternion x,y,z,w) and the emitter "
        "values in the file format ('emitter', null for objects without one; these names are the fields of particle_edit), "
        "its length in seconds and unsaved changes. An effect open in the window is read from there, with its unsaved changes.",
        R"j({"type":"object","properties":{)j"
        R"j("path":{"type":"string","description":"Effect prefab relative to Assets, e.g. Effects/Fire.prefab"}}})j",
        [this](McpCall& call) {
            if (!m_editorFrameCtx || !m_editorFrameCtx->assetPipeline)
            {
                call.Fail("the editor is not ready");
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const std::string path = NormalPath(call.ArgString("path"));
            const std::filesystem::path root = ctx.assetPipeline->GetAssetRoot();
            if (path.empty() || path == ".")
            {
                std::string files;
                std::error_code ec;
                for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec))
                    if (it->path().extension() == ".prefab" && ed::IsParticleEffectFile(it->path()))
                        files += (files.empty() ? "" : ",") + JsonQuote(PathToGenericUtf8(it->path().lexically_relative(root)));
                call.Finish({false, "{\"effects\":[" + files + "],\"shownInWindow\":" + JsonQuote(ed::ActiveParticleEffect()) + "}", {}});
                return true;
            }
            prefab::PrefabAsset loaded;
            const prefab::PrefabAsset* asset = ed::ParticleEffectWorkingCopy(ctx, path);
            if (!asset)
            {
                std::string error;
                if (!prefab::LoadPrefabFromFile(root / PathFromUtf8(path), ctx.registry, loaded, &error))
                {
                    call.Fail("'" + path + "' cannot be read" + (error.empty() ? std::string{} : ": " + error));
                    return true;
                }
                asset = &loaded;
            }
            call.Finish({false, "{" + EffectJson(*asset, path, true) + ",\"openInWindow\":" +
                                    (ed::ParticleEffectWorkingCopy(ctx, path) ? "true" : "false") + "}", {}});
            return true;
        }});

    // ----------------------------------------------------------- particle_edit
    server.AddTool({"particle_edit",
        "Phase 3: changes a particle effect in the particle window like the user does: it opens in a tab, all "
        "'operations' of a call are one undo step, and with an error nothing is changed. 'create' (a template) first "
        "writes a missing effect file. 'save' true writes the file (else the editor's auto save does). Objects are "
        "named by id, by a name that exists once, or by index (particle_get). Operations: "
        "{op:add, template:empty|fire|smoke|sparks|explosion|rain, name} adds the template's emitters below the root; "
        "{op:set, object, fields:{emitter fields in the file format}, position:[x,y,z], rotation:[x,y,z,w] or rotationDeg:[pitch,yaw,roll], name} "
        "(fields on an object without emitter give it one; blendMode alpha|additive|premultiplied|multiply, rotations in degrees, "
        "velocityStretch in seconds, softDistance in meters, lit (without a material; a material decides itself: unlit, or lit with gloss), renderMode image|sphere|model with models:[{path of a .glb, weight}] (each particle shows one, weight = how often) and tumble, localSpace, startDelay in seconds, frameBlend (fades the frames of a flipbook), noiseStrength in meters per second with noiseFrequency and noiseScroll (turbulence), materialPath of a .mat); {op:rename, object, name}; {op:duplicate, object, name}; "
        "{op:remove, object} (not the root); {op:move, object, before} (before an object as its sibling; without before: "
        "last below the root); {op:select, object}; {op:hide, object, hidden} (preview only, not saved, no undo). "
        "Returns the objects, 'created' names and 'ignored' fields the emitter did not take (out of range).",
        R"j({"type":"object","required":["path","operations"],"properties":{)j"
        R"j("path":{"type":"string","description":"Effect prefab relative to Assets"},)j"
        R"j("create":{"type":"string","enum":["empty","fire","smoke","sparks","explosion","rain"],"description":"Write the file from this template if it does not exist"},)j"
        R"j("operations":{"type":"array","items":{"type":"object"}},)j"
        R"j("save":{"type":"boolean","description":"Write the file after the change"}}})j",
        [this](McpCall& call) {
            if (!m_editorFrameCtx || !m_editorFrameCtx->assetPipeline)
            {
                call.Fail("the editor is not ready");
                return true;
            }
            if (!ed::GetEditorPreferences().mcpAllowSceneEdits)
            {
                call.Fail("particle_edit needs 'Allow Scene Changes'");
                return true;
            }
            auto& ctx = *m_editorFrameCtx;
            const std::string path = NormalPath(call.ArgString("path"));
            std::string error;
            if (const std::string create = call.ArgString("create"); !create.empty() && !CreateEffectFile(ctx, path, create, error))
            {
                call.Fail(error);
                return true;
            }
            const JsonValue* operations = call.Args().Get("operations");
            if (!operations || !operations->IsArray())
            {
                call.Fail("'operations' must be a list");
                return true;
            }
            if (!ed::OpenParticleEffect(ctx, path))
            {
                call.Fail(ctx.lastFileMessage.empty() ? "'" + path + "' cannot be opened as a particle effect" : ctx.lastFileMessage);
                return true;
            }
            std::vector<std::string> created;
            std::string ignored;
            std::vector<std::pair<std::string, bool>> hide;   // applied after the change
            bool changesEffect = false;
            const auto run = [&](prefab::PrefabAsset& asset, std::string& selected) {
                for (size_t n = 0; n < operations->arrayVal.size(); ++n)
                {
                    const JsonValue& op = operations->arrayVal[n];
                    const JsonValue* kindValue = op.IsObject() ? op.Get("op") : nullptr;
                    const std::string kind = kindValue && kindValue->IsString() ? kindValue->strVal : std::string{};
                    const std::string where = "operation " + std::to_string(n) + " (" + kind + "): ";
                    const JsonValue* nameValue = op.Get("name");
                    const std::string name = nameValue && nameValue->IsString() ? nameValue->strVal : std::string{};
                    const auto object = [&]() {
                        std::string message;
                        const int index = FindObject(asset, op.Get("object"), message);
                        if (index < 0)
                            error = where + message;
                        return index;
                    };
                    if (kind == "add")
                    {
                        const JsonValue* t = op.Get("template");
                        const auto kindOf = TemplateByName(t && t->IsString() ? t->strVal : "empty");
                        if (!kindOf)
                        {
                            error = where + "unknown template (empty, fire, smoke, sparks, explosion, rain)";
                            return false;
                        }
                        auto records = ed::ParticleTemplateRecords(*kindOf);
                        if (!name.empty() && records.size() == 1u)
                            records.front().name = name;
                        const size_t before = asset.records.size();
                        selected = ed::particle_effect::Add(asset, std::move(records));
                        // They come last: the root's last children.
                        for (size_t i = before; i < asset.records.size(); ++i)
                            created.push_back(asset.records[i].name);
                        changesEffect = true;
                    }
                    else if (kind == "set")
                    {
                        const int index = object();
                        if (index < 0)
                            return false;
                        auto& record = asset.records[static_cast<size_t>(index)];
                        if (const JsonValue* fields = op.Get("fields"))
                        {
                            ParticleEmitterComponent emitter = record.particleEmitter.value_or(ParticleEmitterComponent{});
                            std::vector<std::string> notTaken;
                            std::string message;
                            if (!MergeEmitterFields(emitter, *fields, notTaken, message))
                            {
                                error = where + message;
                                return false;
                            }
                            record.particleEmitter = emitter;
                            if (!notTaken.empty())
                            {
                                std::string list;
                                for (const auto& key : notTaken)
                                    list += (list.empty() ? "" : ",") + JsonQuote(key);
                                ignored += (ignored.empty() ? "" : ",") + JsonQuote(record.name) + ":[" + list + "]";
                            }
                        }
                        if (const JsonValue* position = op.Get("position"))
                        {
                            if (!position->IsArray() || position->arrayVal.size() != 3u)
                            {
                                error = where + "'position' must be [x,y,z]";
                                return false;
                            }
                            record.localPosition = position->AsVec3();
                        }
                        if (const JsonValue* rotation = op.Get("rotation"))
                        {
                            if (!rotation->IsArray() || rotation->arrayVal.size() != 4u)
                            {
                                error = where + "'rotation' must be [x,y,z,w]";
                                return false;
                            }
                            math::Quat q{rotation->arrayVal[0].AsFloat(), rotation->arrayVal[1].AsFloat(),
                                         rotation->arrayVal[2].AsFloat(), rotation->arrayVal[3].AsFloat()};
                            const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
                            if (!(length > 1e-6f) || !std::isfinite(length))
                            {
                                error = where + "'rotation' is no rotation";
                                return false;
                            }
                            record.localRotation = {q.x / length, q.y / length, q.z / length, q.w / length};
                        }
                        if (const JsonValue* degrees = op.Get("rotationDeg"))
                        {
                            if (!degrees->IsArray() || degrees->arrayVal.size() != 3u)
                            {
                                error = where + "'rotationDeg' must be [pitch,yaw,roll]";
                                return false;
                            }
                            const math::Vec3 d = degrees->AsVec3();
                            record.localRotation = math::Quat::FromEulerDeg(d.x, d.y, d.z);
                        }
                        if (!name.empty())
                            record.name = name;
                        changesEffect = true;
                    }
                    else if (kind == "rename")
                    {
                        const int index = object();
                        if (index < 0)
                            return false;
                        if (name.empty())
                        {
                            error = where + "'name' is missing";
                            return false;
                        }
                        asset.records[static_cast<size_t>(index)].name = name;
                        if (static_cast<uint32_t>(index) == asset.rootIndex)
                            asset.name = name;
                        changesEffect = true;
                    }
                    else if (kind == "duplicate")
                    {
                        const int index = object();
                        if (index < 0)
                            return false;
                        const std::string copy = ed::particle_effect::Duplicate(asset, ed::particle_effect::RecordId(asset, static_cast<size_t>(index)));
                        if (copy.empty())
                        {
                            error = where + "the root cannot be copied";
                            return false;
                        }
                        for (auto& record : asset.records)
                            if (record.id == copy)
                            {
                                if (!name.empty())
                                    record.name = name;
                                created.push_back(record.name);
                            }
                        selected = copy;
                        changesEffect = true;
                    }
                    else if (kind == "remove")
                    {
                        const int index = object();
                        if (index < 0)
                            return false;
                        const std::string id = ed::particle_effect::RecordId(asset, static_cast<size_t>(index));
                        if (!ed::particle_effect::Delete(asset, id))
                        {
                            error = where + "the root cannot be removed";
                            return false;
                        }
                        if (selected == id)
                            selected.clear();
                        changesEffect = true;
                    }
                    else if (kind == "move")
                    {
                        const int index = object();
                        if (index < 0)
                            return false;
                        std::string target;
                        if (const JsonValue* before = op.Get("before"))
                        {
                            std::string message;
                            const int targetIndex = FindObject(asset, before, message);
                            if (targetIndex < 0)
                            {
                                error = where + message;
                                return false;
                            }
                            target = ed::particle_effect::RecordId(asset, static_cast<size_t>(targetIndex));
                        }
                        if (!ed::particle_effect::Move(asset, ed::particle_effect::RecordId(asset, static_cast<size_t>(index)), target))
                        {
                            error = where + "cannot move there (the root, or below itself)";
                            return false;
                        }
                        changesEffect = true;
                    }
                    else if (kind == "select")
                    {
                        const int index = object();
                        if (index < 0)
                            return false;
                        selected = ed::particle_effect::RecordId(asset, static_cast<size_t>(index));
                    }
                    else if (kind == "hide")
                    {
                        const int index = object();
                        if (index < 0)
                            return false;
                        const JsonValue* hidden = op.Get("hidden");
                        hide.emplace_back(ed::particle_effect::RecordId(asset, static_cast<size_t>(index)),
                                          !hidden || !hidden->IsBool() || hidden->boolVal);
                    }
                    else
                    {
                        error = where + "unknown op (add, set, rename, duplicate, remove, move, select, hide)";
                        return false;
                    }
                }
                return true;
            };
            if (!ed::ChangeParticleEffect(ctx, path, [&](prefab::PrefabAsset& asset, std::string& selected) {
                    // Selecting or hiding alone is no undo step.
                    prefab::PrefabAsset probe = asset;
                    std::string probeSelected = selected;
                    if (!run(probe, probeSelected))
                        return false;
                    if (!changesEffect)
                    {
                        selected = probeSelected;
                        ed::SelectParticleEffectObject(path, probeSelected);
                        return false;
                    }
                    asset = std::move(probe);
                    selected = probeSelected;
                    return true;
                }) && !error.empty())
            {
                call.Fail(error);
                return true;
            }
            for (const auto& [id, hidden] : hide)
                ed::SetParticleEffectObjectHidden(path, id, hidden);
            if (call.ArgBool("save", false) && !ed::SaveParticleEffect(ctx, path))
            {
                call.Fail("the change is made, but saving failed: " + ctx.lastFileMessage);
                return true;
            }
            std::string createdJson;
            for (const auto& name : created)
                createdJson += (createdJson.empty() ? "" : ",") + JsonQuote(name);
            const prefab::PrefabAsset* asset = ed::ParticleEffectWorkingCopy(ctx, path);
            call.Finish({false, "{" + (asset ? EffectJson(*asset, path, false) + "," : std::string{}) +
                                    "\"created\":[" + createdJson + "],\"ignored\":{" + ignored + "}}", {}});
            return true;
        }});
}

} // namespace engine::app

#else

namespace engine::app {
void KromEditorApp::RegisterMcpParticleTools(engine::mcp::McpServer&) {}
} // namespace engine::app

#endif
