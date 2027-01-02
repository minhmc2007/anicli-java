#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "fixture.h"

namespace anicli::fg::tests {

struct ReportCase {
    std::string id;
    bool passed = false;
    std::string error;
    std::map<std::string, double> metrics;
    std::map<std::string, double> thresholds;
};

struct PerformanceReport {
    double target_fps = 60.0;
    double achieved_fps = 0.0;
    double mean_frame_time_ms = 0.0;
    double p95_frame_time_ms = 0.0;
    double gpu_time_ms = 0.0;
    double budget_frame_time_ms = 0.0;
    double budget_gpu_time_ms = 0.0;
    int measured_frames = 0;
    bool passed = false;
};

struct DeviceInfo {
    std::string model;
    std::string api_level;
    std::string abi;
    std::string gpu;
    std::string vulkan;
};

struct QualityReport {
    std::string schema_version = "1.0.0";
    DeviceInfo device;
    TestFrameSequence source;
    std::vector<ReportCase> cases;
    PerformanceReport performance_60;
    PerformanceReport performance_120;
    int frame_count = 0;
    int passed_cases = 0;
    int failed_cases = 0;
    std::vector<std::string> failed_checks;
    std::string result = "ERROR";
    bool synthetic_inputs_used = false;
};

DeviceInfo collectDeviceInfo(const std::string& gpu_name, uint32_t vulkan_api);
ReportCase makeCase(const std::string& id);
bool writeQualityReport(const std::string& path, const QualityReport& report,
                        std::string& error);
std::string qualityReportToJson(const QualityReport& report);

// Exit code mapping per contracts/validation-cli.md.
int reportExitCode(bool corpus_valid, bool vulkan_ready, const QualityReport& report);

}  // namespace anicli::fg::tests
