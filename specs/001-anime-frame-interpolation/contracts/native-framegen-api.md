# Contract: Native Frame Generation API

## Java surface (`com.minhmc2077.aniclijava.framegen.FrameGenController`)

The class keeps the existing constructor and surface handoff shape used by `PlayerActivity`:

```java
FrameGenController(SurfaceView view, Listener listener)

interface Listener {
    void onInputSurface(Surface surface);   // ImageReader surface for ExoPlayer
    void onFailure(String reason);          // initialize/runtime failure -> direct playback
    void onBypass(String reason);           // non-24 fps / unsupported input -> direct playback
}

void start();
void setTargetFps(int fps);                 // 60 or 120
void setVideoSize(int width, int height, int rotationDegrees);
void setPaused(boolean paused);
void release();
```

Additional behavior:
- `FrameGenController` implements `ImageReader.OnImageAvailableListener` and may be registered by `PlayerActivity` as the `VideoFrameMetadataListener`/timing source.
- `onInputSurface` is called once the `ImageReader` is ready and before ExoPlayer starts decoding. Its surface is owned by the controller.
- `onFailure` and `onBypass` are delivered on the main thread exactly once per session.
- `release()` is synchronous enough that the surface/inputs are detached before returning, matching current `surfaceDestroyed`/`release` durability expectations.
- No warning/confirmation dialog is part of this contract.

## JNI bridge (`FrameGenNative`)

| Native method | Input | Output |
|---|---|---|
| `nativeCreate(Surface outputSurface, int width, int height, int targetFps)` | Output surface + initial geometry | Opaque handle or `0` on failure |
| `nativeSetTargetFps(long handle, int targetFps)` | `60\|120` | status |
| `nativeSetGeometry(long handle, int width, int height, int rotationDegrees)` | Size/rotation | status |
| `nativeSubmitFrame(long handle, HardwareBuffer buffer, long presentationTimeNs, long releaseTimeNs)` | Decoder buffer + timing | status enum (`OK`, `BYPASS_NON_24`, `UNSUPPORTED`, `DROPPED`) |
| `nativeRender(long handle, long frameTimeNanos)` | Display vsync time | status |
| `nativeSetPaused(long handle, boolean paused)` | Paused state | void |
| `nativeRelease(long handle)` | Handle | void |
| `nativeGetCapabilities()` | none | capability summary string/struct for diagnostics |

Threading:
- `nativeSubmitFrame` may be called from the image listener thread; `nativeRender` from the render thread. The native handle serializes submissions and rendering through its own frame ring/queues.
- JNI must acquire an `AHardwareBuffer` reference before returning to Java; Java may close its `Image` immediately after submission.
- JNI exceptions and Vulkan failures map to `onFailure`; non-24 source detection maps to `onBypass`.

## Native core interface (`include/anicli/fg/engine.h`, `interpolator.h`)

```cpp
struct FrameTiming {
    int64_t presentationTimeNs;
    int64_t releaseTimeNs;
    uint64_t sequence;
};

enum class SubmitResult {
    Ok,
    BypassNon24,
    UnsupportedInput,
    DroppedStale
};

class FrameInterpolator {
public:
    // GPU-only core shared by Android engine and offscreen tests.
    // Inputs/output are Vulkan images with documented formats.
    virtual Status configure(const VideoGeometry&, const InterpolationConfig&) = 0;
    virtual Status processPair(const SourceImage& prev, const SourceImage& next,
                               float timestep, const FramePairFlags&, OutputImage& out) = 0;
    virtual Status release() = 0;
};

class FrameGenEngine {
public:
    virtual Status initialize(const OutputSurface&, const InterpolationConfig&) = 0;
    virtual Status setGeometry(const VideoGeometry&) = 0;
    virtual Status setTargetFps(int fps) = 0;
    virtual SubmitResult submitFrame(const SourceBuffer&, const FrameTiming&) = 0;
    virtual Status render(int64_t displayTimeNs) = 0;
    virtual void setPaused(bool) = 0;
    virtual void release() = 0;
};
```

Contract rules:
- `FramePairFlags` carries `isCut`, `isStatic`, `temporalReset`, and validity from the pair classifier; cut/static pairs bypass warping.
- `processPair` must write every output pixel and must not read uninitialized images.
- All Vulkan objects are preallocated per configured geometry; steady-state `processPair`/`render` performs no heap allocation.
- Any error returns a documented `Status`; the Android engine translates it to `onFailure` and the app returns to direct playback.
- Both production engine and test executable call the same `FrameInterpolator`; test-only hooks may inject raw frames into its input images but must exercise the same shaders and pipeline.

## Status/reason codes

- `OK`
- `BYPASS_NON_24_FPS`
- `BYPASS_UNSUPPORTED_FORMAT`
- `BYPASS_GEOMETRY`
- `ERR_VULKAN_UNAVAILABLE`
- `ERR_DEVICE_LOST`
- `ERR_SURFACE_LOST`
- `ERR_OUT_OF_MEMORY`
- `ERR_INVALID_STATE`

Diagnostics are logged with tag `FrameGen` using spam-limited logcat output; no user-facing blocking dialog is raised.
