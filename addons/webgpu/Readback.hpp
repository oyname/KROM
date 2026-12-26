#pragma once
#include "renderer/IDevice.hpp"
#include <functional>
#include <span>

namespace kromgpu
{
// The callback owns no mapped memory after returning. An empty span signals failure.
bool ReadBufferAsync(engine::renderer::IDevice &device, engine::BufferHandle handle,
                     std::function<void(std::span<const uint32_t>)> consume);
} // namespace kromgpu
