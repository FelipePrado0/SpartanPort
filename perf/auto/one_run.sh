#!/usr/bin/env bash
# One warm run of a scenario after the GPU is free; prints run id, FPS, draws per frame and crashes.
# Needs PERF_SETTINGS and PERF_SAVES (perf/README.md); PERF_MONITOR picks the display.
# usage: perf/auto/one_run.sh <scenario.toml> <out dir> [toggles=0]
set -euo pipefail
cd "$(dirname "$0")/../.."
python perf/auto/wait_free.py
mkdir -p "$2"
status=0
python perf/auto/run_scenario.py --scenario "$1" --cache warm --warmup 0 --runs 1 \
    --toggles "${3:-0}" --out "$2" > "$2/harness.log" 2>&1 || status=$?
# The harness's own result line: an older run's JSON in the same folder is never read.
f=$(sed -n 's/^result: //p' "$2/harness.log" | tail -1)
[ -n "$f" ] || { tail -3 "$2/harness.log"; exit 1; }
python - "$f" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
s = d["summary"]
print((d.get("run_ids") or [""])[-1], s["fps_median"], s["draws_per_frame_median"], "crashes", s["crashes"],
      s["crash_line"][:90], d.get("infra_fail") or "")
PY
exit "$status"
