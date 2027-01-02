# Implementation Plan: Anime Frame Interpolation

**Branch**: `001-anime-frame-interpolation` | **Date**: 2026-12-30 | **Spec**: [spec.md](./spec.md)

## Summary

Replace the existing Java/OpenGL ES frame-generation controller with a native C++/Vulkan interpolation engine tuned for 24 fps anime. The engine performs GPU motion-compensated bidirectional interpolation with cut/static/occlusion handling, presents to the existing player `SurfaceView`, and falls back to direct ExoPlayer playback when the source is not 24 fps or Vulkan capabilities are unavailable. Enabling the feature and selecting 60/120 fps no longer show warning dialogs. An on-device C++ test executable validates the Vulkan path against real anime frames extracted from the smallest cached episode on the attached phone over ADB.

## Technical Context

**Language/Version**: Java 17 Android app; new native module in C++20 built with Android NDK r27c (27.2.12479018); GLSL-like Vulkan compute shaders compiled to SPIR-V.

**Primary Dependencies**: Existing AndroidX/Media3 ExoPlayer 1.11.1, Android NDK CMake 3.22.1, Vulkan loader/headers from NDK, Android `ImageReader`/`HardwareBuffer`/`AHardwareBuffer` APIs, host-side `ffmpeg` for extracting raw frames from cached anime during validation.

**Storage**: Existing Media3 `SimpleCache` at `/data/user/0/com.minhmc2077.aniclijava/cache/media` on the root-capable target phone; validation fixtures under `/data/local/tmp/anicli_fg` on device.

**Testing**: Native C++ test executable with unit tests and Vulkan offscreen integration tests, run on the SM-A556E over ADB; host script extracts real decoded frames from the smallest cached anime episode. Synthetic/vector images are prohibited as test inputs.

**Target Platform**: Android minSdk 26, compileSdk/targetSdk 37; primary target Samsung SM-A556E (Android 17/API 37, arm64-v8a). Frame generation active on API 28+ when required Vulkan extensions/features are present; direct playback otherwise.

**Project Type**: Mobile Android application with a JNI native library plus native test binary.

**Performance Goals**: 1080p 24 fps anime at 60 fps target sustains at least 90% of target over 10 minutes; at 120 fps target on 120 Hz display sustains at least 90% over 5 minutes; no audio drift or thermal shutdown. Per-output-frame GPU work stays within the target vsync budget with no per-frame heap allocations in the steady-state render loop.

**Constraints**: No neural network, no invented detail, 24 fps/23.976 fps input only for interpolation, non-24 fps bypasses to direct playback, one source-frame lookahead maximum, no pre-enable warning dialogs, no Java/OpenGL fallback renderer, and no local Gradle builds on the phone (build through GitHub CI).

**Scale/Scope**: Replaces one feature area (`framegen`) and its settings/player glue plus new native module, host validation tooling, and CI provisioning. Test corpus covers at least 100 real frames spanning motion, pan, static hold, fast action, and at least 5 cuts from the cached episode.

## Constitution Check

*GATE: Must pass before Phase 0 research. Re-check after Phase 1 design.*

The repository constitution contains only template placeholders and no ratified principles or gates. No violations. The explicit user requirements for C++/Vulkan are captured as project constraints in [research.md](./research.md) and [contracts](./contracts/native-framegen-api.md).

## Project Structure

### Documentation (this feature)

```text
specs/001-anime-frame-interpolation/
├── plan.md
├── research.md
├── data-model.md
├── quickstart.md
├── contracts/
│   ├── native-framegen-api.md
│   └── validation-cli.md
└── tasks.md              # created by /speckit.tasks
```

### Source Code (repository root)

```text
app/
├── build.gradle                 # add externalNativeBuild/CMake + packaging
└── src/main/
    ├── cpp/
    │   ├── CMakeLists.txt
    │   ├── include/anicli/fg/
    │   │   ├── types.h
    │   │   ├── timing.h
    │   │   ├── capabilities.h
    │   │   ├── interpolator.h
    │   │   ├── engine.h
    │   │   └── test_api.h
    │   ├── src/
    │   │   ├── timing.cpp
    │   │   ├── capabilities.cpp
    │   │   ├── vulkan_context.cpp
    │   │   ├── frame_input.cpp
    │   │   ├── interpolator.cpp
    │   │   ├── output_swapchain.cpp
    │   │   ├── engine.cpp
    │   │   └── jni/framegen_jni.cpp
    │   ├── shaders/            # Vulkan compute shaders
    │   └── tests/              # C++ unit + on-device Vulkan integration tests
    ├── java/com/minhmc2077/aniclijava/
    │   ├── framegen/
    │   │   ├── FrameGenController.java      # thin JNI/ImageReader/Choreographer wrapper
    │   │   └── FrameGenNative.java          # JNI declarations
    │   └── ui/
    │       ├── PlayerActivity.java          # surface, timing, bypass, geometry glue
    │       └── SettingsActivity.java        # remove warning dialogs
    └── res/values/strings.xml               # remove misleading warnings
.github/workflows/build.yml                    # provision NDK, build/upload native test binary
tools/fg/
├── extract_test_frames.sh       # ADB + cache + ffmpeg real-frame extraction
└── run_on_device.sh             # push/run tests, pull JSON report
```

**Structure Decision**: Keep the Java `FrameGenController` class name and `Listener` contract so `PlayerActivity` integration stays small, but move all rendering/interpolation into `libanicli_fg` under `app/src/main/cpp`. The native core exposes a display-independent `FrameInterpolator` reused by the Android engine and the offscreen test executable.

## Complexity Tracking

None. The repository has no ratified constitution violations. The native module adds a second build toolchain and platform surface, which is required by the user's explicit C++/Vulkan direction.
