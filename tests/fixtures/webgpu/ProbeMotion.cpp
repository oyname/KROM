#include "ProbeMotion.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include <emscripten.h>

void ProbeMotion::OnUpdate(engine::script::IScriptContext& ctx)
{
    using namespace engine;
    const int requested = EM_ASM_INT({return Module.probeScene || 0;});
    if (requested != scene)
    {
        // Scene indices in KROM are one-based. Zero means no scene.
        if (!switching) ctx.LoadScene(requested+1);
        switching = true;
        return;
    }
    const int f = EM_ASM_INT({return Module.galleryFrame || 0;});
    EM_ASM({Module.probeReady=$0;},scene);
    const auto cube = ctx.FindEntity("Cube");
    const auto sun = ctx.FindEntity("Sun");
    if (scene == 0)
    {
        if (sun != NULL_ENTITY)
            if (auto* light = ctx.Get<LightComponent>(sun))
                light->intensity = f>=4 && f<12 ? 0.f : 3.f;
        if (f>=20 && cube!=NULL_ENTITY) ctx.Destroy(cube);
    }
    else if (scene == 1)
    {
        const float t = float(f<=120 ? f : 240-f)/120.f;
        ctx.SetPosition({0,2.4f,3.8f+t*16.f});
        if (EM_ASM_INT({return Number(!!Module.movingCaster);}) && cube!=NULL_ENTITY)
            ctx.SetPosition({-.75f+1.5f*t,.55f,.8f},cube);
    }
    else if ((scene == 2 || scene == 8) && cube != NULL_ENTITY)
    {
        if (auto *skin = ctx.Add<SkinComponent>(cube))
        {
            // Fixed bottom joint. Only upper corners follow the second joint.
            const float dx=float(f<=16 ? f : 32-f)*.05f;
            skin->bonePalette = {math::Mat4::Identity(),math::Mat4::Translation({dx,0,0})};
        }
    }
    else if (scene == 3 && f>=8)
    {
        const auto divider = ctx.FindEntity("Wall");
        if (divider!=NULL_ENTITY) ctx.Destroy(divider);
    }
    else if (scene == 4)
        ctx.DrawScreenText("HDR",792,198,28,math::Vec4{0,1,1,1});
    else if (scene == 5 && f>=8 && cube!=NULL_ENTITY)
        ctx.Destroy(cube);
}
