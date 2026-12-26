#include "Context.hpp"
#include <emscripten/html5.h>
#include <emscripten.h>

#ifdef KROM_WEB_PROJECT
int KromGameMain(int, char **);
#else
int KromGameMain();
#endif
int main()
{
    auto &context = kromgpu::Get();
    context.Start(nullptr);
    emscripten_request_animation_frame_loop(
        [](double, void *) {
            auto &ctx = kromgpu::Get();
            ctx.instance.ProcessEvents();
            if (ctx.failed)
                return false;
            if (!ctx.ready)
                return true;
            // clang-format off
        EM_ASM({document.querySelector('#status').textContent=String()});
// clang-format on
#ifdef KROM_WEB_PROJECT
            char app[] = "/krom", project[] = "/project/krom-project.json";
            char *argv[] = {app, project, nullptr};
            const int result = KromGameMain(2, argv);
#else
            const int result = KromGameMain();
#endif
            if (result)
                ctx.Error("Game failed to start. Check console", {});
            return false;
        },
        nullptr);
    return 0;
}
