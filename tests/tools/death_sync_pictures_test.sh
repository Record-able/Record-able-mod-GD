#!/bin/bash
# tools/death_sync.py has to find the first picture of a death, also when there is hardly anything to see in it yet.
set -uo pipefail
. "$(dirname "$0")/death_sync_cases.sh"
make_videos glow glow-two glow-30 seen-30 short-step plain-glow white-glow exact late-60 late

# One or two pictures with a small light on the cube, then the explosion. The level stands still from the first one on.
small_light() {
    for pictures in glow glow-two glow-30; do
        mix $pictures exact
        measured "$pictures, the sound is exact" 0 8 0 0
        mix $pictures late-60
        measured "$pictures, 60 ms late" 1 8 60 60
        mix $pictures late
        measured "$pictures, 80 ms late" 1 8 80 80
    done
}

# Without the small light no earlier picture may be taken.
no_light() {
    mix seen-30 exact
    measured "30 pictures a second" 0 8 0 0
    mix seen-30 late-60
    measured "30 pictures a second, 60 ms late" 1 8 60 60
    mix short-step exact
    measured "the player dies early in the first picture, so the level hardly moves in it" 0 8 0 0
}

# When nobody can tell whether the level stands still, the pictures before count too.
not_clear() {
    for pictures in plain-glow white-glow; do
        mix $pictures late-60
        expect "$pictures: it says what else it can be" 1 "ms if a picture before shows it already" death_sync "$LOG" "$VIDEO"
        expect "$pictures, 60 ms late" 1 "The goal is NOT met" death_sync "$LOG" "$VIDEO"
        mix $pictures exact
        expect "$pictures, the sound is exact" 0 "The goal is met" death_sync "$LOG" "$VIDEO"
    done
}

run_groups small_light no_light not_clear
