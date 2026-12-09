#pragma once
// =============================================================================
// KROM Engine - renderer/FramePacer.hpp
// Decides how many display refreshes one frame stays on screen under VSync,
// so frames are shown for equal times (e.g. always 2 refreshes = 72 fps at
// 144 Hz) instead of alternating 1 and 3 refreshes when a frame takes a bit
// longer than one refresh. Pure logic; the backend measures and waits.
// =============================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace engine::renderer {

class FramePacer
{
public:
    static constexpr uint32_t kMaxRefreshesPerFrame = 4u;
    // A frame should use at most this share of its time on screen; above it
    // the next longer interval is taken (a miss costs a refresh) ...
    static constexpr double kUpThreshold = 0.92;
    // ... once this many frames in a row were above it.
    static constexpr uint32_t kUpFrames = 3u;
    // Going back to a shorter interval needs the work to fit with this share
    // of it ...
    static constexpr double kDownThreshold = 0.80;
    // ... for this many frames in a row (no flipping back and forth).
    // (60 was measured too slow: after loading, 1-2 s at the lower rate.)
    static constexpr uint32_t kDownFrames = 20u;
    // Work between the two thresholds fits the shorter interval too, but only
    // just: it is tried after kRetryFrames. Without this a short hitch (Play
    // starts) left a scene of 11.6 ms at 48 instead of 72 fps for good. A try
    // that fails within kRetryFrames doubles the wait for the next one, so work
    // right at the limit does not flip back and forth every second.
    static constexpr double kRetryThreshold = 0.90;
    static constexpr uint32_t kRetryFrames = 60u;
    static constexpr uint32_t kMaxRetryFrames = 1920u;
    // Smoothing of the measured work per frame (exponential, per frame).
    static constexpr double kSmoothing = 0.2;

    // workMs: time one frame needs without waiting for the display (the
    // longer of CPU and GPU time). refreshMs: one display refresh.
    // Returns the refreshes the next frame should stay on screen.
    uint32_t Update(double workMs, double refreshMs) noexcept
    {
        if (!(refreshMs > 0.0) || !std::isfinite(workMs) || workMs < 0.0)
            return m_refreshes;
        m_smoothedMs = m_hasSample ? m_smoothedMs + (workMs - m_smoothedMs) * kSmoothing : workMs;
        m_hasSample = true;
        m_recent[m_recentNext] = workMs;
        m_recentNext = (m_recentNext + 1u) % kUpFrames;
        m_recentCount = std::min(m_recentCount + 1u, kUpFrames);

        // Longer interval only when kUpFrames frames in a row needed it: a
        // single hitch (loading, a setting switched) must not lower the frame
        // rate for seconds. The level is what the shortest of them needs.
        if (m_recentCount == kUpFrames)
        {
            double shortest = m_recent[0];
            for (uint32_t i = 1u; i < kUpFrames; ++i)
                shortest = std::min(shortest, m_recent[i]);
            uint32_t needed = m_refreshes;
            while (needed < kMaxRefreshesPerFrame && shortest > needed * refreshMs * kUpThreshold)
                ++needed;
            // A failed try goes back to the interval it came from, no further:
            // the frames that missed the shorter interval measure the miss too
            // (e.g. 20 ms for 12 ms of work) and would otherwise overshoot.
            if (m_triedFrames > 0u)
                needed = std::min(needed, m_refreshes + 1u);
            if (needed > m_refreshes)
            {
                m_refreshes = needed;
                m_downCount = 0u;
                m_retryCount = 0u;
                if (m_triedFrames > 0u)
                    m_retryWait = std::min(m_retryWait * 2u, kMaxRetryFrames);
                m_triedFrames = 0u;
                return m_refreshes;
            }
        }
        // A try that held for kRetryFrames was right: the next wait is short again.
        if (m_triedFrames > 0u && --m_triedFrames == 0u)
            m_retryWait = kRetryFrames;

        if (m_refreshes > 1u && m_smoothedMs < (m_refreshes - 1u) * refreshMs * kRetryThreshold)
        {
            if (++m_retryCount >= m_retryWait)
            {
                --m_refreshes;
                m_downCount = 0u;
                m_retryCount = 0u;
                m_triedFrames = kRetryFrames;
                return m_refreshes;
            }
        }
        else
            m_retryCount = 0u;

        if (m_refreshes > 1u && m_smoothedMs < (m_refreshes - 1u) * refreshMs * kDownThreshold)
        {
            if (++m_downCount >= kDownFrames)
            {
                --m_refreshes;
                m_downCount = 0u;
                m_retryCount = 0u;
            }
        }
        else
            m_downCount = 0u;
        return m_refreshes;
    }

    [[nodiscard]] uint32_t RefreshesPerFrame() const noexcept { return m_refreshes; }
    [[nodiscard]] double SmoothedWorkMs() const noexcept { return m_smoothedMs; }
    void Reset() noexcept { *this = FramePacer{}; }

private:
    uint32_t m_refreshes = 1u;
    uint32_t m_downCount = 0u;
    uint32_t m_retryCount = 0u;             // frames in a row below kRetryThreshold
    uint32_t m_retryWait = kRetryFrames;    // frames needed before the next try
    uint32_t m_triedFrames = 0u;            // frames left in which a try counts as failed
    double   m_smoothedMs = 0.0;
    bool     m_hasSample = false;
    double   m_recent[kUpFrames] = {};
    uint32_t m_recentNext = 0u;
    uint32_t m_recentCount = 0u;
};

} // namespace engine::renderer
