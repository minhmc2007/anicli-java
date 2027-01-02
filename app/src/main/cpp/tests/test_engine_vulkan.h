#pragma once

#include <string>

#include "fixture.h"
#include "report.h"

namespace anicli::fg::tests {

// Runs offscreen Vulkan interpolation cases against real fixture frames and
// fills report cases/performance/source fields. Returns process exit code:
// 0 pass, 1 quality/performance failure, 2 corpus error, 3 Vulkan unavailable.
int runVulkanValidation(const TestFrameSequence& sequence,
                        const std::string& manifest_path, int target_fps,
                        QualityReport& report);

}  // namespace anicli::fg::tests
