"""Checks a video that the test app or the phone has recorded. Runs in Ubuntu, needs ffmpeg and ffprobe.
Prints one line per check and at the end every number as JSON. The exit code is 0 when all checks have passed.
usage: check_video.py <file.mp4> [options]      --help lists them

The app's test picture, in parts of its width and height:
  badge      x 0.00 to 0.20, y 0.00 to 0.12   grey. After the copy the app draws the badge here, in magenta
  button     x 0.80 to 0.90, y 0.00 to 0.12   the same for the floating button
  code       x 0.10 to 0.90, y 0.40 to 0.60   two rows of 16 cells, white is 1. Above the picture's number, modulo 65536.
                                              Below the app's clock in ms, modulo 60000
  flash      x 0.92 to 1.00, y 0.40 to 0.60   white for the first 100 ms of every full second of that clock, else black
  box        0.10 wide, y 0.65 to 0.80        white. Its left side is at x = (number modulo 60) / 80
  bars       x 0.00 to 1.00, y 0.85 to 1.00   white, yellow, cyan, green, magenta, red, blue, black
The rest is grey. After the step `busy` there is noise at y 0.14 to 0.38 and, behind the box, 0.62 to 0.83.
After the step `resize` all of it stands in the middle of the video, as large as it fits, with black bars beside or above and below it.
Its sound is a beep of 1000 Hz for the first 100 ms of every full second of the same clock, and silence in between."""
import argparse
import array
import json
import math
import re
import subprocess
import sys
from fractions import Fraction

COLUMNS = 16
# What is left of a picture: rows of 16 cells. Of each part its place in the picture, and how many rows it gets. The edges are
# measured from their own side, so that the very last line is in them.
PARTS = (
    ("badge", "iw*0.16:ih*0.08:iw*0.02:ih*0.02", 1),
    ("button", "iw*0.08:ih*0.08:iw*0.81:ih*0.02", 1),
    ("code", "iw*0.8:ih*0.2:iw*0.1:ih*0.4", 2),
    ("flash", "iw*0.06:ih*0.16:iw*0.93:ih*0.42", 1),
    ("bars", "iw:ih*0.12:0:ih*0.87", 1),
    ("bottom", "iw:ih*0.01:0:ih-oh", 1),
    ("top", "iw*0.5:ih*0.01:iw*0.25:0", 1),
    ("left", "iw*0.01:ih*0.7:0:ih*0.14", 1),  # from top to bottom
    ("right", "iw*0.01:ih*0.7:iw-ow:ih*0.14", 1),
    ("upper", "iw:ih*0.26:0:ih*0.13", 4),
    ("lower", "iw:ih*0.24:0:ih*0.6", 4),
)
ROWS = sum(rows for _, _, rows in PARTS)
CELLS = COLUMNS * ROWS
FIRST = {name: COLUMNS * sum(rows for _, _, rows in PARTS[:i]) for i, (name, _, _) in enumerate(PARTS)}  # the cell each begins with
SMALLER = f"split={len(PARTS)}" + "".join(f"[{name}]" for name, _, _ in PARTS) + ";" + "".join(
    f"[{name}]crop={place}," + ("scale=1:16:flags=area,transpose=0" if name in ("left", "right") else f"scale=16:{rows}:flags=area") + f"[{name}_];"
    for name, place, rows in PARTS) + "".join(f"[{name}_]" for name, _, _ in PARTS) + f"vstack=inputs={len(PARTS)}"
BAR_ROWS = 4  # of each of the two black bars
BAR_CELLS = 2 * BAR_ROWS * COLUMNS
BARS = ((1, 1, 1), (1, 1, 0), (0, 1, 1), (0, 1, 0), (1, 0, 1), (1, 0, 0), (0, 0, 1), (0, 0, 0))
WEIGHTS = {"709": (0.2126, 0.0722), "601": (0.299, 0.114)}  # of red and blue in the brightness

MOST_LEAD = 24        # ms that the first picture may be shown longer: the sound can only begin with a whole AAC packet
MOST_BADGE = 12       # of 128, how far from grey the badge's place may be
MOST_OFF = 10         # of 255, for the colours of bars and background on average over all pictures
MOST_OFF_ONCE = 30    # and in a single one
MOST_OFF_NOISE = 90   # the same for a cell with noise in it
LEAST_NOISE = 4       # of 255, between the lightest and the darkest cell of noise in one picture, on average
DARK = 50             # of 255. Bars that are darker than this are meant to be black
MOST_LATE = 2.5       # places between the time of --resized and the first bars, so up to three pictures from the change itself may lack them
FEW = 12              # places. So many may be empty or repeated in a recording that is over in an instant
MOST_DRIFT = 5        # ms from the first beep to the last
MOST_APART = 0.25     # s between the ends of picture and sound
MOST_CUT_OFF = 0.5    # the same when a crash, a dead encoder or a full disk has cut the video off and its sound ends first: the sound of the
                      # last pictures is held for a moment and goes through the encoder more slowly, so it would have come a little later
MOST_FROM_TIME = 1.85  # places that a new picture may be away from its time. FramePacer itself allows that after a hitch of the game: a
                      # slot is given up when it is kHitch (1.25) of them late, and its lean moves a picture by up to 0.6 more
LEAST_QUIET = 20      # ms of silence, then the next loud sample begins a beep
LEAST_LOUD = 500      # of 32768
MOST_NOISE = 1000     # the same, between two beeps
EDGE = 100            # ms at the start and the end of a video: a beep there may be cut, when the app's clock says so
BEEP = 100            # ms
TONE = 1000           # Hz
MOST_LENGTH_OFF = 10  # ms, for the length of a beep. This long before the next one AAC may be heard already
MOST_SIDES_APART = 1  # ms between the two sides of a beep
MOST_VOLUME_OFF = 0.2  # as a share of the volume
MOST_IMPURE = 0.15    # what is left of 5 ms of a beep without its tone, as a share of it
AAC_FRAME = 25        # ms, a little more than one. The decoder cannot give the last one right. This long after a beep its echo is heard:
                      # Android's encoder leaves up to 1500 of 32768 there, when the beep ends early in a frame


def options():
    parser = argparse.ArgumentParser()
    parser.add_argument("file")
    parser.add_argument("--fps", type=int, default=60)
    parser.add_argument("--size", default="1280x720", help="or any")
    parser.add_argument("--seconds", type=float, help="the length it should have")
    parser.add_argument("--slack", type=float, default=0.25, help="the allowed difference to that, s")
    parser.add_argument("--sync", type=float, default=10, help="the largest allowed distance of a beep from its picture, ms")
    parser.add_argument("--hold", type=float, default=2, help="the longest time that one picture may stand, s")
    parser.add_argument("--keys", type=float, default=1.1, help="the longest allowed distance between key frames, s")
    parser.add_argument("--most-empty", type=float, default=0.02, help="the largest allowed share of pictures that the encoder left out")
    parser.add_argument("--most-lost", type=float, default=0.02,
                        help="the largest allowed share of places with an old picture although the game had drawn a new one")
    parser.add_argument("--least-empty", type=float, default=0, help="so many the encoder has to leave out, or the test has not made it slow")
    parser.add_argument("--volume", type=float, default=0.5, help="how loud a beep is, of 1. With 6 channels it is 0.354")
    parser.add_argument("--busy", action="store_true", help="the plan has the step busy: there has to be noise in the picture")
    parser.add_argument("--matrix", choices=WEIGHTS, default="709", help="601 for Android 8, whose software encoder always uses that")
    parser.add_argument("--resized", metavar="SECOND:WIDTHxHEIGHT", help="what the game has drawn from this second on, counted from the "
                        "first picture, has this size and stands between black bars, and nothing before")
    parser.add_argument("--brief", action="store_true", help="it may be so short that it has a single picture, and no full second with its beep")
    parser.add_argument("--unfinished", action="store_true", help="a video that was saved as a crash has left it")
    parser.add_argument("--cut-off", action="store_true", help="a video that something has cut off, such as a crash: its sound may end a little before the picture")
    parser.add_argument("--any-picture", action="store_true", help="a video from the game: without test picture and beeps")
    wanted = parser.parse_args()
    if wanted.resized:
        parts = re.fullmatch(r"(\d+(?:\.\d+)?):(\d+)x(\d+)", wanted.resized)
        if not parts:
            sys.exit("--resized needs a second and a size, as in 3:800x540")
        wanted.resized = float(parts[1]), int(parts[2]), int(parts[3])
    return wanted


class Report:
    def __init__(self):
        self.failed = False
        self.numbers = {}

    def check(self, name, good, text):
        print(f"{'ok' if good else 'FAIL':5} {name:10} {text}")
        self.failed = self.failed or not good

    def end(self):
        print(json.dumps(self.numbers))
        sys.exit(1 if self.failed else 0)


def run(*command):
    """What it writes, and the first line of what it complains about."""
    done = subprocess.run(command, capture_output=True)
    complaint = done.stderr.decode("utf-8", "replace").strip().split("\n")[0]
    return done.stdout, complaint or (f"exit code {done.returncode}" if done.returncode else "")


def probe(path, *what):
    return json.loads(run("ffprobe", "-v", "error", *what, "-of", "json", path)[0] or "{}")


def packets(path, kind):
    """Time, length and flags of every packet of a stream, in its own units."""
    found = probe(path, "-select_streams", kind, "-show_entries", "packet=pts,duration,flags").get("packets", [])
    return [(packet["pts"], packet.get("duration", 0), packet["flags"]) for packet in found]


def boxes(path):
    """The names of the boxes the file is made of, whether the last one is whole, and the content of the index."""
    names, moov, at = [], b"", 0
    with open(path, "rb") as file:
        size = file.seek(0, 2)
        while at + 8 <= size:
            file.seek(at)
            head = file.read(16)
            length, name = int.from_bytes(head[:4], "big"), head[4:8].decode("latin1")
            if length == 1:
                length = int.from_bytes(head[8:16], "big")
            elif length == 0:
                length = size - at
            names.append(name)
            if length < 8:
                return names, False, moov
            if name == "moov":
                file.seek(at)
                moov = file.read(length)
            at += length
    return names, at == size, moov


def check_file(report, wanted, path):
    names, whole, moov = boxes(path)
    # Unfinished it has pieces of about a second, each with an index of its own.
    good = whole and names.count("moov") == 1 and "mdat" in names and ("moof" in names) == wanted.unfinished
    shown = " ".join(name if name.isprintable() else "?" for name in names[:8])
    report.check("layout", good, shown + ("" if whole else ", and the file ends too early"))
    report.check("no edits", b"elst" not in moov, "edit list found" if b"elst" in moov else "no edit list")


def check_streams(report, wanted, picture, sound, path):
    size = f"{picture['width']}x{picture['height']}"
    report.check("picture", picture["codec_name"] == "h264" and wanted.size in ("any", size) and picture.get("pix_fmt") == "yuv420p"
                 and picture.get("has_b_frames") == 0,
                 f"{picture['codec_name']} {picture.get('profile')} {size} {picture.get('pix_fmt')}, b frames {picture.get('has_b_frames')}")
    colour = [picture.get(key) for key in ("color_range", "color_space", "color_primaries", "color_transfer")]
    report.check("colour tag", colour == ["tv", "bt709", "bt709", "bt709"], " ".join(map(str, colour)))
    times = [time for time, _, _ in packets(path, "a")]
    ticks = 1024 / (seconds_per_tick(sound) * int(sound["sample_rate"]))  # of one AAC packet
    gaps = sum(1 for a, b in zip(times, times[1:]) if b - a != ticks)
    report.check("sound", sound["codec_name"] == "aac" and sound.get("profile") == "LC" and sound["channels"] == 2
                 and sound["sample_rate"] in ("44100", "48000") and len(times) > 0 and gaps == 0,
                 f"{sound['codec_name']} {sound.get('profile')}, {sound['channels']} channels, {sound['sample_rate']} Hz, "
                 f"{len(times)} packets, {gaps} gaps")
    begins = [float(stream.get("start_time", "nan")) for stream in (picture, sound)]
    report.check("start", begins == [0, 0], f"picture {begins[0]}, sound {begins[1]}")
    ends = [float(stream.get("duration", "nan")) for stream in (picture, sound)]
    least = -MOST_CUT_OFF if wanted.cut_off else -MOST_APART
    report.check("ends", least <= ends[1] - ends[0] <= MOST_APART, f"picture {ends[0]:.3f} s, sound {ends[1]:.3f} s")


def seconds_per_tick(stream):
    return Fraction(stream["time_base"])


def allowed(wanted, share, pictures):
    return max(share * pictures, FEW if wanted.brief else 0)


def check_times(report, wanted, picture, length, path):
    """Every picture has a place in a steady grid, and a place without one was left out by the encoder. Gives back their times in ms."""
    found = packets(path, "v")
    tick = seconds_per_tick(picture) * 1000
    place = Fraction(1000, wanted.fps) / tick  # in ticks
    times = [time for time, _, _ in found]
    steps = [b - a for a, b in zip(times, times[1:])]
    if not steps:
        report.check("frame rate", wanted.brief and times == [0], f"{len(times)} pictures")
        report.numbers.update(frames=len(times), seconds=length)
        return [float(time * tick) for time in times]
    # The first step also has the time that the first picture is shown longer. As much of it as may be counts as that.
    first = max(1, -int(-(steps[0] - MOST_LEAD / tick) // place))
    lead = float((steps[0] - first * place) * tick)
    off = [number for number, step in enumerate(steps[1:], 2) if step <= 0 or step % place]
    empty = first - 1 + sum(round(step / place) - 1 for step in steps[1:])
    least = math.ceil(wanted.least_empty * (len(times) + empty))
    good = 0 <= lead <= MOST_LEAD and not off and least <= empty <= allowed(wanted, wanted.most_empty, len(times) + empty)
    report.check("frame rate", good, f"{len(times)} pictures, the first {lead:.1f} ms longer, {empty} places empty"
                 + (f", and at least {least} have to be" if empty < least else "") + f", off the grid at {off[:5]}")

    keys = [float(time * tick) / 1000 for time, _, flags in found if "K" in flags]
    longest = max((b - a for a, b in zip(keys, keys[1:] + [length])), default=0)
    report.check("key frames", bool(keys) and keys[0] == 0 and longest <= wanted.keys, f"{len(keys)}, longest distance {longest:.2f} s")
    if wanted.seconds:
        report.check("length", abs(length - wanted.seconds) <= wanted.slack,
                     f"{length:.3f} s, wanted {wanted.seconds:.1f} give or take {wanted.slack:.2f}")
    report.numbers.update(empty=empty, frames=len(times), seconds=length)
    return [float(time * tick) for time in times]


class Picture:
    """What one picture of the video says, read from its small version, which may have black bars behind the other cells."""

    def __init__(self, data):
        plane = len(data) // 3
        self.planes = y, u, v = [data[at:at + CELLS] for at in range(0, len(data), plane)]
        self.black = [data[at + CELLS:at + plane] for at in range(0, len(data), plane)]
        code, flash = FIRST["code"], FIRST["flash"]
        self.badge = max(abs(value - 128) for value in u[:code] + v[:code])  # and button
        cells = y[code:code + 2 * COLUMNS]
        self.unclear = sum(70 < value < 180 for value in cells)
        bits = int("".join("1" if value > 125 else "0" for value in cells), 2)
        self.number, self.clock = bits >> 16, bits & 0xFFFF
        self.lit = sum(y[flash:flash + COLUMNS]) / COLUMNS > 125
        self.bars = [(plane[at + 2 * i] + plane[at + 2 * i + 1]) / 2
                     for at in (FIRST["bars"], FIRST["bottom"]) for i in range(len(BARS)) for plane in (y, u, v)]


def expected_bars(matrix):
    red, blue = WEIGHTS[matrix]
    values = []
    for r, g, b in BARS:
        light = red * r + (1 - red - blue) * g + blue * b
        values += [16 + 219 * light, 128 + 224 * (b - light) / (2 - 2 * blue), 128 + 224 * (r - light) / (2 - 2 * red)]
    return values


def place_in_video(picture, video):
    """Where a picture of another shape stands: x, y, width and height. The same as fitInto() in src/core/quality.cpp."""
    scale = min(video[0] / picture[0], video[1] / picture[1])
    width, height = (math.floor(side * scale + 0.5) for side in picture)
    return (video[0] - width) // 2, (video[1] - height) // 2, width, height


def smaller_between_bars(video, place):
    """The filter for the small version of a picture that stands there, and of the two bars."""
    x, y, width, height = place
    if x:
        bars = f"{x}:{video[1]}:0:0", f"{video[0] - x - width}:{video[1]}:{x + width}:0"
    else:
        bars = f"{video[0]}:{y}:0:0", f"{video[0]}:{video[1] - y - height}:0:{y + height}"
    smaller = "".join(f"[{name}]crop={bar},scale=16:{BAR_ROWS}:flags=area[{name}_];" for name, bar in zip(("one", "two"), bars))
    return f"split=3[game][one][two];{smaller}[game]crop={width}:{height}:{x}:{y},{SMALLER}[game_];[game_][one_][two_]vstack=inputs=3"


def check_bars(report, wanted, pictures, between):
    """All pictures, read as if they filled the video, and as if they stood between bars. Gives back the number of the first one that does,
    or how many there are."""
    second, *_ = wanted.resized
    dark = [sum(picture.black[0]) / BAR_CELLS < DARK for picture in between]
    if True not in dark:
        report.check("bars", False, "no black bars in any picture")
        return len(pictures)
    first = dark.index(True)
    off = [[abs(value - black) for plane, black in zip(picture.black, (16, 128, 128)) for value in plane] for picture in between[first:]]
    average = max(sum(values) for values in zip(*off)) / len(off)
    worst, where = max((max(values), n) for n, values in enumerate(off, first))
    # When a picture was drawn is what its own clock says. A stretched one looks like a right one of the old size, and it is only told by
    # that. The time in the video would not do: when the encoder is late, an old picture is shown for longer, which is no fault.
    zero = (pictures if first else between)[0].clock
    begun, until = ((picture.clock - zero) % 60000 / 1000 for picture in (between[first], pictures[first - 1] if first else between[0]))
    late = MOST_LATE / wanted.fps
    in_time = begun >= second - late and until <= second + late
    report.check("bars", in_time and average <= MOST_OFF and worst <= MOST_OFF_ONCE,
                 f"black bars on what was drawn from {begun:.3f} s on" + (f", none until {until:.3f} s" if first else "")
                 + ("" if in_time else f", wanted from {second:.3f} s on") + f", off by {average:.1f} of 255, and by {worst} in picture {where}")
    return first


def check_pictures(report, wanted, pictures, before=0):
    """What can be seen in each picture alone. `before`: how many the video has before these."""
    badge = max(picture.badge for picture in pictures)
    report.check("badge", badge <= MOST_BADGE, f"the strongest colour in the places of badge and button is {badge} of 128")
    unclear = sum(picture.unclear for picture in pictures)
    report.check("readable", unclear == 0, f"{unclear} unclear cells")
    wrong = [n for n, picture in enumerate(pictures, before) if picture.lit != (picture.clock % 1000 < 100)]
    report.check("flash", not wrong, f"in picture {wrong[0]} it does not fit the clock, {len(wrong)} times" if wrong else "always at its time")

    expected = expected_bars(wanted.matrix)
    expected += expected  # once more for the very bottom
    average = [sum(values) / len(pictures) for values in zip(*(picture.bars for picture in pictures))]
    off = max(abs(a - b) for a, b in zip(average, expected))
    # Against the average, so that a video in another matrix is told apart from a picture with an odd colour.
    once, where = max((max(abs(a - b) for a, b in zip(picture.bars, average)), n) for n, picture in enumerate(pictures, before))
    report.check("colours", off <= MOST_OFF and once <= MOST_OFF_ONCE,
                 f"off by {off:.1f} of 255 against BT.{wanted.matrix}, and by {once:.1f} more in picture {where}")


def overlap(first, last, begin, end):
    """The share of the line from first to last that lies between begin and end."""
    return max(0, min(last, end) - max(first, begin)) / (last - first)


def expected_background(number, lit):
    """How light every cell from the top edge on has to be. None of them has a colour."""
    box = number % 60 / 80
    cells = [0] * COLUMNS  # top. From here on 0 is grey, 1 white and -1 black
    down = [(0.14 + 0.7 * i / COLUMNS, 0.14 + 0.7 * (i + 1) / COLUMNS) for i in range(COLUMNS)]
    cells += [overlap(0, 0.01, box, box + 0.1) * overlap(*cell, 0.65, 0.8) for cell in down]
    cells += [overlap(*cell, 0.4, 0.6) * (1 if lit else -1) for cell in down]
    cells += [0] * (4 * COLUMNS)
    cells += [overlap(i / COLUMNS, (i + 1) / COLUMNS, box, box + 0.1) * overlap(0.6 + 0.06 * row, 0.66 + 0.06 * row, 0.65, 0.8)
              for row in range(4) for i in range(COLUMNS)]
    return [16 + 219 * (0.5 + share / 2) for share in cells]


def check_background(report, wanted, pictures, before=0):
    """Everything between the parts that say something: grey but for the box, or noise that is grey on average."""
    first, count = FIRST["top"], CELLS - FIRST["top"]
    known = {}
    total = [0] * (3 * count)
    worst, where, spread = 0, 0, [0, 0]
    noisy = range(COLUMNS, count) if wanted.busy else ()  # all but the top edge
    for n, picture in enumerate(pictures, before):
        look = picture.number % 60, picture.lit
        if look not in known:
            known[look] = expected_background(*look) + [128] * (2 * count)
        off = [a - b for a, b in zip(b"".join(plane[first:] for plane in picture.planes), known[look])]
        total = [a + b for a, b in zip(total, off)]
        if wanted.busy:
            for i, part in enumerate(("upper", "lower")):
                light = off[FIRST[part] - first:][:4 * COLUMNS]
                spread[i] += (max(light) - min(light)) / len(pictures)
            for plane in range(0, 3 * count, count):
                for cell in noisy:
                    off[plane + cell] *= MOST_OFF_ONCE / MOST_OFF_NOISE
        once = max(max(off), -min(off))
        if once > worst:
            worst, where = once, n
    average = max(max(total), -min(total)) / len(pictures)
    noise = min(spread) >= LEAST_NOISE
    report.check("background", average <= MOST_OFF and worst <= MOST_OFF_ONCE and (noise or not wanted.busy),
                 f"off by {average:.1f} of 255, and by {worst:.1f} in picture {where}" + ("" if noise or not wanted.busy else ", no noise"))


def check_order(report, wanted, pictures, times, length):
    """New pictures come in the right order and at their time. Gives back what to add to the app's clock for the video's time, in ms,
    or nothing. A slow game repeats pictures, which is no fault."""
    steps = [(b.number - a.number) % 65536 for a, b in zip(pictures, pictures[1:])]
    back = sum(step > 1000 for step in steps)
    repeated, skipped = steps.count(0), sum(1 < step <= 1000 for step in steps)
    report.check("order", back == 0, f"{repeated} repeated, {skipped} skipped, {back} backwards")
    # The game counts what it draws. When it goes on by 1 after a repeat, it was slow. When it goes on by more, there was something
    # new for the repeated places, and it was not taken.
    lost = waiting = 0
    for step in steps:
        if step == 0:
            waiting += 1
            continue
        if step <= 1000:
            lost += min(waiting, step - 1)
        waiting = 0
    report.check("lost", lost <= allowed(wanted, wanted.most_lost, len(pictures)), f"{lost} pictures that the game drew are not there, but an old one in their place")
    report.numbers.update(repeats=repeated, skips=skipped, lost=lost)

    clock, turns = [], 0
    for picture in pictures:
        if clock and picture.clock + turns < clock[-1] - 30000:
            turns += 60000
        clock.append(picture.clock + turns)
    # Only new pictures: while the game stands still, the last one is repeated and its clock stands too.
    new = [0] + [n for n, step in enumerate(steps, 1) if step]
    shifts = [times[n] - clock[n] for n in new[1:]]  # the first picture may be shown longer
    hold = max(b - a for a, b in zip([times[n] for n in new], [times[n] for n in new[1:]] + [length * 1000]))
    if not shifts:  # so there is nothing to measure the beeps against either
        report.check("pace", wanted.brief and length <= wanted.hold, "1 different picture in the whole video")
        return None
    middle = sorted(shifts)[len(shifts) // 2]
    late = max(abs(shift - middle) for shift in shifts)
    most = MOST_FROM_TIME * 1000 / wanted.fps
    first = times[0] - clock[0] - middle
    text = f"a new picture is at most {late:.1f} ms away from its time, the longest stood {hold:.0f} ms"
    if abs(first) > most + MOST_LEAD:  # such as one that is left over from the recording before
        text += f", the first picture is {abs(first):.0f} ms too {'old' if first > 0 else 'new'}"
    report.check("pace", late <= most and hold <= wanted.hold * 1000 and abs(first) <= most + MOST_LEAD, text)
    report.numbers.update(pace_ms=round(late, 1), longest_hold_ms=round(hold))
    return middle


def find_beeps(samples, rate):
    """When each one begins and ends, in ms."""
    loud = max(max(samples, default=0) * 0.25, LEAST_LOUD)
    beeps, first, last = [], None, 0
    for i, value in enumerate(samples):
        if value > loud or value < -loud:
            if i - last > rate * LEAST_QUIET / 1000:
                if first is not None:
                    beeps.append((first * 1000 / rate, last * 1000 / rate))
                first = i
            elif first is None:
                first = i
            last = i
    if first is not None:
        beeps.append((first * 1000 / rate, last * 1000 / rate))
    return beeps


def problem_of_beep(samples, rate, begin, end, volume):
    """What is wrong with the sound of one beep, or nothing."""
    if abs(end - begin - BEEP) > MOST_LENGTH_OFF:
        return f"lasts {end - begin:.1f} ms"
    window = round(rate * 0.005)
    wave = [(math.sin(2 * math.pi * TONE * i / rate), math.cos(2 * math.pi * TONE * i / rate)) for i in range(window)]
    first = round(begin * rate / 1000)
    for at in range(first + window, first + round(rate * BEEP / 1000) - 2 * window + 1, window):  # without its two ends
        part = samples[at:at + window]
        a = sum(value * sine for value, (sine, _) in zip(part, wave)) * 2 / window
        b = sum(value * cosine for value, (_, cosine) in zip(part, wave)) * 2 / window
        power = (a * a + b * b) / 2  # of the tone alone
        rest = max(0, sum(value * value for value in part) / window - power)
        after = (at - first) * 1000 / rate
        if rest > MOST_IMPURE ** 2 * power:
            return f"is not a clean tone {after:.0f} ms after it began"
        strength = math.sqrt(2 * power) / 32768
        if abs(strength - volume) > MOST_VOLUME_OFF * volume:
            return f"has the volume {strength:.3f} instead of {volume} {after:.0f} ms after it began"
    return ""


def check_sound(report, wanted, sides, beeps, rate, shift):
    """How the beeps sound, and that there is nothing between them. `beeps`: a list for each side. `shift`: from the app's clock to the
    video's time."""
    length = len(sides[0]) * 1000 / rate
    # A video that is cut out of a running sound lacks the packet before its first one. So what is in the first one is heard twice there,
    # the second time mirrored. That matters when a beep ends in it.
    start = AAC_FRAME if 0 < (shift + BEEP) % 1000 < AAC_FRAME else 0
    problems, looked, noise, where = [], 0, 0, 0
    for side, samples, found in zip(("left", "right"), sides, beeps):
        for begin, end in found:
            if begin < EDGE or begin + BEEP > length - AAC_FRAME:  # perhaps cut by the start or the end of the video
                continue
            looked += 1
            problem = problem_of_beep(samples, rate, begin, end, wanted.volume)
            if problem:
                problems.append(f"the one at {begin / 1000:.3f} s, {side} side, {problem}")
        ends = [start] + [end + AAC_FRAME for _, end in found]
        begins = [begin - MOST_LENGTH_OFF for begin, _ in found] + [length]
        for quiet in zip(ends, begins):
            first, last = (round(time * rate / 1000) for time in quiet)
            between = samples[first:max(first, last)]
            loudest = max(max(between, default=0), -min(between, default=0))
            if loudest > noise:
                noise, where = loudest, first + next(i for i, value in enumerate(between) if abs(value) == loudest)
    report.check("beeps", not problems, f"{looked} on both sides looked at, {len(problems)} are wrong" + "".join(f": {text}" for text in problems[:1]))
    report.check("quiet", noise <= MOST_NOISE, f"the loudest sample between two beeps is {noise} of 32768, at {where / rate:.3f} s")


def check_times_of_beeps(wanted, beeps, length, shift):
    """Of one side: whether every full second of the app's clock has its beep and there is no other, that in words, and how far each
    one that counts is from its picture. `shift`: from that clock to the video's time. A beep that the video's start has cut is right
    when the clock says that one was running, but it does not count: when it began is not known."""
    # A beep may begin a little before its second, and the video may end between the two.
    last = length + wanted.sync
    seconds = [second * 1000 + shift for second in range(int(-shift // 1000), int((last - shift) // 1000) + 1)]
    begins, offsets = [], []
    for begin, end in beeps:
        second = min(seconds, key=lambda second: abs(second - begin))
        offset = begin - second
        if begin < EDGE:  # check_sound does not look at it, so its end has to be right too
            end_offset = end - min(second + BEEP, length)  # the video can be over before it is
            if abs(end_offset) > wanted.sync + MOST_LENGTH_OFF:
                offset = end_offset
            elif second < MOST_LEAD and begin <= MOST_LEAD + wanted.sync:  # it was running when the sound began
                continue
        begins.append(begin)
        offsets.append(offset)
    good = [offset for offset in offsets if abs(offset) <= wanted.sync]
    missing = sum(EDGE <= second <= length - EDGE and not any(abs(begin - second) <= wanted.sync for begin in begins) for second in seconds)
    worst = max(offsets, key=abs, default=0)
    text = (f"{len(begins)} beeps, worst beep {worst:+.1f} ms after its picture, {len(begins) - len(good)} at a wrong time, "
            f"{missing} missing")
    return (bool(begins) or wanted.brief) and missing == 0 and len(good) == len(begins), text, good


def check_beeps(report, wanted, samples, rate, shift):
    sides = [samples[0::2], samples[1::2]]
    peaks = [max(max(side, default=0), -min(side, default=0)) for side in sides]
    if min(peaks) <= LEAST_LOUD < max(peaks):
        report.check("sync", False, "one side is silent")
        return
    beeps = [find_beeps(side, rate) for side in sides]
    length = len(sides[0]) * 1000 / rate
    left, right = (check_times_of_beeps(wanted, found, length, shift) for found in beeps)
    text = left[1] + (f"; right side: {right[1]}" if right[1] != left[1] else "")
    apart = 0
    if left[0] and right[0] and len(beeps[0]) == len(beeps[1]):
        apart = max((abs(a - b) for (a, _), (b, _) in zip(*beeps)), default=0)
        if apart > MOST_SIDES_APART:
            text += f"; the sides are {apart:.1f} ms apart"
    report.check("sync", left[0] and right[0] and apart <= MOST_SIDES_APART, text)
    good = left[2]
    if good:
        drift = max((side[2][-1] - side[2][0] for side in (left, right) if side[2]), key=abs)
        report.check("drift", abs(drift) <= MOST_DRIFT, f"{drift:+.1f} ms from the first beep to the last")
        report.numbers.update(sync_ms=round(sum(good) / len(good), 1), worst_beep_ms=round(max(good, key=abs), 1), drift_ms=round(drift, 1))
    report.numbers.update(beeps=len(beeps[0]))
    if left[0] and right[0]:  # else it is not known where a beep has to be
        check_sound(report, wanted, sides, beeps, rate, shift)


def read_pictures(path, small):
    """Every picture of the video in its small version, and what ffmpeg complains about."""
    data, trouble = run("ffmpeg", "-v", "error", "-i", path, "-map", "0:v", "-vf", f"format=yuv444p,{small},format=yuv444p", "-fps_mode", "passthrough",
                        "-enc_time_base:v", "1/90000", "-f", "rawvideo", "-")
    size = 3 * (CELLS + (BAR_CELLS if "[one]" in small else 0))
    return [Picture(data[at:at + size]) for at in range(0, len(data) - size + 1, size)], trouble


def main():
    wanted = options()
    report = Report()
    try:
        check_file(report, wanted, wanted.file)
    except OSError as error:
        report.check("layout", False, str(error))
        report.end()
    info = probe(wanted.file, "-show_streams", "-show_format")
    streams = {stream["codec_type"]: stream for stream in info.get("streams", [])}
    if set(streams) != {"video", "audio"} or len(info["streams"]) != 2:
        report.check("streams", False, "instead of one picture and one sound: " + (", ".join(streams) or "nothing"))
        report.end()
    picture, sound = streams["video"], streams["audio"]
    length = float(info["format"]["duration"])
    report.numbers.update(megabits=round(int(info["format"]["bit_rate"]) / 1e6, 2))
    check_streams(report, wanted, picture, sound, wanted.file)
    times = check_times(report, wanted, picture, length, wanted.file)

    pictures, trouble = read_pictures(wanted.file, SMALLER)
    pcm, sound_trouble = run("ffmpeg", "-v", "error", "-i", wanted.file, "-map", "0:a", "-f", "s16le", "-")
    trouble = trouble or sound_trouble
    report.check("decodes", not trouble and len(pictures) == len(times) and len(pcm) > 0,
                 f"{len(pictures)} of {len(times)} pictures" + (", " + trouble if trouble else ""))
    if not wanted.any_picture and pictures and len(pictures) == len(times):
        resized = len(pictures)  # from this one on
        if wanted.resized:
            video = picture["width"], picture["height"]
            place = place_in_video(wanted.resized[1:], video)
            if place[2:] == video:
                sys.exit("--resized: that size gives no black bars")
            between, _ = read_pictures(wanted.file, smaller_between_bars(video, place))
            resized = check_bars(report, wanted, pictures, between)
            pictures[resized:] = between[resized:]
        for before, part in ((0, pictures[:resized]), (resized, pictures[resized:])):
            if part:
                check_pictures(report, wanted, part, before)
                check_background(report, wanted, part, before)
        shift = check_order(report, wanted, pictures, times, length)
        if shift is not None:
            check_beeps(report, wanted, array.array("h", pcm), int(sound["sample_rate"]), shift)
    report.end()


main()
