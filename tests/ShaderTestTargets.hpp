#pragma once

#include "assets/AssetRegistry.hpp"

namespace test {

// FXC is only available on Windows. The cross-platform target uses DXC.
inline constexpr engine::assets::ShaderTargetProfile kShaderTargets[] = {
#if defined(_WIN32)
    engine::assets::ShaderTargetProfile::DirectX11_SM5,
#endif
    engine::assets::ShaderTargetProfile::Vulkan_SPIRV,
};

} // namespace test
