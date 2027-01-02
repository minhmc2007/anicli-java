#pragma once

#include <cstdint>
#include <vector>

#include "anicli/fg/classifier.h"
#include "anicli/fg/types.h"
#include "anicli/fg/vulkan_context.h"

namespace anicli::fg {

// GPU-only core shared by the Android engine and offscreen validation tests.
class FrameInterpolator {
public:
    virtual ~FrameInterpolator() = default;

    // Inputs/output are Vulkan images with documented formats.
    virtual Status configure(const VideoGeometry& geometry,
                             const InterpolationConfig& config) = 0;
    virtual Status processPair(const SourceImage& prev, const SourceImage& next,
                               float timestep, const FramePairFlags& flags,
                               OutputImage& out) = 0;
    virtual Status release() = 0;
};

class VulkanFrameInterpolator final : public FrameInterpolator {
public:
    explicit VulkanFrameInterpolator(VulkanContext* context);
    ~VulkanFrameInterpolator() override;

    Status configure(const VideoGeometry& geometry,
                     const InterpolationConfig& config) override;
    Status processPair(const SourceImage& prev, const SourceImage& next,
                       float timestep, const FramePairFlags& flags,
                       OutputImage& out) override;
    Status release() override;

    // Classifies the pair on the GPU using the same preprocess/classify shaders as playback.
    Status classifyPair(const SourceImage& prev, const SourceImage& next,
                        bool temporal_reset, PairMetrics& metrics,
                        FramePairFlags& flags);
    Status preprocessPair(const SourceImage& prev, const SourceImage& next);

    // Offscreen helpers used by the real-frame validation executable.
    Status createSourceImage(uint32_t width, uint32_t height, VkFormat format,
                             SourceImage& out, VkDeviceMemory* out_memory);
    Status uploadRgba(const SourceImage& image, const uint8_t* rgba);
    Status createOutputImage(OutputImage& out);
    Status readOutput(const OutputImage& out, std::vector<uint8_t>& rgba);
    void destroySourceImage(SourceImage& image, VkDeviceMemory memory);
    void destroyOutputImage(OutputImage& image);

    const MotionField& motionField() const { return motion_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    const VideoGeometry& geometry() const { return geometry_; }
    const InterpolationConfig& config() const { return config_; }

private:
    struct Impl;

    VulkanContext* context_ = nullptr;
    Impl* impl_ = nullptr;
    VideoGeometry geometry_{};
    InterpolationConfig config_{};
    MotionField motion_{};
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t source_width_ = 0;
    uint32_t source_height_ = 0;
};

}  // namespace anicli::fg
