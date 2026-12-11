#pragma once
#include "krom.h"

// Moves the object slowly back and forth on the X axis, between startX and
// endX, for as long as Play runs. Y and Z stay where they are in the scene.
class CubeShuttle final : public engine::script::ComponentScript
{
public:
    float startX = 0.0f;
    float endX = 7.0f;
    float speed = 1.0f;   // m/s

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;

private:
    float x = 0.0f;
    bool  towardsEnd = true;
};
