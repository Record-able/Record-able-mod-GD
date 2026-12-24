"""Measures how far picture and sound of each death are apart, in a video that the mod recorded in the game.
The log says when the player died. Around that moment this looks for the first picture that shows it and for the start of the crash
sound. The explosion comes a picture or two after the death, but the level stands still from the first one on. When that cannot be
seen, the pictures before count as well, and the goal has to be met with them too.
The game stops the music there, so it does not get much louder, but the whole character of the sound changes. A beat of the music can
change it almost as much. What tells them apart: the crash sound is the same recording at every death, and no music is mixed into it.
So all deaths are looked at together. With a single death there is only the change to go by.
"not sure" means that something else could be meant as well. A death without its crash sound means that the sound is lost or far off,
and then the goal is not met, however good the other deaths are. In practice mode the music goes on, so those deaths do not count.
usage: death_sync.py <log> <video> [<which recording, as 20261222-153012>]
The log is the one that the video was recorded with, or the notes of the first phone test. The recording is found by the time in the
video's name. When the video has another name now, it is the only recording with deaths, or else you have to say which one.
The exit code is 0 when the goal is met, 1 when it is not, 2 when there is nothing to measure. Needs ffmpeg and ffprobe."""
import array
import json
import math
import os
import re
import statistics
import subprocess
import sys
from itertools import accumulate, pairwise
from operator import mul, sub
from typing import NamedTuple

GOAL_MS, GOAL_DEATHS = 50, 5
BEFORE, AFTER = 100, 300    # ms around the moment in the log: the explosion has to begin in there
EARLY, LATE = 300, 500      # the same for the sound. A sound that is far off gets a number too. The next attempt begins later.

# Times in the sound are milliseconds from the start of the video.
PER_MS = 48                 # samples
BANDS = (None, 150), (150, 600), (600, 2000), (2000, 5000), (5000, None)  # Hz
WAVE = 150, 1500            # Hz: the part of the sound whose waveform is compared
THIN = 12                   # only every 12th sample of it is needed
CHANNELS = len(BANDS) + 1   # of the sound as ffmpeg hands it over: the bands, then the part to compare
FAINTEST = 60               # of 32768
LONG = 200, 200             # ms before and after a moment that are compared, to find where the sound changes for good
SHORT = 12, 20              # the same, to find the exact place
LENGTH = 200                # ms of a crash sound that are compared with the others
ALIKE = 0.55                # 1 is the same waveform. In the first phone test nothing else came above 0.4.
SIDE = 40                   # ms before and after a moment, to find where the deaths begin to be alike
STEP = 0.3                  # how much more alike the deaths are from the crash on than before it
SAME = 0.7                  # how much alike they are at once
RIVAL = 0.9                 # another change that is nearly as big as this one could be meant as well
MUSIC = 3000                # ms before a death: what the music does by itself
SETTLED = 400               # ms after the start of an attempt: the music has begun

TICKS = 90000              # a second, for the times of the pictures
WIDTH, HEIGHT, TILE = 80, 40, 8
ENDS = 100                 # ms that the sound of a good video may end before its picture
CALM = 500                 # ms of pictures before the window, to know how much the game changes anyway
FINE_WIDTH, FINE_HEIGHT, FINE_TILE = 320, 160, 32  # to see whether the level moves: about 3 pixels in a picture at 60 FPS
FARTHEST = 10              # of these pixels that a level moves from one picture to the next
STEPS = 6                  # pairs of pictures that tell how the level moves
FITS = 0.8                 # a tile fits better where it differs less than this much of what it does elsewhere
VOTES = 4                  # tiles that have to say the same
LIGHT = 40                 # ms that the explosion may come after the death


# It is started twice for each death, for a second or a few. Starting threads would take longer than the work.
FFMPEG = "ffmpeg", "-hide_banner", "-nostats", "-copyts", "-filter_threads", "1", "-filter_complex_threads", "1", "-threads", "1"


class Unusable(Exception):
    """Why nothing can be measured at all."""


class NotSure(Exception):
    """Why one death has no number. It says nothing against the video."""


class Missing(Exception):
    """Why a death seems to have no crash sound. That is a fault of the video."""


# The log

class Death(NamedTuple):
    at: int          # ms
    attempt: int     # ms: when its attempt began. The sound between the two is the music.
    practice: bool


def deaths_in(path):
    """The deaths of each recording. The old notes hold one recording, without a name."""
    recordings, running, attempt = {}, None, 0
    with open(path, encoding="utf-8", errors="replace") as file:
        for line in file:
            if started := re.search(r"recorder: started (\d{8}-\d{6})-", line):
                running, attempt = started[1], 0
                recordings.setdefault(running, [])
            elif event := re.search(r"\bevent (\d+\.\d+) s: (died,|destroyPlayer,|reset,|resetLevel ends)(.*)", line):
                at = round(float(event[1]) * 1000)
                if not event[2].startswith("reset"):
                    practice = re.search(r"practice (1|true)", event[3]) is not None
                    recordings.setdefault(running, []).append(Death(at, attempt, practice))
                attempt = at
    if not any(recordings.values()):
        raise Unusable(f"{path} has no death that was recorded")
    return recordings


def choose(recordings, video, wanted):
    if None in recordings and not wanted:
        return recordings[None]
    if not wanted:
        named = re.search(r"\d{8}-\d{6}", os.path.basename(video))
        wanted = named and named[0]
    if wanted:
        if wanted not in recordings:
            raise Unusable(f"the log has no recording {wanted}, only {', '.join(map(str, recordings))}")
        return recordings[wanted]
    with_deaths = [name for name, deaths in recordings.items() if deaths]
    if len(with_deaths) == 1:
        return recordings[with_deaths[0]]
    raise Unusable(f"the name of the video does not say which recording it is: {', '.join(with_deaths)}")


# The picture

def output(*command):
    done = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, check=False)
    said = done.stderr.decode(errors="replace")
    if done.returncode != 0:
        raise Unusable(f"{command[0]}: {said.strip()[-600:]}")
    return done.stdout, said


def facts_of(video):
    """The first time in the file in ms, 0 in ours, and whether there is a sound."""
    try:
        text, _ = output("ffprobe", "-v", "error", "-show_entries", "format=format_name,start_time:stream=codec_type", "-of", "json", video)
    except Unusable as error:
        raise Unusable(f"{video}: {error}") from error
    facts = json.loads(text)
    kinds = [stream["codec_type"] for stream in facts["streams"]]
    if "mp4" not in facts["format"]["format_name"] or "video" not in kinds:
        raise Unusable(f"{video} is no MP4 with a picture")
    return float(facts["format"]["start_time"]) * 1000, "audio" in kinds


class Picture(NamedTuple):
    at: float        # ms
    change: float    # how much it differs from the one before
    before: bytes    # the one before and this one, in FINE_WIDTH and FINE_HEIGHT
    fine: bytes


def changes(video, start, begin, end):
    """The pictures between two moments in ms. How much each differs from the one before is measured in the tile that changes most,
    because an explosion is small and a level that scrolls changes everywhere a little."""
    # Both sizes in one: the small one at the top left, the fine one below it.
    filters = (f"settb=1/{TICKS},trim=start={begin / 1000}:end={end / 1000},format=gray,split[a][b];"
               f"[a]scale={WIDTH}:{HEIGHT}:flags=area,pad={FINE_WIDTH}:{HEIGHT}[small];"
               f"[b]scale={FINE_WIDTH}:{FINE_HEIGHT}:flags=area[fine];[small][fine]vstack,showinfo")
    seek = max(0, (begin - start) / 1000 - 1)  # ffmpeg counts this from the first time in the file, but not the times above
    data, said = output(*FFMPEG, "-ss", str(seek), "-i", video, "-map", "0:v:0", "-vf", filters, "-fps_mode", "passthrough", "-f",
                        "rawvideo", "-")
    times = [int(ticks) * 1000 / TICKS for ticks in re.findall(r"showinfo.*\bn: *\d+ pts: *(-?\d+)", said)]
    size, small = FINE_WIDTH * (HEIGHT + FINE_HEIGHT), FINE_WIDTH * HEIGHT
    if len(data) != size * len(times):
        raise Unusable(f"ffmpeg gave {len(data)} bytes for {len(times)} pictures")
    pictures = [data[at:at + size] for at in range(0, len(data), size)]
    found = []
    for time, (old, new) in zip(times[1:], pairwise(pictures)):
        tiles = [0] * (WIDTH // TILE * (HEIGHT // TILE))
        for y in range(HEIGHT):
            row = y * FINE_WIDTH
            differences = list(map(abs, map(sub, new[row:row + WIDTH], old[row:row + WIDTH])))
            for x in range(0, WIDTH, TILE):
                tiles[y // TILE * (WIDTH // TILE) + x // TILE] += sum(differences[x:x + TILE])
        found.append(Picture(time, max(tiles) / TILE ** 2, old[small:], new[small:]))
    return found


def misfit(picture, left, top, step):
    """How much a tile differs from the picture before, when the level has moved to the left by so many pixels in between."""
    return sum(sum(map(abs, map(sub, picture.fine[at:at + FINE_TILE], picture.before[at + step:at + step + FINE_TILE])))
               for at in range(top * FINE_WIDTH + left, (top + FINE_TILE) * FINE_WIDTH, 4 * FINE_WIDTH))


def moving_tiles(calm):
    """The tiles where something moves in these pictures, as (left, top, pixels in each picture)."""
    found = []
    for top in range(0, FINE_HEIGHT, FINE_TILE):
        for left in range(FINE_TILE, FINE_WIDTH - FINE_TILE, FINE_TILE):  # not at the edges, what is there was not to be seen before
            misfits = {step: sum(misfit(picture, left, top, step) for picture in calm) for step in range(-FARTHEST, FARTHEST + 1)}
            usual = min(misfits, key=misfits.get)
            if misfits[usual] < FITS * misfits[0]:
                found.append((left, top, usual))
    return found


def stands_still(picture, tiles):
    """Whether the level is where it was in the picture before. None when that is not clear, for example in a flash. The explosion
    covers only some of the tiles."""
    still = moved = 0
    for left, top, usual in tiles:
        side = 1 if usual > 0 else -1
        here = misfit(picture, left, top, 0)
        if min(misfit(picture, left, top, side * step) for step in range(1, abs(usual) + 2)) < FITS * here:
            moved += 1
        elif here < FITS * misfit(picture, left, top, usual):
            still += 1
    if max(still, moved) < VOTES or max(still, moved) < 2 * min(still, moved):
        return None
    return still > moved


def picture_of(found, death):
    """When the first picture came that shows the death, in ms, when it came at the earliest if that is not clear, and how many times
    more than usual the picture changed."""
    calm = [picture for picture in found if picture.at < death - BEFORE]
    near = [picture for picture in found if death - BEFORE <= picture.at < death + AFTER]
    if len(near) < 4 or near[-1].at < death + AFTER / 2:
        raise NotSure("the video ends there")
    usual = sorted(picture.change for picture in calm)[len(calm) * 9 // 10] if calm else 0
    best = max(range(len(near)), key=lambda i: near[i].change)
    most = near[best].change
    if most < 12 or most < 2 * usual:
        raise NotSure(f"no picture changes much more than the others ({most:.0f}, usual are {usual:.0f})")
    # An explosion grows over several pictures, and the first one need not be the one that changes most.
    belongs = max(0.3 * most, 1.3 * usual)
    first = last = best
    while first > 0 and near[first - 1].change >= belongs:
        first -= 1
    while last + 1 < len(near) and near[last + 1].change >= belongs:
        last += 1
    if first == 0:
        raise NotSure("the picture changes too early for this death")
    other = max((picture.change for picture in near[:first] + near[last + 1:]), default=0)
    if other > 0.7 * most:
        raise NotSure(f"two pictures could be it ({most:.0f} and {other:.0f})")
    # The death itself changes little. But a picture where the level is still where it was comes after one that shows the death.
    # That one can be a little before the window.
    tiles = moving_tiles(calm[-STEPS:])
    first += len(calm)
    while first > 0 and stands_still(found[first], tiles):
        first -= 1
    earliest = first
    while earliest > 0 and found[first].at - found[earliest - 1].at < LIGHT and stands_still(found[earliest], tiles) is not False:
        earliest -= 1
    return found[first].at, found[earliest].at, most / max(usual, 1)


# The sound

class Sound:
    """The sound around one death: how strong each band is in every ms, and a waveform to compare."""

    def __init__(self, samples, begin):
        ms = len(samples) // (PER_MS * CHANNELS)
        self.begin, self.end = begin, begin + ms
        self.sums = []
        for band in range(len(BANDS)):
            values = samples[band::CHANNELS]
            parts = (values[at:at + PER_MS] for at in range(0, ms * PER_MS, PER_MS))
            self.sums.append(list(accumulate((sum(map(mul, part, part)) / PER_MS for part in parts), initial=0)))
        self.wave = list(samples[len(BANDS):ms * PER_MS * CHANNELS:THIN * CHANNELS])
        self.power = list(accumulate(map(mul, self.wave, self.wave), initial=0))

    def energies(self, begin, end):
        """For each band. What is outside of the sound is silence."""
        first, last = (min(max(round(at), self.begin), self.end) - self.begin for at in (begin, end))
        return [(sums[last] - sums[first]) / (end - begin) for sums in self.sums]

    def change(self, at, windows):
        """How much the character of the sound changes at a moment, in all bands and in both directions."""
        before, after = self.energies(at - windows[0], at), self.energies(at, at + windows[1])
        return sum(abs(math.log((new + FAINTEST ** 2) / (old + FAINTEST ** 2))) for old, new in zip(before, after))

    def most_like(self, other, at, first, last):
        """Where between two moments this sounds most like the other sound does from `at` on, to a quarter of a millisecond, and how
        much, up to 1."""
        per_ms, length = PER_MS // THIN, LENGTH * PER_MS // THIN
        begin = round((at - other.begin) * per_ms)
        wanted = other.wave[begin:begin + length]
        faintest = FAINTEST ** 2 * length
        power = other.power[begin + length] - other.power[begin]
        begin, end = max(first - self.begin, 0) * per_ms, (min(last, self.end - LENGTH) - self.begin) * per_ms

        def alike(i):
            own = max(self.power[i + length] - self.power[i], faintest)
            return math.sumprod(wanted, self.wave[i:i + length]) / math.sqrt(own * power)

        if begin > end or power < faintest:
            return first, 0
        best = max(range(begin, end + 1), key=alike)  # in bigger steps, the music of two deaths can win where it is not the same
        return self.begin + best / per_ms, alike(best)


def sound_around(video, start, begin, end):
    """The sound between two moments in ms. Gaps in its times are filled with silence."""
    begin = max(begin, 0)
    parts = []
    for n, (low, high) in enumerate((*BANDS, WAVE)):
        steep = [f"highpass=f={low}"] * 2 * (low is not None) + [f"lowpass=f={high}"] * 2 * (high is not None)
        parts.append(f"[a{n}]{','.join(steep)}[b{n}]")
    split, joined = ("".join(f"[{name}{n}]" for n in range(CHANNELS)) for name in "ab")
    # Two steps, because ffmpeg counts first_pts in samples of the sound that comes in.
    graph = (f"[0:a:0]aresample={PER_MS * 1000},aresample=async=1:min_hard_comp=0.01:first_pts={begin * PER_MS},atrim=end={end / 1000},"
             f"aformat=sample_fmts=dblp:channel_layouts=mono,asplit={CHANNELS}{split};{';'.join(parts)};{joined}amerge=inputs={CHANNELS}")
    seek = max(0, (begin - start) / 1000 - 1)
    data, _ = output(*FFMPEG, "-ss", str(seek), "-i", video, "-filter_complex", graph, "-f", "s16le", "-")
    samples = array.array("h", data)
    if sys.byteorder == "big":
        samples.byteswap()
    return Sound(samples, begin)


def peaks(changes, count):
    """The moments with the biggest changes, the biggest first, and each change only once."""
    found = []
    for at in sorted(changes, key=changes.get, reverse=True):
        if len(found) < count and all(abs(at - other) >= LONG[0] for other in found):
            found.append(at)
    return found


def by_change(death, sound):
    """When the crash sound begins, or why that is not known, with nothing else to go by than how much the sound changes there."""
    first, last = death.at - EARLY, min(death.at + LATE, sound.end - LONG[1])
    music = max(min(death.attempt + SETTLED, first), death.at - MUSIC, sound.begin + LONG[0])
    if last - music < 2 * LONG[0]:
        return NotSure("there is too little sound around it")
    changes = {at: sound.change(at, LONG) for at in range(music, last + 1)}
    best = max((at for at in changes if at >= first), key=changes.get)
    rival = max((at for at in changes if abs(at - best) >= LONG[0]), key=changes.get)
    if changes[rival] > RIVAL * changes[best]:
        return NotSure(f"the sound changes as much another time ({changes[best]:.1f} there, {changes[rival]:.1f} "
                       f"{rival - best:+} ms from there)")
    begun = max(range(best - 30, best + 31), key=lambda at: sound.change(at, SHORT))
    before, after = sound.energies(begun - LONG[0], begun), sound.energies(begun, begun + LONG[1])
    if not any(new > 2 * old + FAINTEST ** 2 for old, new in zip(before, after)):
        return Missing("the music stops, but nothing begins")
    return begun


def places_of(sounds, example, at):
    """Where the other deaths have the sound that this one has from `at` on. Those without it are left out."""
    found = {example: at}
    for death in sounds.keys() - found.keys():
        place, alike = sounds[death].most_like(sounds[example], at, death.at - EARLY, death.at + LATE)
        if alike >= ALIKE:
            found[death] = place
    return found


def same_sound(sounds):
    """The sound that the deaths have in common, as a moment in each of them. A beat of the music can be there at several deaths too,
    but the sound does not change as much at all of them."""
    best, most, tried = {}, 0, []
    for death in list(sounds)[:8]:
        sound = sounds[death]
        window = range(max(death.at - EARLY, sound.begin + LONG[0]), min(death.at + LATE, sound.end - LENGTH) + 1)
        for at in peaks({at: sound.change(at, LONG) for at in window}, 2):
            # Not a piece of what most deaths are already known to have in common.
            if any(2 * len(other) > len(sounds) and abs(other.get(death, math.inf) - at) < LENGTH for other in tried):
                continue
            found = places_of(sounds, death, at)
            tried.append(found)
            change = sum(sounds[other].change(place, LONG) for other, place in found.items())
            if len(found) > 1 and change > most:
                best, most = found, change
    return best


def beginning(sounds, found):
    """How many ms from these moments the deaths begin to sound alike. Before the crash, each has another part of the music."""
    per_ms, around = PER_MS // THIN, EARLY + LATE + LENGTH  # the common sound can have been found by its end
    length = (around + 2 * LENGTH) * per_ms
    waves = []
    for death, at in found.items():
        first = round((at - around - sounds[death].begin) * per_ms)
        wave = [0] * -first + sounds[death].wave[max(first, 0):max(first + length, 0)]
        waves.append(wave + [0] * (length - len(wave)))
    joined = list(accumulate((total * total for total in map(sum, zip(*waves))), initial=0))
    single = list(accumulate((sum(map(mul, values, values)) for values in zip(*waves)), initial=0))

    def alike(begin, end):
        """1 when all have the same waveform, 0 when they have nothing in common."""
        begin, end = ((at + around) * per_ms for at in (begin, end))
        power = single[end] - single[begin] + len(waves) * FAINTEST ** 2 * (end - begin)
        return ((joined[end] - joined[begin]) / power - 1) / (len(waves) - 1)

    # Only where all of them have sound, enough of it to compare it once more.
    first = max(LENGTH - around, *(math.ceil(sounds[death].begin - at) for death, at in found.items()))
    last = min(LENGTH, *(math.floor(sounds[death].end - LENGTH - at) for death, at in found.items()))

    def step(at, length):
        return alike(at, at + length) - alike(at - length, at)

    # The first step, because another noise can cover the crash sound later on. It has to last: music can be alike for a moment.
    # And it has to go up to nearly the same at once, or else it is music that is a little alike at all deaths.
    clear = next((at for at in range(first, last + 1) if min(step(at, SIDE), step(at, LENGTH)) >= STEP), None)
    if clear is not None:
        begun = max(range(clear, min(clear + SIDE, last) + 1), key=lambda at: step(at, SIDE))
        if alike(begun, begun + SIDE) >= SAME:
            return begun
    raise NotSure("the music is alike at these deaths, so it cannot be told from a crash sound")


def crashes_in(sounds):
    """For each death that has the crash sound: when it begins, in ms, or why that is not sure."""
    if len(sounds) < 2:
        return {death: by_change(death, sound) for death, sound in sounds.items()}
    found = same_sound(sounds)
    if not found:
        return {}
    try:
        begun = beginning(sounds, found)
        example, at = next(iter(found.items()))
        for death, sound in sounds.items():
            if sound.most_like(sounds[example], at + begun, death.attempt, death.at - EARLY - LENGTH)[1] >= ALIKE:
                raise NotSure("the music has a sound like that by itself")
        return places_of(sounds, example, at + begun)
    except NotSure as why:
        return dict.fromkeys(found, why)


# Both together

def measure(video, deaths):
    """The distance in ms for each death that has one, the same with the earliest picture that can be meant, and how many deaths have no
    crash sound. Prints a line for every death."""
    start, has_sound = facts_of(video)
    pictures, sounds, problems = {}, {}, {death: [] for death in deaths}
    for death in deaths:
        found = changes(video, start, death.at - BEFORE - CALM, death.at + AFTER + CALM)
        try:
            pictures[death] = picture_of(found, death.at)
        except NotSure as why:
            problems[death].append(why)
        if not has_sound:
            problems[death].append(Missing("the video has no sound"))
            continue
        sound = sound_around(video, start, death.at - MUSIC - LATE, death.at + LATE + LENGTH)
        if sound.end >= death.at + AFTER:
            sounds[death] = sound
        elif found and sound.end + ENDS < found[-1].at:
            problems[death].append(Missing("the sound ends there, but the picture goes on"))
        else:
            problems[death].append(NotSure("the sound ends there, together with the video"))
    if len(sounds) == 1:
        print("only one death to look at, so the crash sound is just the biggest change of the sound. No other death confirms it")
    crashes = crashes_in(sounds)
    for death in sounds:
        crash = crashes.get(death, Missing("nothing begins there that the other deaths have too"))
        if isinstance(crash, Exception):
            problems[death].append(crash)
    distances, at_most = [], []
    for death in deaths:
        print(f"death at {death.at / 1000:.3f} s: ", end="")
        if problems[death]:
            print("; ".join(f"{'no crash sound' if isinstance(why, Missing) else 'not sure'}: {why}" for why in problems[death]))
            continue
        (picture, earliest, clear), crash = pictures[death], crashes[death]
        distances.append(crash - picture)
        at_most.append(crash - earliest)
        other = f", or {crash - earliest:+.0f} ms if a picture before shows it already" if earliest < picture else ""
        print(f"sound {crash - picture:+.0f} ms from the picture{other} (picture {picture - death.at:+.0f} ms and "
              f"sound {crash - death.at:+.0f} ms from the moment in the log; the picture changed {clear:.1f} times more than usual, "
              f"the sound changed by {sounds[death].change(crash, LONG):.1f})")
    return distances, at_most, sum(any(isinstance(why, Missing) for why in found) for found in problems.values())


def judge(deaths, distances, at_most, missing):
    """Prints the last line. Whether the goal is met: more deaths without a number than with one prove nothing, and a single death
    without its sound can mean that the sound was lost or slipped away."""
    met = (not missing and len(distances) >= GOAL_DEATHS and 2 * len(distances) > deaths
           and max(map(abs, distances + at_most)) <= GOAL_MS)
    numbers = ""
    if distances:
        numbers = f", median {statistics.median(distances):+.0f} ms, largest {max(distances, key=abs):+.0f} ms"
        if at_most != distances:
            numbers += f", or up to {max(distances + at_most, key=abs):+.0f} ms where the first picture is not clear"
    print(f"{deaths} death{'s' * (deaths != 1)}, {len(distances)} measured, {missing} without a crash sound{numbers}. The goal is "
          f"{'met' if met else 'NOT met'}: at least {GOAL_DEATHS} deaths and more than half of all measured, none over {GOAL_MS} ms, and "
          f"a crash sound at every death")
    return met


def main():
    if len(sys.argv) not in (3, 4):
        raise Unusable(__doc__)
    log, video, *wanted = sys.argv[1:]
    deaths = choose(deaths_in(log), video, *wanted or [None])
    for death in deaths:
        if death.practice:
            print(f"death at {death.at / 1000:.3f} s: does not count, in practice mode the music goes on")
    deaths = [death for death in deaths if not death.practice]
    if not deaths:
        raise Unusable("the log has no death in this recording, or only in practice mode")
    return 0 if judge(len(deaths), *measure(video, deaths)) else 1


try:
    sys.exit(main())
except (Unusable, OSError) as error:
    print(error, file=sys.stderr)
    sys.exit(2)
