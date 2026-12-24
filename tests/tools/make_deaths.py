"""Makes videos with 8 deaths for tests/tools/death_sync_cases.sh. The first pictures that show them are at the times in DEATHS.
A world scrolls past a cube. The first picture of a death has moved like all before it, and from then on the world stands still. The
cube is gone and an explosion grows in its place. A second later the next attempt begins. In the video from the phone, at 30 pictures a
second, the explosion begins one picture after the death. The first picture only has a small light on the cube.
The sound is made here, but its loudness in each band follows a video from the phone. The music has a beat every 750 ms that changes
the sound almost as much as a crash. It stops at the crash and begins anew with the next attempt. The crash sound is the same every
time: a boom, and a hiss that has its top 100 ms later. All in all it is hardly louder than the music.
usage: make_deaths.py <folder> <name>..."""
import array
import concurrent.futures
import functools
import math
import os
import random
import subprocess
import sys

WIDTH, HEIGHT, FPS, RATE = 320, 144, 60, 24000
SECONDS = 29
DEATHS = (2.0, 5.6, 8.1, 12.2, 15.5, 20.0, 22.8, 26.7)
LAPS = 1 * FPS  # of standing still after a death
BEAT = 0.75
CUBE_X, CUBE_Y, CUBE = 100, 96, 16


def run_ffmpeg(*options, data=None):
    subprocess.run(["ffmpeg", "-nostdin" if data is None else "-hide_banner", "-v", "error", "-y", *options], input=data, check=True)


def world(shades):
    """Rows that are wider than the picture, with blocks of these shades."""
    dice = random.Random(1)
    rows = []
    for band in range(HEIGHT // 16):
        row = b"".join(bytes([dice.choice(shades)]) * dice.choice((16, 32, 48)) for _ in range(200))
        rows += [row] * 16
    return rows


def box(picture, left, top, width, height, shade):
    for y in range(max(top, 0), min(top + height, HEIGHT)):
        picture[y * WIDTH + left:y * WIDTH + left + width] = bytes([shade]) * width


def explosion(picture, age):
    radius = min(14 + 3 * age, 40)
    shade = max(250 - 6 * age, 60)
    if shade == 60:
        return
    for y in range(-radius, radius + 1):
        half = int(math.sqrt(radius * radius - y * y))
        box(picture, CUBE_X + CUBE // 2 - half, CUBE_Y + CUBE // 2 + y, 2 * half, 1, shade)


def make_pictures(folder, name, seen=True, flashes=0, glow=0, last_step=3, shades=(40, 60, 80, 110), white=False, every=1):
    """seen: the deaths can be seen. flashes: at so many deaths, the last ones, all of it turns white for a moment 9 pictures later.
    glow: for so many pictures there is only the small light, then comes the explosion. last_step: how far the world moves in the first
    picture of a death. white: all of it turns white with the explosion and fades. every: only every so many pictures are kept."""
    rows, pictures, walked = world(shades), [], 0  # the world is longer than all steps together
    for n in range(SECONDS * FPS):
        ages = [n - round(at * FPS) for at in DEATHS if n >= round(at * FPS)]
        age = min(ages, default=LAPS)
        dying = seen and age < LAPS
        walked += 3 if not dying else last_step if age == 0 else 0
        picture = bytearray().join(row[walked:walked + WIDTH] for row in rows)
        if dying and age >= glow:
            explosion(picture, age - glow)
            if white:
                left = max(1 - (age - glow) / 20, 0)
                picture = picture.translate(bytes(round(shade + (255 - shade) * left) for shade in range(256)))
        else:
            box(picture, CUBE_X, CUBE_Y, CUBE, CUBE, 235)
            if dying:
                box(picture, CUBE_X + CUBE // 2, CUBE_Y + CUBE // 4, CUBE // 2, CUBE // 2, 180)
        if 9 <= age < 12 and len(ages) > len(DEATHS) - flashes:
            picture = bytearray(b"\xff" * len(picture))
        pictures.append(picture)
    run_ffmpeg("-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{WIDTH}x{HEIGHT}", "-r", str(FPS // every), "-i", "-", "-pix_fmt", "yuv420p",
               "-c:v", "libx264", "-preset", "veryfast", "-crf", "18", "-bf", "0", os.path.join(folder, name + ".mp4"),
               data=b"".join(pictures[::every]))


def fading(dice, seconds, *layers):
    """Noise in several bands, each as (middle in Hz, width in Hz, [(second, loudness)...]). In between, the loudness changes evenly on
    a logarithmic scale. The loudness is a root mean square, where 32768 is the most a file can hold."""
    count = round(seconds * RATE)
    sound = [0.0] * count
    for middle, width, points in layers:
        keep = math.exp(-math.pi * width / RATE)
        fresh = math.sqrt((1 - keep * keep) * 2)  # the noise is as loud as 1 after it is moved to its band
        a = b = 0.0
        points = [(round(second * RATE), math.log(loudness)) for second, loudness in points]
        for (first, start), (last, end) in zip(points, points[1:]):
            for i in range(first, min(last, count)):
                a, b = keep * a + fresh * dice.gauss(), keep * b + fresh * dice.gauss()
                turn = 2 * math.pi * middle * i / RATE
                loudness = math.exp(start + (end - start) * (i - first) / (last - first))
                sound[i] += loudness * (a * math.cos(turn) + b * math.sin(turn)) / 2 ** 0.5
    return sound


def add(sound, other, at, loudness=1.0):
    for i, value in enumerate(other, round(at * RATE)):
        if 0 <= i < len(sound):
            sound[i] += loudness * value


@functools.cache
def crash_sound():
    return fading(random.Random(5), 0.95,
                  (55, 40, [(0, 1300), (0.04, 5000), (0.1, 5000), (0.4, 1800), (0.95, 200)]),
                  (320, 200, [(0, 1500), (0.01, 3800), (0.03, 2200), (0.3, 1300), (0.95, 100)]),
                  (1100, 400, [(0, 350), (0.3, 250), (0.95, 40)]),
                  (3000, 1200, [(0, 700), (0.1, 1200), (0.3, 1300), (0.95, 150)]),
                  (6800, 2000, [(0, 350), (0.1, 4000), (0.2, 1800), (0.4, 1100), (0.95, 100)]))


@functools.cache
def music(seconds):
    """The drum is the same recording at every beat, the tones are others."""
    dice = random.Random(3)
    sound = [0.0] * round(seconds * RATE)
    drum = fading(dice, BEAT,
                  (60, 40, [(0, 900), (0.1, 700), (0.3, 170), (BEAT, 110)]),
                  (7000, 3000, [(0, 1300), (0.05, 900), (0.2, 400), (BEAT, 350)]),
                  (10000, 2000, [(0, 2000), (0.05, 700), (0.2, 250), (BEAT, 180)]))
    for beat in range(math.ceil(seconds / BEAT)):
        tones = [(dice.uniform(low, high), 3, [(0, loudest), (0.1, 0.7 * loudest), (BEAT, 0.6 * loudest)])
                 for low, high, loudest in ((180, 550, 2000), (180, 550, 2000), (650, 1900, 2600), (650, 1900, 2600), (2200, 4500, 1300))]
        add(sound, drum, beat * BEAT)
        add(sound, fading(dice, BEAT, *tones), beat * BEAT)
    return sound


def make_sound(folder, name, late=(0.010,) * len(DEATHS), stops=True, places=None, others=(), others_at=range(len(DEATHS)), volume=1.0):
    """late: seconds from the picture of each death to its crash sound, None for a death without one. Everything else shifts with it, as
    in a recording. stops: whether the music stops at a death without a crash sound too. places: where the music is at the picture of
    each death, in seconds. Without it, every attempt begins with the first beat. others: (seconds after a death,
    length, loudness, dice) of more noises, at the deaths in others_at. The same dice make the same noise at each death."""
    dice, song, crash = random.Random(2), music(14), crash_sound()
    sound = [0.0] * (SECONDS * RATE)
    begun = 0
    for n, (death, distance) in enumerate(zip(DEATHS, late)):
        crashed = death + (distance or 0)
        length = crashed - begun
        first = places[n] + (distance or 0) - length if places else 0
        last = first + length + (0 if stops or distance is not None else 0.95)
        add(sound, song[round(first * RATE):round(last * RATE)], begun)
        if distance is not None:
            add(sound, crash, crashed)
        for after, seconds, loudness, same in others if n in others_at else ():
            add(sound, fading(random.Random(same) if same else dice, seconds, (1000, 3000, [(0, loudness), (seconds, loudness / 10)])),
                death + after)
        begun = crashed + 1
    data = array.array("h", (round(max(-32768, min(32767, volume * x))) for x in sound)).tobytes()
    run_ffmpeg("-f", "s16le", "-ar", str(RATE), "-ac", "1", "-i", "-", "-ac", "2", "-ar", "48000", "-c:a", "aac", "-b:a", "192k",
               os.path.join(folder, name + ".m4a"), data=data)


def main():
    folder, *wanted = sys.argv[1:]
    deaths = len(DEATHS)
    good, none = (0.010,) * deaths, (None,) * deaths
    same_place = (6.2,) * deaths
    # At the same spike, but the player does not get there at exactly the same time. The music is a little alike then, which at the
    # second one looks like a crash sound 75 ms before the real one.
    apart = tuple(0.001 * (3 * n % deaths) for n in range(deaths))
    spike, other_spike = tuple(5.0 + later for later in apart), tuple(4.33 + later for later in apart)
    on_a_beat = tuple(BEAT * n - 0.010 for n in range(5, 5 + deaths))
    jobs = [
        (make_pictures, "seen", {}),
        (make_pictures, "unseen", {"seen": False}),
        (make_pictures, "flash-at-three", {"flashes": 3}),
        (make_pictures, "flash-at-six", {"flashes": 6}),
        (make_pictures, "glow", {"glow": 1}),
        (make_pictures, "glow-two", {"glow": 2}),
        (make_pictures, "glow-30", {"glow": 2, "every": 2}),  # as in the video from the phone
        (make_pictures, "seen-30", {"every": 2}),
        (make_pictures, "short-step", {"last_step": 1}),
        # The level cannot be seen to stand still.
        (make_pictures, "plain-glow", {"glow": 1, "shades": (60,)}),
        (make_pictures, "white-glow", {"glow": 1, "white": True}),
        (make_sound, "good", {}),
        (make_sound, "quiet", {"volume": 0.1}),
        (make_sound, "exact", {"late": (0.0,) * deaths}),
        (make_sound, "late-60", {"late": (0.060,) * deaths}),
        (make_sound, "late", {"late": (0.080,) * deaths}),
        (make_sound, "early", {"late": (-0.080,) * deaths}),
        (make_sound, "far", {"late": (0.450,) * deaths}),
        (make_sound, "too-far", {"late": (0.900,) * deaths}),
        (make_sound, "drift", {"late": tuple(0.010 + 0.1 * death / SECONDS for death in DEATHS)}),
        (make_sound, "one-70", {"late": good[:3] + (0.070,) + good[4:]}),
        # The other deaths are good.
        (make_sound, "one-none", {"late": good[:3] + (None,) + good[4:]}),
        (make_sound, "first-none", {"late": (None,) + good[1:], "stops": False}),
        (make_sound, "last-two-none", {"late": good[:-2] + none[:2]}),
        (make_sound, "four-far-off", {"late": good[:-4] + (0.310, 0.350, 0.450, -0.200)}),
        # No crash sound at all. The music stops, or it goes on.
        (make_sound, "no-crash", {"late": none}),
        (make_sound, "music-only", {"late": none, "stops": False}),
        (make_sound, "beat", {"late": none, "stops": False, "places": on_a_beat}),
        (make_sound, "beat-and-stop", {"late": none, "places": on_a_beat}),
        (make_sound, "click", {"late": none, "stops": False, "others": ((0.010, 0.03, 14000, 7),)}),
        (make_sound, "clap", {"late": none, "stops": False, "others": tuple((n + 0.010, 0.3, 14000, 7) for n in range(-3, 1))}),
        (make_sound, "slow-clap", {"late": none, "stops": False, "others": tuple((n + 0.010, 0.3, 14000, 7) for n in (-2, 0))}),
        # Always at the same place of the level, so the music before the crash is always the same too.
        (make_sound, "same-place", {"places": same_place}),
        (make_sound, "same-place-late", {"places": on_a_beat[3:4] * deaths, "late": (0.080,) * deaths}),
        (make_sound, "same-place-too-far", {"places": on_a_beat[3:4] * deaths, "late": (0.900,) * deaths}),
        (make_sound, "same-place-no-crash", {"places": same_place, "late": none}),
        (make_sound, "same-place-music-only", {"places": on_a_beat[3:4] * deaths, "late": none, "stops": False}),
        (make_sound, "spike", {"places": spike}),
        (make_sound, "spike-late", {"places": other_spike, "late": (0.080,) * deaths}),
        (make_sound, "spike-music-only", {"places": tuple(5.6 + later / 4 for later in apart), "late": none, "stops": False}),
        # Another loud noise, each time a different one, begins just before the crash sound or after it.
        (make_sound, "noise-then-60", {"late": (0.060,) * deaths, "others": ((0.010, 0.3, 3000, None),)}),
        (make_sound, "noise-then-80", {"late": (0.080,) * deaths, "others": ((0.010, 0.3, 3000, None),)}),
        (make_sound, "noise-then-100", {"late": (0.100,) * deaths, "others": ((0.010, 0.3, 3000, None),)}),
        (make_sound, "weak-noise-then-80", {"late": (0.080,) * deaths, "others": ((0.010, 0.15, 2000, None),)}),
        (make_sound, "early-then-noise", {"late": (-0.060,) * deaths, "others": ((0.010, 0.3, 3000, None),)}),
        (make_sound, "loud-before", {"others": ((-0.7, 0.3, 9000, None),)}),
        (make_sound, "late-loud-before", {"late": (0.080,) * deaths, "others": ((-0.7, 0.3, 9000, None),)}),
        (make_sound, "loud-after", {"others": ((0.200, 0.3, 9000, None),)}),
        # A new best has a sound of its own, on top of the crash sound.
        (make_sound, "new-best", {"others": ((0.030, 0.4, 3000, 8),), "others_at": (0, 1, 4)}),
    ]
    if unknown := set(wanted) - {name for _, name, _ in jobs}:
        sys.exit(f"nobody knows how to make {', '.join(sorted(unknown))}")
    with concurrent.futures.ProcessPoolExecutor(int(os.environ.get("JOBS", "6"))) as pool:
        for job in [pool.submit(make, folder, name, **options) for make, name, options in jobs if name in wanted]:
            job.result()


if __name__ == "__main__":
    main()
