#!/bin/bash
# tools/check_video.py has to find every fault that is planted in the sound, on either side, and name the right one.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
. "$ROOT/tests/tools/video_checks.sh"

make_videos right "six channels" "late sound" "late right side" "right side a little late" "noise right" noise "noise after beeps" "click after beeps" "echo after beeps" crackle \
    "another tone" clipped "quiet sound" "cut beeps" "beeps of 3 ms" "long beeps" drift "no beep" "two beeps" "one side" "short sound" silence \
    "old beep" "old tone" "long first beep" "cut and a little late" "start=37010" "end of a beep at once" "click at once"
cases() {
    right right
    says "12 on both sides looked at, 0 are wrong"
    right "six channels" --volume 0.354
    # A beep was running when the recording started: only its end is in the video.
    right "start=37010"
    right "cut and a little late"
    says "6 beeps, worst beep +20."
    # The end of a beep in the very first packet is heard again within it, but nothing else may be heard there.
    right "end of a beep at once"
    wrong "click at once" quiet "at 0.01"
    # The two sides of the limit behind a beep, where nothing may be heard any more.
    right "echo after beeps"
    wrong "late sound" sync "+80."
    wrong "late right side" sync "right side: 6 beeps, worst beep +200."
    wrong "right side a little late" sync "the sides are 5.0 ms apart"
    wrong "noise right" sync "right side: "
    wrong noise quiet "between two beeps"
    wrong "noise after beeps" beeps "lasts 11"
    wrong "click after beeps" quiet "between two beeps"
    wrong "cut beeps" beeps "lasts 2"
    wrong "beeps of 3 ms" beeps "lasts 2"
    wrong "long beeps" beeps "lasts 69"
    wrong crackle beeps "not a clean tone"
    wrong "another tone" beeps "not a clean tone"
    wrong clipped beeps "not a clean tone"
    wrong "quiet sound" beeps "volume 0.02"
    wrong "six channels" beeps "volume 0.35"
    wrong drift drift "ms from the first beep to the last"
    wrong "no beep" sync "1 missing"
    wrong "two beeps" sync "1 at a wrong time"
    wrong "one side" sync "one side is silent"
    wrong silence sync "missing"
    # Sound at the video's start for which the app's clock has no beep, or one that ends sooner.
    wrong "old beep" sync "7 beeps, worst beep +12"
    wrong "old tone" sync "1 at a wrong time"
    wrong "long first beep" sync "1 at a wrong time"
    broken "short sound" "FAIL  ends "
}
look_at_cases
summary
