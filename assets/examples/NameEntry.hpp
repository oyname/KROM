#pragma once
#include "krom.h"

// Asks for the player's name. Put it on the object with the UI Layout component
// (name_entry.kui, "Menu" on). The field is chosen at once, so the player can type
// right away; Enter in the field or the OK button takes the name. While the menu is
// open the scripts get no keys, so typing "W" does not move the figure.
class NameEntry final : public engine::script::ComponentScript
{
public:
    std::string playerName;   // the name taken; empty until then
    std::string nextScene;    // scene name to load after the name; empty = only close

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
    void OnEvent(engine::script::IScriptContext& ctx, const engine::script::ScriptEvent& event) override;
};
