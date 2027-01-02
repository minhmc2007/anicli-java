#pragma once

#include <cstdint>
#include <memory>

#include "anicli/fg/types.h"

namespace anicli::fg {

class FrameGenEngine {
public:
    virtual ~FrameGenEngine() = default;

    virtual Status initialize(const OutputSurface& surface,
                              const InterpolationConfig& config) = 0;
    virtual Status setGeometry(const VideoGeometry& geometry) = 0;
    virtual Status setSurfaceSize(uint32_t width, uint32_t height) = 0;
    virtual Status setTargetFps(int fps) = 0;
    virtual SubmitResult submitFrame(const SourceBuffer& buffer, const FrameTiming& timing) = 0;
    virtual Status render(int64_t displayTimeNs) = 0;
    virtual void setPaused(bool paused) = 0;
    virtual void release() = 0;
};

// PlaybackSession helpers shared by engine and unit tests.
bool isAllowedPlaybackTransition(PlaybackState from, PlaybackState to);
void resetPlaybackSession(PlaybackSession& session, const VideoGeometry& geometry,
                          const InterpolationConfig& config);
void resetPlaybackSessionTimeline(PlaybackSession& session);

// Production Vulkan engine. Returns nullptr only on allocation failure.
std::unique_ptr<FrameGenEngine> createVulkanFrameGenEngine();

}  // namespace anicli::fg
