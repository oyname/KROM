#include "Bounce.hpp"
#include "platform/IInput.hpp"
#include "platform/WebStorage.hpp"
#include <charconv>

void Bounce::OnStart(engine::script::IScriptContext& ctx)
{
    if (auto saved = engine::platform::web::Load("WebBounce", "best"))
    {
        int value{};
        auto result = std::from_chars(saved->data(), saved->data()+saved->size(), value);
        if (result.ec == std::errc{} && value > 0 && value <= 1000000)
            best = value;
    }
    ctx.SetUiText("Score", "0");
    ctx.SetUiText("Best", "BEST  " + std::to_string(best));
}

void Bounce::OnUpdate(engine::script::IScriptContext& ctx)
{
    using namespace engine::platform;
    const auto* input = ctx.GetInput();
    const float y = ctx.GetPosition().y;
    const bool falling = ctx.GetVelocity().y < -0.5f;
    const bool target = y <= -2.91f && falling;
    if (started && y < -3.82f && !falling && ctx.GetVelocity().y < 0.1f)
    {
        started = false;
        missed = true;
    }
    if (input && (input->MouseButtonHit(MouseButton::Left) || input->KeyHit(Key::Space)))
    {
        if ((!started || target) && ctx.SetVelocity({0, impulse, 0}))
        {
            score = started ? score + 1 : 0;
            started = true;
            missed = false;
            ctx.PlayOneShot("Audio/click.wav", 0.5f);
            ctx.SetUiText("Score", std::to_string(score));
            if (score > best)
            {
                best = score;
                ctx.SetUiText("Best", "BEST  " + std::to_string(best));
#ifdef __EMSCRIPTEN__
                canSave = web::Save("WebBounce", "best", std::to_string(best));
#endif
            }
        }
    }

    const char* line = !started ? (missed ? "Tap to retry" : "Tap to launch")
                                : target ? "TAP!" : "Catch the ball in the teal zone";
    auto screen = ctx.GetScreenSize();
    const float size = std::clamp(screen.x / 26.f, 12.f, 22.f);
    auto label = ctx.MeasureScreenText(line, size);
    ctx.DrawScreenText(line, (screen.x-label.x)*0.5f, screen.y-size-14.f, size,
                       target ? engine::math::Vec4{.3f,1.f,.9f,1.f} : engine::math::Vec4{.85f,.94f,1.f,1.f});
    if (!canSave)
        ctx.DrawScreenText("Storage unavailable", 10, 10, 14);
}
