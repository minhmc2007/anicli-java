#pragma once

#include <cstdint>
#include <string>

namespace anicli::fg::tests {

struct CutBlendMetrics {
    float nearest_source_mae = 0.0f;
    float midpoint_mae = 0.0f;
    bool blended = false;
    bool passed = false;
};

struct StaticMetrics {
    float frame_mae = 0.0f;
    float temporal_delta = 0.0f;
    bool passed = false;
};

struct MotionQualityMetrics {
    float ghost_ratio = 0.0f;
    float double_edge_ratio = 0.0f;
    float line_sharpness_ratio = 0.0f;
    float color_fidelity_mae = 0.0f;
    float warping_ratio = 0.0f;
    bool passed = false;
};

struct MotionThresholds {
    float max_ghost_ratio = 0.12f;
    float max_double_edge_ratio = 0.06f;
    float min_line_sharpness_ratio = 0.80f;
    float max_color_fidelity_mae = 4.0f;
    float max_warping_ratio = 0.10f;
};

// All functions operate on tightly packed RGBA8 frames and are deterministic.
CutBlendMetrics evaluateCutNoBlend(const uint8_t* prev, const uint8_t* next,
                                   const uint8_t* output, uint32_t width, uint32_t height);
StaticMetrics evaluateStaticHold(const uint8_t* prev, const uint8_t* output,
                                 uint32_t width, uint32_t height);
MotionQualityMetrics evaluateMotionQuality(const uint8_t* prev, const uint8_t* next,
                                           const uint8_t* output, uint32_t width,
                                           uint32_t height,
                                           const MotionThresholds& thresholds = {});
bool motionMetricsPass(const MotionQualityMetrics& m,
                       const MotionThresholds& thresholds = {});

// Downsample RGBA to luma in [0,255].
void rgbaToLuma(const uint8_t* rgba, uint32_t width, uint32_t height, uint8_t* luma);

}  // namespace anicli::fg::tests
