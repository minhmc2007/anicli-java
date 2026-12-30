#include "test_suites.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "fixture.h"
#include "report.h"

namespace anicli::fg::tests {

namespace {

std::string makeManifest(bool synthetic, bool real_flag, int frame_count, int cut_count) {
    std::ostringstream os;
    os << "{\n";
    os << "  \"provenance\": \"" << (synthetic ? "SyntheticVector" : "RealCachedAnime")
       << "\",\n";
    os << "  \"package\": \"com.minhmc2077.aniclijava\",\n";
    os << "  \"source_episode\": \"" << (synthetic ? "synthetic_drawn_episode" : "cached-episode")
       << "\",\n";
    os << "  \"source_path\": \"/data/user/0/com.minhmc2077.aniclijava/cache/media\",\n";
    os << "  \"source_bytes\": 123456,\n";
    os << "  \"width\": 640,\n  \"height\": 360,\n";
    os << "  \"pixel_format\": \"yuv420p\",\n";
    os << "  \"source_fps\": 23.976,\n";
    os << "  \"frames\": [\n";
    for (int i = 0; i < frame_count; ++i) {
        os << "    {\"path\":\"frames/" << (i < 10 ? "00000" : "0000") << i
           << ".yuv\",\"pts_ns\":" << (i * 41708333LL)
           << ",\"real\":" << (real_flag ? "true" : "false") << "}"
           << (i + 1 < frame_count ? "," : "") << "\n";
    }
    os << "  ],\n  \"segments\": [\n";
    os << "    {\"start\":0,\"end\":20,\"label\":\"pan\"}";
    for (int c = 0; c < cut_count; ++c) {
        const int index = 21 + c * 6;
        if (index + 1 >= frame_count) {
            break;
        }
        os << ",\n    {\"start\":" << index << ",\"end\":" << index
           << ",\"label\":\"cut\"}";
    }
    os << "\n  ]\n}\n";
    return os.str();
}

bool writeText(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out << text;
    return static_cast<bool>(out);
}

}  // namespace

int runFixtureTests() {
    const int start_failures = failuresRef();
    const std::string dir = "/data/local/tmp/anicli_fixture_test";
    std::string error;

    // Valid real manifest parses.
    {
        const std::string path = dir + "/manifest.json";
        CHECK_TRUE(writeText(path, makeManifest(false, true, 100, 5)));
        TestFrameSequence sequence;
        CHECK_TRUE(loadFixtureManifest(path, sequence, error));
        CHECK_TRUE(sequence.provenance == "RealCachedAnime");
        CHECK_TRUE(sequence.frames.size() == 100);
        CHECK_TRUE(sequence.segments.size() == 6);
        const FixtureValidation validation = validateFixture(sequence);
        CHECK_TRUE(validation.valid);
        CHECK_TRUE(validation.cut_count == 5);
    }
    // Too few frames rejected.
    {
        const std::string path = dir + "/short.json";
        CHECK_TRUE(writeText(path, makeManifest(false, true, 50, 5)));
        TestFrameSequence sequence;
        CHECK_TRUE(!loadFixtureManifest(path, sequence, error));
        CHECK_TRUE(error.find("100") != std::string::npos);
    }
    // Too few cuts rejected.
    {
        const std::string path = dir + "/fewcuts.json";
        CHECK_TRUE(writeText(path, makeManifest(false, true, 100, 4)));
        TestFrameSequence sequence;
        CHECK_TRUE(!loadFixtureManifest(path, sequence, error));
    }
    // Synthetic provenance rejected.
    {
        const std::string path = dir + "/synthetic.json";
        CHECK_TRUE(writeText(path, makeManifest(true, true, 100, 5)));
        TestFrameSequence sequence;
        CHECK_TRUE(!loadFixtureManifest(path, sequence, error));
        CHECK_TRUE(error.find("RealCachedAnime") != std::string::npos);
    }
    // Non-real frame rejected.
    {
        const std::string path = dir + "/fakeframe.json";
        CHECK_TRUE(writeText(path, makeManifest(false, false, 100, 5)));
        TestFrameSequence sequence;
        CHECK_TRUE(!loadFixtureManifest(path, sequence, error));
    }
    // Missing manifest rejected.
    {
        TestFrameSequence sequence;
        CHECK_TRUE(!loadFixtureManifest(dir + "/missing.json", sequence, error));
    }
    // Explicit synthetic_inputs_used=true rejected.
    {
        std::string text = makeManifest(false, true, 100, 5);
        const size_t brace = text.find('{');
        text.insert(brace + 1, "\n  \"synthetic_inputs_used\": true,");
        const std::string path = dir + "/synthetic_flag.json";
        CHECK_TRUE(writeText(path, text));
        TestFrameSequence sequence;
        CHECK_TRUE(!loadFixtureManifest(path, sequence, error));
    }

    // JSON report writing includes contract fields and escapes strings.
    {
        QualityReport report;
        report.device = {"SM-A556E", "35", "arm64-v8a", "Xclipse", "1.3.0"};
        report.source.provenance = "RealCachedAnime";
        report.source.package = "com.minhmc2077.aniclijava";
        report.source.source_episode = "episode-19";
        report.source.source_path = "/data/user/0/pkg/cache/media";
        report.source.width = 960;
        report.source.height = 540;
        report.source.pixel_format = "yuv420p";
        report.source.source_bytes = 1234;
        report.frame_count = 100;
        report.cases.push_back(makeCase("corpus_provenance"));
        report.cases.back().passed = true;
        report.passed_cases = 1;
        report.performance_60.target_fps = 60.0;
        report.performance_60.achieved_fps = 60.0;
        report.result = "PASS";
        const std::string path = dir + "/report.json";
        CHECK_TRUE(writeQualityReport(path, report, error));
        std::ifstream in(path);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        const std::string json = buffer.str();
        CHECK_TRUE(json.find("\"schema_version\"") != std::string::npos);
        CHECK_TRUE(json.find("\"provenance\":\"RealCachedAnime\"") != std::string::npos);
        CHECK_TRUE(json.find("\"synthetic_inputs_used\": false") != std::string::npos);
        CHECK_TRUE(json.find("\"result\": \"PASS\"") != std::string::npos);
        CHECK_TRUE(json.find("\"target_60\"") != std::string::npos);
        CHECK_TRUE(reportExitCode(true, true, report) == 0);
        report.failed_checks.push_back("motion_quality");
        CHECK_TRUE(reportExitCode(true, true, report) == 1);
        CHECK_TRUE(reportExitCode(false, true, report) == 2);
        CHECK_TRUE(reportExitCode(true, false, report) == 3);
    }

    return failuresRef() - start_failures;
}

}  // namespace anicli::fg::tests
