#!/bin/bash
# SPDX-License-Identifier: MIT
# No installer. Only an explicit live mode may open the application's GPU client.
set -euo pipefail
umask 077
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
base=$(cd "$(dirname "$0")" && pwd -P)
cd "$base"
if [[ $# != 1 ]]; then
    echo "usage: ./run-surface.sh --check | --probe | --bo | --smoke | --full" >&2
    exit 2
fi
case "$1" in
    --check|--probe|--bo|--smoke|--full) ;;
    *) echo 'Unknown mode. Start with --check.' >&2; exit 2 ;;
esac
if env | grep -E '^(DYLD_|KMD_|NM_|NATIVE_METAL_|SURFACE_|TU_|XNU_CPU_|VK_|MTL_|METAL_DEVICE_)' >/dev/null; then
    echo 'Refusing inherited driver or test overrides. Use an unmodified shell.' >&2
    exit 2
fi
shasum -a 256 -c SHA256SUMS
for executable in NativeMetalX285.bundle surface_bo x2-render x2-inspect x2-compare x2-85-replay x2-turnip; do
    codesign --verify --strict "$executable"
done
./x2-inspect --load
if [[ $1 == --check ]]; then
    echo 'PASS package and bundle load. No service requested.'
    exit 0
fi
if [[ $(uname -m) != arm64 || $EUID == 0 ]]; then
    echo 'Use a regular arm64 desktop session.' >&2
    exit 2
fi
run=$(mktemp -d "$base/run-XXXXXX")
echo "Logs in $run"
trap 'rc=$?; if (( rc != 0 )); then echo "STOP rc=$rc. Preserve $run and the matching kernel log. No automatic retry." >&2; fi' EXIT
mkdir "$run/tmp" "$run/cache"
export TMPDIR="$run/tmp/" NATIVE_METAL_CACHE_DIR="$run/cache"
sw_vers > "$run/system.log"
date -u >> "$run/system.log"
cat BUILD.txt >> "$run/system.log"
./x2-inspect --surface 2>&1 | tee "$run/probe.log"
if [[ $1 == --probe ]]; then
    echo 'No submissions. Check the same-session geometry in the kernel log.'
    exit 0
fi
if [[ $1 == --bo ]]; then
    ./surface_bo --surface 2>&1 | tee "$run/bo.log"
    grep -q '^PASS mode=surface submitted=100 completed=100 write_bytes=256 sentinels=ok faults=0 ' "$run/bo.log"
    echo 'Check kernel task, geometry and register counters before drawing.'
    exit 0
fi

source "$base/render-pair.sh"
full=0
frames=4
sizes=(64)
if [[ $1 == --full ]]; then
    full=1
    frames=100
    sizes+=(2880)
fi
for width in "${sizes[@]}"; do
    height=64
    if [[ $width == 2880 ]]; then height=1920; fi
    for scene in triangle texture blend hole same split; do
        for fmt in bgra rgba; do
            for timing in immediate delayed; do
                folder="$run/${width}x${height}-$scene-$fmt-$timing"
                mkdir "$folder"
                cd "$folder"
                if (( full )); then render turnip "$width" "$height" "$frames" "$scene" "$fmt" "$timing"; fi
                render native "$width" "$height" "$frames" "$scene" "$fmt" "$timing"
            done
        done
    done
done
echo "PASS $1 application checks. Inspect the matching kernel log before any further tests." | tee -a "$run/cases.log"
