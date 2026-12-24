#!/bin/bash
# tools/death_sync.py must never call a bad video good, whatever the music and other sounds do.
set -uo pipefail
. "$(dirname "$0")/death_sync_cases.sh"
make_videos seen no-crash music-only beat beat-and-stop click clap slow-clap too-far same-place same-place-late same-place-too-far \
    same-place-no-crash same-place-music-only spike spike-late spike-music-only noise-then-60 noise-then-80 noise-then-100 \
    weak-noise-then-80 early-then-noise loud-before late-loud-before loud-after new-best one-none first-none last-two-none four-far-off \
    good

# Deaths without their sound are a fault, no matter how good the others are.
lost_sound() {
    mix seen one-none
    measured "one has no crash sound" 1 7 10 10 1
    mix seen first-none
    measured "the first has no crash sound and the music goes on" 1 7 10 10 1
    mix seen last-two-none
    measured "the last two have no crash sound" 1 6 10 10 2
    mix seen four-far-off
    measured "four of them are far off" 1 8 10 450
    for number in "15.493 s: sound +31" "19.993 s: sound +35" "22.793 s: sound +45" "26.693 s: sound -19"; do
        expect "each one is found: $number" 1 "death at $number" death_sync "$LOG" "$VIDEO"
    done
    mix seen good -t 22
    measured "the sound ends before the picture" 1 6 10 10 2
    expect "it says that" 1 "the sound ends there, but the picture goes on" death_sync "$LOG" "$VIDEO"
}

# Without the crash sound nothing may be taken for it, neither the end of the music nor its beats nor another noise that is there at
# every death.
only_music() {
    for sound in no-crash music-only beat beat-and-stop click clap slow-clap too-far; do
        mix seen $sound
        expect "no crash sound: $sound" 1 "8 deaths, 0 measured, " death_sync "$LOG" "$VIDEO"
    done
}

# When the music is the same at all deaths too, it cannot be told from the crash sound.
always_the_same_place() {
    for sound in same-place same-place-late same-place-too-far same-place-no-crash same-place-music-only; do
        mix seen $sound
        expect "always the same place: $sound" 1 "8 deaths, 0 measured, " death_sync "$LOG" "$VIDEO"
    done
    # At the same spike the music is not at exactly the same place, and that can be enough.
    mix seen spike
    measured "always the same spike" 0 8 10 10
    for sound in spike-late spike-music-only; do
        mix seen $sound
        expect "always the same spike: $sound" 1 "8 deaths, 0 measured, " death_sync "$LOG" "$VIDEO"
    done
}

# Another loud noise is near, but it is not the same at every death.
other_noises() {
    for late in 60 80 100; do
        mix seen noise-then-$late
        # The noise hides the first few ms of it.
        measured "a noise with the picture, the crash sound $late ms late" 1 8 $((late + 2)) $((late + 2))
    done
    mix seen weak-noise-then-80
    measured "a weak noise with the picture, the crash sound 80 ms late" 1 8 80 80
    mix seen early-then-noise
    measured "the crash sound 60 ms early, a noise with the picture" 1 8 -60 -60
    mix seen loud-before
    measured "loud before the death" 0 8 10 10
    mix seen late-loud-before
    measured "loud before the death, and late" 1 8 80 80
    mix seen loud-after
    measured "loud after the death" 0 8 10 10
    mix seen new-best
    measured "some deaths are a new best and have its sound too" 0 8 10 10
}

run_groups only_music always_the_same_place other_noises lost_sound
