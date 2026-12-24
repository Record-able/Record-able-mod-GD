#!/bin/bash
# tools/death_sync.py has to measure the distance between the picture and the sound of a death.
set -uo pipefail
. "$(dirname "$0")/death_sync_cases.sh"
make_videos seen unseen flash-at-three flash-at-six good quiet late early far one-70 drift last-two-none beat-and-stop music-only
ffmpeg -nostdin -v error -i "$WORK/good.m4a" -ar 44100 "$WORK/good-44100.m4a"
ffmpeg -nostdin -v error -i "$WORK/good.m4a" -c copy -bsf:a "noise=drop='between(pts,480000,482500)'" "$WORK/hole.m4a"

good_videos() {
    mix seen good
    measured "a good video" 0 8 10 10
    expect "it says so" 0 "The goal is met" death_sync "$LOG" "$VIDEO"
    expect "every death says how clear it is" 0 " times more than usual, the sound changed by " death_sync "$LOG" "$VIDEO"
    expect "every death has a line" 0 "death at 26.693 s: sound " death_sync "$LOG" "$VIDEO"
    mix seen quiet
    measured "the game is turned down" 0 8 10 10
    mix seen good-44100
    measured "the sound has 44100 samples a second" 0 8 10 10
    mix seen hole
    measured "64 ms of the sound are missing, and the times in the file say so" 0 8 10 10
    mix seen good -itsoffset 0.08
    measured "the sound's times in the file are 80 ms late" 1 8 90 90
    mix seen good -itsoffset -0.09
    measured "the sound's times in the file are 90 ms early" 1 8 -80 -80
}

shifted_sound() {
    mix seen late
    measured "80 ms late" 1 8 80 80
    expect "it says so" 1 "The goal is NOT met" death_sync "$LOG" "$VIDEO"
    mix seen early
    measured "80 ms early" 1 8 -80 -80
    mix seen far
    measured "450 ms late" 1 8 450 450
    mix seen one-70
    measured "one of them is 60 ms later than the others" 1 8 10 70
    mix seen drift
    measured "the sound gets later and later, 100 ms in the whole video" 1 8 59 102
}

# Some deaths cannot be measured, because something else could be meant as well. That says nothing against the video.
unclear_deaths() {
    mix flash-at-three good
    measured "5 of 8 are enough" 0 5 10 10
    expect "it says why" 0 "not sure: two pictures could be it" death_sync "$LOG" "$VIDEO"
    mix flash-at-six good
    measured "2 of 8 are not" 1 2 10 10
    ffmpeg -nostdin -v error -y -i "$WORK/seen.mp4" -c copy "$VIDEO"
    expect "no sound at all" 1 "8 deaths, 0 measured, 8 without a crash sound." death_sync "$LOG" "$VIDEO"
    expect "it says that" 1 "the video has no sound" death_sync "$LOG" "$VIDEO"
    ffmpeg -nostdin -v error -y -i "$WORK/seen.mp4" -f lavfi -i anullsrc=r=48000:d=29 -map 0:v -map 1:a -c:v copy "$VIDEO"
    expect "silence" 1 "8 deaths, 0 measured, 8 without a crash sound." death_sync "$LOG" "$VIDEO"
    mix unseen good
    expect "nothing to see" 1 "8 deaths, 0 measured, 0 without a crash sound." death_sync "$LOG" "$VIDEO"
}

# In practice mode the music goes on.
practice_mode() {
    mix seen last-two-none
    recording 20261222-153012 1.993 5.593 8.093 12.193 15.493 19.993 22.793p 26.693p > "$WORK/practice.txt"
    LOG=$WORK/practice.txt measured "deaths in practice mode do not count" 0 6 10 10
    expect "it says so" 0 "death at 26.693 s: does not count, in practice mode the music goes on" death_sync "$WORK/practice.txt" "$VIDEO"
    recording 20261222-153012 1.993p 5.593p > "$WORK/only-practice.txt"
    expect "only practice mode" 2 "or only in practice mode" death_sync "$WORK/only-practice.txt" "$VIDEO"
}

# A single death: only the change of the sound tells where the crash sound is.
single_death() {
    recording 20261222-153012 19.993 > "$WORK/one.txt"
    for case in good:10 late:80 early:-80; do
        mix seen ${case%:*}
        LOG=$WORK/one.txt measured "a single death, ${case%:*}" 1 1 ${case#*:} ${case#*:}
    done
    expect "it says that nothing confirms it" 1 "No other death confirms it" death_sync "$WORK/one.txt" "$VIDEO"
    mix seen beat-and-stop
    expect "a single death, the music only stops" 1 "1 death, 0 measured, 1 without a crash sound." death_sync "$WORK/one.txt" "$VIDEO"
    mix seen music-only
    expect "a single death, only music" 1 "not sure: the sound changes as much another time" death_sync "$WORK/one.txt" "$VIDEO"
    mix seen good
    recording 20261222-153012 5.593p 8.093 > "$WORK/short.txt"
    LOG=$WORK/short.txt measured "a single death, soon after the music began" 1 1 10 10
    recording 20261222-153012 0.050 > "$WORK/at-once.txt"
    expect "a single death, at the very beginning" 1 "not sure: there is too little sound around it" death_sync "$WORK/at-once.txt" "$VIDEO"
}

# The notes of the first test on the phone write their lines in another way. Their video is not kept here, so this one has a death
# at the same moment. The first times in its file are not 0. A single death is only exact to about 5 ms.
first_test() {
    ffmpeg -nostdin -v error -y -ss 16.6 -i "$WORK/seen.mp4" -ss 16.6 -i "$WORK/good.m4a" -map 0:v -map 1:a -c:a copy "$WORK/part.mp4"
    ffmpeg -nostdin -v error -y -itsoffset 3.014 -i "$WORK/part.mp4" -c copy "$WORK/first.mp4"
    LOG=$ROOT/docs/phone-tests/2026-12-22-test-1.txt VIDEO=$WORK/first.mp4 measured "one death, and the spike at the start is none" 1 1 12 12
    expect "the notes of the first test" 1 "death at 6.407 s: sound +" death_sync "$ROOT/docs/phone-tests/2026-12-22-test-1.txt" "$WORK/first.mp4"
}

# The log.
logs() {
    mix seen good
    recording 20261222-153012 19.993 26.693 > "$WORK/two-deaths.txt"
    { recording 20261222-152800 3.500 6.500 8.888; cat "$WORK/two-deaths.txt"; recording 20261222-154500 8.888; } > "$WORK/three.txt"
    LOG=$WORK/three.txt measured "the right one of three recordings" 1 2 10 10
    cp "$VIDEO" "$WORK/video.mp4"
    expect "a video with another name" 2 "20261222-152800, 20261222-153012, 20261222-154500" death_sync "$WORK/three.txt" "$WORK/video.mp4"
    expect "which one, said by hand" 1 "2 deaths, 2 measured" death_sync "$WORK/three.txt" "$WORK/video.mp4" 20261222-153012
    expect "one that is not there" 2 "no recording 20261222-153013" death_sync "$WORK/three.txt" "$WORK/video.mp4" 20261222-153013
    { recording 20261222-152800; cat "$WORK/two-deaths.txt"; recording 20261222-154500; } > "$WORK/one-of-three.txt"
    expect "only one has deaths, so the name does not matter" 1 "2 deaths, 2 measured" death_sync "$WORK/one-of-three.txt" "$WORK/video.mp4"
    cp "$VIDEO" "$WORK/Stereo Madness 20261222-160000.mp4"
    expect "a video of another log" 2 "no recording 20261222-160000" death_sync "$LOG" "$WORK/Stereo Madness 20261222-160000.mp4"
    expect "a recording without deaths" 2 "no death in this recording" death_sync "$WORK/one-of-three.txt" "$VIDEO" 20261222-154500
    recording 20261222-153012 1.993 5.593 8.093 12.193 > "$WORK/four.txt"
    expect "4 deaths are too few" 1 "4 deaths, 4 measured" death_sync "$WORK/four.txt" "$VIDEO"
    # Each death a second time, so late that its picture changes too early. Its sound is there.
    recording 20261222-153012 1.993 5.593 8.093 12.193 15.493 2.095 5.695 8.195 12.295 15.595 > "$WORK/ten.txt"
    expect "5 of 10 prove nothing" 1 "10 deaths, 5 measured, 0 without a crash sound, " death_sync "$WORK/ten.txt" "$VIDEO"
    recording 20261222-153012 28.950 32.000 > "$WORK/after.txt"
    expect "after the end of the video" 1 "2 deaths, 0 measured, 0 without a crash sound." death_sync "$WORK/after.txt" "$VIDEO"
    expect "a log without deaths" 2 "no death" death_sync "$ROOT/mod.json" "$VIDEO"
    expect "no video" 2 "nothing.mp4" death_sync "$LOG" "$WORK/nothing.mp4"
    expect "no log" 2 "nothing.txt" death_sync "$WORK/nothing.txt" "$VIDEO"
    expect "not a video" 2 "log.txt" death_sync "$LOG" "$LOG"
}

run_groups good_videos unclear_deaths shifted_sound logs single_death practice_mode first_test
