# Quickstart Validation: Anime Frame Interpolation

## Prerequisites

- Target phone `SM-A556E` connected over ADB. Find the adbd port with `ss -tlnp | grep -E 'adbd|:5555'`, connect with `adb connect 127.0.0.1:<port>`, confirm `adb devices -l` shows `device`.
- Debug APK and arm64-v8a `anicli_fg_tests` binary built by GitHub CI (`Build APK` workflow) and downloaded from artifacts. Do not run Gradle/NDK builds on the phone.
- At least one cached anime episode in the app cache (`/data/user/0/com.minhmc2077.aniclijava/cache/media`) or ability to play/download one in the app.
- Host tools: `adb`, `ffmpeg`, `jq`, `python3`.

## Install App

```sh
adb -s 127.0.0.1:<port> install -r path/to/anicli-java-debug-universal.apk
```

## Native On-Device Validation

1. Extract real frames from the smallest cached anime episode over ADB:

```sh
tools/fg/extract_test_frames.sh \
  --serial 127.0.0.1:<port> \
  --package com.minhmc2077.aniclijava \
  --out /tmp/opencode/fg-fixture \
  --frames 100
```

Expected: manifest reports `"provenance": "RealCachedAnime"`, at least 100 frames, at least 5 cut segments, and covers motion/pan/static/action. The script must fail instead of fabricating frames if no cached anime exists.

2. Run the C++ Vulkan test suite on the phone:

```sh
tools/fg/run_on_device.sh \
  --serial 127.0.0.1:<port> \
  --fixture-dir /tmp/opencode/fg-fixture \
  --binary path/to/anicli_fg_tests \
  --report /tmp/opencode/fg-report.json \
  --target-fps 60
```

Expected: exit code `0`, `result: "PASS"`, `synthetic_inputs_used: false`, all mandatory cases pass (`cut_no_blend`, `static_hold_stability`, `motion_quality`, `non24_bypass`, `performance_60`, `performance_120`, `vulkan_offscreen`).

3. Inspect the report:

```sh
jq '{result, cases: .cases | map({id, pass, metrics}), performance, source}' /tmp/opencode/fg-report.json
```

## Manual Playback Validation

1. Open Settings and toggle frame generation on. No warning or confirmation dialog appears; the setting persists after leaving and reopening Settings.
2. Select 60 fps and 120 fps targets. Neither selection shows a warning dialog.
3. Play a cached 24 fps anime episode and compare frame generation off/on:
   - motion and camera pans are smoother with no visible ghosting, double edges, or warped outlines;
   - scene cuts are not blended;
   - audio stays in sync;
   - seeking, pausing, rotating, backgrounding, and changing episodes leave no stale frames or crashes.
4. Play a non-24 fps source. Playback stays on the direct path with no synthesized frames and no error dialog.
5. If Vulkan is unavailable or forced to fail, playback falls back to direct playback without crash or blocking dialog; logcat tag `FrameGen` records the reason.

## Settings/Warning Check

Verify `strings.xml`/SettingsActivity no longer reference the old frame-generation warning dialogs and that the settings hint is a short factual description. `grep -R "frame_gen_warning\|frame_gen_fps_120_message" app/src/main` should return no matches after implementation.
