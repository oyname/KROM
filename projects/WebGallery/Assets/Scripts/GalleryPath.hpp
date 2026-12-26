#pragma once
#include <algorithm>

namespace gallery
{
constexpr int frames = 480;
constexpr float CameraX(int frame) { return .6f * std::clamp((frame - 119) / 120.f, 0.f, 1.f); }
constexpr float CubeX(int frame) { return -.75f + 1.5f * std::clamp((frame - 359) / 120.f, 0.f, 1.f); }
}
