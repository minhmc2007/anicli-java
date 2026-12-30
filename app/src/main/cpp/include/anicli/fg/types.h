#pragma once

#include <cstdint>
#include <vulkan/vulkan.h>

#if defined(__ANDROID__)
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#else
struct AHardwareBuffer;
struct ANativeWindow;
#endif

namespace anicli::fg {

// Status codes shared by the native core and the JNI bridge.
enum class Status : int {
    OK = 0,
    BYPASS_NON_24_FPS = 1,
    BYPASS_UNSUPPORTED_FORMAT = 2,
    BYPASS_GEOMETRY = 3,
    ERR_VULKAN_UNAVAILABLE = 4,
    ERR_DEVICE_LOST = 5,
    ERR_SURFACE_LOST = 6,
    ERR_OUT_OF_MEMORY = 7,
    ERR_INVALID_STATE = 8,
    ERR_INVALID_ARGUMENT = 9,
};

inline const char* statusName(Status status) {
    switch (status) {
        case Status::OK: return "OK";
        case Status::BYPASS_NON_24_FPS: return "BYPASS_NON_24_FPS";
        case Status::BYPASS_UNSUPPORTED_FORMAT: return "BYPASS_UNSUPPORTED_FORMAT";
        case Status::BYPASS_GEOMETRY: return "BYPASS_GEOMETRY";
        case Status::ERR_VULKAN_UNAVAILABLE: return "ERR_VULKAN_UNAVAILABLE";
        case Status::ERR_DEVICE_LOST: return "ERR_DEVICE_LOST";
        case Status::ERR_SURFACE_LOST: return "ERR_SURFACE_LOST";
        case Status::ERR_OUT_OF_MEMORY: return "ERR_OUT_OF_MEMORY";
        case Status::ERR_INVALID_STATE: return "ERR_INVALID_STATE";
        case Status::ERR_INVALID_ARGUMENT: return "ERR_INVALID_ARGUMENT";
    }
    return "ERR_UNKNOWN";
}

enum class PixelFormat : int {
    Unknown = 0,
    Yuv420p = 1,
    Rgba8 = 2,
};

enum class ColorSpace : int {
    Unknown = 0,
    Bt601Limited = 1,
    Bt601Full = 2,
    Bt709Limited = 3,
    Bt709Full = 4,
    Other = 5,
};

enum class FrameState : int {
    Submitted = 0,
    GpuInUse = 1,
    QueuedForPresent = 2,
    Released = 3,
};

enum class PlaybackState : int {
    Idle = 0,
    Initializing = 1,
    WaitingForFrames = 2,
    Streaming = 3,
    Paused = 4,
    Bypassed = 5,
    Failed = 6,
    Released = 7,
};

struct Rect {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct Rational {
    uint32_t numerator = 1;
    uint32_t denominator = 1;
};

struct FpsRange {
    float min_fps = 23.5f;
    float max_fps = 24.5f;
};

// Decoder output frame metadata. The AHardwareBuffer reference is owned by the engine.
struct SourceFrame {
    uint64_t sequence = 0;
    int64_t presentation_time_ns = 0;
    int64_t release_time_ns = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    Rect visible_rect{};
    uint32_t rotation_degrees = 0;
    AHardwareBuffer* buffer = nullptr;
    ColorSpace color_space = ColorSpace::Unknown;
    FrameState state = FrameState::Submitted;
};

struct FramePair {
    SourceFrame* prev = nullptr;
    SourceFrame* next = nullptr;
    int64_t source_period_ns = 0;
    bool is_cut = false;
    bool is_static = false;
    bool is_valid_for_interpolation = false;
    float timestep = 0.0f;
};

struct GlobalMotion {
    float tx = 0.0f;
    float ty = 0.0f;
    bool valid = false;
};

struct MotionField {
    VkImage forward = VK_NULL_HANDLE;
    VkImage backward = VK_NULL_HANDLE;
    VkImage confidence = VK_NULL_HANDLE;
    VkImage occlusion = VK_NULL_HANDLE;
    GlobalMotion global_motion{};
    bool valid = false;
};

struct InterpolationConfig {
    bool enabled = true;
    int target_fps = 60;
    FpsRange source_fps_tolerance{};
    uint32_t max_lookahead_frames = 1;
    float cut_threshold = 0.22f;
    float static_threshold = 0.006f;
    float confidence_threshold = 0.42f;
    uint32_t max_search_range_px = 32;

    static InterpolationConfig defaults() {
        return InterpolationConfig{};
    }
};

struct VideoGeometry {
    uint32_t coded_width = 0;
    uint32_t coded_height = 0;
    uint32_t visible_width = 0;
    uint32_t visible_height = 0;
    Rational pixel_aspect_ratio{};
    uint32_t rotation_degrees = 0;
    uint32_t surface_width = 0;
    uint32_t surface_height = 0;
    Rect visible_rect{};

    bool valid() const {
        return coded_width > 0 && coded_height > 0 &&
               (visible_width == 0 || visible_width <= coded_width) &&
               (visible_height == 0 || visible_height <= coded_height);
    }
};

struct DeviceCapabilities {
    uint32_t vulkan_api = 0;
    bool has_swapchain = false;
    bool has_android_surface = false;
    bool has_ahardwarebuffer_import = false;
    bool has_ycbcr_conversion = false;
    struct {
        int graphics = -1;
        int compute = -1;
        int present = -1;
    } queue_families{};
    VkFormat swapchain_format = VK_FORMAT_UNDEFINED;
    bool supported = false;
    char device_name[256] = {};
};

struct PlaybackSession {
    PlaybackState state = PlaybackState::Idle;
    VideoGeometry geometry{};
    InterpolationConfig config{};
    SourceFrame ring[3]{};
    FramePair pair{};
    MotionField motion{};
    float display_refresh_hz = 60.0f;
    float source_fps_estimate = 0.0f;
    int64_t last_presentation_ns = 0;
};

// JNI boundary timing payload (field names follow the JNI contract).
struct FrameTiming {
    int64_t presentationTimeNs = 0;
    int64_t releaseTimeNs = 0;
    uint64_t sequence = 0;
};

enum class SubmitResult : int {
    Ok = 0,
    BypassNon24 = 1,
    UnsupportedInput = 2,
    DroppedStale = 3,
};

struct FramePairFlags {
    bool isCut = false;
    bool isStatic = false;
    bool temporalReset = false;
    bool validForInterpolation = false;
};

struct SourceImage {
    uint32_t width = 0;
    uint32_t height = 0;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkSampler sampler = VK_NULL_HANDLE;
    ColorSpace color_space = ColorSpace::Unknown;
};

struct OutputImage {
    uint32_t width = 0;
    uint32_t height = 0;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkDeviceMemory test_memory = VK_NULL_HANDLE;
};

struct SourceBuffer {
    AHardwareBuffer* buffer = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    Rect visible_rect{};
    uint32_t rotation_degrees = 0;
    ColorSpace color_space = ColorSpace::Unknown;
    PixelFormat format = PixelFormat::Unknown;
};

struct OutputSurface {
    ANativeWindow* window = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct PairMetrics {
    float mean_abs_diff = 0.0f;
    float mean_sq_diff = 0.0f;
    float edge_diff = 0.0f;
    float hist_distance = 0.0f;
    bool valid = false;
};

// GPU pair statistics shared by classify.comp and classifier.cpp.
struct GpuPairStats {
    uint32_t diff_sum = 0;
    uint32_t diff_count = 0;
    uint32_t sq_diff_sum = 0;
    uint32_t edge_diff_sum = 0;
    uint32_t edge_count = 0;
    uint32_t hist_prev[16]{};
    uint32_t hist_next[16]{};
    uint32_t pad[2]{};
};

}  // namespace anicli::fg
