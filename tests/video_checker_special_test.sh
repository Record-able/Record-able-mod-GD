#!/bin/bash
# tools/check_video.py and videos that are not like the others on purpose: the game's picture gets another size in the middle, the
# recording is over in an instant, or a crash has cut it off. Whatever else is wrong has to be found in them too.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
. "$ROOT/tests/tools/video_checks.sh"

make_videos right resized "resized flat" "resized grey bars" "resized dark bars" "resized to the right" "resized upwards" "resized too wide" \
    "resized too narrow" "resized badge" "resized and back" "resized late" "resized behind" right@0.5 right@0.0166 right@1.5 start=36931@0.1 start=36931@0.18 "cut beep at once@0.18" "a little early@0.874" silence@1.5 "one a second@2.9" "old beep@0.5" \
    badge@2.6 fragments "sound 0.4 s shorter" "sound 0.6 s shorter" "sound 0.4 s longer"
cases() {
    # The game's picture has another size from the third second on. It is told by its bars, which have to be black, and it is looked at
    # as closely as before, in the place where it belongs.
    right resized --resized 3:1040x720
    says "black bars on what was drawn from 3.000 s on, none until 2.983 s"
    right "resized flat" --resized 3:1280x576
    # What the game draws from that moment on has to have them, but for three pictures. Until then nothing has.
    right resized --resized 2.95:1040x720
    right resized --resized 3.03:1040x720
    wrong resized bars "wanted from 2.930 s on" --resized 2.93:1040x720
    wrong resized bars "wanted from 3.060 s on" --resized 3.06:1040x720
    wrong resized bars "wanted from 2.500 s on" --resized 2.5:1040x720
    wrong "resized late" bars "from 3.500 s on, none until 3.483 s, wanted from 3.000 s on" --resized 3:1040x720  # stretched for half a second
    right "resized late" --resized 3.5:1040x720
    right "resized behind" --resized 3:1040x720  # an old picture that is shown for longer was drawn before
    says "none until 2.983 s"
    broken resized "FAIL  background"  # nobody has said it
    wrong right bars "no black bars" --resized 3:1040x720  # stretched instead
    wrong right@1.5 bars "no black bars" --resized 1:1040x720 --seconds 1.5
    wrong "resized dark bars" bars "off by 2" --resized 3:1040x720
    broken "resized grey bars" "FAIL  bars       no black bars" --resized 3:1040x720
    wrong resized bars "wanted from 1.500 s on" --resized 1.5:1040x720
    wrong resized bars "wanted from 3.500 s on" --resized 3.5:1040x720
    broken "resized to the right" "FAIL  background" --resized 3:1040x720  # by 4 of 1280
    broken "resized upwards" "FAIL  background" --resized 3:1280x576       # by 7 of 720
    broken "resized too narrow" "FAIL  background" --resized 3:1040x720    # by 4 on either side
    broken "resized too wide" "FAIL  bars" --resized 3:1040x720
    broken resized "FAIL  " --resized 3:1000x720
    wrong "resized badge" badge "of 128" --resized 3:1040x720
    broken "resized and back" "FAIL  bars" --resized 3:1040x720
    broken resized "that size gives no black bars" --resized 3:640x360
    broken resized "--resized" --resized 3

    # So short that there is no full second in it, or only one picture. What is there still has to be right.
    right right@0.5 --seconds 0.5 --brief
    wrong right@0.5 sync "0 beeps" --seconds 0.5
    right right@0.0166 --seconds 0 --brief
    broken right@0.0166 "FAIL  frame rate" --seconds 0
    right right@1.5 --seconds 1.5 --brief
    # Its only beep begins in the first 100 ms and is cut by the end. It still has to last until there.
    right start=36931@0.1 --seconds 0.1 --brief
    says "1 beeps"
    right start=36931@0.18 --seconds 0.18 --brief
    wrong "cut beep at once@0.18" sync "1 at a wrong time" --seconds 0.18 --brief
    # The beep begins, and the video is over before the second does that it belongs to
    right "a little early@0.874" --seconds 0.87 --brief
    wrong silence@1.5 sync "1 missing" --seconds 1.5 --brief
    wrong "old beep@0.5" sync "1 at a wrong time" --seconds 0.5 --brief
    wrong "one a second@2.9" lost "pictures" --seconds 2.9 --brief
    wrong badge@2.6 badge "102 of 128" --seconds 2.6 --brief

    # A recording that was saved without being finished.
    right fragments --unfinished
    wrong fragments layout "moof"
    wrong right layout "moov" --unfinished
    # One that was cut off lacks the last sound, but not much of it, and it has no more sound than pictures.
    wrong "sound 0.4 s shorter" ends "sound 5.6"
    right "sound 0.4 s shorter" --cut-off
    right right --cut-off
    wrong "sound 0.6 s shorter" ends "sound 5.4" --cut-off
    wrong "sound 0.4 s longer" ends "sound 6.4" --cut-off --slack 0.5 --keys 2
}
look_at_cases
summary
