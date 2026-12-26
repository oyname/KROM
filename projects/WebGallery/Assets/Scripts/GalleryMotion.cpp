#include "GalleryMotion.hpp"
#include "GalleryPath.hpp"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

void GalleryMotion::OnUpdate(engine::script::IScriptContext& ctx)
{
#ifdef __EMSCRIPTEN__
    // The image test can hold a frame until the GPU has presented it.
    frame = EM_ASM_INT({ return Number.isInteger(Module.galleryFrame) ?
        Math.max(0, Math.min(479, Module.galleryFrame)) : $0; }, frame);
#endif
    if (camera)
        ctx.SetPosition({gallery::CameraX(frame), 2.4f, 6.f});
    else
        ctx.SetPosition({gallery::CubeX(frame), .55f, .8f});
    frame = (frame + 1) % gallery::frames;
}
