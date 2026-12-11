#include "NameEntry.hpp"

void NameEntry::OnStart(engine::script::IScriptContext& ctx)
{
    ctx.ShowUi();
    ctx.FocusUi("Name");
}

// Scripts still run while the menu is open; they only get no keys.
void NameEntry::OnUpdate(engine::script::IScriptContext& ctx)
{
    if (ctx.IsUiShown())
        ctx.SetUiEnabled("OK", !ctx.GetUiText("Name").empty());
}

// "Name" comes from Enter in the field, "OK" from the button.
void NameEntry::OnEvent(engine::script::IScriptContext& ctx, const engine::script::ScriptEvent& event)
{
    if (event.name != "Name" && event.name != "OK")
        return;
    const std::string name = ctx.GetUiText("Name");
    if (name.empty())
        return;   // Enter in an empty field does nothing
    playerName = name;
    ctx.ShowUi(false);
    if (!nextScene.empty())
        ctx.LoadScene(nextScene);
}
