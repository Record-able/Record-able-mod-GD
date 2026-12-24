#!/bin/bash
# tools/check_video.py has to find every fault that is planted in the file or its pictures, name the right one, and let correct
# videos pass. The sound has a test of its own, video_checker_sound_test.sh.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
. "$ROOT/tests/tools/video_checks.sh"

make_videos right "start=36800" "start=36950" "start=37050" "start=36120" "start=57500" stall slow busy bt601 badge button \
    "wrong colours once" "green band" "green top" "green bottom" "green left" "green right" skip swap "wrong flash" frozen freezes \
    "old picture first" "old picture for long" "not taken" "one a second" "edit list" "b pictures" "few key frames" \
    "every fourth missing" "off the grid" "a picture 28 ms late" "a picture 33 ms late"
# A video from the game has no test picture and no beeps.
ffmpeg -v error -f lavfi -i testsrc2=s=1000x450:r=60:d=6 -f lavfi -i sine=r=44100:d=6 -ac 2 -c:v libx264 -preset veryfast -bf 0 -g 60 \
    -vf format=yuv420p,setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709 -video_track_timescale 60000 -use_editlist 0 "$WORK/game.mp4"
cp "$WORK/game.mp4" "$WORK/broken.mp4"
printf '%5000s' | dd of="$WORK/broken.mp4" bs=1 seek=200000 conv=notrunc status=none
head -c 40000 "$WORK/right.mp4" > "$WORK/half.mp4"
echo "no video" > "$WORK/text.mp4"

cases() {
    right right --most-empty 0 --size 1280x720
    says '"empty": 0, "frames": 360,'
    says "worst beep +0.0 ms"
    # The first full second comes at any moment of a recording: right after its start, before it, or as it ends.
    for start in 36800 36950 37050 36120; do right "start=$start"; done
    right start=57500  # the time in the picture begins anew after a minute
    right stall
    says "the longest stood 500 ms"
    right slow  # 20 pictures a second: a slow game
    says "240 repeated, 0 skipped"
    right busy --busy
    right "not taken" --most-lost 0.7
    right bt601 --matrix 601
    right "every fourth missing" --most-empty 0.3 --keys 1.4
    right "every fourth missing" --most-empty 0.3 --least-empty 0.2 --keys 1.4
    right "few key frames" --keys 2.1

    wrong bt601 colours "27.6 of 255"
    wrong right colours "against BT.601" --matrix 601
    wrong badge badge "102 of 128"
    wrong button badge "of 128"
    wrong "wrong colours once" colours "in picture 150"
    wrong skip pace "200.0 ms"
    wrong stall pace "stood 500 ms" --hold 0.4
    wrong swap order "1 backwards"
    wrong "wrong flash" flash "picture 150"
    wrong frozen pace "1 different picture"
    wrong freezes pace "the longest stood 4000 ms"
    right "a picture 28 ms late"  # as the recorder's own pacing may do it after a hitch of the game
    wrong "a picture 33 ms late" pace "33."
    wrong "old picture first" pace "the first picture"
    wrong "old picture for long" lost,pace "the first picture"
    wrong "not taken" lost "238 pictures"
    wrong "one a second" lost "295 pictures"
    wrong "not taken" lost "238 pictures" --most-lost 0.6
    wrong "green band" background "off by"
    wrong "green top" background "off by"
    wrong "green bottom" colours "of 255"
    wrong "green left" background "off by"
    wrong "green right" background "off by"
    wrong right background "no noise" --busy
    wrong "edit list" "no edits" "edit list found"
    broken "b pictures" "FAIL  picture "
    wrong "few key frames" "key frames" "longest distance 2."
    wrong "every fourth missing" "frame rate" "places empty" --keys 1.4
    wrong right "frame rate" "0 places empty, and at least 18 have to be" --least-empty 0.05  # the encoder was not slow at all
    wrong "off the grid" "frame rate" "off the grid at [100, 101]"
    wrong right length "wanted 5.0" --seconds 5
    wrong right picture "1280x720" --size 960x540
    broken right "FAIL  frame rate" --fps 50

    # A video from the game. Everything else still counts.
    right game --any-picture --size any
    broken game "FAIL  readable" --size any
    wrong badge picture "1280x720" --any-picture --size 640x360
    wrong broken decodes "" --any-picture --size any

    broken half "FAIL  layout"
    broken text "FAIL  layout"
    broken nothing "No such file"
}
look_at_cases
expect "an unknown fault" 1 "unknown fault: flying" python3 -I "$ROOT/tools/make_test_video.py" "$WORK/a.mp4" flying
summary
