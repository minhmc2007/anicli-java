#include "anicli/fg/classifier.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace anicli::fg {

PairMetrics metricsFromGpuStats(const GpuPairStats& stats) {
    PairMetrics metrics;
    if (stats.diff_count == 0) {
        return metrics;
    }
    const float inv_count = 1.0f / static_cast<float>(stats.diff_count);
    // The GPU accumulates luma in normalized [0,1] scaled by 255 before converting to uint.
    metrics.mean_abs_diff = static_cast<float>(stats.diff_sum) * inv_count / 255.0f;
    metrics.mean_sq_diff = static_cast<float>(stats.sq_diff_sum) * inv_count * 64.0f / (255.0f * 255.0f);
    metrics.edge_diff = stats.edge_count > 0
            ? static_cast<float>(stats.edge_diff_sum) / static_cast<float>(stats.edge_count) / 255.0f
            : 0.0f;

    double total_prev = 0.0;
    double total_next = 0.0;
    for (int i = 0; i < 16; ++i) {
        total_prev += stats.hist_prev[i];
        total_next += stats.hist_next[i];
    }
    if (total_prev > 0.0 && total_next > 0.0) {
        double distance = 0.0;
        for (int i = 0; i < 16; ++i) {
            const double p = static_cast<double>(stats.hist_prev[i]) / total_prev;
            const double q = static_cast<double>(stats.hist_next[i]) / total_next;
            distance += std::fabs(p - q);
        }
        metrics.hist_distance = static_cast<float>(distance * 0.5);
    }
    metrics.valid = true;
    return metrics;
}

static void computeEdgeMap(const uint8_t* luma, uint32_t width, uint32_t height, uint8_t* edge) {
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const int xm = static_cast<int>(x) - 1;
            const int xp = static_cast<int>(x) + 1;
            const int ym = static_cast<int>(y) - 1;
            const int yp = static_cast<int>(y) + 1;
            const int xl = std::clamp(xm, 0, static_cast<int>(width) - 1);
            const int xr = std::clamp(xp, 0, static_cast<int>(width) - 1);
            const int yt = std::clamp(ym, 0, static_cast<int>(height) - 1);
            const int yb = std::clamp(yp, 0, static_cast<int>(height) - 1);
            const int diff = std::abs(static_cast<int>(luma[y * width + xr]) -
                                      static_cast<int>(luma[y * width + xl])) +
                             std::abs(static_cast<int>(luma[yb * width + x]) -
                                      static_cast<int>(luma[yt * width + x]));
            edge[y * width + x] = static_cast<uint8_t>(std::min(diff, 255));
        }
    }
}

PairMetrics computePairMetricsFromLuma(const uint8_t* prev_luma, const uint8_t* next_luma,
                                       const uint8_t* prev_edge, const uint8_t* next_edge,
                                       uint32_t width, uint32_t height) {
    PairMetrics metrics;
    if (prev_luma == nullptr || next_luma == nullptr || width == 0 || height == 0) {
        return metrics;
    }
    const size_t count = static_cast<size_t>(width) * height;
    std::vector<uint8_t> local_prev_edge;
    std::vector<uint8_t> local_next_edge;
    if (prev_edge == nullptr) {
        local_prev_edge.resize(count);
        computeEdgeMap(prev_luma, width, height, local_prev_edge.data());
        prev_edge = local_prev_edge.data();
    }
    if (next_edge == nullptr) {
        local_next_edge.resize(count);
        computeEdgeMap(next_luma, width, height, local_next_edge.data());
        next_edge = local_next_edge.data();
    }

    uint64_t sum_abs = 0;
    uint64_t sum_sq = 0;
    uint64_t sum_edge = 0;
    uint32_t hist_prev[16]{};
    uint32_t hist_next[16]{};
    for (size_t i = 0; i < count; ++i) {
        const int a = prev_luma[i];
        const int b = next_luma[i];
        const int diff = std::abs(a - b);
        sum_abs += static_cast<uint64_t>(diff);
        sum_sq += static_cast<uint64_t>(diff * diff);
        sum_edge += static_cast<uint64_t>(std::abs(static_cast<int>(prev_edge[i]) -
                                                  static_cast<int>(next_edge[i])));
        ++hist_prev[std::min(a >> 4, 15)];
        ++hist_next[std::min(b >> 4, 15)];
    }

    GpuPairStats stats{};
    stats.diff_sum = static_cast<uint32_t>(std::min<uint64_t>(sum_abs, UINT32_MAX));
    stats.diff_count = static_cast<uint32_t>(count);
    stats.sq_diff_sum = static_cast<uint32_t>(std::min<uint64_t>(sum_sq, UINT32_MAX));
    stats.edge_diff_sum = static_cast<uint32_t>(std::min<uint64_t>(sum_edge, UINT32_MAX));
    stats.edge_count = static_cast<uint32_t>(count);
    for (int i = 0; i < 16; ++i) {
        stats.hist_prev[i] = hist_prev[i];
        stats.hist_next[i] = hist_next[i];
    }
    return metricsFromGpuStats(stats);
}

FramePairFlags classifyPairMetrics(const PairMetrics& metrics, const InterpolationConfig& config,
                                   bool temporal_reset) {
    FramePairFlags flags;
    flags.temporalReset = temporal_reset;
    if (!metrics.valid) {
        flags.isCut = false;
        flags.isStatic = true;
        flags.validForInterpolation = false;
        return flags;
    }

    // A large luminance change or histogram jump is a scene cut. Cut pairs never blend.
    const bool cut = metrics.mean_abs_diff >= config.cut_threshold ||
                     (metrics.hist_distance >= config.cut_threshold * 2.5f &&
                      metrics.edge_diff >= config.cut_threshold * 0.75f);
    // Very low difference with matching edges is a hold/duplicate frame.
    const bool is_static = !cut && metrics.mean_abs_diff <= config.static_threshold &&
                           metrics.mean_sq_diff <= config.static_threshold * config.static_threshold * 4.0f;
    flags.isCut = cut;
    flags.isStatic = is_static;
    flags.validForInterpolation = !cut && !is_static;
    return flags;
}

void updatePairFromClassification(FramePair& pair, const FramePairFlags& flags) {
    pair.is_cut = flags.isCut;
    pair.is_static = flags.isStatic;
    pair.is_valid_for_interpolation = flags.validForInterpolation;
}

}  // namespace anicli::fg
