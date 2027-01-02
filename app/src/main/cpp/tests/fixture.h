#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace anicli::fg::tests {

struct FixtureFrame {
    std::string path;
    int64_t pts_ns = 0;
    bool real = true;
};

struct FixtureSegment {
    int start = 0;
    int end = 0;
    std::string label;
};

struct TestFrameSequence {
    std::string package;
    std::string source_episode;
    std::string source_path;
    std::string provenance;
    std::string pixel_format = "rgba";
    uint64_t source_bytes = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    double source_fps = 24.0;
    std::vector<FixtureFrame> frames;
    std::vector<FixtureSegment> segments;
};

struct FixtureValidation {
    bool valid = false;
    std::string error;
    int cut_count = 0;
    int segment_count = 0;
};

bool loadFixtureManifest(const std::string& manifest_path, TestFrameSequence& out,
                         std::string& error);
FixtureValidation validateFixture(const TestFrameSequence& sequence);
bool loadFrameRgba(const TestFrameSequence& sequence, const FixtureFrame& frame,
                   const std::string& manifest_path, std::vector<uint8_t>& rgba,
                   std::string& error);
std::string joinPath(const std::string& base_file_path, const std::string& relative);

}  // namespace anicli::fg::tests
