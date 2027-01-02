#include "report.h"

#include <android/api-level.h>
#include <sys/system_properties.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace anicli::fg::tests {

namespace {

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (const char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                                  static_cast<unsigned int>(static_cast<unsigned char>(c)));
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

std::string number(double value) {
    if (!std::isfinite(value)) {
        return "null";
    }
    std::ostringstream ss;
    ss << std::setprecision(6) << value;
    return ss.str();
}

void writeMap(std::ostringstream& os, const std::map<std::string, double>& values) {
    os << "{";
    bool first = true;
    for (const auto& [key, value] : values) {
        if (!first) {
            os << ",";
        }
        first = false;
        os << "\"" << jsonEscape(key) << "\":" << number(value);
    }
    os << "}";
}

void writePerformance(std::ostringstream& os, const PerformanceReport& perf) {
    os << "{"
       << "\"target_fps\":" << number(perf.target_fps) << ","
       << "\"achieved_fps\":" << number(perf.achieved_fps) << ","
       << "\"mean_frame_time_ms\":" << number(perf.mean_frame_time_ms) << ","
       << "\"p95_frame_time_ms\":" << number(perf.p95_frame_time_ms) << ","
       << "\"gpu_time_ms\":" << number(perf.gpu_time_ms) << ","
       << "\"budget_frame_time_ms\":" << number(perf.budget_frame_time_ms) << ","
       << "\"budget_gpu_time_ms\":" << number(perf.budget_gpu_time_ms) << ","
       << "\"measured_frames\":" << perf.measured_frames << ","
       << "\"passed\":" << (perf.passed ? "true" : "false") << "}";
}

std::string property(const char* name, const char* fallback) {
    char buffer[PROP_VALUE_MAX] = {};
    if (__system_property_get(name, buffer) > 0) {
        return buffer;
    }
    return fallback;
}

}  // namespace

DeviceInfo collectDeviceInfo(const std::string& gpu_name, uint32_t vulkan_api) {
    DeviceInfo info;
    info.model = property("ro.product.model", "unknown");
    info.api_level = std::to_string(android_get_device_api_level());
    info.abi = property("ro.product.cpu.abi", "unknown");
    info.gpu = gpu_name.empty() ? "unknown" : gpu_name;
    char version[32];
    std::snprintf(version, sizeof(version), "%u.%u.%u",
                  VK_VERSION_MAJOR(vulkan_api), VK_VERSION_MINOR(vulkan_api),
                  VK_VERSION_PATCH(vulkan_api));
    info.vulkan = version;
    return info;
}

ReportCase makeCase(const std::string& id) {
    ReportCase c;
    c.id = id;
    return c;
}

int reportExitCode(bool corpus_valid, bool vulkan_ready, const QualityReport& report) {
    if (!corpus_valid) {
        return 2;
    }
    if (!vulkan_ready) {
        return 3;
    }
    if (report.result != "PASS" || report.failed_cases > 0 ||
        !report.failed_checks.empty()) {
        return 1;
    }
    return 0;
}

std::string qualityReportToJson(const QualityReport& report) {
    std::ostringstream os;
    os << "{\n";
    os << "  \"schema_version\": \"" << jsonEscape(report.schema_version) << "\",\n";
    os << "  \"synthetic_inputs_used\": "
       << (report.synthetic_inputs_used ? "true" : "false") << ",\n";
    os << "  \"device\": {"
       << "\"model\":\"" << jsonEscape(report.device.model) << "\","
       << "\"api_level\":\"" << jsonEscape(report.device.api_level) << "\","
       << "\"abi\":\"" << jsonEscape(report.device.abi) << "\","
       << "\"gpu\":\"" << jsonEscape(report.device.gpu) << "\","
       << "\"vulkan\":\"" << jsonEscape(report.device.vulkan) << "\"},\n";
    os << "  \"source\": {"
       << "\"provenance\":\"" << jsonEscape(report.source.provenance) << "\","
       << "\"package\":\"" << jsonEscape(report.source.package) << "\","
       << "\"source_episode\":\"" << jsonEscape(report.source.source_episode) << "\","
       << "\"source_path\":\"" << jsonEscape(report.source.source_path) << "\","
       << "\"source_bytes\":" << report.source.source_bytes << ","
       << "\"width\":" << report.source.width << ","
       << "\"height\":" << report.source.height << ","
       << "\"pixel_format\":\"" << jsonEscape(report.source.pixel_format) << "\","
       << "\"source_fps\":" << number(report.source.source_fps) << ","
       << "\"frame_count\":" << report.source.frames.size() << ","
       << "\"segment_count\":" << report.source.segments.size() << "},\n";
    os << "  \"cases\": [\n";
    for (size_t i = 0; i < report.cases.size(); ++i) {
        const ReportCase& c = report.cases[i];
        os << "    {\"id\":\"" << jsonEscape(c.id) << "\","
           << "\"passed\":" << (c.passed ? "true" : "false") << ","
           << "\"error\":\"" << jsonEscape(c.error) << "\","
           << "\"metrics\":";
        writeMap(os, c.metrics);
        os << ",\"thresholds\":";
        writeMap(os, c.thresholds);
        os << "}" << (i + 1 < report.cases.size() ? "," : "") << "\n";
    }
    os << "  ],\n";
    os << "  \"performance\": {"
       << "\"target_60\":";
    writePerformance(os, report.performance_60);
    os << ",\"target_120\":";
    writePerformance(os, report.performance_120);
    os << "},\n";
    os << "  \"aggregate\": {"
       << "\"frame_count\":" << report.frame_count << ","
       << "\"passed_cases\":" << report.passed_cases << ","
       << "\"failed_cases\":" << report.failed_cases << ","
       << "\"failed_checks\":[";
    for (size_t i = 0; i < report.failed_checks.size(); ++i) {
        if (i > 0) {
            os << ",";
        }
        os << "\"" << jsonEscape(report.failed_checks[i]) << "\"";
    }
    os << "]},\n";
    os << "  \"result\": \"" << jsonEscape(report.result) << "\"\n";
    os << "}\n";
    return os.str();
}

bool writeQualityReport(const std::string& path, const QualityReport& report,
                        std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot open report path: " + path;
        return false;
    }
    const std::string json = qualityReportToJson(report);
    out.write(json.data(), static_cast<std::streamsize>(json.size()));
    if (!out) {
        error = "failed writing report: " + path;
        return false;
    }
    return true;
}

}  // namespace anicli::fg::tests
