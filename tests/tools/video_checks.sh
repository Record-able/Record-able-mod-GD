# For the tests of tools/check_video.py. Source it with ROOT and WORK set, call make_videos, write down the cases in a function
# called cases, and end with look_at_cases.
. "$ROOT/tests/tools/expect.sh"

# <what make_test_video.py calls it>...: as many as the PC has room for are made at once.
make_videos() {
    if ! printf '%s\0' "$@" | xargs -0 -P "${JOBS:-6}" -I {} python3 -I "$ROOT/tools/make_test_video.py" "$WORK/{}.mp4" {}; then
        echo "the test itself: a video could not be made"
        exit 1
    fi
}
check() {  # <video> [options]
    local video=$1
    shift
    python3 -I "$ROOT/tools/check_video.py" "$WORK/$video.mp4" --seconds 6 --sync 25 "$@"
}
# The cases are gone through twice, to save time: first the checker runs for each of them, several at once, and then what it said
# is looked at.
PASS=run
# <video> [options]: sets OUTPUT, the file with what the checker says and its exit code.
look() {
    OUTPUT=$WORK/$(tr -c 'A-Za-z0-9.\n' _ <<< "$*").txt
    [ $PASS = run ] && [ ! -e "$OUTPUT" ] || return
    : > "$OUTPUT"
    while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-6}" ]; do wait -n; done
    { check "$@" > "$OUTPUT" 2>&1; echo "exit code $?" >> "$OUTPUT"; } &
}
right() {
    look "$@"
    [ $PASS = look ] || return
    expect "passes: $*" 0 "exit code 0" cat "$OUTPUT"
    expect "comes to its end: $*" 0 '"frames": ' cat "$OUTPUT"
}
says() { [ $PASS = run ] || expect "says $1" 0 "$1" cat "$OUTPUT"; }  # the last video that was checked
# <video> <the check that has to fail, and only that one, or several with commas> <text in the output> [options]
wrong() {
    local video=$1 name=$2 text=$3 failures
    shift 3
    look "$video" "$@"
    [ $PASS = look ] || return
    failures=$(grep '^FAIL' "$OUTPUT" | cut -c7-16 | sed 's/ *$//' | paste -sd, -)
    expect "fails: $video $*" 0 "$text" cat "$OUTPUT"
    expect "fails because of $name alone: $video $*" 0 "=$name= exit code 1" echo "=$failures= $(tail -n 1 "$OUTPUT")"
}
# The same for a file that is so wrong that several checks fail.
broken() {  # <video> <text in the output> [options]
    look "$1" "${@:3}"
    [ $PASS = run ] || expect "broken: $1 ${*:3}" 0 "$2" cat "$OUTPUT"
    [ $PASS = run ] || expect "broken: $1 ${*:3}" 0 "exit code 1" cat "$OUTPUT"
}
look_at_cases() {
    cases
    wait
    PASS=look
    cases
}
