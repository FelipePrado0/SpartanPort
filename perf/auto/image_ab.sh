#!/usr/bin/env bash
# Screenshot of the still scene with a toggle mask A and B, then image_diff.py between them.
# Two runs with the same mask first measure the noise between runs (a still scene can still
# animate: fire, water), which the A/B difference is read against.
# usage: perf/auto/image_ab.sh <out dir> <mask A> <mask B> [min PSNR=40]
set -euo pipefail
cd "$(dirname "$0")/../.."
out=$1 a=$2 b=$3 min=${4:-40}
scenario=perf/auto/scenarios/checks/native-image.toml
shot() {
    local line
    line=$(bash perf/auto/one_run.sh "$scenario" "$out/$1" "$2") || { echo "$line" >&2; return 1; }
    line=${line##*$'\n'}  # one_run.sh's result line (after wait_free.py's): this run's id first
    echo "$out/$1/${line%% *}/scene.png"
}
a1=$(shot a1 "$a"); a2=$(shot a2 "$a"); b1=$(shot b1 "$b")
echo "noise (A vs A): $(python perf/auto/image_diff.py "$a1" "$a2")"
echo "A vs B:         $(python perf/auto/image_diff.py "$a1" "$b1" --map "$out/diff.png" --min-psnr "$min")"
