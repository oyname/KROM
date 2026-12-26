#include "Rotate.hpp"
#include "platform/IInput.hpp"
#include "platform/ITouchInput.hpp"

void Rotate::OnUpdate(engine::script::IScriptContext& ctx)
{
    const auto* input = ctx.GetInput();
    if (input && (input->MouseButtonHit(engine::platform::MouseButton::Left) ||
                  input->KeyHit(engine::platform::Key::Space)))
        paused = !paused;
    // Hold a second finger to reverse both orbits, even while paused.
    if (engine::platform::ActiveTouches(input).size() >= 2)
        ctx.RotateEulerDeg(0.f, 0.f, -speedDegPerSecond * ctx.DeltaTime(), engine::script::Space::World);
    else if (!paused)
        ctx.RotateEulerDeg(0.f, 0.f, speedDegPerSecond * ctx.DeltaTime(), engine::script::Space::World);
}
