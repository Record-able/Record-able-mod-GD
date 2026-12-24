"""Makes a video like one of the test app's, right or with a chosen fault. The checker is tested with it, and the test app has a
right one inside to put into the gallery. Needs ffmpeg. The picture's layout is explained in check_video.py.
usage: make_test_video.py <file.mp4> [right | <fault> | start=<ms on the app's clock>]
A fault may have a length behind it, as in right@0.5. Without one the video has 6 seconds."""
import array
import math
import os
import random
import subprocess
import sys
import tempfile

WIDTH, HEIGHT, FPS, SECONDS, RATE = 320, 100, 60, 6, 48000  # drawn this small, the video has 1280x720
START = 37123  # ms on the app's clock when the recording starts
VOLUME, BEEP = 0.5, 100  # of full scale, and ms
GREY, WHITE, BLACK, MAGENTA, GREEN = (128,) * 3, (255,) * 3, (0,) * 3, (255, 0, 255), (0, 255, 0)
BARS = (WHITE, (255, 255, 0), (0, 255, 255), GREEN, MAGENTA, (255, 0, 0), (0, 0, 255), BLACK)
# Faults that only ffmpeg makes, as changes of its options
OPTIONS = {
    "edit list": {"-use_editlist": "1"},
    "b pictures": {"-bf": "2"},
    "few key frames": {"-g": "120"},
    "fragments": {"-movflags": "frag_keyframe+empty_moov+default_base_moof"},  # as a recording is before it is finished
    # Cut out of a running sound: the packet is missing that comes before the first one, and that ffmpeg fills with silence
    "end of a beep at once": {"-bsf:a": "noise=drop=eq(n\\,0)"},
    "click at once": {"-bsf:a": "noise=drop=eq(n\\,0)"},
}
FILTERS = {
    "every fourth missing": "select='mod(n,4)'",
    "off the grid": "settb=1/60000,setpts='PTS+if(eq(N,100),240,0)'",
}
# Where a green area or line lies in every picture: left, right, top, bottom. A line has 1 % of the width or height.
GREEN_AREAS = {
    "green band": (0, 1, 0.14, 0.38),
    "green top": (0, 1, 0, 0.01),
    "green bottom": (0, 1, 0.99, 1),
    "green left": (0, 0.01, 0.12, 0.85),
    "green right": (0.99, 1, 0.12, 0.85),
}
# From the third second on the game's picture has another shape and stands in the middle: where, as x, y, width and height of what is
# drawn, and the colour of the bars beside it. The right ones are 1040x720 and 1280x576 in the video.
RESIZED = {
    "resized": (30, 0, 260, 100, BLACK),
    "resized flat": (0, 10, 320, 80, BLACK),
    "resized grey bars": (30, 0, 260, 100, GREY),
    "resized dark bars": (30, 0, 260, 100, (24,) * 3),
    "resized to the right": (31, 0, 260, 100, BLACK),
    "resized upwards": (0, 9, 320, 80, BLACK),
    "resized too wide": (29, 0, 262, 100, BLACK),
    "resized too narrow": (31, 0, 258, 100, BLACK),
    "resized badge": (30, 0, 260, 100, BLACK),
    "resized and back": (30, 0, 260, 100, BLACK),
    "resized late": (30, 0, 260, 100, BLACK),
    "resized behind": (30, 0, 260, 100, BLACK),
}
STRETCHED = 30  # places. For so long the pictures of "resized late" are stretched to the old shape, before the bars come
# How long every beep lasts instead, in ms
LENGTHS = {"cut beeps": 25, "cut beep at once": 25, "beeps of 3 ms": 3, "long beeps": 700, "long first beep": 750}
# How much later the sound ends than the picture, in seconds
SOUND_ENDS = {"short sound": -2, "sound 0.4 s shorter": -0.4, "sound 0.6 s shorter": -0.6, "sound 0.4 s longer": 0.4}
# One picture is shown so many places after it was drawn
LATE_PICTURES = {"a picture 28 ms late": 1.7, "a picture 33 ms late": 2}
# How long a tone at the video's start lasts, in ms, that is left over from the recording before
OLD_TONES = {"old beep": 100, "old tone": 800}
# When the recording starts instead. The first beep begins 50 ms later, or had begun 50 ms before, or it begins 69 ms later, or ends 5 ms
# later
STARTS = {"long first beep": 36950, "cut and a little late": 37050, "cut beep at once": 36931, "end of a beep at once": 37095}
KNOWN = ("right", "busy", "bt601", *OPTIONS, *FILTERS, *GREEN_AREAS, *RESIZED, *LENGTHS, *OLD_TONES, *STARTS, *SOUND_ENDS, *LATE_PICTURES,
         "badge", "button", "wrong colours once", "frozen", "freezes", "slow", "skip", "stall", "swap", "wrong flash",
         "old picture first", "old picture for long", "not taken", "one a second",
         "late sound", "a little early", "drift", "no beep", "two beeps", "one side", "silence",
         "late right side", "right side a little late", "noise right", "noise", "noise after beeps", "click after beeps",
         "echo after beeps", "crackle", "another tone", "clipped", "quiet sound", "six channels")


def fill(rows, left, right, top, bottom, colour):
    """A rectangle, in parts of the width and height."""
    width = len(rows[0]) // 3
    first, last = round(left * width), round(right * width)
    for y in range(round(top * len(rows)), round(bottom * len(rows))):
        rows[y][first * 3:last * 3] = bytes(colour) * (last - first)


def shown(n, fault):
    """Which of the app's pictures place n in the video holds: its number, and when it was drawn, in places since the start."""
    if fault == "frozen":
        return 0, 0
    if fault == "freezes":
        return min(n, 120), min(n, 120)
    if fault == "slow":  # the game draws 20 pictures a second
        return n // 3, n - n % 3
    if fault == "stall" and n >= 100:  # it draws nothing for half a second
        return (100, 100) if n < 130 else (n - 29, n)
    if fault == "not taken":  # it draws all of them
        return n - n % 3, n - n % 3
    if fault == "resized behind" and 180 <= n < 186:  # the encoder is late just then, and shows the last picture of the old size again
        return 179, 179
    if fault == "one a second":
        return n - n % 60, n - n % 60
    if fault == "old picture first" and n == 0 or fault == "old picture for long" and n < 114:
        return -600, -600
    if fault == "skip" and n >= 200:
        return n + 12, n + 12
    if fault in LATE_PICTURES and n == 200:
        return n, n - LATE_PICTURES[fault]
    if fault == "swap" and n in (100, 101):
        return 201 - n, 201 - n
    return n, n


def make_background(width, height):
    rows = [bytearray(bytes(GREY) * width) for _ in range(height)]
    for i, colour in enumerate(BARS):
        fill(rows, i / 8, (i + 1) / 8, 0.85, 1.0, colour)
    return rows


def with_bars(rows, place):
    x, y, width, height, colour = place
    whole = [bytearray(bytes(colour) * WIDTH) for _ in range(HEIGHT)]
    for i, row in enumerate(rows):
        whole[y + i][x * 3:(x + width) * 3] = row
    return whole


def draw(background, n, start, fault):
    drawn, moment = shown(n, fault)
    number = (drawn + 500) % 65536
    ms = start + round(moment * 1000 / FPS)
    rows = [bytearray(row) for row in background]
    if fault == "busy":
        for y in (*range(14, 38), *range(62, 83)):
            rows[y][:] = random.randbytes(WIDTH * 3)
    for row, value in enumerate((number, ms % 60000)):
        for bit in range(16):
            left, top = 0.1 + bit * 0.05, 0.4 + row * 0.1
            fill(rows, left, left + 0.05, top, top + 0.1, WHITE if value >> (15 - bit) & 1 else BLACK)
    lit = ms % 1000 < 100
    if fault == "wrong flash" and n == 150:
        lit = not lit
    fill(rows, 0.92, 1.0, 0.4, 0.6, WHITE if lit else BLACK)
    place = number % 60 / 80
    fill(rows, place, place + 0.1, 0.65, 0.8, WHITE)
    if n == 150 and fault == "badge" or n == 250 and fault == "resized badge":
        fill(rows, 0.0, 0.2, 0.0, 0.12, MAGENTA)
    if n == 150 and fault == "button":
        fill(rows, 0.8, 0.9, 0.0, 0.12, MAGENTA)
    if n == 150 and fault == "wrong colours once":
        for i, colour in enumerate(BARS):
            fill(rows, i / 8, (i + 1) / 8, 0.85, 1.0, colour[1:] + colour[:1])
    if fault in GREEN_AREAS:
        fill(rows, *GREEN_AREAS[fault], GREEN)
    return rows


def tone(ms, second, fault):
    """The sound at this time of a second of the app's clock, of 1."""
    first = second == START // 1000
    length = LENGTHS.get(fault, BEEP) if first == (fault in ("long first beep", "cut beep at once")) else BEEP
    if fault == "two beeps" and second == START // 1000 + 3 and 200 <= ms < 300:
        ms -= 200
    if fault == "silence" or fault == "no beep" and second == START // 1000 + 3 or fault == "crackle" and ms % 10 < 4:
        return 0
    if fault == "noise" and ms >= length:
        return random.uniform(-0.05, 0.05)
    if fault == "noise after beeps" and length <= ms < length + 18:
        return random.uniform(-VOLUME, VOLUME)
    if fault == "click after beeps" and length + 29 <= ms < length + 32 and not first:  # the video has no beep before that one
        return 0.08 * math.sin(2 * math.pi * ms)
    if fault == "echo after beeps" and length <= ms < length + 23:  # as an AAC encoder that has only long blocks leaves one
        return 1500 / 32768 * math.sin(2 * math.pi * ms)
    if ms >= length:
        return 0
    value = VOLUME * math.sin(2 * math.pi * ms * (3 if fault == "another tone" else 1))
    if fault == "clipped":
        return max(-VOLUME, min(VOLUME, value * 4))
    return value * {"quiet sound": 0.05, "six channels": 0.7071}.get(fault, 1)


def sound(start, fault, seconds):
    """Both sides of the sound: 1000 Hz for the first 100 ms of every full second of the app's clock."""
    samples = array.array("h")
    speed = 0.998 if fault == "drift" else 1
    length = seconds + SOUND_ENDS.get(fault, 0)
    late = {"late sound": 80, "cut and a little late": 20, "a little early": -8}.get(fault, 0)
    late_right = {"late right side": 200, "right side a little late": 5}.get(fault, 0)
    for i in range(round(RATE * length)):
        ms = start + i * 1000 / RATE * speed - late
        second, inside = divmod(ms, 1000)
        left = right = round(32767 * tone(inside, second, fault))
        if i * 1000 / RATE < OLD_TONES.get(fault, 0):
            left = right = round(32767 * VOLUME * math.sin(2 * math.pi * i * 1000 / RATE))
        if late_right:
            second, inside = divmod(ms - late_right, 1000)
            right = round(32767 * tone(inside, second, fault))
        if fault == "one side":
            right = 0
        if fault == "noise right":
            right = random.randint(-16383, 16383)
        if fault == "click at once" and 10 <= i * 1000 / RATE < 13:
            left = right = round(32767 * 0.08 * math.sin(2 * math.pi * i * 1000 / RATE))
        samples.extend((left, right))
    return samples.tobytes()


def main():
    out = sys.argv[1]
    fault, _, seconds = (sys.argv[2] if len(sys.argv) > 2 else "right").partition("@")
    seconds = float(seconds or SECONDS)
    start = STARTS.get(fault, START)
    if fault.startswith("start="):
        start = int(fault[len("start="):])
    elif fault not in KNOWN:
        sys.exit(f"unknown fault: {fault}")

    random.seed(1)  # the same noise every time
    background = make_background(WIDTH, HEIGHT)
    place = RESIZED.get(fault)
    first = FPS * 3 + (STRETCHED if fault == "resized late" else 0)  # that stands between the bars
    resized = place and make_background(*place[2:4])
    matrix = "bt601" if fault == "bt601" else "bt709"
    filters = [f"scale=1280:720:flags=neighbor:out_color_matrix={matrix}:out_range=tv", "format=yuv420p",
               "setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709"]
    if fault in FILTERS:
        filters.append(FILTERS[fault])
    options = {"-bf": "0", "-g": "60", "-use_editlist": "0"} | OPTIONS.get(fault, {})
    with tempfile.TemporaryDirectory() as folder:
        pictures, samples = os.path.join(folder, "pictures"), os.path.join(folder, "sound")
        with open(pictures, "wb") as file:
            for n in range(round(FPS * seconds)):
                if place and shown(n, fault)[1] >= first and not (fault == "resized and back" and n >= 300):
                    file.write(b"".join(with_bars(draw(resized, n, start, fault), place)))
                else:
                    file.write(b"".join(draw(background, n, start, fault)))
        with open(samples, "wb") as file:
            file.write(sound(start, fault, seconds))
        subprocess.run(
            ["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{WIDTH}x{HEIGHT}", "-r", str(FPS), "-i", pictures,
             "-f", "s16le", "-ac", "2", "-ar", str(RATE), "-i", samples, "-vf", ",".join(filters), "-fps_mode", "passthrough",
             "-c:v", "libx264", "-preset", "ultrafast", "-threads", "1", "-b:v", "8M", "-c:a", "aac", "-b:a", "192k",
             "-enc_time_base:v", "1/60000", "-video_track_timescale", "60000",
             *(text for option in options.items() for text in option), out], check=True)


main()
