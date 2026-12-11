#include "FirstPersonController.hpp"

#include <algorithm>
#include <cmath>

namespace {

using engine::math::Vec3;

// Frame-rate independent approach factor for exponential smoothing.
float Approach(float rate, float dt)
{
    return 1.f - std::exp(-rate * dt);
}

Vec3 MoveTowards(const Vec3& current, const Vec3& target, float maxDelta)
{
    const Vec3 diff = target - current;
    const float len = std::sqrt(diff.LengthSq());
    if (len <= maxDelta || len < 1e-6f)
        return target;
    return current + diff * (maxDelta / len);
}

} // namespace

void FirstPersonController::OnStart(engine::script::IScriptContext& ctx)
{
    // Take over the view direction the camera was given in the editor:
    // its heading turns the player, its tilt stays with the camera.
    const Vec3 f = camera.IsValid() ? ctx.GetWorldRotation(camera).Rotate(Vec3{ 0.f, 0.f, -1.f })
                                    : ctx.Forward();
    m_yawDeg = engine::math::RAD_TO_DEG * std::atan2(-f.x, -f.z);
    m_pitchDeg = engine::math::RAD_TO_DEG * std::asin(std::clamp(f.y, -1.f, 1.f));
    m_pitchDeg = std::clamp(m_pitchDeg, -maxPitchDeg, maxPitchDeg);
    ctx.SetRotationEulerDeg(0.f, m_yawDeg, 0.f);

    m_smoothFeetY = ctx.GetWorldPosition().y;
}

void FirstPersonController::OnUpdate(engine::script::IScriptContext& ctx)
{
    using Krom::Key;

    // Pause: no input, so nothing queued acts after resuming.
    if (ctx.GetTimeScale() <= 0.0f)
    {
        m_velocity = Vec3{ 0.f, 0.f, 0.f };
        ctx.SetMoveVelocity(m_velocity);
        return;
    }

    // ── Looking ──────────────────────────────────────────────────────────────
    const float lookDt = ctx.UnscaledDeltaTime();
    const engine::math::Vec2 mouse = (!lookWithRightMouse || ctx.MouseButtonDown(Krom::MouseButton::Right))
        ? ctx.MouseDelta() : engine::math::Vec2::Zero();

    m_yawDeg -= ctx.Axis(Key::Left, Key::Right) * turnSpeedDegPerSecond * lookDt + mouse.x * mouseSensitivity;
    m_pitchDeg += ctx.Axis(Key::Down, Key::Up) * turnSpeedDegPerSecond * lookDt - mouse.y * mouseSensitivity;
    m_pitchDeg = std::clamp(m_pitchDeg, -maxPitchDeg, maxPitchDeg);
    if (m_yawDeg > 360.f || m_yawDeg < -360.f)
        m_yawDeg = std::fmod(m_yawDeg, 360.f);
    ctx.SetRotationEulerDeg(0.f, m_yawDeg, 0.f);

    // ── Walking ──────────────────────────────────────────────────────────────
    const float yawRad = m_yawDeg * engine::math::DEG_TO_RAD;
    const Vec3 forward{ -std::sin(yawRad), 0.f, -std::cos(yawRad) };
    const Vec3 right = Vec3::Cross(forward, Vec3{ 0.f, 1.f, 0.f });

    Vec3 input = forward * ctx.Axis(Key::S, Key::W) + right * ctx.Axis(Key::A, Key::D);
    if (input.LengthSq() > 1.f)
        input = input.Normalized();

    const bool grounded = ctx.IsGrounded();
    const float speed = ctx.KeyDown(Key::LeftShift) ? runSpeed : walkSpeed;
    const float accel = acceleration * (grounded ? 1.f : airControl);
    m_velocity = MoveTowards(m_velocity, input * speed, accel * ctx.DeltaTime());
    ctx.SetMoveVelocity(m_velocity);

    if (ctx.KeyHit(Key::Space) && grounded)
        ctx.Jump(jumpSpeed);
}

void FirstPersonController::OnLateUpdate(engine::script::IScriptContext& ctx)
{
    if (!camera.IsValid())
        return;

    const float dt = ctx.DeltaTime();
    const Vec3 feet = ctx.GetWorldPosition();   // character origin = feet
    const bool grounded = ctx.IsGrounded();

    if (dt > 0.f)
    {
        m_time += dt;

        // Measured movement (what the character really did, incl. walls and ramps).
        if (m_hasLastPos)
        {
            const Vec3 d = feet - m_lastPos;
            const float horizontal = std::sqrt(d.x * d.x + d.z * d.z) / dt;
            m_speed += (horizontal - m_speed) * Approach(10.f, dt);
            m_fallSpeed = grounded ? m_fallSpeed : std::max(0.f, -d.y / dt);
        }
        m_lastPos = feet;
        m_hasLastPos = true;

        // Landing: a short dip of the head, springing back.
        if (grounded && !m_wasGrounded && m_time > 0.5f)
            m_landVelocity -= std::min(m_fallSpeed, 12.f) * landingDip * 12.f;
        if (grounded)
            m_fallSpeed = 0.f;
        m_wasGrounded = grounded;

        constexpr float kStiffness = 120.f;
        const float damping = 2.f * std::sqrt(kStiffness) * 0.85f;
        m_landVelocity += (-kStiffness * m_landOffset - damping * m_landVelocity) * dt;
        m_landOffset += m_landVelocity * dt;
        m_landOffset = std::clamp(m_landOffset, -0.3f, 0.1f);

        // Steps and stairs: the character snaps up, the eye follows smoothly.
        // In the air the eye follows directly (jumping must not lag).
        if (grounded)
            m_smoothFeetY += (feet.y - m_smoothFeetY) * Approach(stepSmoothing, dt);
        else
            m_smoothFeetY = feet.y;
        m_smoothFeetY = std::clamp(m_smoothFeetY, feet.y - 0.5f, feet.y + 0.5f);

        // Step rhythm: one step = PI of phase. Longer steps when running.
        const float runFactor = std::clamp((m_speed - walkSpeed) / std::max(0.01f, runSpeed - walkSpeed), 0.f, 1.f);
        const float length = std::max(0.1f, stepLength * (1.f + 0.4f * runFactor));
        const float moving = (grounded && m_speed > 0.2f) ? 1.f : 0.f;
        const float previousStep = std::floor(m_phase / engine::math::PI);
        m_phase += engine::math::PI * (m_speed / length) * dt * moving;
        m_bobWeight += (moving * std::min(1.f, m_speed / std::max(0.01f, walkSpeed)) - m_bobWeight)
                     * Approach(6.f, dt);

        if (moving > 0.f && std::floor(m_phase / engine::math::PI) != previousStep && !footstepSound.empty())
            ctx.PlayOneShotAt(footstepSound, feet, footstepVolume);
    }

    // Head bob: lowest at each foot contact, sway left/right per stride.
    const float runBoost = 1.f + 0.5f * std::clamp((m_speed - walkSpeed) / std::max(0.01f, runSpeed - walkSpeed), 0.f, 1.f);
    const float bobY = bobHeight * runBoost * m_bobWeight * 0.5f * (std::cos(2.f * m_phase) - 1.f);
    const float bobX = bobSway * m_bobWeight * std::sin(m_phase);
    const float rollDeg = -bobRollDeg * m_bobWeight * std::sin(m_phase);

    // The camera is a child of the player: divide world metres by the player's scale.
    const Vec3 scale = ctx.GetScale();
    const float sx = std::abs(scale.x) > 1e-4f ? scale.x : 1.f;
    const float sy = std::abs(scale.y) > 1e-4f ? scale.y : 1.f;
    const float eyeY = eyeHeight + (m_smoothFeetY - feet.y) + bobY + m_landOffset;

    ctx.SetPosition(Vec3{ bobX / sx, eyeY / sy, 0.f }, camera);
    ctx.SetRotationEulerDeg(m_pitchDeg, 0.f, rollDeg, camera);
}
