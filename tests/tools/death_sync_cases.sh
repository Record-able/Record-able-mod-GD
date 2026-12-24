# For the tests of tools/death_sync.py: death_sync_test.sh, death_sync_sounds_test.sh and death_sync_pictures_test.sh, because one
# alone would take too long.
# Source it, call make_videos with the names of the pictures and sounds from make_deaths.py, then run_groups with functions that hold
# the cases.
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
make_videos() { python3 -I "$ROOT/tests/tools/make_deaths.py" "$WORK" "$@" || exit 1; }

LOG=$WORK/log.txt
STATE="start position 0, ignore damage 0, checkpoints 0"

say() { echo "15:30:12.345 INFO  [Main] [GD Record-able]: $1"; }  # as Geode writes it
# <seconds>...: a recording with deaths there, with "p" behind it in practice mode. The game knows of each 7 ms before the picture that
# shows it.
recording() {
    local work=$1 at practice
    shift
    say "event without video: entered, best 19, practice 0, $STATE"
    say "order: start $work-h0001-p1.mp4.work"
    say "recorder: started $work-h0001-p1.mp4.work"
    for at in "$@"; do
        [ "${at%p}" = "$at" ] && practice=0 || practice=1
        at=${at%p}
        say "event $at s: died, best 19 to 19, practice $practice, $STATE"
        say "event $((${at%.*} + 1)).${at#*.} s: reset, best 19, practice $practice, $STATE"
    done
    say "recorder: saved $work-h0001-p1.mp4.work, Stereo Madness $work.mp4"
}
DEATHS="1.993 5.593 8.093 12.193 15.493 19.993 22.793 26.693"
# shellcheck disable=SC2086  # the times are separate words
recording 20261222-153012 $DEATHS > "$LOG"

mix() {  # <pictures> <sound> [option for the sound's file]...
    local pictures=$1 sound=$2
    shift 2
    ffmpeg -nostdin -v error -y -i "$WORK/$pictures.mp4" "$@" -i "$WORK/$sound.m4a" -map 0:v -map 1:a -c copy "$VIDEO"
}
# Each video takes the tool a few seconds, so what it said is kept for the next question about the same files.
death_sync() {
    local known
    known=${VIDEO%/*}/known-$({ cat "$1" "$2"; echo "${2##*/} ${3:-}"; } 2> /dev/null | md5sum | cut -c1-32)
    if [ ! -f "$known.code" ]; then
        python3 -I "$ROOT/tools/death_sync.py" "$@" > "$known" 2>&1
        echo $? > "$known.code"
    fi
    cat "$known"
    return "$(cat "$known.code")"
}
# <what> <exit code> <how many are measured> <median in ms> <largest in ms> [how many have no crash sound]: both times give or take 3 ms
measured() {
    local what=$1 code=$2 count=$3 middle=$4 largest=$5 missing=${6:-0} output ended
    output=$(death_sync "$LOG" "$VIDEO" 2>&1)
    ended=$?
    CASES=$((CASES + 1))
    if [ $ended = "$code" ] && tail -n 1 <<< "$output" | awk -v count="$count" -v middle="$middle" -v largest="$largest" -v missing="$missing" '
        function near(a, b) { return a - b <= 3 && b - a <= 3 }
        match($0, /^[0-9]+ deaths?, [0-9]+ measured, [0-9]+ without a crash sound, median [-+][0-9]+ ms, largest [-+][0-9]+ ms\. /) {
            found = $3 == count && $5 == missing && near($11 + 0, middle) && near($14 + 0, largest)
        }
        END { exit !found }'; then return; fi
    WRONG=$((WRONG + 1))
    printf 'wrong: %s\n  expected exit code %s, %s measured, %s without a crash sound, median %s, largest %s\n  got exit code %s and: %s\n' \
        "$what" "$code" "$count" "$missing" "$middle" "$largest" $ended "$output"
}

# <function>...: runs them side by side, because each video takes the tool a few seconds. Each has its own folder for its video.
run_groups() {
    local group cases wrong
    for group in "$@"; do
        while [ "$(jobs -r | wc -l)" -ge "${JOBS:-6}" ]; do wait -n; done
        mkdir "$WORK/$group"
        (
            VIDEO="$WORK/$group/Stereo Madness 20261222-153012.mp4"
            $group
            echo "$CASES $WRONG" > "$WORK/$group/count"
        ) > "$WORK/$group/output" 2>&1 &
    done
    wait
    for group in "$@"; do
        cat "$WORK/$group/output"
        read -r cases wrong < "$WORK/$group/count" || { echo "the cases of $group did not end"; exit 1; }
        CASES=$((CASES + cases))
        WRONG=$((WRONG + wrong))
    done
    summary
}
