# Research: Anime Frame Interpolation

## 1. Native engine boundary and old renderer removal

**Decision**: Replace the GLES implementation inside `FrameGenController.java` with a thin Java wrapper that owns an `ImageReader`, a `Choreographer` loop, and JNI calls into `libanicli_fg.so`. Delete the old GLSL shaders and EGL/GLES20 code. `PlayerActivity` keeps the same surface handoff shape (`onInputSurface`/`onFailure`) plus a bypass callback.

**Rationale**: The user explicitly rejected the Java/OpenGL implementation and required C++ and Vulkan. Keeping the Java lifecycle shell avoids broad player changes while making the native core testable through a standalone executable.

**Alternatives considered**: Rewriting `PlayerActivity` around a native `SurfaceView` (larger blast radius); extending the GLES shaders (rejected: keeps the Java path and quantized RGBA8 motion fields); using RenderScript/OpenCL (not Vulkan).

## 2. Decoded frame input path

**Decision**: Decode into a Java `ImageReader` using `ImageFormat.PRIVATE`. `FrameGenController` passes the `ImageReader` surface to ExoPlayer via the existing `onInputSurface` callback. On image availability, acquire the latest image and pass its `HardwareBuffer` plus PTS/release timing to JNI. Native code acquires an `AHardwareBuffer` reference, imports it as a Vulkan image through `VK_ANDROID_external_memory_android_hardware_buffer`, and uses a `VkSamplerYcbcrConversion` when the buffer reports an external YCbCr format. Gate this path on API 28+ and runtime capability checks; fall back to direct playback otherwise.

**Rationale**: ExoPlayer/MediaCodec writes decoder output into a `Surface`; `ImageReader` is the supported bridge to zero-copy GPU buffers. Importing `AHardwareBuffer` directly into Vulkan avoids a CPU copy and avoids OpenGL interop. Source buffers stay in color-managed YCbCr when the decoder produces them.

**Alternatives considered**: `SurfaceTexture` external OES texture (requires GLES sampling; not directly importable into Vulkan on Android); `ImageReader` with RGBA format (forces decoder conversion/extra copy and may not be supported for all codecs); CPU readback (too slow for 60/120 fps); Vulkan video decode (not available through MediaCodec/ExoPlayer on the target path and unnecessary scope).

**Risk to resolve during implementation**: MediaCodec/ImageReader may expose an opaque private format whose Vulkan external format lacks sampler YCbCr support on a specific GPU. The capability probe treats this as unsupported and uses the direct playback fallback rather than crashing.

## 3. Output presentation path

**Decision**: Create a Vulkan `VkSurfaceKHR` from the existing `SurfaceView`'s `ANativeWindow` using `VK_KHR_android_surface`. Use a swapchain sized to the surface, with mailbox or FIFO presentation selected by capability and target rate. Java `Choreographer` drives `nativeRender(frameTimeNanos)` on a dedicated render thread; native chooses the source pair and timestep from presentation time and presents the interpolated image. Handle surface size changes, rotation/crop geometry, and pause/resume through the session state machine.

**Rationale**: The existing `PlayerActivity` already owns an `AspectRatioFrameLayout` and `SurfaceView`; presenting the custom `VkImage` to that surface preserves full-screen behavior and avoids an extra view. Using `Choreographer` keeps pacing aligned with display vsync.

**Alternatives considered**: Rendering into a `TextureView` (extra composition path); using a second overlay (wastes surface); native `AChoreographer` alone (harder to coordinate with Java surface lifecycle and existing player callbacks).

## 4. Vulkan capability gating and fallback

**Decision**: Probe instance/device extensions and features at startup: graphics+compute+present queue, swapchain, `VK_KHR_android_surface`, `VK_ANDROID_external_memory_android_hardware_buffer`, external memory/semaphore fd support where required, YCbCr conversion support, and required shader formats. Cache results per process. If initialization fails, the device is lost, or the input format is unsupported, invoke the existing `playDirect()` path without a dialog.

**Rationale**: The feature must never block playback or crash on unsupported hardware. The existing `PlayerActivity.playDirect()` already resets the player surface to the `SurfaceView`.

**Alternatives considered**: Requiring Vulkan and refusing playback (violates fallback requirement); silently keeping the old GLES path (explicitly rejected by user).

## 5. Anime-specific interpolation algorithm

**Decision**: Implement a Vulkan compute pipeline with these stages:

1. **Preprocess**: Import source frames, derive luma at full/half resolution, compute edge/gradient maps, and compute a compact luminance histogram per frame.
2. **Pair classification**: Detect scene cuts from histogram/frame-difference discontinuity and lacked motion consistency; detect static/duplicate/limited-animation holds from low frame SAD and near-zero motion. A cut pair disables interpolation and resets temporal predictors. A static pair outputs a single clean source image without synthetic motion.
3. **Global motion**: Estimate dominant camera translation (and coarse pan/zoom) from coarse tiles to predict background motion and separate it from foreground characters.
4. **Hierarchical bidirectional motion estimation**: Multi-scale tile/block matching on luma with edge-weighted cost (luma + gradient), temporal prediction from the previous pair, regularization toward the predictor in flat regions, and forward/backward flow fields. Refine to dense/per-pixel fields with confidence derived from matching SAD and forward-backward consistency.
5. **Occlusion and inconsistency masks**: Mark disoccluded/inconsistent pixels from forward-backward disagreement, flow divergence, and edge mismatch; refine motion fields with an edge-preserving filter guided by anime line art so background motion does not bleed across outlines.
6. **Synthesis**: For timestep `t` in `[0,1]`, sample both source frames using the backward/forward warp. Blend only where both samples agree in color/flow confidence; where occluded or inconsistent, take the valid sample or nearest source frame instead of cross-fading. Resample with an edge-aware/clamped filter that does not invent detail or ring around hard outlines. Keep chroma consistent with the luma-derived motion to avoid color fringing.
7. **Present**: Composite the result into the swapchain image with source geometry/color conversion handled and no extra sharpening or detail invention.

**Rationale**: Existing GLES code already uses tile search and warping, but it has fixed approximations (RGBA8 flow quantization, no explicit cut detection, heuristics without bidirectional consistency, wall-clock pair timing, no non-24 bypass). Anime needs sharp line art, flat fills, holds, camera pans, and cuts handled explicitly. Compute shaders in C++/Vulkan allow half-float flow/confidence storage and deterministic buffer reuse. No neural network is used.

**Alternatives considered**: Simple cross-fade (causes double images); RIFE/neural interpolation (too heavy for the phone and explicitly rejected); CPU optical flow (too slow); keeping existing shader algorithm with minor tweaks (does not address root quality issues).

## 6. Timing, 24 fps gating, and audio sync

**Decision**: Use source PTS and ExoPlayer release timing (`VideoFrameMetadataListener` where available, plus image timestamp fallback) to build source frame pairs. Accept only stable 23.976–24 fps sources; after a short confirmation window, mark anything else as bypass and switch to direct playback. Compute output presentation times against the selected target cadence (60 or 120), map each display time onto the bracketing source pair, and hold the nearest frame when the next source frame is late. On seek, pause/resume, surface change, rotation, or large PTS discontinuity, clear the ring and temporal predictors; never interpolate across the discontinuity. Maintain at most one source-frame lookahead.

**Rationale**: The current wall-clock `pairStartNs`/`intervalNs` logic is fragile around 23.976/24 cadence and late frames. Source-timestamp bracketing handles 24→60 non-integer cadence correctly. Using ExoPlayer release metadata keeps presentation aligned with the audio clock.

**Alternatives considered**: Fixed display counter ignoring PTS (drifts on variable delivery); interpolating any detected source rate (violates 24 fps-only scope); increasing lookahead beyond one source frame (adds latency and memory).

## 7. Color and geometry handling

**Decision**: Track width, height, crop, unapplied rotation, pixel aspect ratio, and color space from `VideoSize`/`Format` and apply the matching transform on the output path. Use YCbCr conversion metadata for imported decoder buffers and preserve limited/full range and 8-bit luma/chroma values. If the color format or geometry cannot be handled safely, bypass to direct playback.

**Rationale**: Bypassing or corrupting rotated/cropped/nonstandard streams violates the edge cases. Anime line art and flat fills expose chroma/luma misalignment and ringing quickly.

**Alternatives considered**: Assuming 16:9 8-bit 1080p RGB (breaks real content); forcing CPU color conversion (too slow).

## 8. Build and CI

**Decision**: Add CMake via `externalNativeBuild` to `app/build.gradle` and build `libanicli_fg.so` for the existing APK ABIs. Add a separate CMake executable target for the native test suite (built on CI, not packaged into the APK). Update `.github/workflows/build.yml` to provision Android NDK r27c and CMake 3.22.1, build debug APKs and the arm64-v8a test executable, and upload the test binary artifact. Keep release/debug ABI split behavior. No Gradle/NDK builds run on the phone.

**Rationale**: The project currently has no native code or NDK provisioning. CI is the established build path per repository policy; the phone only receives artifacts through ADB.

**Alternatives considered**: Prebuilt binaries committed to the repo (rejected: unmaintainable); building on the phone (forbidden by project rules); adding a separate Gradle module (unnecessary for one JNI library and test target).

## 9. Real cached anime frame extraction and test harness

**Decision**: Add `tools/fg/extract_test_frames.sh` and `tools/fg/run_on_device.sh`. The host script discovers the ADB device using the environment's adbd loopback port, reads the app's Media3 `SimpleCache` directory `/data/user/0/com.minhmc2077.aniclijava/cache/media` (root/ADB as available), groups cache span files by their cache key/episode, reconstructs the smallest available complete episode, pulls it, and uses host `ffmpeg` to decode real consecutive 24 fps frames. It also selects additional windows around scene cuts and high-motion/pan/static segments from the same episode so the corpus covers the required cases. Frames are converted to raw YUV420 or RGBA, pushed to `/data/local/tmp/anicli_fg`, and passed to the on-device C++ test executable. The executable runs Vulkan offscreen interpolation on those real frames, computes metrics and timings, writes a JSON report, and exits non-zero on threshold failure. Synthetic/vector images are never accepted as fixtures.

**Rationale**: The user explicitly requires real anime frames from the phone cache and prohibits drawn/vector test data. A standalone Android C++ executable gives direct Vulkan unit/integration testing without needing instrumentation tests, while host ffmpeg avoids shipping a decoder in the test binary. Grouping cache spans matches how Media3 stores cached media and avoids selecting an arbitrary partial chunk.

**Alternatives considered**: Decoding on device with MediaCodec in the test binary (complex and duplicates production decoder path); using generated frames (explicitly rejected); running tests only on host Vulkan (no phone GPU/cache); pulling every cached episode (wasteful; smallest episode is sufficient).

**Fallbacks**: If the smallest reconstructed cache item lacks enough cuts, scan additional cached episodes in ascending size order; if no complete span set exists, fail with a clear data error rather than fabricating frames.

## 10. Quality metrics and test thresholds

**Decision**: The C++ test suite reports per-case and aggregate metrics on real frames:
- Cut preservation: no blended output at labeled cut pairs; source-hold timing check.
- Static/hold stability: output difference on static pairs below a small threshold; no shimmer.
- Ghost/double-edge metric: compare warped/occluded regions against source edges and temporal consistency; count edge doublets and high-error pixels.
- Line-art/color fidelity: edge sharpness and flat-region color error against the nearest source frame.
- Non-24 bypass: feed a non-24 sequence and assert the engine selects bypass with zero interpolated frames.
- Performance: GPU timestamp queries / steady-state wall-clock per output frame and achieved output rate for 60 and 120 targets.
A frame pair passes quality checks only when both source frames are real cached anime frames, confidence/occlusion masks are produced, and measured artifact metrics stay under configured thresholds. The report includes corpus provenance and a check that no synthetic inputs were supplied.

**Rationale**: Subjective "looks good" cannot gate CI/on-device regression. Combining edge/double-edge, temporal stability, cut behavior, and GPU timing catches the failure modes the old implementation had.

**Alternatives considered**: Only SSIM/PSNR (poorly suited to interpolated motion and can reward blur/ghosting); visual-only review (not repeatable); synthetic test patterns (rejected by user).

## 11. Settings and warning removal

**Decision**: In `SettingsActivity`, apply the enable toggle immediately without `confirmFrameGenEnable`, and apply 60/120 selection immediately without `confirmFrameGenFps120`. Remove the warning dialog strings for frame generation and update the hint to a short factual description of 24 fps anime interpolation. Keep the persisted `frame_gen` and `frame_gen_fps` settings keys and the 60/120 values so existing user preferences keep working.

**Rationale**: The user explicitly called the current warnings pointless and the feature is being reworked to handle the cases the old warnings described.

**Alternatives considered**: Keeping a softer warning (still violates the no-warning requirement); removing the setting (scope requires it remains available).
