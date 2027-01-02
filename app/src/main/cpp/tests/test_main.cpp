#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "fixture.h"
#include "report.h"
#include "test_engine_vulkan.h"
#include "test_suites.h"

using namespace anicli::fg;
using namespace anicli::fg::tests;

namespace {

void printUsage(const char* argv0) {
    std::printf(
            "Usage: %s --fixture-dir <dir> --report <json-path> [--target-fps 60|120]\n"
            "       %s --unit-only\n",
            argv0, argv0);
}

int runUnitTests() {
    int failures = 0;
    failures += runTimingTests();
    failures += runSessionTests();
    failures += runMathTests();
    failures += runFixtureTests();
    failures += runQualityMetricTests();
    if (failures == 0) {
        std::printf("UNIT TESTS: PASS\n");
        return 0;
    }
    std::printf("UNIT TESTS: FAIL (%d failures)\n", failures);
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string fixture_dir;
    std::string report_path;
    std::string manifest_override;
    int target_fps = 60;
    bool unit_only = false;
    bool keep_unit_marker = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--fixture-dir" && i + 1 < argc) {
            fixture_dir = argv[++i];
        } else if (arg == "--report" && i + 1 < argc) {
            report_path = argv[++i];
        } else if (arg == "--target-fps" && i + 1 < argc) {
            target_fps = std::atoi(argv[++i]) >= 120 ? 120 : 60;
        } else if (arg == "--manifest" && i + 1 < argc) {
            manifest_override = argv[++i];
        } else if (arg == "--unit-only") {
            unit_only = true;
        } else if (arg == "--self-test") {
            keep_unit_marker = true;
        } else if (arg == "--help" || arg == "-h") {
            printUsage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "unknown or incomplete argument: %s\n", arg.c_str());
            printUsage(argv[0]);
            return 2;
        }
    }
    (void)keep_unit_marker;

    mkdir("/data/local/tmp/anicli_fixture_test", 0700);
    const int unit_failures = runUnitTests();
    if (unit_only) {
        return unit_failures == 0 ? 0 : 1;
    }
    if (fixture_dir.empty() || report_path.empty()) {
        printUsage(argv[0]);
        return 2;
    }
    if (unit_failures != 0) {
        std::printf("RESULT: FAIL (unit tests failed)\n");
        return 1;
    }
    const std::string manifest_path =
            manifest_override.empty() ? fixture_dir + "/manifest.json" : manifest_override;
    TestFrameSequence sequence;
    std::string error;
    QualityReport report;
    report.device = collectDeviceInfo("", 0);
    report.synthetic_inputs_used = false;
    if (!loadFixtureManifest(manifest_path, sequence, error)) {
        ReportCase c = makeCase("corpus_provenance");
        c.passed = false;
        c.error = error;
        report.cases.push_back(c);
        report.failed_cases = 1;
        report.failed_checks.push_back("corpus_provenance");
        report.result = "ERROR";
        report.schema_version = "1.0.0";
        std::string write_error;
        if (!writeQualityReport(report_path, report, write_error)) {
            std::fprintf(stderr, "%s\n", write_error.c_str());
        }
        std::printf("RESULT: ERROR invalid fixture: %s\n", error.c_str());
        return 2;
    }
    report.source = sequence;
    report.frame_count = static_cast<int>(sequence.frames.size());
    {
        ReportCase c = makeCase("corpus_provenance");
        c.passed = true;
        c.metrics["frame_count"] = static_cast<double>(sequence.frames.size());
        c.metrics["segment_count"] = static_cast<double>(sequence.segments.size());
        int cuts = 0;
        for (const auto& s : sequence.segments) {
            if (s.label == "cut") {
                ++cuts;
            }
        }
        c.metrics["cut_count"] = cuts;
        c.thresholds["min_frames"] = 100;
        c.thresholds["min_cuts"] = 5;
        c.error.clear();
        report.cases.push_back(c);
    }

    const int exit_code =
            runVulkanValidation(sequence, manifest_path, target_fps, report);
    // runVulkanValidation clears failed_checks; re-add corpus case pass count etc.
    report.passed_cases = 0;
    report.failed_cases = 0;
    report.failed_checks.clear();
    for (const auto& c : report.cases) {
        if (c.passed) {
            ++report.passed_cases;
        } else {
            ++report.failed_cases;
            report.failed_checks.push_back(c.id);
        }
    }
    if (report.failed_cases == 0) {
        report.result = "PASS";
    } else if (exit_code == 3) {
        report.result = "ERROR";
    } else {
        report.result = "FAIL";
    }
    std::string write_error;
    if (!writeQualityReport(report_path, report, write_error)) {
        std::fprintf(stderr, "%s\n", write_error.c_str());
        return 2;
    }
    std::printf("RESULT: %s cases passed=%d failed=%d frames=%zu target=%d\n",
                report.result.c_str(), report.passed_cases, report.failed_cases,
                sequence.frames.size(), target_fps);
    for (const auto& c : report.cases) {
        if (!c.passed) {
            std::printf("  FAILED %s: %s\n", c.id.c_str(), c.error.c_str());
        }
    }
    return report.failed_cases == 0 && exit_code == 0 ? 0
           : (exit_code == 2 ? 2 : (exit_code == 3 ? 3 : 1));
}
