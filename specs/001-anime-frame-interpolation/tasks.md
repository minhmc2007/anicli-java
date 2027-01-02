# Tasks: Anime Frame Interpolation

**Input**: Design documents from `/specs/001-anime-frame-interpolation/`

**Prerequisites**: plan.md (required), spec.md (required), research.md, data-model.md, contracts/

**Tests**: Included because the spec and user explicitly require native C++ unit tests and an on-device Vulkan validation suite against real cached anime frames.

**Organization**: Tasks are grouped by user story to enable independent implementation and testing of each story.

## Format: `[ID] [P?] [Story] Description`

- **[P]**: Can run in parallel (different files, no dependencies)
- **[Story]**: Which user story this task belongs to (US1, US2, US3)
- Exact file paths are included in every task.

## Path Conventions

- Android app: `app/src/main/...`
- Native code/tests: `app/src/main/cpp/...`
- Host validation tooling: `tools/fg/...`
- Design docs: `specs/001-anime-frame-interpolation/...`

---

## Phase 1: Setup (Shared Infrastructure)

**Purpose**: Add the native C++/Vulkan build and CI provisioning required by all native work.

- [x] T001 Configure `app/build.gradle` with NDK `31.0.16996043-beta1` and CMake `3.22.1`, add `externalNativeBuild.cmake` pointing at `app/src/main/cpp/CMakeLists.txt`, keep existing ABI splits/packaging, and ensure the native test executable is not packaged into the APK.
- [x] T002 Create `app/src/main/cpp/CMakeLists.txt` to build `libanicli_fg.so` for the configured APK ABIs and a test-only `anicli_fg_tests` executable for arm64-v8a; link Vulkan, log, Android, and hardware-buffer/JNI libraries; add a custom target that compiles `app/src/main/cpp/shaders/*.comp` to embedded SPIR-V using the host `glslc` compiler.
- [x] T003 Update `.github/workflows/build.yml` and `.github/workflows/release.yml` to provision NDK `31.0.16996043-beta1` and CMake `3.22.1`, build debug/release APKs, build `anicli_fg_tests`, and upload the test binary as a CI artifact alongside the debug APKs; no local Gradle builds on the phone.

---

## Phase 2: Foundational (Blocking Prerequisites)

**Purpose**: Shared native types, Vulkan device/surface infrastructure, and interfaces needed before any user story implementation.

**⚠️ CRITICAL**: No user story work can begin until this phase is complete.

- [x] T004 [P] Define native types and status codes in `app/src/main/cpp/include/anicli/fg/types.h` for `SourceFrame` (`data-model.md`: `SourceFrame.sequence`, `SourceFrame.presentation_time_ns`, `SourceFrame.release_time_ns`, `SourceFrame.width`, `SourceFrame.height`, `SourceFrame.visible_rect`, `SourceFrame.rotation_degrees`, `SourceFrame.buffer`, `SourceFrame.color_space`, `SourceFrame.state`), `FramePair` (`data-model.md`: `FramePair.prev`, `FramePair.next`, `FramePair.source_period_ns`, `FramePair.is_cut`, `FramePair.is_static`, `FramePair.is_valid_for_interpolation`, `FramePair.timestep`), `MotionField` (`data-model.md`: `MotionField.forward`, `MotionField.backward`, `MotionField.confidence`, `MotionField.occlusion`, `MotionField.global_motion`, `MotionField.valid`), `InterpolationConfig` (`data-model.md`: `InterpolationConfig.enabled`, `InterpolationConfig.target_fps`, `InterpolationConfig.source_fps_tolerance`, `InterpolationConfig.max_lookahead_frames`, `InterpolationConfig.cut_threshold`, `InterpolationConfig.static_threshold`, `InterpolationConfig.confidence_threshold`, `InterpolationConfig.max_search_range_px`), and `VideoGeometry` (`data-model.md`: `VideoGeometry.coded_width`, `VideoGeometry.coded_height`, `VideoGeometry.visible_width`, `VideoGeometry.visible_height`, `VideoGeometry.pixel_aspect_ratio`, `VideoGeometry.rotation_degrees`, `VideoGeometry.surface_width`, `VideoGeometry.surface_height`).
- [x] T005 [P] Implement runtime Vulkan and input capability probing in `app/src/main/cpp/include/anicli/fg/capabilities.h` and `app/src/main/cpp/src/capabilities.cpp`, populating `DeviceCapabilities` (`data-model.md`: `DeviceCapabilities.vulkan_api`, `DeviceCapabilities.has_swapchain`, `DeviceCapabilities.has_android_surface`, `DeviceCapabilities.has_ahardwarebuffer_import`, `DeviceCapabilities.has_ycbcr_conversion`, `DeviceCapabilities.queue_families`, `DeviceCapabilities.swapchain_format`, `DeviceCapabilities.supported`) with API 28+ and extension/feature/format checks.
- [x] T006 [P] Implement Vulkan instance/device/queue/command-pool/fence RAII and device-lost/error status mapping in `app/src/main/cpp/include/anicli/fg/vulkan_context.h` and `app/src/main/cpp/src/vulkan_context.cpp`.
- [x] T007 [P] Implement decoder-buffer input in `app/src/main/cpp/include/anicli/fg/frame_input.h` and `app/src/main/cpp/src/frame_input.cpp`: `AHardwareBuffer` reference handling, external-memory `VkImage` import, `VkSamplerYcbcrConversion` setup, slot ring, and fence-gated release using `SourceFrame.buffer`, `SourceFrame.width`, `SourceFrame.height`, `SourceFrame.color_space`, and `SourceFrame.state` from `data-model.md`.
- [x] T008 [P] Implement output presentation in `app/src/main/cpp/include/anicli/fg/output_swapchain.h` and `app/src/main/cpp/src/output_swapchain.cpp`: `ANativeWindow` to `VkSurfaceKHR`, swapchain creation/recreation, resize/rotation/crop transform, mailbox/FIFO format selection, acquire/present, and surface-loss handling per `data-model.md`: `VideoGeometry.coded_width`, `VideoGeometry.coded_height`, `VideoGeometry.visible_width`, `VideoGeometry.visible_height`, `VideoGeometry.pixel_aspect_ratio`, `VideoGeometry.rotation_degrees`, `VideoGeometry.surface_width`, `VideoGeometry.surface_height`.
- [x] T009 [P] Declare the shared engine/interpolator interfaces in `app/src/main/cpp/include/anicli/fg/engine.h` and `app/src/main/cpp/include/anicli/fg/interpolator.h` following `contracts/native-framegen-api.md`, including `FrameTiming`, `SubmitResult`, `FrameInterpolator`, `FrameGenEngine`, and status codes.
- [x] T010 Add Java JNI declarations in `app/src/main/java/com/minhmc2077/aniclijava/framegen/FrameGenNative.java` and JNI entry points/status mapping/logging tagged `FrameGen` in `app/src/main/cpp/src/jni/framegen_jni.cpp` per `contracts/native-framegen-api.md`.

**Checkpoint**: Native types, capability probe, Vulkan infrastructure, input/output surfaces, and JNI boundary are ready.

---

## Phase 3: User Story 1 - High-quality anime motion interpolation during playback (Priority: P1) 🎯 MVP

**Goal**: Replace the Java/GLES renderer with a C++/Vulkan anime interpolation engine that produces smooth, artifact-controlled 60/120 fps playback from 24 fps anime and handles cuts, static holds, pans, seeks, and fallback safely.

**Independent Test**: Play a cached 24 fps anime episode with frame generation off/on on the target phone; compare smoothness and artifact behavior, verify audio sync, pause/seek/rotate/episode-change handling, and confirm forced fallback returns to direct playback without a dialog.

### Tests for User Story 1 (write first; confirm fail before implementation)

- [x] T011 [P] [US1] Add C++ tests in `app/src/main/cpp/tests/test_timing.cpp` and `app/src/main/cpp/tests/test_session.cpp` for 23.976/24 fps acceptance, non-24 bypass, 24→60/120 cadence and timestep bracketing, stale-frame rejection, seek/discontinuity resets, and `PlaybackSession` state transitions; use timestamp/scalar inputs only.
- [x] T012 [P] [US1] Add C++ tests in `app/src/main/cpp/tests/test_math.cpp` for flow-vector consistency, warp coordinate math, cut/static threshold logic, and confidence/occlusion threshold decisions; use scalar/vector math only with no drawn or synthetic image fixtures.

### Implementation for User Story 1

- [x] T013 [US1] Implement source timing and pair scheduling in `app/src/main/cpp/src/timing.cpp` and `app/src/main/cpp/include/anicli/fg/timing.h`: PTS interval estimation, 23.976/24 fps gating, target 60/120 cadence, presentation-time bracketing, seek/discontinuity reset, and stale sequence rejection per `data-model.md`: `SourceFrame.presentation_time_ns`, `SourceFrame.release_time_ns`, `SourceFrame.sequence`, `FramePair.source_period_ns`, `FramePair.timestep`, `InterpolationConfig.source_fps_tolerance`, `InterpolationConfig.max_lookahead_frames`, `PlaybackSession.source_fps_estimate`, `PlaybackSession.last_presentation_ns`.
- [x] T014 [US1] Implement preprocessing and pair classification in `app/src/main/cpp/shaders/preprocess.comp`, `app/src/main/cpp/shaders/classify.comp`, `app/src/main/cpp/include/anicli/fg/classifier.h`, and `app/src/main/cpp/src/classifier.cpp` for luma/edge/histogram computation, scene-cut detection, and static/limited-animation hold detection per `data-model.md`: `FramePair.is_cut`, `FramePair.is_static`, `FramePair.is_valid_for_interpolation`, `InterpolationConfig.cut_threshold`, `InterpolationConfig.static_threshold`.
- [x] T015 [US1] Implement global motion and hierarchical bidirectional motion estimation in `app/src/main/cpp/shaders/global_motion.comp`, `app/src/main/cpp/shaders/tile_match.comp`, `app/src/main/cpp/shaders/flow_refine.comp`, `app/src/main/cpp/shaders/flow_confidence.comp`, and `app/src/main/cpp/src/interpolator.cpp`, including temporal prediction, edge-weighted matching cost, forward/backward flow, and confidence maps per `data-model.md`: `MotionField.forward`, `MotionField.backward`, `MotionField.global_motion`, `MotionField.confidence`, `MotionField.valid`, `InterpolationConfig.max_search_range_px`, `InterpolationConfig.confidence_threshold`.
- [x] T016 [US1] Implement edge-guided motion refinement, occlusion masks, and anime-oriented synthesis in `app/src/main/cpp/shaders/edge_filter.comp`, `app/src/main/cpp/shaders/occlusion.comp`, `app/src/main/cpp/shaders/synthesize.comp`, and `app/src/main/cpp/shaders/present.comp`: no cross-fade on occlusion/inconsistency, no cross-cut blending, preserve line art/flat color, edge-aware resampling, and correct color/geometry transform per `data-model.md`: `MotionField.occlusion`, `FramePair.timestep`, `SourceFrame.color_space`, `SourceFrame.visible_rect`, `SourceFrame.rotation_degrees`, `SourceFrame.width`, `SourceFrame.height`, `VideoGeometry.rotation_degrees`, `VideoGeometry.visible_width`, `VideoGeometry.visible_height`.
- [x] T017 [US1] Finish `FrameInterpolator` resource/pipeline management in `app/src/main/cpp/src/interpolator.cpp`: descriptor sets, shader modules, image layouts/barriers, command buffers, fences/semaphores, preallocated intermediates, and zero steady-state heap allocation; reuse the same core path from the test executable.
- [x] T018 [US1] Implement `FrameGenEngine` and `PlaybackSession` state machine in `app/src/main/cpp/src/engine.cpp`: frame ring, pair management, pause/resume, seek/large-PTS reset, non-24 bypass, unsupported-input bypass, device/surface loss fallback, and cleanup per `data-model.md`: `PlaybackSession.state`, `PlaybackSession.geometry`, `PlaybackSession.config`, `PlaybackSession.ring`, `PlaybackSession.pair`, `PlaybackSession.motion`, `PlaybackSession.display_refresh_hz`, `PlaybackSession.source_fps_estimate`, `PlaybackSession.last_presentation_ns`, plus `SourceFrame.buffer`, `SourceFrame.state`, `FramePair.prev`, `FramePair.next`, `MotionField.valid`.
- [x] T019 [US1] Replace the Java/GLES `FrameGenController` implementation in `app/src/main/java/com/minhmc2077/aniclijava/framegen/FrameGenController.java` with a thin `ImageReader` + `Choreographer` + JNI wrapper implementing the `Listener` contract, submitting hardware buffers/timestamps (`SourceFrame.presentation_time_ns`, `SourceFrame.release_time_ns`, `SourceFrame.buffer`, `SourceFrame.state`), presenting via `nativeRender`, and reporting `onFailure`/`onBypass`; remove all EGL/GLES20 shader code from the file.
- [x] T020 [US1] Update `app/src/main/java/com/minhmc2077/aniclijava/ui/PlayerActivity.java` to register frame timing metadata with the controller, forward video size/rotation/geometry, switch to `playDirect()` on `onFailure` or `onBypass`, preserve pause/resume/seek/episode-change/rotation lifecycle behavior, and keep `setTargetFps` updates wired to settings.

**Checkpoint**: User Story 1 is functional and independently testable through real anime playback and unit tests; fallback works without dialogs.

---

## Phase 4: User Story 2 - Enable frame generation without misleading warnings (Priority: P2)

**Goal**: Make frame-generation enable and 60/120 target selection immediate, with no warning or confirmation dialogs, and keep settings persistence.

**Independent Test**: Open Settings; toggle frame generation on/off and select 60/120 fps targets; confirm no dialog appears, the selected values persist after leaving/reopening Settings, and `strings.xml` contains no old warning text.

- [x] T021 [P] [US2] Update `app/src/main/java/com/minhmc2077/aniclijava/ui/SettingsActivity.java` so `setUpFrameGen` applies enable/disable immediately and `pickFrameGenFps` applies 60/120 immediately; delete `confirmFrameGenEnable` and `confirmFrameGenFps120`; keep persisted `frame_gen` and `frame_gen_fps` behavior per `data-model.md`: `InterpolationConfig.enabled`, `InterpolationConfig.target_fps`.
- [x] T022 [P] [US2] Update `app/src/main/res/values/strings.xml` to remove the old frame-generation warning titles/messages/confirm labels and 120 fps warning text, and set `settings_frame_gen_hint` to a short factual description of 24 fps anime interpolation; keep the existing 60/120 labels.

**Checkpoint**: User Story 2 is complete and independently testable in Settings without touching the native engine.

---

## Phase 5: User Story 3 - On-device validation with real cached anime frames (Priority: P3)

**Goal**: Provide a C++ on-device Vulkan validation suite that pulls real frames from the smallest cached anime episode over ADB, verifies quality/performance/cut/static/bypass behavior, and emits a pass/fail JSON report with non-zero exit on failure.

**Independent Test**: From the target phone with cached anime, run `tools/fg/extract_test_frames.sh` then `tools/fg/run_on_device.sh`; report must show `RealCachedAnime` provenance, no synthetic inputs, all checks passing, and exit code `0`; corrupt/synthetic manifests and threshold failures must return non-zero.

### Tests for User Story 3

- [x] T023 [P] [US3] Implement fixture manifest parsing/validation and JSON report writing plus unit tests in `app/src/main/cpp/tests/fixture.cpp`, `app/src/main/cpp/tests/report.cpp`, and `app/src/main/cpp/tests/test_fixture.cpp`: enforce `TestFrameSequence` (`data-model.md`: `TestFrameSequence.source_episode`, `TestFrameSequence.source_path`, `TestFrameSequence.provenance`, `TestFrameSequence.width`, `TestFrameSequence.height`, `TestFrameSequence.pixel_format`, `TestFrameSequence.frames`, `TestFrameSequence.segments`) including real-only provenance and minimum corpus rules; emit `QualityReport` (`data-model.md`: `QualityReport.schema_version`, `QualityReport.device`, `QualityReport.source`, `QualityReport.cases`, `QualityReport.performance`, `QualityReport.aggregate`, `QualityReport.result`) with exit codes 0/1/2/3 per `contracts/validation-cli.md`.
- [x] T024 [P] [US3] Implement real-frame quality and performance metrics in `app/src/main/cpp/tests/quality_metrics.cpp` and unit tests in `app/src/main/cpp/tests/test_quality_metrics.cpp`: cut-blend check, static-hold stability, ghost/double-edge, line-art/color fidelity, GPU time and achieved output rate, and aggregate pass/fail thresholds; no drawn/synthetic image fixtures.
- [x] T025 [US3] Implement the on-device Vulkan integration test runner in `app/src/main/cpp/tests/test_main.cpp` and `app/src/main/cpp/tests/test_engine_vulkan.cpp`: parse `--fixture-dir`, `--report`, `--target-fps`; load real raw frames from the manifest; run offscreen `FrameInterpolator`/engine cases for cuts, static holds, motion, non-24 bypass, fallback, 60/120 performance, and Vulkan capability failure; print concise console summary and write the JSON report.

### Implementation for User Story 3

- [x] T026 [P] [US3] Implement `tools/fg/extract_test_frames.sh`: discover the ADB device/serial, inspect `/data/user/0/com.minhmc2077.aniclijava/cache/media` Media3 `SimpleCache` spans, group/reconstruct the smallest complete cached anime episode, pull it, use host `ffmpeg` to extract real consecutive 24 fps frames plus pan/motion/static/action/cut windows, write `manifest.json` with `TestFrameSequence` fields and real-only provenance, and fail without fabricating frames when no real cache data exists.
- [x] T027 [P] [US3] Implement `tools/fg/run_on_device.sh`: push `anicli_fg_tests` and the fixture directory to `/data/local/tmp/anicli_fg/`, run the binary with fixture/report/target-fps arguments, pull the JSON report, print a summary, propagate exit code, and clean up device temp files unless `--keep` is passed.

**Checkpoint**: User Story 3 is independently runnable from the host against the target phone and produces a machine-readable pass/fail report using only real cached anime frames.

---

## Phase 6: Polish & Cross-Cutting Concerns

**Purpose**: Final cleanup, performance/thermal validation, and end-to-end verification across all stories.

- [x] T028 [P] Audit and remove any remaining obsolete GLES/Java frame-generation code, dead imports, warning resources, and misleading references across `app/src/main/java/com/minhmc2077/aniclijava/framegen/FrameGenController.java`, `app/src/main/java/com/minhmc2077/aniclijava/ui/SettingsActivity.java`, and `app/src/main/res/values/strings.xml`.
- [x] T029 [P] Add/verify spam-limited `FrameGen` diagnostic logging and status-code handling in `app/src/main/cpp/src/engine.cpp`, `app/src/main/cpp/src/interpolator.cpp`, and `app/src/main/cpp/src/jni/framegen_jni.cpp`, ensuring no per-frame heap allocation or blocking dialog path.
- [x] T030 Tune steady-state Vulkan synchronization, frame-ring reuse, thermal pressure handling, and scheduling in `app/src/main/cpp/src/interpolator.cpp` and `app/src/main/cpp/src/engine.cpp`; validate 10-minute 60 fps target and 5-minute 120 fps target playback budgets on the target phone.
- [ ] T031 Verify the full CI build produces all ABI debug/release APKs plus `anicli_fg_tests`, then run the `specs/001-anime-frame-interpolation/quickstart.md` validation scenarios on the target SM-A556E, including real-frame ADB tests, no-warning settings check, manual playback, non-24 bypass, and forced fallback.

---

## Dependencies & Execution Order

### Phase Dependencies

- **Setup (Phase 1)**: No dependencies; T001–T003 can start immediately, but T002 depends on T001's build configuration.
- **Foundational (Phase 2)**: Depends on Phase 1. T004 must precede T005–T010; T005–T009 can proceed in parallel once T004 exists; T010 follows T009.
- **User Story 1 (Phase 3)**: Depends on Foundational. T011–T012 tests are written first; T013–T020 follow in order where files overlap.
- **User Story 2 (Phase 4)**: Depends on Foundational per workflow but has no native dependency; T021 and T022 can run in parallel.
- **User Story 3 (Phase 5)**: Depends on Foundational and can start after T023/T024; tests T023–T025 follow tests-first ordering where practical; T026 and T027 are independent host scripts.
- **Polish (Phase 6)**: Depends on US1, US2, and US3 completion; T028–T029 can run in parallel before T030/T031.

### User Story Dependencies

- **US1 (P1)**: Independent MVP after Foundational. No dependency on US2 or US3.
- **US2 (P2)**: Independent UI/settings change; no dependency on US1/US3.
- **US3 (P3)**: Builds on the shared native interfaces and US1 `FrameInterpolator`; the host scripts T026/T027 are independent of US1 implementation details.

### Within Each User Story

- Tests before implementation: T011–T012 before T013–T020; T023–T025 before final on-device run.
- Shared types/interfaces before implementations.
- Core algorithm before player/JNI integration; settings UI independent.
- Each story checkpoint must pass before moving to polish.

---

## Parallel Execution Examples

### User Story 1

```text
Run together: T011 (timing/session tests) and T012 (math tests)
After T011/T012 fail as expected: T014 (preprocess/classify) and T015 (motion estimation) can be developed in parallel after T013 identifies shared shader layouts.
```

### User Story 2

```text
Run together: T021 (SettingsActivity dialog removal) and T022 (strings.xml warning/hint cleanup)
```

### User Story 3

```text
Run together: T023 (fixture/report), T024 (quality metrics), T026 (cache/frame extractor), T027 (device runner)
Then run T025 (Vulkan integration runner) after T023/T024 and the US1 interpolator core exist.
```

---

## Implementation Strategy

### MVP First (User Story 1 Only)

1. Complete Phase 1 setup and Phase 2 foundational native/Vulkan infrastructure.
2. Write and confirm failing Tests T011–T012.
3. Implement T013–T020 for the Vulkan anime interpolation engine and player integration.
4. **STOP and VALIDATE**: run unit tests and play real cached 24 fps anime on the target phone; verify 60 fps target, cuts, static holds, pans, seek/pause/rotation, non-24 bypass, and fallback.
5. Deploy/demo the MVP.

### Incremental Delivery

1. Setup + Foundational → native build and shared Vulkan foundation ready.
2. US1 → high-quality anime playback works and is independently testable.
3. US2 → settings no longer nag with misleading warnings; independently testable in UI.
4. US3 → real cached anime frame validation suite and report tooling; independently runnable over ADB.
5. Polish → cleanup, performance/thermal tuning, full quickstart verification.

### Parallel Team Strategy

1. Team completes Setup + Foundational together.
2. Once Foundational is done:
   - Developer A: US1 native engine and player integration.
   - Developer B: US2 settings/strings cleanup.
   - Developer C: US3 fixture/report/extraction scripts.
3. Integrate at checkpoints; final polish tasks T028–T031 run after all stories complete.

---

## Notes

- `[P]` tasks touch different files and have no incomplete-task dependency.
- `[US1]`/`[US2]`/`[US3]` labels map directly to spec.md user stories.
- All constrained data-model fields are explicitly cited in at least one implementing task (T004, T005, T007, T008, T013–T018, T021, T023, T026).
- Test fixtures for interpolation quality must always be real cached anime frames; never draw vector/synthetic test images.
- Do not build Gradle/NDK artifacts locally on the phone; use GitHub CI artifacts and ADB transfer.
