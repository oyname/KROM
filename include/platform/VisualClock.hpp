#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace engine::platform {

// Visual histories can run on render workers. The capture's one StdTiming
// publishes a single instant per frame for all of them. Profilers, I/O and
// watchdogs always keep their own wall clocks.
class VisualClock
{
    using Clock = std::chrono::steady_clock;
    static inline std::atomic<int64_t> s_frame{-1};

public:
    static constexpr double kCaptureHz = 60.0;

    // For a standalone capture process. Install before constructing any views.
    struct ScopedCapture
    {
        ScopedCapture() { s_frame.store(0); }
        ~ScopedCapture() { s_frame.store(-1); }
        ScopedCapture(const ScopedCapture&) = delete;
        ScopedCapture& operator=(const ScopedCapture&) = delete;
    };

    static Clock::time_point Now() noexcept
    {
        const auto frame = s_frame.load(std::memory_order_relaxed);
        if (frame < 0) return Clock::now();
        return Clock::time_point(std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(static_cast<double>(frame) / kCaptureHz)));
    }

private:
    friend class StdTiming;
    static bool PublishCaptureFrame(uint64_t frame) noexcept
    {
        if (s_frame.load(std::memory_order_relaxed) < 0) return false;
        s_frame.store(static_cast<int64_t>(frame), std::memory_order_relaxed);
        return true;
    }
};

} // namespace engine::platform
