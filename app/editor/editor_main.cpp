#include "app/KromEditorApp.hpp"
#include "addons/editor/EditorScriptAssets.hpp"
#include "app/editor/EditorScene.hpp"
#include "core/Debug.hpp"
#include "core/LogFile.hpp"

#include <cstdlib>
#include <string_view>

int main(int argc, char** argv)
{
    using namespace engine;

    if (argc == 3 && std::string_view(argv[1]) == "--generate-bindings")
    {
        const auto project = std::filesystem::absolute(argv[2]);
        if (!std::filesystem::is_regular_file(project / "krom-project.json"))
            return 2;
        return renderer::addons::editor::GenerateCppScriptBindings(project).ok ? 0 : 1;
    }

    Debug::ResetMinLevelForBuild();
    // No console window: the log goes to logs/<exe name>.log next to the EXE.
    InstallLogFileNextToExecutable();

    app::KromEditorAppConfig config{};
    config.backend     = app::SelectAppBackend();
    config.windowTitle = std::string("KROM Editor (") + app::BackendDisplayName(config.backend) + ")";
    config.width       = 1060u;
    config.height      = 620u;
    config.windowMode  = engine::platform::WindowMode::Windowed;

    // Use the normal renderer and MCP preferences without opening a desktop window.
    if (argc == 2 && std::string_view(argv[1]) == "--hidden")
    {
        config.visible = false;
        config.width = 1920u;
        config.height = 1040u;
    }

    // KROM_VALIDATION=1: Validierungsschicht des Backends (z. B. Vulkan) einschalten.
    config.enableDebugLayer  = std::getenv("KROM_VALIDATION") != nullptr;
    config.clearColor        = { 0.f, 0.f, 0.f, 1.f };
    config.enableForwardPlus = true;
    config.enableGtao        = true;
    config.enableContactShadows = true;
    config.enableSurfaceCache   = true;   // off until switched on in the viewport settings

    config.ambientColor     = { 0.02f, 0.02f, 0.03f };
    config.ambientIntensity = 1.0f;

    app::KromEditorApp editorApp;
    if (!editorApp.Initialize(config))
        return 1;

    app::EditorScene scene;
    return editorApp.Run(scene);
}
