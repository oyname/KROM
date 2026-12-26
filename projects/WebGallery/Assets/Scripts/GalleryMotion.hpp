#pragma once
#include "krom.h"

class GalleryMotion final : public engine::script::ComponentScript
{
public:
    bool camera = false;
    void OnUpdate(engine::script::IScriptContext& ctx) override;
private:
    int frame = 0;
};
