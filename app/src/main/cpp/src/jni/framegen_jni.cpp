#include <android/hardware_buffer.h>
#include <android/hardware_buffer_jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include "anicli/fg/capabilities.h"
#include "anicli/fg/engine.h"

namespace {

constexpr const char* kTag = "FrameGen";

struct NativeHandle {
    std::unique_ptr<anicli::fg::FrameGenEngine> engine;
    std::atomic<uint64_t> sequence{0};
    std::once_flag failure_log;
    std::atomic<bool> accepted_logged{false};
    std::atomic<bool> unsupported_logged{false};
};

int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
}

void logOnce(NativeHandle* handle, int priority, const char* message) {
    if (handle == nullptr) {
        __android_log_print(priority, kTag, "%s", message);
        return;
    }
    std::call_once(handle->failure_log, [&]() {
        __android_log_print(priority, kTag, "%s", message);
    });
}

anicli::fg::InterpolationConfig makeConfig(int targetFps) {
    anicli::fg::InterpolationConfig config =
            anicli::fg::InterpolationConfig::defaults();
    config.target_fps = targetFps >= 120 ? 120 : 60;
    return config;
}

int statusToInt(anicli::fg::Status status) {
    return static_cast<int>(status);
}

int submitToInt(anicli::fg::SubmitResult result) {
    switch (result) {
        case anicli::fg::SubmitResult::Ok:
            return 0;
        case anicli::fg::SubmitResult::BypassNon24:
            return 1;
        case anicli::fg::SubmitResult::UnsupportedInput:
            return 2;
        case anicli::fg::SubmitResult::DroppedStale:
            return 3;
    }
    return 2;
}

}  // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeCreate(
        JNIEnv* env, jclass, jobject output_surface, jint width, jint height, jint target_fps) {
    if (output_surface == nullptr || width <= 0 || height <= 0) {
        return 0;
    }
    ANativeWindow* window = ANativeWindow_fromSurface(env, output_surface);
    if (window == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "nativeCreate: null ANativeWindow");
        return 0;
    }

    auto handle = std::make_unique<NativeHandle>();
    handle->engine = anicli::fg::createVulkanFrameGenEngine();
    if (!handle->engine) {
        ANativeWindow_release(window);
        return 0;
    }
    anicli::fg::OutputSurface surface{};
    surface.window = window;
    surface.width = static_cast<uint32_t>(width);
    surface.height = static_cast<uint32_t>(height);
    const anicli::fg::Status status =
            handle->engine->initialize(surface, makeConfig(target_fps));
    ANativeWindow_release(window);
    if (status != anicli::fg::Status::OK) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "nativeCreate failed: %s",
                            anicli::fg::statusName(status));
        handle->engine->release();
        return 0;
    }
    __android_log_print(ANDROID_LOG_INFO, kTag, "nativeCreate ok %dx%d target=%d", width,
                        height, target_fps >= 120 ? 120 : 60);
    return reinterpret_cast<jlong>(handle.release());
}

extern "C" JNIEXPORT jint JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeSetTargetFps(
        JNIEnv*, jclass, jlong handle_ptr, jint target_fps) {
    auto* handle = reinterpret_cast<NativeHandle*>(handle_ptr);
    if (handle == nullptr || !handle->engine) {
        return statusToInt(anicli::fg::Status::ERR_INVALID_STATE);
    }
    return statusToInt(handle->engine->setTargetFps(target_fps));
}

extern "C" JNIEXPORT jint JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeSetGeometry(
        JNIEnv*, jclass, jlong handle_ptr, jint width, jint height, jint rotation_degrees) {
    auto* handle = reinterpret_cast<NativeHandle*>(handle_ptr);
    if (handle == nullptr || !handle->engine || width <= 0 || height <= 0) {
        return statusToInt(anicli::fg::Status::ERR_INVALID_ARGUMENT);
    }
    anicli::fg::VideoGeometry geometry{};
    geometry.coded_width = static_cast<uint32_t>(width);
    geometry.coded_height = static_cast<uint32_t>(height);
    geometry.visible_width = geometry.coded_width;
    geometry.visible_height = geometry.coded_height;
    geometry.visible_rect = {0, 0, geometry.coded_width, geometry.coded_height};
    geometry.pixel_aspect_ratio = {1, 1};
    geometry.rotation_degrees = static_cast<uint32_t>(((rotation_degrees % 360) + 360) % 360);
    geometry.surface_width = 0;
    geometry.surface_height = 0;
    const int status = statusToInt(handle->engine->setGeometry(geometry));
    if (status != 0) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "setGeometry %dx%d rot=%d failed: %s",
                            width, height, rotation_degrees,
                            anicli::fg::statusName(static_cast<anicli::fg::Status>(status)));
    }
    return status;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeSetSurfaceSize(
        JNIEnv*, jclass, jlong handle_ptr, jint width, jint height) {
    auto* handle = reinterpret_cast<NativeHandle*>(handle_ptr);
    if (handle == nullptr || !handle->engine || width <= 0 || height <= 0) {
        return statusToInt(anicli::fg::Status::ERR_INVALID_ARGUMENT);
    }
    const int status = statusToInt(handle->engine->setSurfaceSize(
            static_cast<uint32_t>(width), static_cast<uint32_t>(height)));
    if (status != 0) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "setSurfaceSize %dx%d failed: %s",
                            width, height,
                            anicli::fg::statusName(static_cast<anicli::fg::Status>(status)));
    }
    return status;
}
extern "C" JNIEXPORT jint JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeSubmitFrame(
        JNIEnv* env, jclass, jlong handle_ptr, jobject hardware_buffer,
        jlong presentation_time_ns, jlong release_time_ns) {
    auto* handle = reinterpret_cast<NativeHandle*>(handle_ptr);
    if (handle == nullptr || !handle->engine || hardware_buffer == nullptr) {
        return 2;
    }
    AHardwareBuffer* buffer =
            AHardwareBuffer_fromHardwareBuffer(env, hardware_buffer);
    if (buffer == nullptr) {
        return 2;
    }
    AHardwareBuffer_acquire(buffer);
    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(buffer, &desc);

    anicli::fg::SourceBuffer source{};
    source.buffer = buffer;
    source.width = desc.width;
    source.height = desc.height;
    source.visible_rect = {0, 0, desc.width, desc.height};
    source.color_space = anicli::fg::ColorSpace::Unknown;
    source.format = anicli::fg::PixelFormat::Yuv420p;

    anicli::fg::FrameTiming timing{};
    timing.presentationTimeNs = presentation_time_ns;
    timing.releaseTimeNs = release_time_ns > 0 ? release_time_ns : nowNs();
    timing.sequence = handle->sequence.fetch_add(1, std::memory_order_relaxed) + 1;
    const anicli::fg::SubmitResult result = handle->engine->submitFrame(source, timing);
    if (result == anicli::fg::SubmitResult::Ok) {
        if (!handle->accepted_logged.exchange(true)) {
            __android_log_print(ANDROID_LOG_INFO, kTag,
                                "first input frame accepted %ux%u stride=%u format=%u",
                                desc.width, desc.height, desc.stride, desc.format);
        }
    } else if (result == anicli::fg::SubmitResult::BypassNon24) {
        logOnce(handle, ANDROID_LOG_INFO, "non-24 fps source, bypassing");
    } else if (result == anicli::fg::SubmitResult::UnsupportedInput) {
        if (!handle->unsupported_logged.exchange(true)) {
            __android_log_print(ANDROID_LOG_WARN, kTag,
                                "unsupported input buffer %ux%u stride=%u format=%u",
                                desc.width, desc.height, desc.stride, desc.format);
        }
    }
    return submitToInt(result);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeRender(
        JNIEnv*, jclass, jlong handle_ptr, jlong frame_time_nanos) {
    auto* handle = reinterpret_cast<NativeHandle*>(handle_ptr);
    if (handle == nullptr || !handle->engine) {
        return statusToInt(anicli::fg::Status::ERR_INVALID_STATE);
    }
    return statusToInt(handle->engine->render(frame_time_nanos));
}

extern "C" JNIEXPORT void JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeSetPaused(
        JNIEnv*, jclass, jlong handle_ptr, jboolean paused) {
    auto* handle = reinterpret_cast<NativeHandle*>(handle_ptr);
    if (handle != nullptr && handle->engine) {
        handle->engine->setPaused(paused == JNI_TRUE);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeRelease(
        JNIEnv*, jclass, jlong handle_ptr) {
    auto* handle = reinterpret_cast<NativeHandle*>(handle_ptr);
    if (handle == nullptr) {
        return;
    }
    if (handle->engine) {
        handle->engine->release();
    }
    delete handle;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_minhmc2077_aniclijava_framegen_FrameGenNative_nativeGetCapabilities(
        JNIEnv* env, jclass) {
    const anicli::fg::DeviceCapabilities caps = anicli::fg::probeCapabilities();
    const std::string summary = anicli::fg::capabilitiesSummary(caps);
    return env->NewStringUTF(summary.c_str());
}
