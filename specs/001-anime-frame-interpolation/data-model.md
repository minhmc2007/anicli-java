# Data Model: Anime Frame Interpolation

## SourceFrame

Represents one decoded video frame submitted by the player.

| Field | Type | Meaning |
|---|---|---|
| `sequence` | uint64 | Monotonic submission id; used to reject stale frames. |
| `presentation_time_ns` | int64 | Source frame PTS in nanoseconds. |
| `release_time_ns` | int64 | Player/audio-clock-aligned release time when available. |
| `width`, `height` | uint32 | Coded frame dimensions. |
| `visible_rect` | rect | Crop/visible area applied for display. |
| `rotation_degrees` | uint32 | Unapplied rotation from `VideoSize`/format metadata. |
| `buffer` | `AHardwareBuffer` | Decoder output buffer; held until GPU use completes. |
| `color_space` | enum | Unknown / BT.601 / BT.709 / other, plus range if known. |
| `state` | enum | `Submitted`, `GpuInUse`, `QueuedForPresent`, `Released`. |

**Validation rules**
- `presentation_time_ns` must be positive and monotonic within a playback segment.
- Frame dimensions must match the configured `VideoGeometry`; a mismatch triggers session reset.
- Buffer must be released exactly once after the GPU fence signals completion.

## FramePair

Two consecutive source frames bracketing output presentation time.

| Field | Type | Meaning |
|---|---|---|
| `prev`, `next` | `SourceFrame` refs | Consecutive 24 fps source frames. |
| `source_period_ns` | int64 | Estimated source frame interval from PTS. |
| `is_cut` | bool | True when scene discontinuity detected. |
| `is_static` | bool | True when both frames are effectively identical. |
| `is_valid_for_interpolation` | bool | False for cut/static/insufficient data/discontinuities. |
| `timestep` | float [0,1] | Position of output frame between `prev` and `next`. |

**Validation rules**
- `prev` and `next` must be from the same playback segment and same geometry.
- `is_cut` pairs never blend; output is one of the source frames according to timeline position.
- `is_static` pairs never synthesize subpixel motion.

## MotionField

GPU-resident motion and confidence data for one frame pair.

| Field | Type | Meaning |
|---|---|---|
| `forward` | R16G16_SFLOAT image | Motion from `prev` to `next` in pixels. |
| `backward` | R16G16_SFLOAT image | Motion from `next` to `prev` in pixels. |
| `confidence` | R16_SFLOAT image | Match confidence from weighted SAD/consistency. |
| `occlusion` | R8_UNORM image | Disocclusion/inconsistency mask. |
| `global_motion` | struct | Dominant background translation/affine estimate. |
| `valid` | bool | Whether estimation completed for this pair. |

**Validation rules**
- All maps share the same luma resolution.
- Motion values clamp to the configured maximum search range; out-of-range values are marked low confidence, not extrapolated.
- Forward-backward inconsistency marks occlusion instead of producing a warp.

## InterpolationConfig

Persistent and runtime settings for the engine.

| Field | Type | Meaning |
|---|---|---|
| `enabled` | bool | User setting (`frame_gen`). |
| `target_fps` | 60 or 120 | User setting (`frame_gen_fps`). |
| `source_fps_tolerance` | range | Accept 23.976–24 fps nominal; estimated stable period must match. |
| `max_lookahead_frames` | 1 | Maximum source frame lookahead. |
| `cut_threshold`, `static_threshold`, `confidence_threshold` | float | Algorithm thresholds, calibrated on real anime corpus. |
| `max_search_range_px` | uint32 | Motion search clamp. |

**Validation rules**
- `target_fps` is normalized to 60 or 120 exactly like current `Settings.java`.
- Invalid/missing thresholds fall back to compiled defaults.
- Changing settings while playing applies on next session or clean reconfigure; no mid-pair switch.

## VideoGeometry

Display transform derived from player video metadata.

| Field | Type | Meaning |
|---|---|---|
| `coded_width`, `coded_height` | uint32 | Decoder frame size. |
| `visible_width`, `visible_height` | uint32 | Cropped display size. |
| `pixel_aspect_ratio` | rational | Non-square pixel correction. |
| `rotation_degrees` | 0/90/180/270 | Applied rotation. |
| `surface_width`, `surface_height` | uint32 | Swapchain extent. |

**Validation rules**
- Any geometry change destroys/recreates swapchain and resets pair history.
- Unknown/invalid geometry triggers bypass to direct playback.

## DeviceCapabilities

Result of runtime Vulkan/ImageReader probing.

| Field | Type | Meaning |
|---|---|---|
| `vulkan_api` | version | Loader/device version. |
| `has_swapchain`, `has_android_surface` | bool | Output presentation support. |
| `has_ahardwarebuffer_import` | bool | External memory import support. |
| `has_ycbcr_conversion` | bool | Sampler YCbCr conversion support. |
| `queue_families` | struct | Graphics/compute/present indices. |
| `swapchain_format` | VkFormat | Chosen output format. |
| `supported` | bool | Overall engine-suitable or bypass. |

**Validation rules**
- `supported == false` forces direct playback; no crash or blocking UI.
- Capabilities are immutable for the process lifetime.

## PlaybackSession

Lifecycle and timing state for one playback surface/source.

| Field | Type | Meaning |
|---|---|---|
| `state` | enum | `Idle`, `Initializing`, `WaitingForFrames`, `Streaming`, `Paused`, `Bypassed`, `Failed`, `Released`. |
| `geometry` | `VideoGeometry` | Current display geometry. |
| `config` | `InterpolationConfig` | Active settings. |
| `ring` | `SourceFrame[3]` | Preallocated source frame ring. |
| `pair` | `FramePair` | Active interpolation pair. |
| `motion` | `MotionField` | Motion data for active pair. |
| `display_refresh_hz` | float | Current display refresh rate. |
| `source_fps_estimate` | float | Running estimate from PTS deltas. |
| `last_presentation_ns` | int64 | Previous output presentation time. |

**State transitions**
- `Idle → Initializing` on `start()`
- `Initializing → WaitingForFrames` after Vulkan surface/swapchain ready
- `WaitingForFrames → Streaming` on first valid frame pair
- `WaitingForFrames/Streaming → Bypassed` on non-24 fps confirmation or unsupported geometry/format
- `Initializing/Streaming/WaitingForFrames → Failed` on Vulkan init/device-loss error
- `Streaming ⇄ Paused` on pause/resume; resume clears stale predictors if PTS/time jumped
- Any state except `Released → Idle` on `release()`
- Seek/large PTS discontinuity inside `Streaming` resets ring, pair, temporal predictors, and remains `Streaming` once frames arrive

**Invariants**
- No output frame is presented for a source frame whose GPU work has not completed.
- Input buffers are never leaked across state transitions.
- Non-24 fps bypass presents no synthesized frames.

## TestFrameSequence

Real-frame validation input.

| Field | Type | Meaning |
|---|---|---|
| `source_episode` | string | Cache item identifier/episode title from smallest cached episode. |
| `source_path` | string | Device cache path used to reconstruct the episode. |
| `provenance` | enum | Must be `RealCachedAnime`. |
| `width`, `height` | uint32 | Frame resolution. |
| `pixel_format` | enum | Raw YUV420/RGBA format accepted by test binary. |
| `frames` | `RawFrame[]` | Decoded frames with PTS; each has `real=true`. |
| `segments` | labels | Labels for cut, pan, character motion, static, action. |

**Validation rules**
- At least 100 frames and at least 5 cut pairs; every frame must come from the real cached episode.
- Any synthetic/vector marker or missing provenance fails the test setup before Vulkan runs.

## QualityReport

Output of the on-device C++ validation executable.

| Field | Type | Meaning |
|---|---|---|
| `schema_version` | string | Report format version. |
| `device` | object | Model, API level, ABI, GPU info. |
| `source` | object | `TestFrameSequence` provenance and episode metadata. |
| `cases` | array | Per-test result: id, pass/fail, metrics, thresholds, error. |
| `performance` | object | Frame times, GPU timestamps, achieved fps for 60/120 targets. |
| `aggregate` | object | Frame counts, pass rate, failed checks. |
| `result` | `PASS` / `FAIL` / `ERROR` | Overall result. |

**Validation rules**
- Exit code `0` only when `result == PASS` and all mandatory checks pass.
- Exit code `1` for threshold failures, `2` for corpus/setup error, `3` for device/Vulkan unsupported.
- Report must state that no synthetic/vector inputs were used.
