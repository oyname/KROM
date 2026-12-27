#include "platform/AssetFile.hpp"
#include "KromProjectState.hpp"

#include "addons/script/ScriptList.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <unordered_set>

using engine::PathFromUtf8;
using engine::PathToGenericUtf8;
using engine::PathToUtf8;

namespace Krom::internal {

static const char* ScriptFieldTypeName(engine::script::ScriptFieldType type) noexcept
{
    switch (type)
    {
    case engine::script::ScriptFieldType::Float:  return "Float";
    case engine::script::ScriptFieldType::Int:    return "Int";
    case engine::script::ScriptFieldType::Bool:   return "Bool";
    case engine::script::ScriptFieldType::Vec3:   return "Vec3";
    case engine::script::ScriptFieldType::String: return "String";
    case engine::script::ScriptFieldType::Prefab: return "Prefab";
    case engine::script::ScriptFieldType::Entity: return "Entity";
    }
    return "Unknown";
}

static void WriteRuntimeScriptFieldValue(engine::serialization::JsonWriter& w,
                                         const char* key,
                                         const engine::script::ScriptFieldValue& value)
{
    switch (value.type)
    {
    case engine::script::ScriptFieldType::Float:  w.WriteFloat(key, value.floatValue); break;
    case engine::script::ScriptFieldType::Int:    w.WriteInt(key, value.intValue); break;
    case engine::script::ScriptFieldType::Bool:   w.WriteBool(key, value.boolValue); break;
    case engine::script::ScriptFieldType::Vec3:   w.WriteVec3(key, value.vec3Value); break;
    case engine::script::ScriptFieldType::Entity:
    case engine::script::ScriptFieldType::String:
    case engine::script::ScriptFieldType::Prefab:
        w.WriteString(key, value.stringValue);
        break;
    }
}

void WriteRuntimeStateSnapshot(const ProjectStateContext& ctx)
{
    if (!ctx.editorLiveStateEnabled || !ctx.world || ctx.runtimeStatePath.empty())
        return;

    engine::serialization::JsonWriter w;
    w.BeginObject();
    w.WriteUint("version", 1u);
    w.BeginArray("fields");

    ctx.world->ForEachAlive([&](LPENTITY entity)
    {
        const auto* guid = ctx.world->Get<engine::GuidComponent>(entity);
        if (!guid || guid->guid.empty())
            return;

        auto* scripts = ctx.world->Get<engine::script::ScriptList>(entity);
        if (!scripts)
            return;

        const auto& instances = scripts->Instances();
        for (size_t scriptIndex = 0u; scriptIndex < instances.size(); ++scriptIndex)
        {
            const engine::script::ScriptInstance& inst = instances[scriptIndex];
            if (!inst.script)
                continue;

            const auto* fields = ctx.scriptAddonRegistry.GetFields(inst.className);
            if (!fields)
                continue;

            for (const engine::script::ScriptFieldMeta& field : *fields)
            {
                engine::script::ScriptFieldValue value{};
                if (!ctx.scriptAddonRegistry.ReadField(*inst.script, inst.className, field.name, value))
                    continue;
                if (value.type == engine::script::ScriptFieldType::Entity &&
                    value.entityValue.IsValid())
                {
                    if (const auto* targetGuid = ctx.world->Get<engine::GuidComponent>(value.entityValue))
                        value.stringValue = targetGuid->guid;
                }

                w.BeginObject();
                w.WriteString("entityGuid", guid->guid);
                w.WriteUint("scriptIndex", static_cast<uint32_t>(scriptIndex));
                w.WriteString("script", inst.className);
                w.WriteString("field", field.name);
                w.WriteString("type", ScriptFieldTypeName(value.type));
                WriteRuntimeScriptFieldValue(w, "value", value);
                w.EndObject();
            }
        }
    });

    w.EndArray();
    w.EndObject();

    std::error_code ec;
    std::filesystem::create_directories(ctx.runtimeStatePath.parent_path(), ec);
    if (ec)
        return;

    std::filesystem::path tmpPath = ctx.runtimeStatePath;
    tmpPath += L".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
            return;
        out << w.GetString();
        if (!out.good())
            return;
    }
    std::filesystem::rename(tmpPath, ctx.runtimeStatePath, ec);
    if (ec)
    {
        std::filesystem::remove(ctx.runtimeStatePath, ec);
        ec.clear();
        std::filesystem::rename(tmpPath, ctx.runtimeStatePath, ec);
    }
}

static std::string NormalizeProjectScenePath(std::string scenePath,
                                             const std::string& assetRootName)
{
    std::replace(scenePath.begin(), scenePath.end(), '\\', '/');
    if (scenePath.empty())
        return {};

    std::string assetPrefix = assetRootName;
    std::replace(assetPrefix.begin(), assetPrefix.end(), '\\', '/');
    if (!assetPrefix.empty() && assetPrefix.back() != '/')
        assetPrefix.push_back('/');
    if (!assetPrefix.empty() &&
        scenePath.size() > assetPrefix.size() &&
        scenePath.compare(0u, assetPrefix.size(), assetPrefix) == 0)
    {
        scenePath.erase(0u, assetPrefix.size());
    }

    const std::filesystem::path path = PathFromUtf8(scenePath);
    if (scenePath.find('/') == std::string::npos &&
        scenePath.find('\\') == std::string::npos)
    {
        return PathToGenericUtf8((std::filesystem::path("Scenes") / path)
            .replace_extension(".json"));
    }

    if (!path.has_extension())
        return PathToGenericUtf8(PathFromUtf8(scenePath).replace_extension(".json"));
    return PathToGenericUtf8(PathFromUtf8(scenePath));
}

bool ReadProjectFile(const ProjectStateContext& ctx, const char* projectFilePath)
{
    if (!projectFilePath || projectFilePath[0] == '\0')
        return false;

    std::filesystem::path projectPath = PathFromUtf8(projectFilePath);
    if (std::filesystem::is_directory(projectPath))
        projectPath /= "krom-project.json";

    std::ifstream file(projectPath);
    if (!file)
    {
        engine::Debug::LogError("krom.h: project file not found: %s",
            PathToUtf8(projectPath).c_str());
        return false;
    }

    const std::string json(std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>{});
    std::string err;
    const engine::serialization::JsonValue root =
        engine::serialization::JsonParser::Parse(json, err);
    if (!err.empty() || !root.IsObject())
    {
        engine::Debug::LogError("krom.h: project JSON error in '%s': %s",
            PathToUtf8(projectPath).c_str(),
            err.empty() ? "root is not an object" : err.c_str());
        return false;
    }

    const auto projectRoot = std::filesystem::weakly_canonical(std::filesystem::absolute(projectPath).parent_path());
    std::vector<std::string> packages;
    if (const auto* list = root.Get("assetPackages"))
    {
        const auto* assets = root.Get("assetRoot");
        if (!assets || assets->AsString() != "Content" || !list->IsArray() || list->arrayVal.empty())
        {
            engine::Debug::LogError("KROM PAK: invalid assetPackages in project");
            return false;
        }
        for (const auto& item : list->arrayVal) packages.push_back(item.AsString());
    }
    if (!engine::platform::MountAssetPackages(projectRoot / "Content", packages)) return false;
    ctx.projectRoot = projectRoot;
    ctx.projectSettings = engine::ReadProjectSettings(root);
    LoadUserGameSettings(ctx.render, ctx.projectSettings.windowTitle);   // needs the window title
    ctx.game.SetProjectSettings(ctx.projectSettings);
    if (ctx.projectSettings.renderingStored)
        ApplyProjectRenderSettings(ctx.render, ctx.projectSettings.rendering, ctx.editorLiveStateEnabled);
    ctx.runtimeStatePath = ctx.projectRoot / "editor" / "runtime-state.json";
    ctx.runtimeStateWriteTimer = 0.0f;
    if (ctx.editorLiveStateEnabled)
    {
        std::error_code runtimeStateEc;
        std::filesystem::create_directories(ctx.runtimeStatePath.parent_path(), runtimeStateEc);
        std::filesystem::remove(ctx.runtimeStatePath, runtimeStateEc);
    }

    std::string assetRootName = "Assets";
    if (const auto* assetRoot = root.Get("assetRoot"); assetRoot && assetRoot->IsString())
        assetRootName = assetRoot->AsString();
    Krom::SetAssetRoot(ctx.projectRoot / PathFromUtf8(assetRootName));

    if (const auto* shaderCache = root.Get("shaderCache"); shaderCache && shaderCache->IsString())
        Krom::SetShaderCacheDir(ctx.projectRoot / PathFromUtf8(shaderCache->AsString()));

    ctx.sceneManager.projectScenePaths.clear();
    std::unordered_set<std::string> excludedScenes;
    if (const auto* excluded = root.Get("buildExclude"); excluded && excluded->IsArray())
        for (const auto& item : excluded->arrayVal)
            if (item.IsString())
                excludedScenes.insert(NormalizeProjectScenePath(item.AsString(), assetRootName));
    bool hasSceneOrder = false;
    if (const auto* order = root.Get("sceneOrder"); order && order->IsArray())
    {
        for (const engine::serialization::JsonValue& item : order->arrayVal)
        {
            if (!item.IsString())
                continue;
            std::string normalized = NormalizeProjectScenePath(item.AsString(), assetRootName);
            if (!normalized.empty())
            {
                hasSceneOrder = true;
                if (!excludedScenes.count(normalized))
                    ctx.sceneManager.projectScenePaths.push_back(std::move(normalized));
            }
        }
    }

    if (!hasSceneOrder)
    {
        if (const auto* editorScene = root.Get("editorScene"); editorScene && editorScene->IsString())
        {
            std::string normalized = NormalizeProjectScenePath(editorScene->AsString(), assetRootName);
            if (!normalized.empty() && !excludedScenes.count(normalized))
                ctx.sceneManager.projectScenePaths.push_back(std::move(normalized));
        }
    }

    engine::Debug::Log("krom.h: project loaded '%s' assetRoot='%s' scenes=%zu",
        PathToUtf8(projectPath).c_str(),
        PathToUtf8(ctx.assetRoot).c_str(),
        ctx.sceneManager.projectScenePaths.size());
    return true;
}

void ApplyProjectGraphicsSettings(const engine::ProjectSettings& settings, GraphicsConfig& config)
{
    if (!settings.windowTitle.empty())
        config.title = settings.windowTitle;
    config.width = static_cast<uint32_t>(settings.width);
    config.height = static_cast<uint32_t>(settings.height);
    config.useSystemResolution = settings.useSystemResolution;
    config.windowMode = settings.windowMode;
    config.presentMode = settings.presentMode;
}

void SetEditorLiveStateEnabled(const ProjectStateContext& ctx, bool enabled)
{
    const bool userLevelChanges = ctx.render.userQualityLevel && ctx.editorLiveStateEnabled != enabled;
    ctx.editorLiveStateEnabled = enabled;
    ctx.runtimeStateWriteTimer = 0.0f;
    // Runs started from the editor show the project's options, not a player's level.
    if (userLevelChanges && ctx.projectSettings.renderingStored)
        ApplyProjectRenderSettings(ctx.render, ctx.projectSettings.rendering, ctx.editorLiveStateEnabled);

    if (!enabled || ctx.projectRoot.empty())
        return;

    ctx.runtimeStatePath = ctx.projectRoot / "editor" / "runtime-state.json";
    std::error_code ec;
    std::filesystem::create_directories(ctx.runtimeStatePath.parent_path(), ec);
    std::filesystem::remove(ctx.runtimeStatePath, ec);
}

} // namespace Krom::internal
