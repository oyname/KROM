#pragma once
#include "krom.h"

// Main menu or pause menu. Put it on the object with the UI Layout component
// (main_menu.kui or pause_menu.kui, "Menu" on).
//
// Pause menu (pauseMenu on): hidden at first, Escape opens it and stops the time.
// The layout sends "Continue" for Escape, because scripts get no keys while a menu
// is open. Main menu (pauseMenu off): shown from the start.
class GameMenu final : public engine::script::ComponentScript
{
public:
    bool pauseMenu = true;
    std::string gameScene;       // Start and Restart: scene name, e.g. "Level 1"
    std::string mainMenuScene;   // scene name; empty = the button is disabled

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
    void OnEvent(engine::script::IScriptContext& ctx, const engine::script::ScriptEvent& event) override;
};
