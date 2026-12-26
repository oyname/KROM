#include "addons/editor/EditorFeature.hpp"

#include <algorithm>
#include <cmath>

namespace engine::renderer::addons::editor {

bool BuildEditorCameraRenderView(
    const EditorState& state,
    uint32_t           viewportWidth,
    uint32_t           viewportHeight,
    renderer::RenderView& outView,
    math::Vec3         ambientColor,
    float              ambientIntensity) noexcept
{
    const EditorCameraState& cam = state.editorCamera;

    const float aspect = viewportHeight > 0u
        ? static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight)
        : 16.f / 9.f;

    const float fovY = cam.fovDeg    * math::DEG_TO_RAD;
    const float near = cam.nearPlane;
    const float far  = cam.farPlane;

    const math::Quat rot         = math::Quat::FromEulerDeg(cam.pitchDeg, cam.yawDeg, 0.f);
    const math::Mat4 worldMatrix = math::Mat4::TRS(cam.position, rot, {1.f, 1.f, 1.f});

    outView                  = renderer::RenderView{};
    outView.view             = worldMatrix.InverseAffine();
    outView.projection       = math::Mat4::PerspectiveFovRH(fovY, aspect, near, far);
    outView.cameraPosition   = cam.position;
    outView.cameraForward    = worldMatrix.TransformDirection({0.f, 0.f, -1.f}).Normalized();
    outView.ambientColor     = ambientColor;
    outView.ambientIntensity = ambientIntensity;
    outView.nearPlane        = near;
    outView.farPlane         = far;
    outView.backgroundMode = state.showSkyboxBackground
        ? BackgroundMode::Skybox
        : BackgroundMode::ClearColor;
    outView.clearColor     = state.backgroundColor;
    return true;
}

float Viewport2DUnitsPerPixel(const EditorState& state, float viewportHeight) noexcept
{
    const float viewHeight = 2.f * state.viewportOrthoDistance * std::tan(kViewport2DLensDeg * 0.5f * math::DEG_TO_RAD);
    return viewHeight / std::max(viewportHeight, 1.f);
}

// The 2D view is a very long lens like the orthographic view, straight along -z;
// zoom changes its distance (view height = 2 * distance * tan(lens / 2)).
void SetViewport2D(EditorState& state, bool enable, const math::Vec3* focus)
{
    if (state.viewport2D == enable)
        return;
    EditorCameraState& cam = state.editorCamera;
    if (enable)
    {
        state.viewport3DCamera = cam;
        state.viewport3DOrthographic = state.viewportOrthographic;
        state.viewport3DOrthoDistance = state.viewportOrthoDistance;
        if (!state.viewportOrthographic)
        {
            state.viewportPerspectiveFov = cam.fovDeg;
            state.viewportPerspectiveNear = cam.nearPlane;
            state.viewportPerspectiveFar = cam.farPlane;
        }
        // Look at what the camera looked at: the point on z = 0 along its view,
        // the same height of view there.
        const math::Vec3 forward = math::Quat::FromEulerDeg(cam.pitchDeg, cam.yawDeg, 0.f).Rotate({0.f, 0.f, -1.f});
        math::Vec3 pivot{cam.position.x, cam.position.y, 0.f};
        float depth = state.viewportOrthographic ? state.viewportOrthoDistance : 10.f;
        if (focus)
        {
            pivot = {focus->x, focus->y, 0.f};
            depth = std::max((*focus - cam.position).Length(), 1.f);
        }
        else if (std::abs(forward.z) > 1e-3f)
        {
            const float t = -cam.position.z / forward.z;
            if (t > 0.f)
            {
                pivot = cam.position + forward * t;
                depth = std::max(t, 1.f);
            }
        }
        const float viewHeight = std::clamp(2.f * depth * std::tan(cam.fovDeg * 0.5f * math::DEG_TO_RAD), 1.f, 100000.f);
        const float distance = viewHeight / (2.f * std::tan(kViewport2DLensDeg * 0.5f * math::DEG_TO_RAD));
        cam.position = {pivot.x, pivot.y, distance};
        cam.yawDeg = 0.f;
        cam.pitchDeg = 0.f;
        cam.fovDeg = kViewport2DLensDeg;
        cam.nearPlane = std::max(0.1f, distance * 0.2f);
        cam.farPlane = distance * 3.f + 2000.f;
        state.viewportOrthographic = true;
        state.viewportOrthoDistance = distance;
        state.viewportViewName = nullptr;
    }
    else
    {
        cam = state.viewport3DCamera;
        state.viewportOrthographic = state.viewport3DOrthographic;
        state.viewportOrthoDistance = state.viewport3DOrthoDistance;
        state.viewportViewName = nullptr;
    }
    state.viewport2D = enable;
}

} // namespace engine::renderer::addons::editor
