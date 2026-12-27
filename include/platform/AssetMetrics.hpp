#pragma once
// Explicit runtime benchmark only. No allocations or clock reads on normal runs.
#ifdef _WIN32
#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

namespace engine::platform::metrics {
using Clock = std::chrono::steady_clock;
inline bool enabled = false; // set once in main before workers start
inline std::atomic<uint64_t> textureUploads{}, decodeCpu100ns{};
inline uint64_t peakTextureBytes = 0;
inline std::mutex guard;
inline std::vector<double> reads;

struct ReadSample
{
    Clock::time_point start = enabled ? Clock::now() : Clock::time_point{};
    ~ReadSample()
    {
        if (!enabled) return;
        const double ms = std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        std::lock_guard lock(guard);
        reads.push_back(ms);
    }
};
}
#endif
