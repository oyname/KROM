#include "GameMenu.hpp"

void GameMenu::OnStart(engine::script::IScriptContext& ctx)
{
    ctx.ShowUi(!pauseMenu);
    if (pauseMenu)
        ctx.SetUiEnabled("Main Menu", !mainMenuScene.empty());
}

void GameMenu::OnUpdate(engine::script::IScriptContext& ctx)
{
    if (pauseMenu && !ctx.IsUiShown() && ctx.KeyHit(Krom::Key::Escape))
    {
        ctx.ShowUi();
        ctx.SetTimeScale(0.0f);
    }
}

// Every button sends its event here.
void GameMenu::OnEvent(engine::script::IScriptContext& ctx, const engine::script::ScriptEvent& event)
{
    if (event.name == "Continue")
    {
        ctx.ShowUi(false);
        ctx.SetTimeScale(1.0f);
    }
    else if (event.name == "Start" || event.name == "Restart")
    {
        ctx.SetTimeScale(1.0f);   // it would stay stopped in the next scene
        ctx.LoadScene(gameScene);
    }
    else if (event.name == "Main Menu")
    {
        ctx.SetTimeScale(1.0f);
        ctx.LoadScene(mainMenuScene);
    }
    else if (event.name == "Quit")
        ctx.QuitGame();
}
