#include "anicli/fg/timing.h"

#include <algorithm>
#include <cmath>

namespace anicli::fg {

bool isAcceptedSourceFps(double fps, const InterpolationConfig& config) {
    return fps >= config.source_fps_tolerance.min_fps &&
           fps <= config.source_fps_tolerance.max_fps;
}

int targetFramePeriodNs(int target_fps) {
    return target_fps >= 120 ? 8'333'333 : 16'666'667;
}

double targetFpsOrFallback(int target_fps) {
    return target_fps >= 120 ? 120.0 : 60.0;
}

SourceFpsGate::SourceFpsGate(InterpolationConfig config) : config_(config) {}

void SourceFpsGate::setConfig(const InterpolationConfig& config) {
    config_ = config;
    reset();
}

void SourceFpsGate::reset() {
    last_pts_ns_ = 0;
    pending_count_ = 0;
    total_samples_ = 0;
    consecutive_bad_ = 0;
    estimate_fps_ = 0.0f;
    period_ns_ = 0;
    have_last_ = false;
    confirmed24_ = false;
    bypassed_ = false;
    for (auto& value : pending_) {
        value = 0;
    }
}

FrameRateDecision SourceFpsGate::addTimestamp(int64_t pts_ns) {
    if (confirmed24_) {
        return FrameRateDecision::Accepted24;
    }
    if (bypassed_) {
        return FrameRateDecision::BypassNon24;
    }
    if (pts_ns < 0) {
        return FrameRateDecision::Discontinuity;
    }
    if (!have_last_) {
        have_last_ = true;
        last_pts_ns_ = pts_ns;
        return FrameRateDecision::Pending;
    }

    const int64_t delta = pts_ns - last_pts_ns_;
    if (delta <= 0 || delta > kMaxDiscontinuityNs) {
        last_pts_ns_ = pts_ns;
        pending_count_ = 0;
        total_samples_ = 0;
        consecutive_bad_ = 0;
        return FrameRateDecision::Discontinuity;
    }
    last_pts_ns_ = pts_ns;

    // Ignore implausibly short/long intervals when averaging. A single dropped or
    // stalled frame is tolerated; consecutive implausible intervals indicate a
    // non-24 fps source (for example 60 fps or 12 fps).
    if (delta < 20'000'000LL || delta > 80'000'000LL) {
        ++consecutive_bad_;
        if (consecutive_bad_ >= 2) {
            bypassed_ = true;
            return FrameRateDecision::BypassNon24;
        }
        return FrameRateDecision::Pending;
    }
    consecutive_bad_ = 0;

    if (pending_count_ < 4) {
        pending_[pending_count_++] = delta;
    } else {
        for (int i = 1; i < 4; ++i) {
            pending_[i - 1] = pending_[i];
        }
        pending_[3] = delta;
    }
    ++total_samples_;
    if (pending_count_ < 3) {
        return FrameRateDecision::Pending;
    }

    int64_t sum = 0;
    int64_t min_delta = pending_[0];
    int64_t max_delta = pending_[0];
    for (int i = 0; i < pending_count_; ++i) {
        sum += pending_[i];
        min_delta = std::min(min_delta, pending_[i]);
        max_delta = std::max(max_delta, pending_[i]);
    }
    const double avg = static_cast<double>(sum) / pending_count_;
    const double spread = static_cast<double>(max_delta - min_delta) / avg;
    period_ns_ = static_cast<int64_t>(std::llround(avg));
    estimate_fps_ = avg > 0.0 ? static_cast<float>(1e9 / avg) : 0.0f;

    // Variable-rate streams are bypassed rather than guessed.
    if (spread > 0.12) {
        if (total_samples_ >= 6) {
            bypassed_ = true;
            return FrameRateDecision::BypassNon24;
        }
        return FrameRateDecision::Pending;
    }

    if (isAcceptedSourceFps(estimate_fps_, config_)) {
        if (total_samples_ < 5) {
            return FrameRateDecision::Pending;
        }
        confirmed24_ = true;
        return FrameRateDecision::Accepted24;
    }
    bypassed_ = true;
    return FrameRateDecision::BypassNon24;
}

bool isStaleSequence(uint64_t sequence, uint64_t last_sequence) {
    return sequence <= last_sequence;
}

bool acceptSequence(uint64_t sequence, uint64_t& last_sequence) {
    if (sequence == 0 || sequence <= last_sequence) {
        return false;
    }
    last_sequence = sequence;
    return true;
}

float computeTimestepNs(int64_t display_time_ns, int64_t prev_pts_ns,
                        int64_t next_pts_ns, int64_t media_offset_ns) {
    if (next_pts_ns <= prev_pts_ns) {
        return 0.0f;
    }
    const int64_t media_time =
            media_offset_ns == kNoMediaOffset ? display_time_ns : display_time_ns - media_offset_ns;
    const double t = static_cast<double>(media_time - prev_pts_ns) /
                     static_cast<double>(next_pts_ns - prev_pts_ns);
    return static_cast<float>(std::clamp(t, 0.0, 1.0));
}

bool bracketSourcePair(int64_t media_time_ns, const int64_t* pts_ns, size_t count,
                       size_t& prev_index, size_t& next_index, float& timestep) {
    if (pts_ns == nullptr || count == 0) {
        prev_index = next_index = 0;
        timestep = 0.0f;
        return false;
    }
    if (count == 1 || media_time_ns <= pts_ns[0]) {
        prev_index = next_index = 0;
        timestep = 0.0f;
        return true;
    }
    if (media_time_ns >= pts_ns[count - 1]) {
        prev_index = next_index = count - 1;
        timestep = 0.0f;
        return true;
    }
    for (size_t i = 0; i + 1 < count; ++i) {
        if (media_time_ns >= pts_ns[i] && media_time_ns <= pts_ns[i + 1]) {
            prev_index = i;
            next_index = i + 1;
            const int64_t span = pts_ns[i + 1] - pts_ns[i];
            timestep = span > 0
                    ? static_cast<float>(static_cast<double>(media_time_ns - pts_ns[i]) /
                                         static_cast<double>(span))
                    : 0.0f;
            timestep = std::clamp(timestep, 0.0f, 1.0f);
            return true;
        }
    }
    prev_index = next_index = count - 1;
    timestep = 0.0f;
    return true;
}

bool updateTimelineAnchor(TimelineAnchor& anchor, int64_t pts_ns, int64_t release_time_ns,
                          int64_t* discontinuity_ns) {
    if (pts_ns < 0) {
        return false;
    }
    if (!anchor.anchored) {
        anchor.anchored = true;
        anchor.last_pts_ns = pts_ns;
        anchor.media_offset_ns = release_time_ns > 0 ? release_time_ns - pts_ns : 0;
        anchor.last_presentation_ns = release_time_ns;
        if (discontinuity_ns != nullptr) {
            *discontinuity_ns = 0;
        }
        return true;
    }
    const int64_t delta = pts_ns - anchor.last_pts_ns;
    if (delta <= 0 || delta > kMaxDiscontinuityNs) {
        anchor.last_pts_ns = pts_ns;
        anchor.media_offset_ns = release_time_ns > 0 ? release_time_ns - pts_ns : 0;
        anchor.last_presentation_ns = release_time_ns;
        if (discontinuity_ns != nullptr) {
            *discontinuity_ns = delta;
        }
        return false;
    }
    anchor.last_pts_ns = pts_ns;
    anchor.last_presentation_ns = release_time_ns > 0 ? release_time_ns : anchor.last_presentation_ns;
    if (discontinuity_ns != nullptr) {
        *discontinuity_ns = 0;
    }
    return true;
}

int64_t displayToMediaTime(const TimelineAnchor& anchor, int64_t display_time_ns) {
    if (!anchor.anchored) {
        return display_time_ns;
    }
    return display_time_ns - anchor.media_offset_ns;
}

}  // namespace anicli::fg
