#pragma once
#include <atomic>
#include <cstdint>
#include <vector>

namespace engine::renderer::addons::scene_bvh::detail {

// One producer. Read texels only after Done(). Empty means failure and is
// reported with the material name on the render thread.
struct OpacityBakeResult
{
    std::vector<uint8_t> texels;

    template<class Evaluate>
    void Run(Evaluate&& evaluate) noexcept
    {
        try
        {
            texels = evaluate();
        }
        catch (...)
        {
            texels.clear();
        }
        m_done.store(true, std::memory_order_release);
    }

    [[nodiscard]] bool Done() const noexcept { return m_done.load(std::memory_order_acquire); }

private:
    std::atomic<bool> m_done{false};
};

} // namespace engine::renderer::addons::scene_bvh::detail
