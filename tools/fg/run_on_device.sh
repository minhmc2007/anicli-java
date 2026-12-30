#!/usr/bin/env bash
set -euo pipefail
SERIAL=""
FIXTURE=""
BINARY=""
REPORT=""
FPS=60
KEEP=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --serial) SERIAL="$2"; shift 2;;
    --fixture-dir) FIXTURE="$2"; shift 2;;
    --binary) BINARY="$2"; shift 2;;
    --report) REPORT="$2"; shift 2;;
    --target-fps) FPS="$2"; shift 2;;
    --keep) KEEP=1; shift;;
    *) echo "unknown argument: $1" >&2; exit 2;;
  esac
done
if [[ -z "$FIXTURE" || -z "$BINARY" || -z "$REPORT" ]]; then
  echo "usage: $0 --fixture-dir <dir> --binary <path> --report <json> [--serial s] [--target-fps 60|120] [--keep]" >&2
  exit 2
fi
if [[ ! -f "$BINARY" ]]; then echo "binary not found: $BINARY" >&2; exit 2; fi
if [[ ! -f "$FIXTURE/manifest.json" ]]; then echo "fixture manifest missing: $FIXTURE/manifest.json" >&2; exit 2; fi
if [[ "$FPS" != "60" && "$FPS" != "120" ]]; then echo "target-fps must be 60 or 120" >&2; exit 2; fi

resolve_serial() {
  local devs
  devs=$(adb devices 2>/dev/null | awk 'NR>1 && $2=="device"{print $1}')
  if [[ -n "$SERIAL" ]]; then
    if ! grep -qx "$SERIAL" <<<"$devs"; then
      adb connect "$SERIAL" >/dev/null 2>&1 || true
      devs=$(adb devices 2>/dev/null | awk 'NR>1 && $2=="device"{print $1}')
    fi
    if grep -qx "$SERIAL" <<<"$devs"; then echo "$SERIAL"; return 0; fi
    return 1
  fi
  if [[ $(wc -l <<<"$devs") -eq 1 ]]; then echo "$devs"; return 0; fi
  local port
  for attempt in 1 2 3 4 5; do
    for port in $(ss -tlnp 2>/dev/null | awk '/adbd/{match($4,/:[0-9]+$/); print substr($4,RSTART+1)}'); do
      adb connect "127.0.0.1:$port" >/dev/null 2>&1 || true
    done
    devs=$(adb devices 2>/dev/null | awk 'NR>1 && $2=="device"{print $1}')
    if [[ $(wc -l <<<"$devs") -ge 1 ]]; then echo "$devs" | head -n1; return 0; fi
    sleep 1
  done
  return 1
}
if ! SERIAL=$(resolve_serial); then echo "no adb device available" >&2; exit 3; fi

BASE=/data/local/tmp/anicli_fg
ADB=(adb -s "$SERIAL")
"${ADB[@]}" shell "rm -rf $BASE && mkdir -p $BASE" >/dev/null
"${ADB[@]}" push "$BINARY" "$BASE/anicli_fg_tests" >/dev/null
"${ADB[@]}" shell "chmod 755 $BASE/anicli_fg_tests"
FIX_NAME=$(basename "$FIXTURE")
"${ADB[@]}" shell "mkdir -p $BASE/fixture"
"${ADB[@]}" push "$FIXTURE/." "$BASE/fixture/" >/dev/null
mkdir -p "$(dirname "$REPORT")"
RC=0
"${ADB[@]}" shell "$BASE/anicli_fg_tests --fixture-dir $BASE/fixture --report $BASE/report.json --target-fps $FPS" || RC=$?
OUT_REPORT=$(mktemp)
for attempt in 1 2 3 4 5; do
  "${ADB[@]}" exec-out "cat $BASE/report.json" > "$OUT_REPORT" 2>/dev/null || true
  [[ -s "$OUT_REPORT" ]] && break
  sleep 1
done
if [[ -s "$OUT_REPORT" ]]; then
  cp "$OUT_REPORT" "$REPORT"
else
  echo "report was not produced on device" >&2
  RC=${RC:-1}
  [[ "$RC" -eq 0 ]] && RC=1
fi
rm -f "$OUT_REPORT"
if [[ "$KEEP" -eq 0 ]]; then
  "${ADB[@]}" shell "rm -rf $BASE /data/local/tmp/anicli_fg_pull_list.txt" >/dev/null 2>&1 || true
fi

FINAL=0
python3 - "$REPORT" <<'PY' || FINAL=$?
import json, sys
p = sys.argv[1]
try:
    r = json.load(open(p))
except Exception as e:
    print(f"invalid pulled report: {e}")
    sys.exit(1)
print(f"schema={r.get('schema_version')} result={r.get('result')} provenance={r.get('source',{}).get('provenance')} synthetic={r.get('synthetic_inputs_used')}")
agg = r.get("aggregate", {})
print(f"frames={agg.get('frame_count')} passed_cases={agg.get('passed_cases')} failed_cases={agg.get('failed_cases')} failed={agg.get('failed_checks')}")
for c in r.get("cases", []):
    if not c.get("passed"):
        print(f"  FAIL {c.get('id')}: {c.get('error')}")
if r.get("result") != "PASS" or r.get("source",{}).get("provenance") != "RealCachedAnime" or r.get("synthetic_inputs_used") is not False:
    sys.exit(1)
PY
if [[ "$RC" -ne 0 ]]; then exit "$RC"; fi
if [[ "$FINAL" -ne 0 ]]; then exit 1; fi
echo "PASS: report=$REPORT"
