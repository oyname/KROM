#pragma once
#include "krom.h"

// Score and health of hud.kui. Put it on the object with the UI Layout component.
// Other scripts send events to it: ctx.SendEvent(hud, "Score", 10) or
// ctx.SendEvent(hud, "Damage", 0.25f). For trying it out, H takes some health away
// and J adds a point.
class HudExample final : public engine::script::ComponentScript
{
public:
    void OnUpdate(engine::script::IScriptContext& ctx) override;
    void OnEvent(engine::script::IScriptContext& ctx, const engine::script::ScriptEvent& event) override;

private:
    int score = 0;
};
