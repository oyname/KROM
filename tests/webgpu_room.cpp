// Fixed-time GI regression scene. One neutral wall and floor, a movable
// occluder, a directional shadow and a local light.
#include "krom.h"
#include <algorithm>

static LPENTITY Panel(const char *name, float halfWidth, float height, float roughness)
{
    auto entity = Krom::CreateMesh(name);
    auto surface = Krom::CreateSurface(entity);
    int a = Krom::AddVertex(surface, -halfWidth,height,0, 0,0, 0,0,1);
    int b = Krom::AddVertex(surface,  halfWidth,height,0, 1,0, 0,0,1);
    int c = Krom::AddVertex(surface, -halfWidth,0,0, 0,1, 0,0,1);
    int d = Krom::AddVertex(surface,  halfWidth,0,0, 1,1, 0,0,1);
    Krom::AddTriangle(surface,a,c,b);
    Krom::AddTriangle(surface,b,c,d);
    Krom::SetPBR(entity, Krom::PBR{.color=Krom::Color(.65f,.65f,.65f,1), .roughness=roughness});
    return entity;
}

int main()
{
    if (!Krom::Graphics(Krom::Renderer::WebGPU,480,300,"GI room")) return 1;
    auto camera = Krom::CreateCamera("Camera",{0,1.8f,4},60,true);
    Krom::SetRotationEulerDeg(camera,-10,0,0);
    Krom::CreateDirectionalLight();
    Krom::CreatePointLight("Warm",{-1,2,1},{1,.75f,.5f},5,8);
    Krom::SetPosition(Panel("Wall",8,6,.8f),0,0,-3);
    auto floor = Panel("Floor",8,10,.25f);
    Krom::SetRotationEulerDeg(floor,-90,0,0);
    Krom::SetPosition(floor,0,0,7);
    auto object = Panel("Occluder",.45f,1.4f,.4f);
    Krom::SetRotationEulerDeg(object,0,20,0);
    float elapsed = 0;
    return Krom::Run([=](float dt) mutable {
        elapsed += dt;
        float frame = elapsed * 60;
        Krom::SetPosition(camera, .025f * std::clamp(frame-14,0.f,8.f),1.8f,4);
        Krom::SetPosition(object, .08f * std::clamp(frame-29,0.f,8.f),0,0);
    });
}
