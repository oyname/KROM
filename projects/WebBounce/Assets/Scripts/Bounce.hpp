#pragma once
#include "krom.h"

class Bounce final : public engine::script::ComponentScript
{
public:
    float impulse = 6.8f;
    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;

private:
    int score = 0;
    int best = 0;
    bool started = false;
    bool canSave = true;
    bool missed = false;
};
