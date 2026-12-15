// Opt-in integration test of the project file and the editor live state of the
// krom.h wrapper against the real runtime: LoadProject (missing / broken files,
// directory paths, asset root, scene order with buildExclude and the editorScene
// fallback, path normalisation), ApplyProjectGraphicsSettings, and
// SetEditorLiveStateEnabled with the runtime-state.json snapshot of script
// fields that runs started from the editor write. Uses its own projects in
// out/krom-project-state-test. Start from the repository directory; the DX11
// window stays hidden. The checks document the current behaviour of the
// wrapper, oddities included (marked "current behaviour").
#include "krom.h"
#include "addons/script/ComponentScript.hpp"
#include "core/PathUtf8.hpp"
#include "serialization/SceneSerializer.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

namespace {

class LiveFields final : public engine::script::ComponentScript
{
public:
    float speed = 2.5f;
    int32_t lives = 3;
    bool armed = true;
    void OnUpdate(engine::script::IScriptContext&) override { lives = 7; }
};

void WriteFile(const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Scene with one named entity, so the loaded scene can be told apart.
std::string SceneJson(const char* sceneName, const char* entityName)
{
    return std::string(R"({"scene":")") + sceneName +
        R"(","version":2,"persistent":false,"entities":[{"entityId":1,"components":[{"type":"NameComponent","name":")" +
        entityName +
        R"("},{"type":"TransformComponent","localPosition":[0,0,0],"localRotation":[0,0,0,1],"localScale":[1,1,1]}]}]})";
}

std::string Utf8(const std::filesystem::path& path) { return engine::PathToUtf8(path); }

// Value of field "field" of the first snapshot entry with that field name.
const engine::serialization::JsonValue* SnapshotField(const engine::serialization::JsonValue& root, const char* field)
{
    const auto* fields = root.Get("fields");
    if (!fields || !fields->IsArray())
        return nullptr;
    for (const auto& entry : fields->arrayVal)
    {
        const auto* name = entry.Get("field");
        if (name && name->IsString() && name->AsString() == field)
            return &entry;
    }
    return nullptr;
}

} // namespace

int main()
{
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
        if (!ok) ++failures;
    };

    const auto sourceRoot = std::filesystem::path(__FILE__).parent_path().parent_path();
    const auto scratch = sourceRoot / "out/krom-project-state-test";
    std::error_code ec;
    std::filesystem::remove_all(scratch, ec);

    // Project A: custom asset root "Data", scene order with exclusion and every path form.
    const auto projectA = scratch / "ProjectA";
    WriteFile(projectA / "krom-project.json", R"({
  "assetRoot": "Data",
  "shaderCache": "cache/shaders",
  "settings": {"windowTitle": "Project A", "width": 800, "height": 600, "vsync": false,
               "useSystemResolution": false, "windowMode": 0},
  "sceneOrder": ["First", "Data/Scenes/Second", "Scenes/Third.json", "Scenes\\Fourth", "Excluded", "", 5],
  "buildExclude": ["Scenes/Excluded.json"],
  "editorScene": "Ignored"
})");
    WriteFile(projectA / "Data/Scenes/First.json", SceneJson("First", "FirstEntity"));
    WriteFile(projectA / "Data/Scenes/Second.json", SceneJson("Second", "SecondEntity"));
    WriteFile(projectA / "Data/Scenes/Third.json", SceneJson("Third", "ThirdEntity"));
    WriteFile(projectA / "Data/Scenes/Fourth.json", SceneJson("Fourth", "FourthEntity"));
    WriteFile(projectA / "editor/runtime-state.json", "stale");

    // Project B: no scene order, the editor scene is the only scene; file given by name.
    const auto projectB = scratch / "ProjectB";
    WriteFile(projectB / "custom.json", R"({"editorScene": "Assets/Scenes/Start"})");
    // Project C: editor scene excluded -> no scenes; no settings block.
    const auto projectC = scratch / "ProjectC";
    WriteFile(projectC / "krom-project.json", R"({"editorScene": "Start", "buildExclude": ["Start"]})");
    // Broken projects.
    WriteFile(scratch / "Broken/krom-project.json", "{ not json");
    WriteFile(scratch / "Array/krom-project.json", "[1, 2]");

    // --- LoadProject failures ------------------------------------------------------
    check(!Krom::LoadProject(nullptr) && !Krom::LoadProject(""), "LoadProject(null / empty) returns false");
    check(!Krom::LoadProject(Utf8(scratch / "Missing").c_str()), "LoadProject of a missing folder returns false (logs)");
    check(!Krom::LoadProject(Utf8(scratch / "Broken").c_str()), "LoadProject of broken JSON returns false (logs)");
    check(!Krom::LoadProject(Utf8(scratch / "Array").c_str()), "LoadProject of a JSON array returns false (logs)");
    check(Krom::GetSceneCount() == 0, "failed loads leave no project scenes");

    // --- Project B before Graphics: file path, editorScene fallback ------------------
    check(Krom::LoadProject(Utf8(projectB / "custom.json").c_str()), "LoadProject with a file path (not krom-project.json)");
    check(Krom::GetSceneCount() == 1, "without sceneOrder the editor scene is the only scene");
    check(Krom::GetAssetRoot() == std::filesystem::weakly_canonical(projectB) / "Assets",
          "the default asset root is <project>/Assets");
    Krom::GraphicsConfig projectBConfig{};
    projectBConfig.title = "keep";
    projectBConfig.width = 640u;
    projectBConfig.height = 480u;
    projectBConfig.presentMode = engine::platform::PresentMode::VSync;
    Krom::ApplyProjectGraphicsSettings(projectBConfig);
    check(projectBConfig.title == std::string("keep") && projectBConfig.width == 1280u &&
          projectBConfig.height == 720u &&
          projectBConfig.presentMode == engine::platform::PresentMode::Unlimited,
          "without a settings block: title kept, but size and vsync are overwritten with the defaults "
          "1280x720 / unlimited (current behaviour)");

    check(Krom::LoadProject(Utf8(projectC).c_str()), "LoadProject of project C");
    check(Krom::GetSceneCount() == 0, "an excluded editor scene leaves no scenes");

    // --- Project A ------------------------------------------------------------------
    check(!Krom::EditorLiveStateEnabled(), "editor live state starts off");
    check(Krom::LoadProject(Utf8(projectA).c_str()), "LoadProject of project A (folder)");
    check(Krom::GetAssetRoot() == std::filesystem::weakly_canonical(projectA) / "Data",
          "assetRoot of the project file sets the asset root");
    std::printf("INFO: scene count A = %d\n", Krom::GetSceneCount());
    check(Krom::GetSceneCount() == 4, "sceneOrder: 4 scenes, the excluded one, empty and non-string entries dropped");
    check(std::filesystem::exists(projectA / "editor/runtime-state.json"),
          "LoadProject outside the editor leaves an old runtime-state.json");
    Krom::GraphicsConfig config{};
    Krom::ApplyProjectGraphicsSettings(config);
    check(config.title == std::string("Project A") && config.width == 800u && config.height == 600u &&
          config.presentMode == engine::platform::PresentMode::Unlimited && !config.useSystemResolution,
          "ApplyProjectGraphicsSettings copies title, size, vsync and system resolution");

    config.backend = Krom::Renderer::DX11;
    config.visible = false;
    config.audioDevice = false;
    config.width = 64;
    config.height = 64;
    if (!Krom::Graphics(config))
        return 2;
    Krom::RegisterScriptClass<LiveFields>("LiveFields");
    auto& registry = Krom::GetScriptRegistry();
    registry.RegisterField<LiveFields>("LiveFields", "speed", engine::script::ScriptFieldType::Float, &LiveFields::speed);
    registry.RegisterField<LiveFields>("LiveFields", "lives", engine::script::ScriptFieldType::Int, &LiveFields::lives);
    registry.RegisterField<LiveFields>("LiveFields", "armed", engine::script::ScriptFieldType::Bool, &LiveFields::armed);

    const char* expectedEntities[] = {"FirstEntity", "SecondEntity", "ThirdEntity", "FourthEntity"};
    bool orderOk = true;
    for (int i = 1; i <= 4; ++i)
    {
        const LPSCENE scene = Krom::LoadScene(i);
        orderOk = orderOk && scene.IsValid() && Krom::FindEntity(expectedEntities[i - 1]).IsValid();
    }
    check(orderOk, "LoadScene(1..4) follows the normalised scene order (bare name, asset-root prefix, .json, backslash)");

    // --- Editor live state ------------------------------------------------------------
    Krom::SetEditorLiveStateEnabled(true);
    check(Krom::EditorLiveStateEnabled(), "SetEditorLiveStateEnabled(true)");
    check(!std::filesystem::exists(projectA / "editor/runtime-state.json"),
          "switching the live state on removes the old runtime-state.json");

    const LPENTITY scripted = Krom::CreateEntity("Scripted");
    Krom::AddComponent<engine::GuidComponent>(scripted, engine::GuidComponent{"guid-scripted"});
    check(Krom::AddScript(scripted, "LiveFields"), "test setup: script with fields");
    const LPENTITY noGuid = Krom::CreateEntity("NoGuid");
    (void)Krom::AddScript(noGuid, "LiveFields");

    const auto statePath = projectA / "editor/runtime-state.json";
    int frame = 0;
    int firstFrameWithFile = -1;
    const int runResult = Krom::Run([&](float) {
        ++frame;
        if (firstFrameWithFile < 0 && std::filesystem::exists(statePath))
            firstFrameWithFile = frame;
        if ((firstFrameWithFile > 0 && frame >= firstFrameWithFile + 2) || frame >= 2000)
            Krom::Quit();
    });
    std::printf("INFO: runtime-state.json first seen in frame %d of %d\n", firstFrameWithFile, frame);
    check(runResult == 0 && firstFrameWithFile > 1, "frames write runtime-state.json after about 0.1 s");
    check(!std::filesystem::exists(projectA / "editor/runtime-state.json.tmp"), "no temporary file is left");

    std::string parseError;
    const engine::serialization::JsonValue snapshot =
        engine::serialization::JsonParser::Parse(ReadFile(statePath), parseError);
    check(parseError.empty() && snapshot.IsObject(), "runtime-state.json is a JSON object");
    const auto* version = snapshot.Get("version");
    check(version && version->AsUint() == 1u, "snapshot version 1");
    const auto* fields = snapshot.Get("fields");
    std::printf("INFO: snapshot fields %zu\n", fields && fields->IsArray() ? fields->arrayVal.size() : 0u);
    check(fields && fields->IsArray() && fields->arrayVal.size() == 3u,
          "three fields, only the entity with a GUID is written");
    const auto* speed = SnapshotField(snapshot, "speed");
    const auto* lives = SnapshotField(snapshot, "lives");
    const auto* armed = SnapshotField(snapshot, "armed");
    check(speed && speed->Get("entityGuid") && speed->Get("entityGuid")->AsString() == "guid-scripted" &&
          speed->Get("script")->AsString() == "LiveFields" && speed->Get("scriptIndex")->AsUint() == 0u &&
          speed->Get("type")->AsString() == "Float" && speed->Get("value")->AsFloat() == 2.5f,
          "float field entry: guid, script, index, type, value");
    check(lives && lives->Get("type")->AsString() == "Int" && lives->Get("value")->AsInt() == 7,
          "int field carries the value the script set at runtime");
    check(armed && armed->Get("type")->AsString() == "Bool" && armed->Get("value")->IsBool() &&
          armed->Get("value")->AsBool(), "bool field");

    Krom::SetEditorLiveStateEnabled(false);
    check(!Krom::EditorLiveStateEnabled(), "SetEditorLiveStateEnabled(false)");
    check(std::filesystem::exists(statePath), "switching the live state off keeps the file");

    Krom::Shutdown();
    std::filesystem::remove_all(scratch, ec);
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
