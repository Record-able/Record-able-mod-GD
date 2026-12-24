"""Makes the three sound files that tools/check_clicks.py looks at, for device_tests_test.sh. Needs ffmpeg.
usage: make_clicks.py <folder> right | late      late: every click comes one sample too late"""
import array
import os
import subprocess
import sys

# Rate, seconds, and where the clicks are, as in testapp/native/encoder_steps.cpp.
FILES = {
    "clicks-48000.aac": (48000, 3, (24137, 48301, 96011)),
    "clicks-44100.aac": (44100, 3, (22187, 44401, 88211)),
    "second-48000.aac": (48000, 1, (47900,)),
}
MISSING_DELAY = 1024  # ffmpeg's encoder starts 1024 samples late, Android's 2048


def main():
    folder, late = sys.argv[1], {"right": 0, "late": 1}[sys.argv[2]]
    os.mkdir(folder)
    for name, (rate, seconds, clicks) in FILES.items():
        samples = array.array("h", bytes(4 * (rate * seconds + 4 * 1024)))
        for click in clicks:
            place = 2 * (click + MISSING_DELAY + late)
            samples[place] = samples[place + 1] = 30000
        subprocess.run(["ffmpeg", "-v", "error", "-f", "s16le", "-ac", "2", "-ar", str(rate), "-i", "-", "-c:a", "aac", "-b:a", "192k",
                        os.path.join(folder, name)], input=samples.tobytes(), check=True)


main()
