#pragma once

#include "anicli/fg/types.h"

namespace anicli::fg {

PairMetrics metricsFromGpuStats(const GpuPairStats& stats);
PairMetrics computePairMetricsFromLuma(const uint8_t* prev_luma, const uint8_t* next_luma,
                                       const uint8_t* prev_edge, const uint8_t* next_edge,
                                       uint32_t width, uint32_t height);
FramePairFlags classifyPairMetrics(const PairMetrics& metrics, const InterpolationConfig& config,
                                   bool temporal_reset = false);
void updatePairFromClassification(FramePair& pair, const FramePairFlags& flags);

}  // namespace anicli::fg
