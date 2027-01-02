#include <cmath>
#include <cstdint>
#include <cstdio>

#include "anicli/fg/timing.h"
#include "test_suites.h"

namespace anicli::fg::tests {

namespace {
constexpr int64_t k24Period = 41'666'667;
constexpr int64_t k23976Period = 41'708'333;
constexpr int64_t k30Period = 33'333'333;
}  // namespace

int runTimingTests() {
    const int start_failures = failuresRef();
    const InterpolationConfig config = InterpolationConfig::defaults();

    // 23.976 / 24 fps acceptance and other rates rejected.
    CHECK_TRUE(isAcceptedSourceFps(23.976, config));
    CHECK_TRUE(isAcceptedSourceFps(24.0, config));
    CHECK_TRUE(!isAcceptedSourceFps(30.0, config));
    CHECK_TRUE(!isAcceptedSourceFps(25.0, config));
    CHECK_TRUE(!isAcceptedSourceFps(60.0, config));

    CHECK_TRUE(targetFramePeriodNs(60) == 16'666'667);
    CHECK_TRUE(targetFramePeriodNs(120) == 8'333'333);
    CHECK_NEAR(targetFpsOrFallback(60), 60.0, 1e-6);
    CHECK_NEAR(targetFpsOrFallback(120), 120.0, 1e-6);
    CHECK_NEAR(targetFpsOrFallback(59), 60.0, 1e-6);

    // 24 fps gate confirms after consecutive intervals.
    {
        SourceFpsGate gate(config);
        CHECK_TRUE(gate.addTimestamp(1'000'000'000LL) == FrameRateDecision::Pending);
        CHECK_TRUE(gate.addTimestamp(1'000'000'000LL + k24Period) ==
                   FrameRateDecision::Pending);
        CHECK_TRUE(gate.addTimestamp(1'000'000'000LL + 2 * k24Period) ==
                   FrameRateDecision::Pending);
        CHECK_TRUE(gate.addTimestamp(1'000'000'000LL + 3 * k24Period) ==
                   FrameRateDecision::Pending);
        CHECK_TRUE(gate.addTimestamp(1'000'000'000LL + 4 * k24Period) ==
                   FrameRateDecision::Pending);
        CHECK_TRUE(gate.addTimestamp(1'000'000'000LL + 5 * k24Period) ==
                   FrameRateDecision::Accepted24);
        CHECK_TRUE(gate.confirmed24());
        CHECK_TRUE(!gate.bypassed());
        CHECK_NEAR(gate.estimate(), 24.0, 0.05);
        CHECK_TRUE(gate.periodNs() == k24Period);
    }
    // 23.976 fps accepted.
    {
        SourceFpsGate gate(config);
        gate.addTimestamp(0);
        gate.addTimestamp(k23976Period);
        gate.addTimestamp(2 * k23976Period);
        gate.addTimestamp(3 * k23976Period);
        gate.addTimestamp(4 * k23976Period);
        CHECK_TRUE(gate.addTimestamp(5 * k23976Period) == FrameRateDecision::Accepted24);
        CHECK_NEAR(gate.estimate(), 23.976, 0.05);
    }
    // 30 fps bypassed.
    {
        SourceFpsGate gate(config);
        gate.addTimestamp(0);
        gate.addTimestamp(k30Period);
        gate.addTimestamp(2 * k30Period);
        CHECK_TRUE(gate.addTimestamp(3 * k30Period) == FrameRateDecision::BypassNon24);
        CHECK_TRUE(gate.bypassed());
        CHECK_TRUE(!gate.confirmed24());
        CHECK_TRUE(gate.addTimestamp(4 * k30Period) == FrameRateDecision::BypassNon24);
    }
    // Variable frame rate bypassed.
    {
        SourceFpsGate gate(config);
        const int64_t pts[] = {0, 41'000'000, 82'000'000, 100'000'000,
                               141'000'000, 180'000'000, 230'000'000, 280'000'000};
        FrameRateDecision last = FrameRateDecision::Pending;
        for (int64_t p : pts) {
            last = gate.addTimestamp(p);
            if (last == FrameRateDecision::BypassNon24) {
                break;
            }
        }
        CHECK_TRUE(last == FrameRateDecision::BypassNon24);
    }
    // A single dropped/stalled frame does not bypass a 24 fps source.
    {
        SourceFpsGate gate(config);
        gate.addTimestamp(0);
        gate.addTimestamp(k24Period);
        gate.addTimestamp(2 * k24Period);
        CHECK_TRUE(gate.addTimestamp(2 * k24Period + 100'000'000LL) ==
                   FrameRateDecision::Pending);
        gate.addTimestamp(2 * k24Period + 100'000'000LL + k24Period);
        gate.addTimestamp(2 * k24Period + 100'000'000LL + 2 * k24Period);
        gate.addTimestamp(2 * k24Period + 100'000'000LL + 3 * k24Period);
        CHECK_TRUE(gate.addTimestamp(2 * k24Period + 100'000'000LL + 4 * k24Period) ==
                   FrameRateDecision::Accepted24);
        CHECK_TRUE(!gate.bypassed());
    }
    // Two consecutive short intervals bypass (e.g. 60 fps input).
    {
        SourceFpsGate gate(config);
        gate.addTimestamp(0);
        CHECK_TRUE(gate.addTimestamp(16'666'667) == FrameRateDecision::Pending);
        CHECK_TRUE(gate.addTimestamp(33'333'334) == FrameRateDecision::BypassNon24);
        CHECK_TRUE(gate.bypassed());
    }
    // Seek/discontinuity resets gate and accepts new stable 24 fps segment.
    {
        SourceFpsGate gate(config);
        gate.addTimestamp(0);
        gate.addTimestamp(k24Period);
        gate.addTimestamp(2 * k24Period);
        gate.addTimestamp(3 * k24Period);
        gate.addTimestamp(4 * k24Period);
        CHECK_TRUE(gate.addTimestamp(5 * k24Period) == FrameRateDecision::Accepted24);
        // Once confirmed, a forward jump to a new timeline resets via a new gate usage
        // contract: callers reset on discontinuity before confirming bypass. Here we verify
        // reset() clears state and the gate accepts another 24 fps segment.
        gate.reset();
        CHECK_TRUE(!gate.confirmed24());
        gate.addTimestamp(500'000'000);
        gate.addTimestamp(500'000'000 + k24Period);
        gate.addTimestamp(500'000'000 + 2 * k24Period);
        gate.addTimestamp(500'000'000 + 3 * k24Period);
        gate.addTimestamp(500'000'000 + 4 * k24Period);
        CHECK_TRUE(gate.addTimestamp(500'000'000 + 5 * k24Period) ==
                   FrameRateDecision::Accepted24);
    }
    {
        SourceFpsGate gate(config);
        gate.addTimestamp(0);
        gate.addTimestamp(k24Period);
        CHECK_TRUE(gate.addTimestamp(2'000'000'000LL) == FrameRateDecision::Discontinuity);
        gate.addTimestamp(2'000'000'000LL + k24Period);
        gate.addTimestamp(2'000'000'000LL + 2 * k24Period);
        gate.addTimestamp(2'000'000'000LL + 3 * k24Period);
        gate.addTimestamp(2'000'000'000LL + 4 * k24Period);
        CHECK_TRUE(gate.addTimestamp(2'000'000'000LL + 5 * k24Period) ==
                   FrameRateDecision::Accepted24);
    }

    // Stale sequence rejection.
    uint64_t last = 0;
    CHECK_TRUE(!acceptSequence(0, last));
    CHECK_TRUE(acceptSequence(1, last));
    CHECK_TRUE(!acceptSequence(1, last));
    CHECK_TRUE(!acceptSequence(0, last));
    CHECK_TRUE(acceptSequence(2, last));
    CHECK_TRUE(isStaleSequence(2, last));
    CHECK_TRUE(!isStaleSequence(3, last));

    // Timestep bracketing 24 -> 60 cadence.
    {
        const int64_t pts[] = {0, k24Period, 2 * k24Period, 3 * k24Period};
        size_t prev = 0, next = 0;
        float t = 0.0f;
        const int64_t display60[] = {0,          16'666'667, 33'333'333,
                                     50'000'000, 66'666'667, 83'333'334};
        const float expected[] = {0.0f, 0.4f, 0.8f, 0.2f, 0.6f, 1.0f};
        for (int i = 0; i < 6; ++i) {
            CHECK_TRUE(bracketSourcePair(display60[i], pts, 4, prev, next, t));
            if (display60[i] == 0) {
                CHECK_TRUE(prev == 0 && next == 0);
            } else {
                CHECK_TRUE(prev == 0 || prev == 1);
                CHECK_TRUE(next == prev + 1);
            }
            CHECK_NEAR(t, expected[i], 0.01);
        }
        CHECK_TRUE(bracketSourcePair(-5, pts, 4, prev, next, t));
        CHECK_TRUE(prev == 0 && next == 0);
        CHECK_TRUE(bracketSourcePair(10 * k24Period, pts, 4, prev, next, t));
        CHECK_TRUE(prev == 3 && next == 3);
        CHECK_TRUE(!bracketSourcePair(0, nullptr, 0, prev, next, t));
    }
    // 24 -> 120 cadence steps 0.2 per display frame.
    {
        size_t prev = 0, next = 0;
        float t = 0.0f;
        for (int i = 0; i < 5; ++i) {
            const int64_t display = static_cast<int64_t>(std::llround(
                    static_cast<double>(i) * 8'333'333.0));
            CHECK_TRUE(bracketSourcePair(display, nullptr, 0, prev, next, t) == false);
            const int64_t pts[] = {0, k24Period};
            CHECK_TRUE(bracketSourcePair(display, pts, 2, prev, next, t));
            CHECK_NEAR(t, i * 0.2, 0.01);
        }
    }
    // computeTimestepNs with media offset and clamping.
    {
        CHECK_NEAR(computeTimestepNs(130, 100, 200, 10), 0.2, 1e-5);
        CHECK_NEAR(computeTimestepNs(40, 100, 200, 10), 0.0, 1e-5);
        CHECK_NEAR(computeTimestepNs(310, 100, 200, 10), 1.0, 1e-5);
        CHECK_NEAR(computeTimestepNs(150, 100, 100, 0), 0.0, 1e-5);
        CHECK_NEAR(computeTimestepNs(150, 100, 200, kNoMediaOffset), 0.5, 1e-5);
    }

    // Timeline anchor maps display vsync time to media time and resets on seek.
    {
        TimelineAnchor anchor{};
        int64_t disc = 0;
        CHECK_TRUE(updateTimelineAnchor(anchor, 1'000'000'000LL, 5'000'000'000LL, &disc));
        CHECK_TRUE(anchor.anchored);
        CHECK_TRUE(disc == 0);
        CHECK_TRUE(displayToMediaTime(anchor, 5'016'666'667LL) == 1'016'666'667LL);
        CHECK_TRUE(updateTimelineAnchor(anchor, 1'041'666'667LL, 5'041'666'667LL, &disc));
        CHECK_TRUE(disc == 0);
        // Forward seek: discontinuity detected and timeline anchor rebased.
        CHECK_TRUE(!updateTimelineAnchor(anchor, 20'000'000'000LL, 24'000'000'000LL, &disc));
        CHECK_TRUE(disc > kMaxDiscontinuityNs);
        CHECK_TRUE(displayToMediaTime(anchor, 24'016'666'667LL) == 20'016'666'667LL);
        // Negative PTS rejected.
        CHECK_TRUE(!updateTimelineAnchor(anchor, -1, 0, &disc));
    }

    return failuresRef() - start_failures;
}

}  // namespace anicli::fg::tests
