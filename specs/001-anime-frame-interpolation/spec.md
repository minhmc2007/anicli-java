# Feature Specification: Anime Frame Interpolation

**Feature Branch**: `001-anime-frame-interpolation`

**Created**: 2026-12-30

**Status**: Draft

**Input**: User description: "currently the \"frame generation\" in the media quality is terrible, java shit, quality = trash, turn it on make device warn for nothing, so deepseek , let's cook, first is to reimplement a FG (i will call it fg for short) specificly for anime, just 24 fps input , the FG will be frame interpolation rather than actually a neutron network, thats too much for a gpu, this env have @adb write c++ unit test, vulkan time baby, for testing you can read my phone data partition and pull whatever smallest anime data there (the app have caching system) , use real frame inside the anime, not draw vector image and run against it, thats not anime"

## User Scenarios & Testing *(mandatory)*

### User Story 1 - High-quality anime motion interpolation during playback (Priority: P1)

A user plays a 24 fps anime episode with frame generation enabled. Consecutive decoded frames are interpolated to the display's target rate so motion looks smoother while line art, flat colors, faces, and backgrounds remain sharp and free of warping, ghosting, and double edges.

**Why this priority**: This is the core purpose of the feature. Anime has distinctive visual properties (hard outlines, flat fills, limited animation, camera pans, and frequent cuts) that the current frame generation does not handle well.

**Independent Test**: Play a real cached 24 fps anime episode on the target phone with frame generation enabled, then disable it and compare. The feature is useful when the enabled playback is smoother than source while preserving source image fidelity and audio sync.

**Acceptance Scenarios**:

1. **Given** a 24 fps anime episode is playing with frame generation off, **When** the user enables frame generation at the 60 fps target, **Then** playback continues with interpolated motion and no visible ghosting, double edges, or background tearing on character movement and camera pans.
2. **Given** a fast action scene or a scene cut occurs, **When** frame generation is active, **Then** frames are not blended across the cut and the cut timing remains intact.
3. **Given** a 120 Hz display with the 120 fps target selected, **When** a 24 fps episode plays, **Then** motion is interpolated up to 120 fps without introducing additional artifacts or losing audio sync.
4. **Given** frame generation is enabled, **When** the user seeks, pauses, rotates the device, or changes episode, **Then** interpolation resumes cleanly without stale frames, crashes, or lingering artifacts.
5. **Given** frame generation is off, **When** the user plays any video, **Then** playback behavior is unchanged from the normal player.

---

### User Story 2 - Enable frame generation without misleading warnings (Priority: P2)

A user turns on frame generation from media quality settings. The setting applies immediately without a scary or inaccurate warning dialog, because the new engine is designed for anime's 24 fps content rather than relying on disclaimers about known failures.

**Why this priority**: The current feature discourages use with warnings that describe limitations the new engine is meant to remove. The control should be honest about real constraints only and must not nag the user.

**Independent Test**: Open settings and enable frame generation; no confirmation or warning dialog appears, and the setting persists for subsequent playback.

**Acceptance Scenarios**:

1. **Given** frame generation is off, **When** the user taps the setting to enable it, **Then** it turns on immediately without any warning or confirmation dialog.
2. **Given** frame generation is enabled, **When** the user opens the settings screen again, **Then** the setting still shows enabled and the target frame rate remains selectable.
3. **Given** the user selects the 120 fps target, **When** the selection is made, **Then** no warning dialog claiming known ghosting or warping appears.

---

### User Story 3 - On-device validation with real cached anime frames (Priority: P3)

A developer or tester runs an automated on-device validation suite against real anime frames taken from the app's cache on the phone. The suite exercises the interpolation engine and reports objective quality and performance results, failing when thresholds are not met.

**Why this priority**: The feature cannot be validated with synthetic vector drawings or hand-built images because those do not represent anime line art, flat colors, pans, or cuts. Real frames from the device cache make the results trustworthy.

**Independent Test**: With a cached anime episode on the phone, run the validation suite over ADB. It extracts frames from the smallest available cached anime, runs interpolation on them, prints a report, and exits with a failure status when quality or performance thresholds are violated.

**Acceptance Scenarios**:

1. **Given** the phone has at least one cached anime episode, **When** the validation suite is run over ADB, **Then** it locates the smallest cached anime, extracts real frames, runs the interpolation checks, and prints a pass/fail report.
2. **Given** the test corpus contains only real decoded frames from the cached anime, **When** the suite runs, **Then** no synthetic, drawn, or vector-generated image is used as test input.
3. **Given** an interpolation result violates a quality threshold, **When** the suite finishes, **Then** it exits with a non-zero status and identifies the failing frames or metrics.

---

### Edge Cases

- Scene cuts and abrupt lighting changes must not produce blended frames across the cut.
- Fast action, camera pans, and a character moving against a moving background must not generate torn outlines or doubled faces.
- Static or duplicate frames, including limited-animation hold frames, must remain stable without shimmer or invented motion.
- Very small motions and sub-pixel line movement must not make crisp anime outlines soft.
- Non-24 fps sources (for example 30 fps, 60 fps, or variable frame rate) must pass through without synthetic frames.
- Sources with unusual aspect ratios, resolutions, or color formats must not corrupt the image or crash playback.
- First and last frames of a stream, seeks, pauses, resumes, surface resizes, rotation, and episode changes must discard stale frame history.
- Vulkan initialization failure, unsupported GPU capabilities, or GPU context loss must fall back to direct playback without crashing or blocking the user.
- Backgrounding, screen off/on, thermal throttling, and memory pressure must not leave the renderer in a broken state.

## Requirements *(mandatory)*

### Functional Requirements

- **FR-001**: The system MUST replace the existing frame-generation path with an anime-specific frame interpolation engine that synthesizes intermediate frames from consecutive decoded frames using image-based interpolation, with no neural network and no invented detail.
- **FR-002**: The system MUST support 24 fps anime input (including the common 23.976 fps variant) and MUST produce interpolated output at the selected 60 fps or 120 fps target rate.
- **FR-003**: The system MUST pass non-24 fps sources through unchanged, with no interpolated frames and no error dialog.
- **FR-004**: The interpolation MUST preserve anime line art and flat color regions, and MUST suppress ghosting, double edges, ripples, and warping around characters, text, and moving backgrounds.
- **FR-005**: The system MUST detect scene cuts and motion discontinuities and avoid blending across them.
- **FR-006**: The system MUST keep audio and video synchronized while frames are being synthesized.
- **FR-007**: The system MUST handle static and duplicate frames without introducing shimmer or fake motion.
- **FR-008**: Enabling frame generation and selecting a target frame rate MUST NOT show confirmation, warning, or scare dialogs; settings copy MUST describe only factual behavior.
- **FR-009**: The system MUST release and rebuild interpolation state safely across seeks, pauses, rotation, surface changes, app backgrounding, and episode changes, never displaying stale frames.
- **FR-010**: When the acceleration path is unavailable or fails at runtime, the system MUST fall back to normal direct playback without a crash or blocking dialog, and MAY record a diagnostic message.
- **FR-011**: The feature MUST provide an automated on-device validation suite that runs over ADB, uses only real decoded anime frames taken from the smallest available cached anime episode on the phone, and rejects synthetic or vector-generated test images.
- **FR-012**: The validation suite MUST report per-case quality and performance results and MUST fail with a non-zero exit status when defined thresholds are not met.
- **FR-013**: Frame generation MUST sustain smooth playback at the selected target rate on the target phone without audio drift, sustained frame drops, or thermal shutdown during extended playback.
- **FR-014**: The system MUST run the interpolation workload on the device GPU through the native Vulkan path and MUST NOT retain the existing Java/OpenGL frame-generation renderer as an active fallback.
- **FR-015**: The validation suite MUST be written as native C++ unit tests, as explicitly required by the user.

### Key Entities

- **Source Frame Pair**: Two consecutive decoded anime frames with timestamps, resolution, and color format, used as interpolation input.
- **Interpolated Frame**: A synthesized frame at a target display timestamp between source frames, without new semantic content.
- **Motion Estimation**: Per-region motion information derived from the source pair, including cut/discontinuity and occlusion confidence.
- **Playback Session**: Active video state including source frame rate, target frame rate, display refresh rate, playback state, and lifecycle transitions.
- **Anime Test Corpus**: Real decoded frames extracted from the smallest cached anime episode on the device, including motion, pan, static, and cut cases.
- **Validation Report**: Quality metrics, performance measurements, and pass/fail results produced by the on-device test suite.

## Success Criteria *(mandatory)*

### Measurable Outcomes

- **SC-001**: On the target phone, 1080p 24 fps anime playback with the 60 fps target sustains at least 90% of the selected target frame rate over a 10-minute playback session without audio drift or thermal shutdown.
- **SC-002**: On a 120 Hz display, the 120 fps target sustains at least 90% of target frame rate over a 5-minute playback session; if the device cannot sustain it, the mode is not exposed as usable.
- **SC-003**: On a corpus of at least 100 real anime frames covering character motion, camera pan, fast action, static holds, and at least 5 scene cuts from the cached episode, at least 95% of interpolated frames pass automated ghosting, double-edge, and warping checks, and zero frames blend across a scene cut.
- **SC-004**: Enabling frame generation produces zero warning or confirmation dialogs, and selecting either target frame rate produces zero warning dialogs.
- **SC-005**: Non-24 fps inputs produce output frames identical to direct playback, with zero synthesized frames.
- **SC-006**: The on-device validation suite runs over ADB from the smallest cached anime episode in under 5 minutes, uses zero synthetic or vector-generated images, prints a report, and exits non-zero when any threshold fails.
- **SC-007**: A 30-minute soak session covering playback, seeking, pausing, rotation, backgrounding, and episode changes completes with zero crashes, zero ANRs, and zero stale frames.
- **SC-008**: When GPU acceleration is unavailable or fails, playback continues through the direct path within one frame of the failure and without a blocking dialog.

## Assumptions

- Target input is anime video at 24 fps or the common 23.976 fps variant; other frame rates are out of scope for interpolation and pass through.
- The existing 60 fps and 120 fps target selection in media quality settings is retained.
- The target device is the attached Samsung SM-A556E phone with Vulkan-capable GPU; ADB is available for validation runs.
- Per explicit user direction, the interpolation engine and validation suite are native C++ components executing on the device GPU via Vulkan; detailed pipeline and API design belongs to the planning phase.
- Test data is obtained from the app's existing cache on the phone's data partition by selecting the smallest available cached anime episode and extracting real decoded frames; no synthetic or vector images are acceptable.
- Frame interpolation complements normal decoding and audio playback; audio decoding, seeking, and subtitle behavior remain owned by the existing player.
- No cloud processing, server inference, or neural-network model is used.
- The fixed 24 fps assumption is sufficient for the test corpus; variable frame rate sources are bypassed rather than interpolated.
