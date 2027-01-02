#include "quality_metrics.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace anicli::fg::tests {

namespace {

inline int lumaAt(const uint8_t* rgba, size_t pixel) {
    const uint8_t* p = rgba + pixel * 4;
    return (77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8;
}

inline int colorDistance(const uint8_t* a, const uint8_t* b) {
    return std::abs(static_cast<int>(a[0]) - b[0]) +
           std::abs(static_cast<int>(a[1]) - b[1]) +
           std::abs(static_cast<int>(a[2]) - b[2]);
}

}  // namespace

void rgbaToLuma(const uint8_t* rgba, uint32_t width, uint32_t height, uint8_t* luma) {
    const size_t count = static_cast<size_t>(width) * height;
    for (size_t i = 0; i < count; ++i) {
        luma[i] = static_cast<uint8_t>(lumaAt(rgba, i));
    }
}

CutBlendMetrics evaluateCutNoBlend(const uint8_t* prev, const uint8_t* next,
                                   const uint8_t* output, uint32_t width, uint32_t height) {
    CutBlendMetrics result;
    const size_t count = static_cast<size_t>(width) * height;
    if (count == 0 || prev == nullptr || next == nullptr || output == nullptr) {
        return result;
    }
    double nearest_sum = 0.0;
    double midpoint_sum = 0.0;
    size_t blended_pixels = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* p = prev + i * 4;
        const uint8_t* n = next + i * 4;
        const uint8_t* o = output + i * 4;
        const double d_prev = colorDistance(o, p) / 3.0;
        const double d_next = colorDistance(o, n) / 3.0;
        uint8_t mid[3] = {
                static_cast<uint8_t>((p[0] + n[0]) / 2),
                static_cast<uint8_t>((p[1] + n[1]) / 2),
                static_cast<uint8_t>((p[2] + n[2]) / 2)};
        const double d_mid = colorDistance(o, mid) / 3.0;
        nearest_sum += std::min(d_prev, d_next);
        midpoint_sum += d_mid;
        const double source_sep = colorDistance(p, n) / 3.0;
        if (source_sep > 20.0 && d_mid < 0.35 * source_sep &&
            d_prev > 0.20 * source_sep && d_next > 0.20 * source_sep) {
            ++blended_pixels;
        }
    }
    result.nearest_source_mae = static_cast<float>(nearest_sum / count);
    result.midpoint_mae = static_cast<float>(midpoint_sum / count);
    const double blended_ratio = static_cast<double>(blended_pixels) / count;
    result.blended = blended_ratio > 0.01;
    result.passed = result.nearest_source_mae <= 2.5f && !result.blended;
    return result;
}

StaticMetrics evaluateStaticHold(const uint8_t* prev, const uint8_t* output,
                                 uint32_t width, uint32_t height) {
    StaticMetrics result;
    const size_t count = static_cast<size_t>(width) * height;
    if (count == 0 || prev == nullptr || output == nullptr) {
        return result;
    }
    double sum = 0.0;
    size_t changed = 0;
    for (size_t i = 0; i < count; ++i) {
        const double diff = colorDistance(prev + i * 4, output + i * 4) / 3.0;
        sum += diff;
        if (diff > 8.0) {
            ++changed;
        }
    }
    result.frame_mae = static_cast<float>(sum / count);
    result.temporal_delta = static_cast<float>(changed) / static_cast<float>(count);
    result.passed = result.frame_mae <= 2.0f && result.temporal_delta <= 0.01f;
    return result;
}

bool motionMetricsPass(const MotionQualityMetrics& m, const MotionThresholds& t) {
    return m.ghost_ratio <= t.max_ghost_ratio &&
           m.double_edge_ratio <= t.max_double_edge_ratio &&
           m.line_sharpness_ratio >= t.min_line_sharpness_ratio &&
           m.color_fidelity_mae <= t.max_color_fidelity_mae &&
           m.warping_ratio <= t.max_warping_ratio;
}

MotionQualityMetrics evaluateMotionQuality(const uint8_t* prev, const uint8_t* next,
                                           const uint8_t* output, uint32_t width,
                                           uint32_t height, const MotionThresholds& t) {
    MotionQualityMetrics result;
    const size_t count = static_cast<size_t>(width) * height;
    if (width < 3 || height < 3 || prev == nullptr || next == nullptr || output == nullptr) {
        return result;
    }
    std::vector<float> luma_prev(count), luma_next(count), luma_out(count);
    for (size_t i = 0; i < count; ++i) {
        luma_prev[i] = static_cast<float>(lumaAt(prev, i));
        luma_next[i] = static_cast<float>(lumaAt(next, i));
        luma_out[i] = static_cast<float>(lumaAt(output, i));
    }
    auto grad = [&](const std::vector<float>& luma, uint32_t x, uint32_t y) {
        const size_t i = static_cast<size_t>(y) * width + x;
        const float gx = luma[i + 1] - luma[i - 1];
        const float gy = luma[i + width] - luma[i - width];
        return std::sqrt(gx * gx + gy * gy);
    };

    double edge_prev = 0.0, edge_next = 0.0, edge_out = 0.0;
    size_t edge_samples = 0;
    double color_sum = 0.0;
    size_t color_samples = 0;
    size_t high_diff_samples = 0;
    size_t ghost_samples = 0;
    size_t double_edge_samples = 0;
    size_t warping_samples = 0;
    size_t warping_denom = 0;

    for (uint32_t y = 1; y + 1 < height; ++y) {
        for (uint32_t x = 1; x + 1 < width; ++x) {
            const size_t i = static_cast<size_t>(y) * width + x;
            const float gp = grad(luma_prev, x, y);
            const float gn = grad(luma_next, x, y);
            const float go = grad(luma_out, x, y);
            const float diff = std::abs(luma_prev[i] - luma_next[i]);
            edge_prev += gp;
            edge_next += gn;
            edge_out += go;
            ++edge_samples;

            if (diff < 6.0f) {
                const uint8_t* o = output + i * 4;
                const uint8_t* p = prev + i * 4;
                color_sum += colorDistance(o, p) / 3.0;
                ++color_samples;
            }
            if (diff > 24.0f) {
                ++high_diff_samples;
                const float mid = 0.5f * (luma_prev[i] + luma_next[i]);
                const float mid_error = std::abs(luma_out[i] - mid);
                const float source_min =
                        std::min(std::abs(luma_out[i] - luma_prev[i]),
                                 std::abs(luma_out[i] - luma_next[i]));
                if (mid_error < 0.25f * diff && source_min > 0.15f * diff) {
                    ++ghost_samples;
                }
                // A warped/misaligned structure produces a strong edge in the
                // output where neither source has a matching edge.
                if (go > 1.8f * std::max(gp, gn) + 12.0f) {
                    ++warping_samples;
                }
                ++warping_denom;
            }
            const float max_source_edge = std::max(gp, gn);
            if (go > 1.8f * max_source_edge + 12.0f) {
                ++double_edge_samples;
            }
        }
    }
    const double denom = edge_samples > 0 ? static_cast<double>(edge_samples) : 1.0;
    const double avg_prev = edge_prev / denom;
    const double avg_next = edge_next / denom;
    const double avg_out = edge_out / denom;
    const double ref_edge = std::max(1.0e-3, 0.5 * (avg_prev + avg_next));
    result.line_sharpness_ratio = static_cast<float>(avg_out / ref_edge);
    result.color_fidelity_mae = color_samples > 0
            ? static_cast<float>(color_sum / color_samples)
            : 0.0f;
    result.ghost_ratio = high_diff_samples > 0
            ? static_cast<float>(ghost_samples) / high_diff_samples
            : 0.0f;
    result.double_edge_ratio =
            static_cast<float>(double_edge_samples) / static_cast<float>(denom);
    result.warping_ratio = warping_denom > 0
            ? static_cast<float>(warping_samples) / warping_denom
            : 0.0f;
    result.passed = motionMetricsPass(result, t);
    return result;
}

}  // namespace anicli::fg::tests
