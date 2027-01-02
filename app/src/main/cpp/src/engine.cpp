#include "anicli/fg/engine.h"

#include <android/hardware_buffer.h>
#include <android/native_window.h>

#include <algorithm>
#include <cstring>
#include <mutex>

#include "anicli/fg/capabilities.h"
#include "anicli/fg/frame_input.h"
#include "anicli/fg/interpolator.h"
#include "anicli/fg/output_swapchain.h"
#include "anicli/fg/timing.h"
#include "anicli/fg/vulkan_context.h"

namespace anicli::fg {

namespace {

constexpr uint32_t kRingSize = 2;

struct RingSlot {
    bool valid = false;
    ImportedFrame frame{};
    int64_t pts_ns = 0;
    int64_t release_ns = 0;
    uint64_t sequence = 0;
};

}  // namespace

bool isAllowedPlaybackTransition(PlaybackState from, PlaybackState to) {
    if (from == to) {
        return true;
    }
    switch (from) {
        case PlaybackState::Idle:
            return to == PlaybackState::Initializing || to == PlaybackState::Released;
        case PlaybackState::Initializing:
            return to == PlaybackState::WaitingForFrames || to == PlaybackState::Failed ||
                   to == PlaybackState::Bypassed || to == PlaybackState::Released ||
                   to == PlaybackState::Idle;
        case PlaybackState::WaitingForFrames:
            return to == PlaybackState::Streaming || to == PlaybackState::Paused ||
                   to == PlaybackState::Bypassed || to == PlaybackState::Failed ||
                   to == PlaybackState::Released || to == PlaybackState::Idle;
        case PlaybackState::Streaming:
            return to == PlaybackState::Paused || to == PlaybackState::Bypassed ||
                   to == PlaybackState::Failed || to == PlaybackState::Released ||
                   to == PlaybackState::WaitingForFrames || to == PlaybackState::Idle;
        case PlaybackState::Paused:
            return to == PlaybackState::Streaming || to == PlaybackState::WaitingForFrames ||
                   to == PlaybackState::Bypassed || to == PlaybackState::Failed ||
                   to == PlaybackState::Released || to == PlaybackState::Idle;
        case PlaybackState::Bypassed:
            return to == PlaybackState::Released || to == PlaybackState::Idle;
        case PlaybackState::Failed:
            return to == PlaybackState::Released || to == PlaybackState::Idle;
        case PlaybackState::Released:
            return to == PlaybackState::Idle;
    }
    return false;
}

void resetPlaybackSession(PlaybackSession& session, const VideoGeometry& geometry,
                          const InterpolationConfig& config) {
    session.geometry = geometry;
    session.config = config;
    session.motion = MotionField{};
    session.pair = FramePair{};
    session.source_fps_estimate = 0.0f;
    session.last_presentation_ns = 0;
}

void resetPlaybackSessionTimeline(PlaybackSession& session) {
    session.motion = MotionField{};
    session.pair = FramePair{};
    session.source_fps_estimate = 0.0f;
    session.last_presentation_ns = 0;
}

class VulkanFrameGenEngine final : public FrameGenEngine {
public:
    ~VulkanFrameGenEngine() override { release(); }

    Status initialize(const OutputSurface& surface,
                      const InterpolationConfig& config) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != PlaybackState::Idle) {
            return Status::ERR_INVALID_STATE;
        }
        state_ = PlaybackState::Initializing;
        config_ = config;
        if (config_.target_fps != 120) {
            config_.target_fps = 60;
        }
        if (surface.window == nullptr) {
            state_ = PlaybackState::Failed;
            return Status::ERR_VULKAN_UNAVAILABLE;
        }
        window_ = surface.window;
        ANativeWindow_acquire(window_);
        surface_width_ = surface.width;
        surface_height_ = surface.height;
        if (surface_width_ == 0 || surface_height_ == 0) {
            state_ = PlaybackState::Failed;
            return Status::BYPASS_GEOMETRY;
        }

        const DeviceCapabilities caps = probeCapabilities();
        if (!caps.supported) {
            state_ = PlaybackState::Bypassed;
            return Status::ERR_VULKAN_UNAVAILABLE;
        }
        Status status = context_.create(true);
        if (status != Status::OK) {
            state_ = PlaybackState::Failed;
            return status;
        }
        status = swapchain_.initialize(&context_, window_, surface_width_, surface_height_);
        if (status != Status::OK) {
            context_.destroy();
            state_ = PlaybackState::Failed;
            return status;
        }
        surface_width_ = swapchain_.width();
        surface_height_ = swapchain_.height();
        status = importer_.initialize(&context_);
        if (status != Status::OK) {
            swapchain_.shutdown();
            context_.destroy();
            state_ = PlaybackState::Failed;
            return status;
        }

        geometry_ = VideoGeometry{};
        geometry_.coded_width = surface_width_;
        geometry_.coded_height = surface_height_;
        geometry_.visible_width = surface_width_;
        geometry_.visible_height = surface_height_;
        geometry_.surface_width = surface_width_;
        geometry_.surface_height = surface_height_;
        geometry_.pixel_aspect_ratio = {1, 1};
        geometry_.rotation_degrees = 0;
        geometry_.visible_rect = {0, 0, surface_width_, surface_height_};

        interpolator_ = std::make_unique<VulkanFrameInterpolator>(&context_);
        status = interpolator_->configure(geometry_, config_);
        if (status != Status::OK) {
            importer_.shutdown();
            swapchain_.shutdown();
            context_.destroy();
            state_ = PlaybackState::Failed;
            return status;
        }

        width_ = geometry_.coded_width;
        height_ = geometry_.coded_height;
        geometry_explicit_ = false;
        observed_width_ = 0;
        observed_height_ = 0;
        gate_.setConfig(config_);
        resetPlaybackSession(session_, geometry_, config_);
        state_ = PlaybackState::WaitingForFrames;
        return Status::OK;
    }

    Status setGeometry(const VideoGeometry& geometry) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!geometry.valid()) {
            if (state_ != PlaybackState::Released) {
                state_ = PlaybackState::Bypassed;
            }
            return Status::BYPASS_GEOMETRY;
        }
        if (state_ == PlaybackState::Released || state_ == PlaybackState::Failed) {
            return Status::ERR_INVALID_STATE;
        }
        VideoGeometry normalized = geometry;
        if (normalized.visible_width == 0) {
            normalized.visible_width = normalized.coded_width;
        }
        if (normalized.visible_height == 0) {
            normalized.visible_height = normalized.coded_height;
        }
        const bool caller_supplied_coded =
                normalized.coded_width != normalized.visible_width ||
                normalized.coded_height != normalized.visible_height;
        if (!caller_supplied_coded && observed_width_ >= normalized.visible_width &&
            observed_height_ >= normalized.visible_height &&
            observed_width_ - normalized.visible_width <= 64u &&
            observed_height_ - normalized.visible_height <= 64u) {
            // Decoder output buffers include row/column padding (for example 1080 -> 1088).
            normalized.coded_width = observed_width_;
            normalized.coded_height = observed_height_;
        }
        if (normalized.visible_rect.width == 0 || normalized.visible_rect.height == 0 ||
            !caller_supplied_coded) {
            normalized.visible_rect = {0, 0, normalized.visible_width,
                                       normalized.visible_height};
        }
        if (normalized.coded_width == geometry_.coded_width &&
            normalized.coded_height == geometry_.coded_height &&
            normalized.visible_width == geometry_.visible_width &&
            normalized.visible_height == geometry_.visible_height &&
            normalized.rotation_degrees == geometry_.rotation_degrees &&
            normalized.surface_width == geometry_.surface_width &&
            normalized.surface_height == geometry_.surface_height) {
            geometry_explicit_ = true;
            return Status::OK;
        }
        geometry_explicit_ = true;
        return applyGeometryLocked(normalized, true);
    }

    Status setSurfaceSize(uint32_t width, uint32_t height) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (width == 0 || height == 0) {
            return Status::ERR_INVALID_ARGUMENT;
        }
        if (state_ == PlaybackState::Released || state_ == PlaybackState::Failed) {
            return Status::ERR_INVALID_STATE;
        }
        if (surface_width_ == width && surface_height_ == height &&
            swapchain_.width() == width && swapchain_.height() == height) {
            return Status::OK;
        }
        waitForGpuLocked();
        Status status = swapchain_.recreate(width, height);
        if (status != Status::OK) {
            state_ = PlaybackState::Failed;
            return status;
        }
        surface_width_ = swapchain_.width();
        surface_height_ = swapchain_.height();
        geometry_.surface_width = surface_width_;
        geometry_.surface_height = surface_height_;
        return Status::OK;
    }
    Status setTargetFps(int fps) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == PlaybackState::Released) {
            return Status::ERR_INVALID_STATE;
        }
        config_.target_fps = fps >= 120 ? 120 : 60;
        session_.config = config_;
        return Status::OK;
    }

    SubmitResult submitFrame(const SourceBuffer& buffer, const FrameTiming& timing) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == PlaybackState::Released || state_ == PlaybackState::Failed ||
            state_ == PlaybackState::Bypassed || state_ == PlaybackState::Idle ||
            state_ == PlaybackState::Initializing) {
            releaseRawBuffer(buffer.buffer);
            return SubmitResult::UnsupportedInput;
        }
        if (buffer.buffer == nullptr || timing.presentationTimeNs <= 0) {
            releaseRawBuffer(buffer.buffer);
            return SubmitResult::DroppedStale;
        }
        if (timing.sequence != 0 && !acceptSequence(timing.sequence, last_sequence_)) {
            releaseRawBuffer(buffer.buffer);
            return SubmitResult::DroppedStale;
        }
        if (buffer.width == 0 || buffer.height == 0) {
            releaseRawBuffer(buffer.buffer);
            return SubmitResult::UnsupportedInput;
        }
        observed_width_ = buffer.width;
        observed_height_ = buffer.height;
        if (buffer.width != width_ || buffer.height != height_) {
            const Status geometry_status =
                    ensureBufferGeometryLocked(buffer.width, buffer.height);
            if (geometry_status != Status::OK) {
                releaseRawBuffer(buffer.buffer);
                return SubmitResult::UnsupportedInput;
            }
        }

        const FrameRateDecision decision = gate_.addTimestamp(timing.presentationTimeNs);
        if (decision == FrameRateDecision::BypassNon24) {
            releaseRawBuffer(buffer.buffer);
            clearRingLocked();
            state_ = PlaybackState::Bypassed;
            return SubmitResult::BypassNon24;
        }
        if (decision == FrameRateDecision::Discontinuity) {
            waitForGpuLocked();
            clearRingLocked();
            anchor_ = TimelineAnchor{};
            pair_classified_ = false;
        }

        ImportedFrame imported{};
        Status import_status = importer_.import(buffer.buffer, buffer.width, buffer.height,
                                                buffer.color_space, imported);
        if (import_status != Status::OK) {
            clearRingLocked();
            if (import_status == Status::BYPASS_UNSUPPORTED_FORMAT ||
                import_status == Status::BYPASS_GEOMETRY) {
                state_ = PlaybackState::Bypassed;
                return SubmitResult::UnsupportedInput;
            }
            state_ = PlaybackState::Failed;
            return SubmitResult::UnsupportedInput;
        }

        int64_t discontinuity_ns = 0;
        updateTimelineAnchor(anchor_, timing.presentationTimeNs, timing.releaseTimeNs,
                             &discontinuity_ns);
        if (discontinuity_ns < -kMaxDiscontinuityNs || discontinuity_ns > kMaxDiscontinuityNs) {
            pair_classified_ = false;
        }

        // Keep at most two source frames (prev, next); discard the oldest.
        if (slots_[1].valid) {
            releaseSlotLocked(slots_[0]);
            slots_[0] = slots_[1];
            slots_[1] = RingSlot{};
        } else if (slots_[0].valid) {
            // Move slot 0 to slot 1? We always keep oldest in slot 0 and newest in slot 1.
            // On the second frame slot 0 already holds the first frame.
        }
        RingSlot& dst = slots_[0].valid ? slots_[1] : slots_[0];
        dst.valid = true;
        dst.frame = imported;
        dst.pts_ns = timing.presentationTimeNs;
        dst.release_ns = timing.releaseTimeNs;
        dst.sequence = timing.sequence;
        pair_classified_ = false;
        session_.source_fps_estimate = gate_.estimate();
        session_.last_presentation_ns = timing.presentationTimeNs;
        if (state_ == PlaybackState::WaitingForFrames) {
            state_ = PlaybackState::Streaming;
        }
        return SubmitResult::Ok;
    }

    Status render(int64_t displayTimeNs) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == PlaybackState::Released || state_ == PlaybackState::Failed ||
            state_ == PlaybackState::Bypassed || state_ == PlaybackState::Initializing ||
            state_ == PlaybackState::Idle) {
            return Status::ERR_INVALID_STATE;
        }
        if (state_ == PlaybackState::Paused) {
            return Status::OK;
        }
        if (!slots_[0].valid || !slots_[1].valid) {
            if (!slots_[0].valid && !slots_[1].valid) {
                return Status::OK;
            }
            // Present the single available source frame without synthesizing motion.
            const RingSlot& only = slots_[1].valid ? slots_[1] : slots_[0];
            FramePairFlags flags{};
            flags.isCut = true;
            OutputImage out{};
            Status status = interpolator_->processPair(only.frame.image, only.frame.image, 0.0f,
                                                       flags, out);
            if (status != Status::OK) {
                return handleRenderError(status);
            }
            return presentLocked(out);
        }

        const RingSlot& prev = slots_[0];
        const RingSlot& next = slots_[1];
        const int64_t media_time = displayToMediaTime(anchor_, displayTimeNs);
        float timestep = 0.0f;
        if (next.pts_ns > prev.pts_ns) {
            const double t = static_cast<double>(media_time - prev.pts_ns) /
                             static_cast<double>(next.pts_ns - prev.pts_ns);
            timestep = static_cast<float>(std::clamp(t, 0.0, 1.0));
        }

        FramePairFlags& flags = last_flags_;
        if (!pair_classified_ || prev.sequence != classified_pair_sequence_) {
            PairMetrics metrics{};
            Status status = interpolator_->classifyPair(
                    prev.frame.image, next.frame.image, !anchor_.anchored, metrics, flags);
            if (status != Status::OK) {
                return handleRenderError(status);
            }
            pair_classified_ = true;
            classified_pair_sequence_ = prev.sequence;
            session_.pair.prev = nullptr;
            session_.pair.next = nullptr;
            updatePairFromClassification(session_.pair, flags);
            session_.pair.timestep = timestep;
        }
        if (flags.isCut) {
            timestep = timestep < 0.5f ? 0.0f : 1.0f;
        } else if (flags.isStatic) {
            timestep = 0.0f;
        }

        OutputImage out{};
        Status status = interpolator_->processPair(prev.frame.image, next.frame.image, timestep,
                                                   flags, out);
        if (status != Status::OK) {
            return handleRenderError(status);
        }
        session_.motion = interpolator_->motionField();
        session_.pair.timestep = timestep;
        return presentLocked(out);
    }

    void setPaused(bool paused) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == PlaybackState::Released || state_ == PlaybackState::Failed ||
            state_ == PlaybackState::Bypassed) {
            return;
        }
        if (paused) {
            if (state_ == PlaybackState::Streaming || state_ == PlaybackState::WaitingForFrames) {
                state_ = PlaybackState::Paused;
            }
        } else {
            if (state_ == PlaybackState::Paused) {
                waitForGpuLocked();
                clearRingLocked();
                anchor_ = TimelineAnchor{};
                gate_.reset();
                pair_classified_ = false;
                state_ = PlaybackState::WaitingForFrames;
            }
        }
    }

    void release() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == PlaybackState::Released) {
            return;
        }
        waitForGpuLocked();
        clearRingLocked();
        if (interpolator_ != nullptr) {
            interpolator_->release();
            interpolator_.reset();
        }
        importer_.shutdown();
        swapchain_.shutdown();
        context_.destroy();
        if (window_ != nullptr) {
            ANativeWindow_release(window_);
            window_ = nullptr;
        }
        state_ = PlaybackState::Released;
    }

private:
    static void releaseRawBuffer(AHardwareBuffer* buffer) {
        if (buffer != nullptr) {
            AHardwareBuffer_release(buffer);
        }
    }

    void waitForGpuLocked() {
        if (context_.device() != VK_NULL_HANDLE) {
            context_.waitIdle();
        }
    }

    void releaseSlotLocked(RingSlot& slot) {
        if (slot.valid) {
            importer_.release(slot.frame);
        }
        slot = RingSlot{};
    }

    void clearRingLocked() {
        for (auto& slot : slots_) {
            releaseSlotLocked(slot);
        }
    }

    Status applyGeometryLocked(const VideoGeometry& geometry, bool recreate_swapchain) {
        waitForGpuLocked();
        clearRingLocked();
        geometry_ = geometry;
        if (geometry_.visible_width == 0) {
            geometry_.visible_width = geometry_.coded_width;
        }
        if (geometry_.visible_height == 0) {
            geometry_.visible_height = geometry_.coded_height;
        }
        if (geometry_.surface_width == 0) {
            geometry_.surface_width =
                    surface_width_ != 0 ? surface_width_ : geometry_.coded_width;
        }
        if (geometry_.surface_height == 0) {
            geometry_.surface_height =
                    surface_height_ != 0 ? surface_height_ : geometry_.coded_height;
        }
        if (recreate_swapchain || geometry_.surface_width != surface_width_ ||
            geometry_.surface_height != surface_height_) {
            Status status = swapchain_.recreate(geometry_.surface_width,
                                                geometry_.surface_height);
            if (status != Status::OK) {
                state_ = PlaybackState::Failed;
                return status;
            }
            geometry_.surface_width = swapchain_.width();
            geometry_.surface_height = swapchain_.height();
            surface_width_ = geometry_.surface_width;
            surface_height_ = geometry_.surface_height;
        }
        width_ = geometry_.coded_width;
        height_ = geometry_.coded_height;
        if (interpolator_ != nullptr) {
            Status status = interpolator_->configure(geometry_, config_);
            if (status != Status::OK) {
                state_ = PlaybackState::Failed;
                return status;
            }
        }
        anchor_ = TimelineAnchor{};
        gate_.reset();
        resetPlaybackSession(session_, geometry_, config_);
        state_ = PlaybackState::WaitingForFrames;
        pair_classified_ = false;
        return Status::OK;
    }

    Status ensureBufferGeometryLocked(uint32_t buffer_width, uint32_t buffer_height) {
        if (buffer_width == 0 || buffer_height == 0) {
            return Status::BYPASS_GEOMETRY;
        }
        if (buffer_width == width_ && buffer_height == height_) {
            return Status::OK;
        }
        VideoGeometry updated = geometry_;
        const uint32_t visible_width =
                geometry_.visible_width != 0 ? geometry_.visible_width : width_;
        const uint32_t visible_height =
                geometry_.visible_height != 0 ? geometry_.visible_height : height_;
        if (!geometry_explicit_) {
            // The initial geometry came from the output view before the video size was known.
            updated.coded_width = buffer_width;
            updated.coded_height = buffer_height;
            updated.visible_width = buffer_width;
            updated.visible_height = buffer_height;
            updated.visible_rect = {0, 0, buffer_width, buffer_height};
        } else if (buffer_width >= visible_width && buffer_height >= visible_height) {
            // Accept decoder-aligned buffers and crop to the visible video rectangle.
            updated.coded_width = buffer_width;
            updated.coded_height = buffer_height;
            updated.visible_width = visible_width;
            updated.visible_height = visible_height;
            updated.visible_rect = {0, 0, visible_width, visible_height};
        } else {
            return Status::BYPASS_GEOMETRY;
        }
        return applyGeometryLocked(updated, false);
    }

    Status handleRenderError(Status status) {
        if (status == Status::BYPASS_UNSUPPORTED_FORMAT ||
            status == Status::BYPASS_GEOMETRY) {
            state_ = PlaybackState::Bypassed;
        } else if (status == Status::ERR_DEVICE_LOST) {
            state_ = PlaybackState::Failed;
        }
        return status;
    }

    Status presentLocked(const OutputImage& out) {
        Status status = swapchain_.present(out.image, out.width, out.height);
        if (status == Status::ERR_SURFACE_LOST) {
            status = swapchain_.recreate(surface_width_, surface_height_);
            if (status == Status::OK) {
                status = swapchain_.present(out.image, out.width, out.height);
            }
        }
        if (status != Status::OK) {
            state_ = PlaybackState::Failed;
        }
        return status;
    }

    std::mutex mutex_;
    PlaybackState state_ = PlaybackState::Idle;
    VulkanContext context_;
    OutputSwapchain swapchain_;
    HardwareBufferImporter importer_;
    std::unique_ptr<VulkanFrameInterpolator> interpolator_;
    ANativeWindow* window_ = nullptr;
    uint32_t surface_width_ = 0;
    uint32_t surface_height_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t observed_width_ = 0;
    uint32_t observed_height_ = 0;
    bool geometry_explicit_ = false;
    VideoGeometry geometry_{};
    InterpolationConfig config_{};
    PlaybackSession session_{};
    SourceFpsGate gate_{};
    TimelineAnchor anchor_{};
    RingSlot slots_[kRingSize]{};
    uint64_t last_sequence_ = 0;
    bool pair_classified_ = false;
    uint64_t classified_pair_sequence_ = 0;
    FramePairFlags last_flags_{};
};

std::unique_ptr<FrameGenEngine> createVulkanFrameGenEngine() {
    return std::make_unique<VulkanFrameGenEngine>();
}

}  // namespace anicli::fg
