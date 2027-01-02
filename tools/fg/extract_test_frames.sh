#!/usr/bin/env bash
set -euo pipefail
# Works from POSIX/bash hosts; resolves adbd loopback automatically in helper.
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
exec python3 "$SCRIPT_DIR/extract_cache_frames.py" "$@"
