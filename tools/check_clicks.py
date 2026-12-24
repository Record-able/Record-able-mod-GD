"""Looks for the clicks in the sound files of the test app's step for the sound encoder. Needs ffmpeg.
Every single loud sample that went in has to come back exactly 2048 samples later.
usage: check_clicks.py <folder with the three files>"""
import array
import os
import subprocess
import sys

DELAY = 2048  # kAacDelay in src/android/sound_encoder.hpp
FILES = {  # where the clicks were in the samples, as in encodeClicks() of testapp/native/encoder_steps.cpp
    "clicks-48000.aac": [24137, 48301, 96011],
    "clicks-44100.aac": [22187, 44401, 88211],
    "second-48000.aac": [47900],
}
LOUD = 8000   # a click went in with 30000
APART = 1000  # what is nearer than this belongs to the same click


def clicks(path):
    """The place of the loudest sample of each click, in the left channel."""
    run = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-f", "s16le", "-"], capture_output=True)
    if run.returncode != 0 or run.stderr:
        sys.exit(f"FAILED {path}: {run.stderr.decode('utf-8', 'replace').strip()}")
    left = array.array("h", run.stdout)[::2]
    found = []
    for place, sample in enumerate(left):
        if abs(sample) < LOUD:
            continue
        if not found or place - found[-1] > APART:
            found.append(place)
        elif abs(sample) > abs(left[found[-1]]):
            found[-1] = place
    return found


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    good = True
    for name, wanted in FILES.items():
        late = [place - DELAY for place in clicks(os.path.join(sys.argv[1], name))]
        fine = late == wanted
        good = good and fine
        print(f"{'ok' if fine else 'FAILED'}: {name}: clicks at {wanted}, found at {late} after taking off {DELAY} samples")
    sys.exit(0 if good else 1)


main()
