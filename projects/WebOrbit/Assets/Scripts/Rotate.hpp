#pragma once
#include "krom.h"

class Rotate final : public engine::script::ComponentScript
{
public:
    float speedDegPerSecond = 50.f;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
private:
    bool paused = false;
};
