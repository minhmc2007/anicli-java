# Contract: On-Device Validation CLI

## `tools/fg/extract_test_frames.sh`

**Purpose**: Acquire real decoded anime frames from the phone's app cache for native tests.

**Invocation**:
```text
tools/fg/extract_test_frames.sh \
  --serial <adb-serial> \
  --package com.minhmc2077.aniclijava \
  --out <host-fixture-dir> \
  [--frames 100] \
  [--resolution source]
```

**Behavior contract**:
- Resolve the ADB device serial; if omitted, discover the single connected device (using the environment's adbd loopback port if needed).
- Locate the app cache directory `/data/user/0/<package>/cache/media` (try root/`su` access, then `run-as` for debug builds).
- Enumerate Media3 `SimpleCache` span files; group by cache key/episode; select the smallest reconstructable complete episode. Record provenance metadata (package, cache key, episode label, byte size).
- Pull/reconstruct the episode data and decode with host `ffmpeg` at native 24 fps into raw frames. Select at least 100 frames covering character motion, camera pan, static/limited-animation holds, fast action, and at least 5 scene cuts by scanning scene changes; if the smallest episode lacks enough cuts, fall back to the next smallest cached episode and record why.
- Write frames + manifest to `--out`: `manifest.json`, `frames/NNNNNN.yuv` (or `.rgba`), and timing metadata. Raw format, dimensions, pixel format, PTS, and segment labels must be in the manifest.
- Must fail with non-zero exit and no fabricated frames if no real cached anime data is available.
- Must refuse to emit or accept synthetic/vector test images.

**Manifest fields**:
```json
{
  "provenance": "RealCachedAnime",
  "package": "com.minhmc2077.aniclijava",
  "source_episode": "...",
  "source_bytes": 123456789,
  "width": 1920,
  "height": 1080,
  "pixel_format": "yuv420p",
  "source_fps": 23.976,
  "frames": [{"path": "frames/000000.yuv", "pts_ns": 0}],
  "segments": [{"start": 0, "end": 24, "label": "pan"}, {"start": 25, "end": 25, "label": "cut"}]
}
```

## `tools/fg/run_on_device.sh`

**Invocation**:
```text
tools/fg/run_on_device.sh \
  --serial <adb-serial> \
  --fixture-dir <host-fixture-dir> \
  --binary <host-path-to-anicli_fg_tests> \
  --report <host-output.json> \
  [--target-fps 60|120]
```

**Behavior contract**:
- Push the test binary `anicli_fg_tests` and fixture directory to `/data/local/tmp/anicli_fg/`.
- Run the binary on the device with `fixture_dir`, `--report`, and `--target-fps`.
- Pull the JSON report back to `--report`, print a concise summary, and propagate the binary's exit code.
- Clean up temporary device files unless `--keep` is passed.
- Never claim pass without a valid pulled report and exit code `0`.

## Native test executable `anicli_fg_tests`

**Command line**:
```text
anicli_fg_tests --fixture-dir <dir> --report <json-path> [--target-fps 60|120]
```

**Test cases (minimum)**:
- `corpus_provenance`: manifest is real cached anime, frames >= 100, cuts >= 5, no synthetic marker.
- `cut_no_blend`: cut pairs produce source frames, no blended intermediate.
- `static_hold_stability`: static pairs show no shimmer/synthetic motion.
- `motion_quality`: character motion/pan/action frames pass ghost, double-edge, and line-sharpness metrics.
- `non24_bypass`: non-24 sequence selects bypass and produces zero synthesized frames.
- `performance_60` and `performance_120`: steady-state interpolation throughput and GPU frame times meet budgets.
- `vulkan_offscreen`: the Vulkan device/pipeline initializes and validates output on the target GPU.

**Exit codes**:
- `0`: all mandatory checks passed.
- `1`: threshold/quality/performance failure.
- `2`: invalid/missing fixture or manifest/provenance error.
- `3`: Vulkan/device unsupported or initialization failure.

**Report contract**: JSON matching `QualityReport` in [data-model.md](../data-model.md), including `source.provenance == "RealCachedAnime"`, per-case metrics/thresholds, and `synthetic_inputs_used == false`.
