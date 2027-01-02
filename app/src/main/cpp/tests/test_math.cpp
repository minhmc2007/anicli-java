#include <cmath>

#include "anicli/fg/classifier.h"
#include "anicli/fg/math.h"
#include "test_suites.h"

namespace anicli::fg::tests {

int runMathTests() {
    const int start_failures = failuresRef();

    // Flow clamping.
    {
        Vec2 flow = clampFlow({30.0f, 40.0f}, 25.0f);
        CHECK_NEAR(flow.length(), 25.0, 1e-4);
        CHECK_NEAR(flow.x, 15.0, 1e-4);
        CHECK_NEAR(flow.y, 20.0, 1e-4);
        Vec2 unchanged = clampFlow({3.0f, 4.0f}, 10.0f);
        CHECK_NEAR(unchanged.x, 3.0, 1e-6);
        CHECK_NEAR(unchanged.y, 4.0, 1e-6);
        Vec2 zero = clampFlow({3.0f, 4.0f}, 0.0f);
        CHECK_NEAR(zero.x, 0.0, 1e-6);
        CHECK_NEAR(zero.y, 0.0, 1e-6);
    }
    // Warp coordinate math.
    {
        Vec2 p = warpPoint({100.0f, 50.0f}, {20.0f, -10.0f}, 0.5f);
        CHECK_NEAR(p.x, 110.0, 1e-5);
        CHECK_NEAR(p.y, 45.0, 1e-5);
        Vec2 back = backwardWarpSamplePoint({100.0f, 50.0f}, {20.0f, -10.0f});
        CHECK_NEAR(back.x, 120.0, 1e-5);
        CHECK_NEAR(back.y, 40.0, 1e-5);
    }
    // Forward/backward consistency and occlusion decisions.
    {
        CHECK_NEAR(forwardBackwardError({10.0f, 0.0f}, {-10.0f, 0.0f}), 0.0, 1e-5);
        CHECK_NEAR(forwardBackwardError({10.0f, 5.0f}, {-10.0f, -5.0f}), 0.0, 1e-5);
        CHECK_TRUE(isFlowConsistent({10.0f, 0.0f}, {-9.5f, 0.0f}, 1.0f));
        CHECK_TRUE(!isFlowConsistent({10.0f, 0.0f}, {-4.0f, 0.0f}, 1.0f));
        CHECK_TRUE(isOccluded(false, 0.0f, 1.0f));
        CHECK_TRUE(isOccluded(true, 2.0f, 1.0f));
        CHECK_TRUE(!isOccluded(true, 0.5f, 1.0f));
    }
    // Confidence and scalar helpers.
    {
        CHECK_NEAR(computeConfidence(0.0f, 10.0f, true), 1.0, 1e-5);
        CHECK_NEAR(computeConfidence(10.0f, 10.0f, true), 0.0, 1e-5);
        const float consistent = computeConfidence(5.0f, 10.0f, true);
        const float inconsistent = computeConfidence(5.0f, 10.0f, false);
        CHECK_TRUE(inconsistent < consistent);
        CHECK_NEAR(lumaFromRgb(1.0f, 1.0f, 1.0f), 1.0, 1e-5);
        CHECK_NEAR(lumaFromRgb(0.0f, 0.0f, 0.0f), 0.0, 1e-5);
        CHECK_NEAR(edgeMagnitude(0.0f, 1.0f, 0.0f, 1.0f), 1.0, 1e-5);
        CHECK_NEAR(bilinearSampleValue(100.0f, 50.0f, 640.0f, 360.0f), 125.0, 1e-5);
        CHECK_NEAR(bilinearSampleValue(-5.0f, 500.0f, 640.0f, 360.0f), 179.5, 1e-5);
    }
    // Cut and static classification thresholds.
    {
        InterpolationConfig config = InterpolationConfig::defaults();
        PairMetrics calm{};
        calm.valid = true;
        calm.mean_abs_diff = 0.10f;
        calm.mean_sq_diff = 0.02f;
        calm.edge_diff = 0.05f;
        calm.hist_distance = 0.08f;
        FramePairFlags calm_flags = classifyPairMetrics(calm, config);
        CHECK_TRUE(!calm_flags.isCut);
        CHECK_TRUE(!calm_flags.isStatic);
        CHECK_TRUE(calm_flags.validForInterpolation);

        PairMetrics cut = calm;
        cut.mean_abs_diff = 0.35f;
        FramePairFlags cut_flags = classifyPairMetrics(cut, config);
        CHECK_TRUE(cut_flags.isCut);
        CHECK_TRUE(!cut_flags.isStatic);
        CHECK_TRUE(!cut_flags.validForInterpolation);

        PairMetrics histogram_cut = calm;
        histogram_cut.hist_distance = 0.80f;
        histogram_cut.edge_diff = 0.25f;
        FramePairFlags hist_flags = classifyPairMetrics(histogram_cut, config);
        CHECK_TRUE(hist_flags.isCut);
        CHECK_TRUE(!hist_flags.validForInterpolation);

        PairMetrics hold = calm;
        hold.mean_abs_diff = 0.001f;
        hold.mean_sq_diff = 0.000001f;
        hold.edge_diff = 0.0005f;
        FramePairFlags hold_flags = classifyPairMetrics(hold, config);
        CHECK_TRUE(!hold_flags.isCut);
        CHECK_TRUE(hold_flags.isStatic);
        CHECK_TRUE(!hold_flags.validForInterpolation);

        FramePairFlags reset_flags = classifyPairMetrics(calm, config, true);
        CHECK_TRUE(reset_flags.temporalReset);
        CHECK_TRUE(reset_flags.validForInterpolation);

        PairMetrics invalid{};
        FramePairFlags invalid_flags = classifyPairMetrics(invalid, config);
        CHECK_TRUE(!invalid_flags.validForInterpolation);
        CHECK_TRUE(invalid_flags.isStatic);
    }
    // Pair classification propagation and GPU stats aggregation.
    {
        FramePair pair{};
        FramePairFlags flags{};
        flags.isCut = true;
        flags.isStatic = false;
        flags.validForInterpolation = false;
        updatePairFromClassification(pair, flags);
        CHECK_TRUE(pair.is_cut);
        CHECK_TRUE(!pair.is_static);
        CHECK_TRUE(!pair.is_valid_for_interpolation);

        GpuPairStats stats{};
        stats.diff_sum = 25500;
        stats.diff_count = 1000;
        stats.sq_diff_sum = 0;
        stats.edge_diff_sum = 2000;
        stats.edge_count = 1000;
        for (int i = 0; i < 16; ++i) {
            stats.hist_prev[i] = 100;
            stats.hist_next[i] = 100;
        }
        PairMetrics metrics = metricsFromGpuStats(stats);
        CHECK_TRUE(metrics.valid);
        CHECK_NEAR(metrics.mean_abs_diff, 0.1, 1e-4);
        CHECK_NEAR(metrics.edge_diff, 2000.0 / 1000.0 / 255.0, 1e-4);
        CHECK_NEAR(metrics.hist_distance, 0.0, 1e-5);
        GpuPairStats empty{};
        CHECK_TRUE(!metricsFromGpuStats(empty).valid);
    }

    return failuresRef() - start_failures;
}

}  // namespace anicli::fg::tests
