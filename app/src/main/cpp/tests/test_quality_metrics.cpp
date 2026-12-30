#include "test_suites.h"

#include "quality_metrics.h"

namespace anicli::fg::tests {

int runQualityMetricTests() {
    const int start_failures = failuresRef();
    MotionThresholds t;

    // Metric threshold acceptance / rejection.
    {
        MotionQualityMetrics good{};
        good.ghost_ratio = 0.05f;
        good.double_edge_ratio = 0.02f;
        good.line_sharpness_ratio = 0.92f;
        good.color_fidelity_mae = 1.5f;
        good.warping_ratio = 0.03f;
        CHECK_TRUE(motionMetricsPass(good, t));

        MotionQualityMetrics ghost = good;
        ghost.ghost_ratio = t.max_ghost_ratio + 0.01f;
        CHECK_TRUE(!motionMetricsPass(ghost, t));

        MotionQualityMetrics double_edge = good;
        double_edge.double_edge_ratio = t.max_double_edge_ratio + 0.01f;
        CHECK_TRUE(!motionMetricsPass(double_edge, t));

        MotionQualityMetrics soft = good;
        soft.line_sharpness_ratio = t.min_line_sharpness_ratio - 0.01f;
        CHECK_TRUE(!motionMetricsPass(soft, t));

        MotionQualityMetrics color = good;
        color.color_fidelity_mae = t.max_color_fidelity_mae + 0.1f;
        CHECK_TRUE(!motionMetricsPass(color, t));

        MotionQualityMetrics warp = good;
        warp.warping_ratio = t.max_warping_ratio + 0.01f;
        CHECK_TRUE(!motionMetricsPass(warp, t));
    }
    // Invalid/empty inputs fail closed without crashing.
    {
        const CutBlendMetrics cut = evaluateCutNoBlend(nullptr, nullptr, nullptr, 0, 0);
        CHECK_TRUE(!cut.passed);
        const StaticMetrics hold = evaluateStaticHold(nullptr, nullptr, 0, 0);
        CHECK_TRUE(!hold.passed);
        const MotionQualityMetrics motion =
                evaluateMotionQuality(nullptr, nullptr, nullptr, 0, 0);
        CHECK_TRUE(!motion.passed);
        CHECK_TRUE(!motionMetricsPass(MotionQualityMetrics{}, MotionThresholds{}));
    }
    return failuresRef() - start_failures;
}

}  // namespace anicli::fg::tests
