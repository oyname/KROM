#pragma once
#include "krom.h"

// First-person walker for the "Player" object (needs a CharacterControllerComponent
// on the same object; its origin is at the feet). The camera is a child of the
// player: the player turns left/right, the camera only looks up/down.
//
// WASD walks, Shift runs, Space jumps. Mouse look while the right mouse button is
// held (or always, with lookWithRightMouse off); the arrow keys turn as well.
//
// The camera sways like a walking person (head bob in step rhythm, slight side
// sway and roll), smooths out steps and ramps, and dips briefly on landing.
class FirstPersonController final : public engine::script::ComponentScript
{
public:
    engine::EntityID camera{};

    // Movement (m/s)
    float walkSpeed = 1.6f;
    float runSpeed = 4.0f;
    float jumpSpeed = 4.2f;
    float acceleration = 10.0f;     // m/s^2 on the ground
    float airControl = 0.2f;        // share of the acceleration in the air

    // Looking
    float mouseSensitivity = 0.12f; // degrees per pixel
    float turnSpeedDegPerSecond = 120.0f;
    bool lookWithRightMouse = true;
    float maxPitchDeg = 85.0f;

    // Eye and step rhythm
    float eyeHeight = 1.65f;        // above the feet, metres
    float stepLength = 0.75f;       // metres per step when walking
    float bobHeight = 0.035f;       // vertical head movement per step
    float bobSway = 0.025f;         // sideways sway per stride
    float bobRollDeg = 0.6f;
    float stepSmoothing = 12.0f;    // how fast the eye follows stairs / steps
    float landingDip = 0.025f;      // metres of dip per m/s of falling speed

    // Optional footstep sound (path below Assets, e.g. "Audio/step.wav")
    std::string footstepSound;
    float footstepVolume = 0.5f;

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
    void OnLateUpdate(engine::script::IScriptContext& ctx) override;

private:
    float m_yawDeg = 0.f;
    float m_pitchDeg = 0.f;
    engine::math::Vec3 m_velocity{ 0.f, 0.f, 0.f };   // horizontal, wanted

    bool  m_hasLastPos = false;
    engine::math::Vec3 m_lastPos{ 0.f, 0.f, 0.f };
    float m_speed = 0.f;            // measured horizontal speed, smoothed
    float m_fallSpeed = 0.f;        // measured downward speed
    float m_smoothFeetY = 0.f;
    float m_phase = 0.f;            // advances by PI per step
    float m_bobWeight = 0.f;
    float m_landOffset = 0.f;
    float m_landVelocity = 0.f;
    bool  m_wasGrounded = true;
    float m_time = 0.f;
};
