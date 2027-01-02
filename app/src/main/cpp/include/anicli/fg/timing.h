#pragma once

#include <cstddef>
#include <cstdint>

#include "anicli/fg/types.h"

namespace anicli::fg {

enum class FrameRateDecision : int {
    Pending = 0,
    Accepted24 = 1,
    BypassNon24 = 2,
    Discontinuity = 3,
};

constexpr int64_t kNoMediaOffset = INT64_MIN;
constexpr int64_t kMaxDiscontinuityNs = 500'000'000LL;

bool isAcceptedSourceFps(double fps, const InterpolationConfig& config);
int targetFramePeriodNs(int target_fps);
double targetFpsOrFallback(int target_fps);

class SourceFpsGate {
public:
    explicit SourceFpsGate(InterpolationConfig config = InterpolationConfig::defaults());

    void setConfig(const InterpolationConfig& config);
    void reset();
    FrameRateDecision addTimestamp(int64_t pts_ns);

    bool confirmed24() const { return confirmed24_; }
    bool bypassed() const { return bypassed_; }
    float estimate() const { return estimate_fps_; }
    int64_t periodNs() const { return period_ns_; }
    int64_t lastPtsNs() const { return last_pts_ns_; }

private:
    InterpolationConfig config_{};
    int64_t last_pts_ns_ = 0;
    int64_t pending_[4]{};
    int pending_count_ = 0;
    int total_samples_ = 0;
    int consecutive_bad_ = 0;
    float estimate_fps_ = 0.0f;
    int64_t period_ns_ = 0;
    bool have_last_ = false;
    bool confirmed24_ = false;
    bool bypassed_ = false;
};

bool isStaleSequence(uint64_t sequence, uint64_t last_sequence);
bool acceptSequence(uint64_t sequence, uint64_t& last_sequence);

float computeTimestepNs(int64_t display_time_ns, int64_t prev_pts_ns,
                        int64_t next_pts_ns, int64_t media_offset_ns);

// Finds the source pair bracketing media_time_ns. Returns false only when pts is null/empty.
bool bracketSourcePair(int64_t media_time_ns, const int64_t* pts_ns, size_t count,
                       size_t& prev_index, size_t& next_index, float& timestep);

struct TimelineAnchor {
    bool anchored = false;
    int64_t media_offset_ns = 0;
    int64_t last_presentation_ns = 0;
    int64_t last_pts_ns = 0;
};

bool updateTimelineAnchor(TimelineAnchor& anchor, int64_t pts_ns, int64_t release_time_ns,
                          int64_t* discontinuity_ns = nullptr);
int64_t displayToMediaTime(const TimelineAnchor& anchor, int64_t display_time_ns);

}  // namespace anicli::fg
