#include "HudExample.hpp"

#include <cmath>
#include <string>

void HudExample::OnUpdate(engine::script::IScriptContext& ctx)
{
    if (ctx.KeyHit(Krom::Key::H))
        ctx.SendEvent(ctx.GetEntity(), "Damage", 0.1f);
    if (ctx.KeyHit(Krom::Key::J))
        ctx.SendEvent(ctx.GetEntity(), "Score", 1.0f);
}

void HudExample::OnEvent(engine::script::IScriptContext& ctx, const engine::script::ScriptEvent& event)
{
    if (event.name == "Score")
    {
        score += static_cast<int>(event.value);
        ctx.SetUiText("ScoreText", std::to_string(score));
    }
    else if (event.name == "Damage")
    {
        // What is in the bar is read and written back; it stays between 0 and 1.
        ctx.SetUiValue("HealthBar", ctx.GetUiValue("HealthBar") - event.value);
        const int percent = static_cast<int>(std::lround(ctx.GetUiValue("HealthBar") * 100.0f));
        ctx.SetUiText("HealthValue", std::to_string(percent));
    }
}
