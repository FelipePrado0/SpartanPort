#!/usr/bin/env bash
# Live A/B sessions of one toggle bit in City of Olympia: each session starts the game, walks the
# recorded route, then runs tools/ab_abba.sh (on-off-off-on) while the camera is still.
# Needs PERF_SETTINGS and PERF_SAVES (perf/README.md); PERF_MONITOR picks the display.
# usage: perf/auto/ab_sessions.sh <out prefix> <bit> <sessions> [base mask=0] [scenario] [groups=4]
# Triage: 1 session, groups=2 with native-ab-short.toml (about 3 min of A/B, sees gains of ~6% and
# up); confirmation before a commit: 2 sessions, groups=4 with native-ab-long.toml (~4% and up).
set -euo pipefail
cd "$(dirname "$0")/../.."
prefix=$1 bit=$2 count=$3 base=${4:-0}
scenario=${5:-perf/auto/scenarios/checks/cidade-olimpia-ab-long.toml} groups=${6:-4}
for k in $(seq 1 "$count"); do
    out=perf/results/$prefix-$k
    mkdir -p "$out"
    # PERF_GPU_LOAD_TEST=1: a test that loads the GPU on purpose skips the free-GPU wait.
    [ -n "${PERF_GPU_LOAD_TEST:-}" ] || python perf/auto/wait_free.py
    python perf/auto/run_scenario.py --scenario "$scenario" \
        --cache warm --warmup 0 --runs 1 --toggles "$base" --out "$out" > "$out/harness.log" 2>&1 &
    pid=$!
    sleep 5
    d=""
    for _ in $(seq 1 200); do
        kill -0 "$pid" 2>/dev/null || break
        d=$(ls -d "$out"/*/ 2>/dev/null | tail -1 || true)
        [ -n "$d" ] && grep -q 'pad replay finished' "${d}session.log" 2>/dev/null && break
        sleep 3
    done
    if [ -z "$d" ] || ! grep -q 'pad replay finished' "${d}session.log" 2>/dev/null; then
        echo "== session $k: the route did not end; $out/harness.log:"
        tail -3 "$out/harness.log"
        wait $pid || true
        continue
    fi
    sleep 15
    echo "== session $k: $d"
    bash tools/ab_abba.sh "${d}session.log" "${d}toggles" "$bit" "$groups" 22 "$base" | tail -2
    # Both sides' picture in the same session.
    echo $((base | bit)) > "${d}toggles"; sleep 3; python perf/auto/shot.py "${d}ab-set.png" || true
    echo "$base" > "${d}toggles"; sleep 3; python perf/auto/shot.py "${d}ab-clear.png" || true
    if [ -f "${d}ab-set.png" ] && [ -f "${d}ab-clear.png" ]; then
        python perf/auto/image_diff.py "${d}ab-clear.png" "${d}ab-set.png" | tail -1 || true
    fi
    wait $pid || true
    echo "faults: $(grep -c 'Fault\|Unhandled\|Assert' "${d}session.log" || true)"
done
