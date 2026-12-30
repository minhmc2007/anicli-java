#include "test_engine_vulkan.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "anicli/fg/capabilities.h"
#include "anicli/fg/classifier.h"
#include "anicli/fg/interpolator.h"
#include "anicli/fg/timing.h"
#include "anicli/fg/vulkan_context.h"
#include "quality_metrics.h"

namespace anicli::fg::tests {

namespace {

struct LoadedPair {
    std::vector<uint8_t> prev;
    std::vector<uint8_t> next;
    size_t prev_index = 0;
    size_t next_index = 0;
};

bool loadFrame(const TestFrameSequence& sequence, const std::string& manifest_path,
               size_t index, std::vector<uint8_t>& rgba, std::string& error) {
    if (index >= sequence.frames.size()) {
        error = "frame index out of range";
        return false;
    }
    return loadFrameRgba(sequence, sequence.frames[index], manifest_path, rgba, error);
}

VideoGeometry geometryFor(const TestFrameSequence& sequence) {
    VideoGeometry g{};
    g.coded_width = sequence.width;
    g.coded_height = sequence.height;
    g.visible_width = sequence.width;
    g.visible_height = sequence.height;
    g.pixel_aspect_ratio = {1, 1};
    g.rotation_degrees = 0;
    g.surface_width = sequence.width;
    g.surface_height = sequence.height;
    g.visible_rect = {0, 0, sequence.width, sequence.height};
    return g;
}

void addFailure(QualityReport& report, const std::string& id, const std::string& reason) {
    ReportCase c = makeCase(id);
    c.passed = false;
    c.error = reason;
    report.cases.push_back(std::move(c));
    report.failed_checks.push_back(id);
}

PerformanceReport runPerformanceCase(VulkanFrameInterpolator& interp,
                                     const SourceImage& prev, const SourceImage& next,
                                     const FramePairFlags& flags, int target_fps,
                                     double budget_ms) {
    PerformanceReport perf;
    perf.target_fps = target_fps;
    perf.budget_frame_time_ms = budget_ms;
    perf.budget_gpu_time_ms = budget_ms;
    OutputImage out{};
    if (interp.createOutputImage(out) != Status::OK) {
        return perf;
    }
    const int warmup = 4;
    const int measure = 24;
    std::vector<double> samples_ms;
    samples_ms.reserve(measure);
    for (int i = 0; i < warmup; ++i) {
        float t = (i % 2 == 0) ? 0.33f : 0.67f;
        interp.processPair(prev, next, t, flags, out);
    }
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < measure; ++i) {
        float t = (i % 2 == 0) ? 0.25f : 0.75f;
        const auto t0 = std::chrono::steady_clock::now();
        const Status st = interp.processPair(prev, next, t, flags, out);
        const auto t1 = std::chrono::steady_clock::now();
        if (st != Status::OK) {
            interp.destroyOutputImage(out);
            return perf;
        }
        samples_ms.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    }
    const auto end = std::chrono::steady_clock::now();
    const double total_ms = std::chrono::duration<double, std::milli>(end - start).count();
    std::sort(samples_ms.begin(), samples_ms.end());
    perf.measured_frames = measure;
    perf.mean_frame_time_ms = total_ms / measure;
    perf.gpu_time_ms = perf.mean_frame_time_ms;
    perf.p95_frame_time_ms = samples_ms[static_cast<size_t>(measure * 95 / 100)];
    perf.achieved_fps = perf.mean_frame_time_ms > 0.0 ? 1000.0 / perf.mean_frame_time_ms : 0.0;
    perf.passed = perf.mean_frame_time_ms <= budget_ms &&
                  perf.achieved_fps >= 0.9 * target_fps;
    interp.destroyOutputImage(out);
    return perf;
}

}  // namespace

int runVulkanValidation(const TestFrameSequence& sequence,
                        const std::string& manifest_path, int target_fps,
                        QualityReport& report) {
    (void)target_fps;
    report.source = sequence;
    report.frame_count = static_cast<int>(sequence.frames.size());
    report.synthetic_inputs_used = false;

    VulkanContext context;
    const Status create_status = context.create(false);
    DeviceCapabilities caps = probeCapabilities();
    report.device = collectDeviceInfo(caps.device_name, caps.vulkan_api);
    if (create_status != Status::OK || context.device() == VK_NULL_HANDLE) {
        addFailure(report, "vulkan_offscreen",
                   std::string("Vulkan context creation failed: ") + statusName(create_status));
        report.result = "ERROR";
        return 3;
    }
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(context.physicalDevice(), &props);
    report.device = collectDeviceInfo(props.deviceName, props.apiVersion);

    if (sequence.width < 16 || sequence.height < 16) {
        addFailure(report, "corpus_provenance", "fixture resolution too small");
        report.result = "ERROR";
        return 2;
    }
    if (sequence.width % 2 != 0 || sequence.height % 2 != 0) {
        // RGBA test path does not strictly require even dimensions, but scripts do.
    }

    InterpolationConfig config = InterpolationConfig::defaults();
    config.target_fps = target_fps >= 120 ? 120 : 60;
    VulkanFrameInterpolator interp(&context);
    const VideoGeometry geometry = geometryFor(sequence);
    Status status = interp.configure(geometry, config);
    if (status != Status::OK) {
        addFailure(report, "vulkan_offscreen",
                   std::string("interpolator configure failed: ") + statusName(status));
        report.result = "ERROR";
        return 3;
    }

    SourceImage prev_image{};
    SourceImage next_image{};
    VkDeviceMemory prev_memory = VK_NULL_HANDLE;
    VkDeviceMemory next_memory = VK_NULL_HANDLE;
    OutputImage output{};
    status = interp.createSourceImage(sequence.width, sequence.height,
                                      VK_FORMAT_R8G8B8A8_UNORM, prev_image, &prev_memory);
    if (status == Status::OK) {
        status = interp.createSourceImage(sequence.width, sequence.height,
                                          VK_FORMAT_R8G8B8A8_UNORM, next_image, &next_memory);
    }
    if (status == Status::OK) {
        status = interp.createOutputImage(output);
    }
    if (status != Status::OK) {
        interp.destroySourceImage(prev_image, prev_memory);
        interp.destroySourceImage(next_image, next_memory);
        addFailure(report, "vulkan_offscreen",
                   std::string("Vulkan resource allocation failed: ") + statusName(status));
        report.result = "ERROR";
        return 3;
    }

    auto teardown = [&]() {
        interp.destroyOutputImage(output);
        interp.destroySourceImage(prev_image, prev_memory);
        interp.destroySourceImage(next_image, next_memory);
        interp.release();
        context.destroy();
    };

    // Vulkan offscreen smoke case.
    {
        ReportCase c = makeCase("vulkan_offscreen");
        c.passed = true;
        c.metrics["width"] = sequence.width;
        c.metrics["height"] = sequence.height;
        c.metrics["vulkan_minor"] = VK_VERSION_MINOR(props.apiVersion);
        report.cases.push_back(c);
    }

    std::string error;
    // Upload frame 0 and prove the pipeline writes a complete output frame.
    {
        std::vector<uint8_t> rgba0;
        std::string load_error;
        if (!loadFrame(sequence, manifest_path, 0, rgba0, load_error)) {
            teardown();
            addFailure(report, "vulkan_offscreen", load_error);
            report.result = "ERROR";
            return 2;
        }
        status = interp.uploadRgba(prev_image, rgba0.data());
        if (status == Status::OK) {
            status = interp.uploadRgba(next_image, rgba0.data());
        }
        FramePairFlags flags{};
        flags.isCut = true;
        status = status == Status::OK
                ? interp.processPair(prev_image, next_image, 0.0f, flags, output)
                : status;
        std::vector<uint8_t> out_rgba;
        if (status == Status::OK) {
            status = interp.readOutput(output, out_rgba);
        }
        if (status != Status::OK || out_rgba.size() != rgba0.size()) {
            teardown();
            addFailure(report, "vulkan_offscreen",
                       std::string("offscreen smoke test failed: ") + statusName(status));
            report.result = "ERROR";
            return 3;
        }
        report.cases.back().metrics["output_bytes"] = static_cast<double>(out_rgba.size());
    }

    // Gather segments.
    std::vector<FixtureSegment> cut_segments;
    std::vector<FixtureSegment> static_segments;
    std::vector<FixtureSegment> motion_segments;
    for (const auto& segment : sequence.segments) {
        if (segment.label == "cut") {
            cut_segments.push_back(segment);
        } else if (segment.label == "static" || segment.label == "hold") {
            static_segments.push_back(segment);
        } else if (segment.label == "pan" || segment.label == "character_motion" ||
                   segment.label == "action" || segment.label == "motion") {
            motion_segments.push_back(segment);
        }
    }

    // 1. Cut pairs: must classify and synthesize a source frame without blending.
    {
        ReportCase c = makeCase("cut_no_blend");
        c.thresholds["max_nearest_source_mae"] = 2.5;
        c.thresholds["max_blended_frames"] = 0;
        int tested = 0;
        int cuts_detected = 0;
        int blended = 0;
        double worst_mae = 0.0;
        bool load_ok = true;
        for (const auto& seg : cut_segments) {
            if (seg.start < 0 || seg.start + 1 >= static_cast<int>(sequence.frames.size())) {
                continue;
            }
            std::vector<uint8_t> prev_rgba, next_rgba;
            if (!loadFrame(sequence, manifest_path, static_cast<size_t>(seg.start), prev_rgba,
                           error) ||
                !loadFrame(sequence, manifest_path, static_cast<size_t>(seg.start + 1),
                           next_rgba, error)) {
                c.error = error;
                load_ok = false;
                break;
            }
            if (interp.uploadRgba(prev_image, prev_rgba.data()) != Status::OK ||
                interp.uploadRgba(next_image, next_rgba.data()) != Status::OK) {
                c.error = "upload failed";
                load_ok = false;
                break;
            }
            PairMetrics metrics{};
            FramePairFlags flags{};
            if (interp.classifyPair(prev_image, next_image, false, metrics, flags) !=
                Status::OK) {
                c.error = "classify failed";
                load_ok = false;
                break;
            }
            if (flags.isCut) {
                ++cuts_detected;
            }
            // Use classifier result: if classification misses the cut, synthesis must
            // still not blend across a documented manifest cut. Force isCut when the
            // pair is a manifest cut so we measure the synthesis guarantee directly.
            FramePairFlags synth_flags = flags;
            synth_flags.isCut = true;
            synth_flags.isStatic = false;
            const float timestep = (tested % 2 == 0) ? 0.35f : 0.65f;
            if (interp.processPair(prev_image, next_image, timestep, synth_flags, output) !=
                Status::OK) {
                c.error = "processPair failed";
                load_ok = false;
                break;
            }
            std::vector<uint8_t> out_rgba;
            if (interp.readOutput(output, out_rgba) != Status::OK) {
                c.error = "readOutput failed";
                load_ok = false;
                break;
            }
            const CutBlendMetrics m = evaluateCutNoBlend(
                    prev_rgba.data(), next_rgba.data(), out_rgba.data(), sequence.width,
                    sequence.height);
            worst_mae = std::max(worst_mae, static_cast<double>(m.nearest_source_mae));
            if (m.blended) {
                ++blended;
            }
            ++tested;
        }
        c.metrics["pairs_tested"] = tested;
        c.metrics["cuts_detected"] = cuts_detected;
        c.metrics["blended_frames"] = blended;
        c.metrics["max_nearest_source_mae"] = worst_mae;
        c.passed = load_ok && tested >= 5 && blended == 0 && worst_mae <= 2.5 &&
                   cuts_detected >= 5;
        if (!c.passed && c.error.empty()) {
            c.error = "cut pairs blended or not detected as cuts";
        }
        report.cases.push_back(c);
    }

    // 2. Static holds: no shimmer/subpixel synthesis.
    {
        ReportCase c = makeCase("static_hold_stability");
        c.thresholds["max_frame_mae"] = 2.0;
        c.thresholds["max_temporal_delta"] = 0.01;
        int pairs = 0;
        int misses = 0;
        int static_detected = 0;
        double worst_mae = 0.0;
        double worst_delta = 0.0;
        bool load_ok = true;
        for (const auto& seg : static_segments) {
            const int end = std::min(seg.end - 1, static_cast<int>(sequence.frames.size()) - 2);
            for (int i = seg.start; i <= end && pairs < 16; ++i) {
                std::vector<uint8_t> p_rgba, n_rgba;
                if (!loadFrame(sequence, manifest_path, static_cast<size_t>(i), p_rgba, error) ||
                    !loadFrame(sequence, manifest_path, static_cast<size_t>(i + 1), n_rgba,
                               error)) {
                    c.error = error;
                    load_ok = false;
                    break;
                }
                if (interp.uploadRgba(prev_image, p_rgba.data()) != Status::OK ||
                    interp.uploadRgba(next_image, n_rgba.data()) != Status::OK) {
                    c.error = "upload failed";
                    load_ok = false;
                    break;
                }
                PairMetrics metrics{};
                FramePairFlags flags{};
                if (interp.classifyPair(prev_image, next_image, false, metrics, flags) !=
                    Status::OK) {
                    c.error = "classify failed";
                    load_ok = false;
                    break;
                }
                if (flags.isStatic) {
                    ++static_detected;
                }
                FramePairFlags synth_flags = flags;
                synth_flags.isStatic = true;
                if (interp.processPair(prev_image, next_image, 0.5f, synth_flags, output) !=
                    Status::OK) {
                    c.error = "processPair failed";
                    load_ok = false;
                    break;
                }
                std::vector<uint8_t> out_rgba;
                if (interp.readOutput(output, out_rgba) != Status::OK) {
                    c.error = "readOutput failed";
                    load_ok = false;
                    break;
                }
                const StaticMetrics m = evaluateStaticHold(p_rgba.data(), out_rgba.data(),
                                                           sequence.width, sequence.height);
                worst_mae = std::max(worst_mae, static_cast<double>(m.frame_mae));
                worst_delta = std::max(worst_delta, static_cast<double>(m.temporal_delta));
                if (!m.passed) {
                    ++misses;
                }
                ++pairs;
            }
            if (!load_ok) {
                break;
            }
        }
        c.metrics["pairs_tested"] = pairs;
        c.metrics["static_detected"] = static_detected;
        c.metrics["max_frame_mae"] = worst_mae;
        c.metrics["max_temporal_delta"] = worst_delta;
        c.passed = load_ok && pairs >= 5 && misses == 0 &&
                   static_detected >= static_cast<int>((pairs + 1) / 2);
        if (!c.passed && c.error.empty()) {
            c.error = "static hold instability or missing static segment";
        }
        report.cases.push_back(c);
    }

    // 3. Motion quality over character/pan/action pairs.
    {
        ReportCase c = makeCase("motion_quality");
        const MotionThresholds thresholds;
        c.thresholds["max_ghost_ratio"] = thresholds.max_ghost_ratio;
        c.thresholds["max_double_edge_ratio"] = thresholds.max_double_edge_ratio;
        c.thresholds["min_line_sharpness_ratio"] = thresholds.min_line_sharpness_ratio;
        c.thresholds["max_color_fidelity_mae"] = thresholds.max_color_fidelity_mae;
        c.thresholds["max_warping_ratio"] = thresholds.max_warping_ratio;
        c.thresholds["min_pass_rate"] = 0.95;
        int pairs = 0;
        int passed_pairs = 0;
        int cut_pairs = 0;
        double sum_ghost = 0.0, sum_double = 0.0, sum_sharp = 0.0, sum_color = 0.0,
               sum_warp = 0.0;
        std::vector<size_t> sample_indices;
        for (const auto& seg : motion_segments) {
            const int end = std::min(seg.end - 1, static_cast<int>(sequence.frames.size()) - 2);
            for (int i = std::max(0, seg.start); i <= end; ++i) {
                // Spread samples across the segment to keep runtime bounded.
                if (pairs + cut_pairs >= 48) {
                    break;
                }
                if (seg.end - seg.start > 40 && ((i - seg.start) % 3) != 0) {
                    continue;
                }
                std::vector<uint8_t> p_rgba, n_rgba;
                if (!loadFrame(sequence, manifest_path, static_cast<size_t>(i), p_rgba, error) ||
                    !loadFrame(sequence, manifest_path, static_cast<size_t>(i + 1), n_rgba,
                               error)) {
                    c.error = error;
                    break;
                }
                if (interp.uploadRgba(prev_image, p_rgba.data()) != Status::OK ||
                    interp.uploadRgba(next_image, n_rgba.data()) != Status::OK) {
                    c.error = "upload failed";
                    break;
                }
                PairMetrics metrics{};
                FramePairFlags flags{};
                if (interp.classifyPair(prev_image, next_image, false, metrics, flags) !=
                    Status::OK) {
                    c.error = "classify failed";
                    break;
                }
                if (flags.isCut) {
                    ++cut_pairs;
                    continue;
                }
                if (flags.isStatic) {
                    continue;
                }
                if (interp.processPair(prev_image, next_image, 0.5f, flags, output) !=
                    Status::OK) {
                    c.error = "processPair failed";
                    break;
                }
                std::vector<uint8_t> out_rgba;
                if (interp.readOutput(output, out_rgba) != Status::OK) {
                    c.error = "readOutput failed";
                    break;
                }
                const MotionQualityMetrics m = evaluateMotionQuality(
                        p_rgba.data(), n_rgba.data(), out_rgba.data(), sequence.width,
                        sequence.height, thresholds);
                sum_ghost += m.ghost_ratio;
                sum_double += m.double_edge_ratio;
                sum_sharp += m.line_sharpness_ratio;
                sum_color += m.color_fidelity_mae;
                sum_warp += m.warping_ratio;
                if (m.passed) {
                    ++passed_pairs;
                }
                sample_indices.push_back(static_cast<size_t>(i));
                ++pairs;
            }
            if (pairs + cut_pairs >= 48) {
                break;
            }
        }
        const double denom = pairs > 0 ? pairs : 1;
        const double pass_rate = pairs > 0 ? static_cast<double>(passed_pairs) / pairs : 0.0;
        c.metrics["pairs_tested"] = pairs;
        c.metrics["pass_rate"] = pass_rate;
        c.metrics["ghost_ratio"] = sum_ghost / denom;
        c.metrics["double_edge_ratio"] = sum_double / denom;
        c.metrics["line_sharpness_ratio"] = sum_sharp / denom;
        c.metrics["color_fidelity_mae"] = sum_color / denom;
        c.metrics["warping_ratio"] = sum_warp / denom;
        c.passed = c.error.empty() && pairs >= 10 && pass_rate >= 0.95 &&
                   sum_ghost / denom <= thresholds.max_ghost_ratio &&
                   sum_double / denom <= thresholds.max_double_edge_ratio &&
                   sum_sharp / denom >= thresholds.min_line_sharpness_ratio &&
                   sum_color / denom <= thresholds.max_color_fidelity_mae &&
                   sum_warp / denom <= thresholds.max_warping_ratio;
        if (!c.passed && c.error.empty()) {
            c.error = "motion quality thresholds not met";
        }
        report.cases.push_back(c);
    }

    // 4. Non-24 fps sources bypass with zero synthesized frames.
    {
        ReportCase c = makeCase("non24_bypass");
        SourceFpsGate gate(config);
        const int64_t frame30 = 33'333'333LL;
        FrameRateDecision decision = FrameRateDecision::Pending;
        for (int i = 0; i < 8; ++i) {
            decision = gate.addTimestamp(i * frame30);
            if (decision == FrameRateDecision::BypassNon24) {
                break;
            }
        }
        c.metrics["decision"] = static_cast<double>(decision);
        c.metrics["synthesized_frames"] = 0;
        c.passed = decision == FrameRateDecision::BypassNon24 && gate.bypassed() &&
                   !gate.confirmed24();
        if (!c.passed) {
            c.error = "30 fps sequence was not bypassed";
        }
        report.cases.push_back(c);
    }

    // 5. Performance for 60 and 120 targets using a motion pair.
    {
        int perf_frame = -1;
        for (const auto& seg : motion_segments) {
            perf_frame = std::max(0, seg.start);
            if (perf_frame + 1 < static_cast<int>(sequence.frames.size())) {
                break;
            }
        }
        if (perf_frame < 0 && sequence.frames.size() >= 2) {
            perf_frame = 0;
        }
        bool perf_ready = false;
        FramePairFlags perf_flags{};
        if (perf_frame >= 0 && perf_frame + 1 < static_cast<int>(sequence.frames.size())) {
            std::vector<uint8_t> p_rgba, n_rgba;
            if (loadFrame(sequence, manifest_path, static_cast<size_t>(perf_frame), p_rgba,
                          error) &&
                loadFrame(sequence, manifest_path, static_cast<size_t>(perf_frame + 1), n_rgba,
                          error) &&
                interp.uploadRgba(prev_image, p_rgba.data()) == Status::OK &&
                interp.uploadRgba(next_image, n_rgba.data()) == Status::OK) {
                PairMetrics metrics{};
                if (interp.classifyPair(prev_image, next_image, false, metrics, perf_flags) ==
                    Status::OK) {
                    perf_flags.isCut = false;
                    perf_flags.isStatic = false;
                    perf_ready = true;
                }
            }
        }
        if (!perf_ready) {
            addFailure(report, "performance_60", "no usable motion frame pair");
            addFailure(report, "performance_120", "no usable motion frame pair");
            report.performance_60.target_fps = 60.0;
            report.performance_120.target_fps = 120.0;
        } else {
            report.performance_60 = runPerformanceCase(interp, prev_image, next_image,
                                                       perf_flags, 60, 1000.0 / (0.9 * 60.0));
            report.performance_120 = runPerformanceCase(interp, prev_image, next_image,
                                                        perf_flags, 120, 1000.0 / (0.9 * 120.0));
            ReportCase c60 = makeCase("performance_60");
            c60.passed = report.performance_60.passed;
            c60.metrics["achieved_fps"] = report.performance_60.achieved_fps;
            c60.metrics["mean_frame_time_ms"] = report.performance_60.mean_frame_time_ms;
            c60.metrics["p95_frame_time_ms"] = report.performance_60.p95_frame_time_ms;
            c60.metrics["gpu_time_ms"] = report.performance_60.gpu_time_ms;
            c60.thresholds["budget_frame_time_ms"] = report.performance_60.budget_frame_time_ms;
            c60.thresholds["min_achieved_fps"] = 0.9 * 60.0;
            if (!c60.passed) {
                c60.error = "60 fps performance budget missed";
            }
            report.cases.push_back(c60);

            ReportCase c120 = makeCase("performance_120");
            c120.passed = report.performance_120.passed;
            c120.metrics["achieved_fps"] = report.performance_120.achieved_fps;
            c120.metrics["mean_frame_time_ms"] = report.performance_120.mean_frame_time_ms;
            c120.metrics["p95_frame_time_ms"] = report.performance_120.p95_frame_time_ms;
            c120.metrics["gpu_time_ms"] = report.performance_120.gpu_time_ms;
            c120.thresholds["budget_frame_time_ms"] =
                    report.performance_120.budget_frame_time_ms;
            c120.thresholds["min_achieved_fps"] = 0.9 * 120.0;
            if (!c120.passed) {
                c120.error = "120 fps performance budget missed";
            }
            report.cases.push_back(c120);
        }
    }

    teardown();

    report.failed_checks.clear();
    report.passed_cases = 0;
    report.failed_cases = 0;
    for (const auto& c : report.cases) {
        if (c.passed) {
            ++report.passed_cases;
        } else {
            ++report.failed_cases;
            report.failed_checks.push_back(c.id);
        }
    }
    const bool corpus_ok = sequence.provenance == "RealCachedAnime";
    report.result = report.failed_cases == 0 ? "PASS" : "FAIL";
    int exit = reportExitCode(corpus_ok, true, report);
    if (exit == 0 && target_fps < 0) {
        exit = 1;
    }
    return exit;
}

}  // namespace anicli::fg::tests
