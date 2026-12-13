#pragma once
// =============================================================================
// KROM Engine - renderer/GpuPassProfiler.hpp
// GPU time per render-graph pass from backend timestamps (IDevice /
// ICommandList::WriteGpuTimestamp). Results arrive a few frames late and are
// smoothed over about half a second. Off by default; while off nothing is
// recorded and no queries exist.
// =============================================================================
#include "renderer/IDevice.hpp"
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace engine::renderer {

struct GpuPassTiming
{
    std::string name;
    float       ms = 0.0f;   // smoothed GPU time, summed over all views of a frame
    // A part of a pass ("<pass>.<part>", RGExecContext::BeginGpuPart): already
    // contained in its pass, so not added to totalMs. Listed right after it.
    bool        part = false;
};

// One finished frame, unsmoothed: to follow single frames (frame pacing).
struct GpuPassFrameSample
{
    uint64_t frameId = 0u;
    double   spanMs  = 0.0;   // begin of the first pass to end of the last one
    std::vector<std::pair<std::string, double>> passes;   // per name, summed over views; parts included
    // Every recorded pass on its own (views not summed), ms from the frame's first
    // timestamp; originCpuMs places them on the CPU clock (< 0: unknown).
    struct Interval { std::string name; double beginMs = 0.0; double endMs = 0.0; };
    std::vector<Interval> intervals;
    double originCpuMs = -1.0;
};

struct GpuPassTimingReport
{
    bool                       enabled   = false;
    bool                       supported = false;  // backend has timestamps
    float                      totalMs   = 0.0f;   // sum of the passes (smoothed)
    std::vector<GpuPassTiming> passes;              // order of the last measured frame, parts after their pass
    GpuPassFrameSample         lastFrame;           // the newest finished frame, unsmoothed
};

class GpuPassProfiler
{
public:
    // Smoothing time constant in seconds (exponential, ~63 % after this time).
    static constexpr double kSmoothingSeconds = 0.5;
    // Pending frames older than this are dropped (results never arrived).
    static constexpr uint64_t kMaxPendingFrames = 16u;

    void SetEnabled(IDevice& device, bool enabled);
    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }

    // Called around each pass while recording. begin/end come from
    // ICommandList::WriteGpuTimestamp; invalid indices are ignored.
    void RecordPass(uint64_t frameId, const std::string& name, uint32_t beginIndex, uint32_t endIndex);

    // Pulls finished frames from the device and updates the smoothed values.
    // nowSeconds: any monotonic clock, used for the smoothing.
    void Collect(IDevice& device, double nowSeconds);

    [[nodiscard]] GpuPassTimingReport GetReport() const;

    // Applies one finished frame; public for tests.
    void ApplyFrame(const GpuTimestampFrame& frame, double nowSeconds);

private:
    struct PassRecord
    {
        std::string name;
        uint32_t    begin = kInvalidGpuTimestamp;
        uint32_t    end   = kInvalidGpuTimestamp;
    };
    struct PendingFrame
    {
        uint64_t                frameId = 0u;
        std::vector<PassRecord> passes;
    };
    struct Smoothed
    {
        std::string name;
        double      ms = 0.0;
        uint64_t    lastFrameId = 0u;
    };

    bool                     m_requested = false;
    bool                     m_enabled   = false;
    bool                     m_supported = false;
    std::deque<PendingFrame> m_pending;
    std::vector<Smoothed>    m_smoothed;
    std::vector<std::string> m_lastOrder;
    GpuPassFrameSample       m_lastFrame;
    double                   m_lastApplySeconds = -1.0;
    uint64_t                 m_lastAppliedFrameId = 0u;
    std::vector<GpuTimestampFrame> m_scratch;
    mutable std::mutex       m_reportMutex;
};

} // namespace engine::renderer
