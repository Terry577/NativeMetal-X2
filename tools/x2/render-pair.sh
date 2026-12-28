# SPDX-License-Identifier: MIT
# Keep each renderer and comparator in a separate process. A successful
# frame sends a one-byte acknowledgement back through a private FIFO.
# With pipefail a post-read telemetry failure still fails the case.
render() {
    local backend="$1" w="$2" h="$3" frames="$4" scene="$5" fmt="$6" timing="$7"
    local exe=x2-render
    if [[ $backend == turnip ]]; then exe=x2-turnip; fi
    echo "$backend $w $h $frames $scene $fmt $timing" | tee -a "$run/cases.log"
    mkfifo "$backend.ack"
    export NM_X2_FRAME_ACK=1
    if [[ $scene == blend && $full == 1 ]]; then
        if [[ $backend == turnip ]]; then export NM_X2_BLEND_REF=record
        else export NM_X2_BLEND_REF=verify; fi
    fi
    if [[ $backend == native ]]; then
        mkdir pm4
        export NM_X2_PM4_CAPTURE_DIR="$PWD/pm4"
    fi
    "$base/$exe" "--$backend" "$w" "$h" "$frames" "$scene" "$fmt" "$timing" \
        2>"$backend.log" < "$backend.ack" |
        "$base/x2-compare" "$w" "$h" "$frames" "$scene" "$fmt" \
        2>"$backend.compare.log" > "$backend.ack"
    unlink "$backend.ack"
    unset NM_X2_BLEND_REF NM_X2_PM4_CAPTURE_DIR NM_X2_FRAME_ACK
    if [[ $backend == native ]]; then
        local expected=$frames
        if [[ $scene == split ]]; then expected=$((expected * 2)); fi
        if ((expected>16)); then expected=16; fi
        set -- pm4/*.info
        [[ $# == "$expected" ]]
        "$base/x2-85-replay" "$@" > replay.log 2>&1
        grep '^submits=' native.log | tee -a "$run/cases.log"
    fi
    grep '^PASS compare ' "$backend.compare.log" | tee -a "$run/cases.log"
}
