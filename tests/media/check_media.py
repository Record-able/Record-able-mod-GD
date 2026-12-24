"""Records real streams through SegmentWriter, and lets ffmpeg say whether the files are right:
  the three states of a file hold the same video, also when they are cut off and repaired
  a flash and its click stay together in every file, whatever the encoder's delay and wherever the file begins
  what is left of a recording that was killed decodes cleanly
usage: check_media.py <encoders> <folder with the streams of make_media.sh> <folder to work in> <limit for the clicks in ms>"""
import array
import concurrent.futures
import itertools
import os
import random
import shutil
import subprocess
import sys

PICTURES = {60: 1440, 30: 720}  # in 24 seconds
FIRST_FLASH, FLASH_EVERY = 47, 97  # in pictures, see make_media.sh
KEYS_ON_DEMAND = (437, 701, 713)
AT_ONCE = int(os.environ.get("JOBS", "6"))
LARGEST_LOSS = 2.0  # seconds, when the recording is killed


class Wrong(Exception):
    """What is wrong with a file."""


def demand(good, what):
    if not good:
        raise Wrong(what)


def output(*command):
    """What a program printed. It must end well, and ffmpeg must have nothing to say about the file."""
    done = subprocess.run([str(word) for word in command], stdin=subprocess.DEVNULL, capture_output=True, check=False)
    said = done.stderr.decode(errors="replace").strip()
    demand(done.returncode == 0 and not said, f"{' '.join(map(str, command))}: exit code {done.returncode}, {said[:600]}")
    return done.stdout


def ffmpeg(path, *options, level="warning"):
    return output("ffmpeg", "-nostdin", "-v", level, "-i", path, *options, "-")


def ffprobe(path, *options):
    return output("ffprobe", "-v", "error", *options, "-of", "csv=p=0", path).decode().split()


def packets(path, stream):
    """Time, length, size and flags of every packet, as text."""
    return ffprobe(path, "-select_streams", stream, "-show_entries", "packet=pts,dts,duration,size,flags")


def decoded(path, stream, level="warning"):
    """The checksum of every decoded picture or block of sound."""
    text = ffmpeg(path, "-map", f"0:{stream}", "-fps_mode", "passthrough", "-f", "framemd5", level=level).decode()
    return [line.split(",")[-1].strip() for line in text.splitlines() if not line.startswith("#")]


def stream_facts(path, stream, names):
    lines = output("ffprobe", "-v", "error", "-select_streams", stream, "-show_entries", f"stream={names}", "-of",
                   "default=nw=1", path).decode().split()
    return dict(line.split("=", 1) for line in lines)


class Media:
    def __init__(self, encoders, streams, work):
        self.encoders, self.streams, self.work = encoders, streams, work

    def pictures(self, fps):
        return os.path.join(self.streams, f"pictures-{fps}.h264")

    def sound(self, fps, rate, delay):
        return os.path.join(self.streams, f"sound-{fps}-{rate}-{delay}.aac")

    def record(self, name, fps=60, rate=48000, delay=2048, first_picture=0, late=50, splits=()):
        """Returns the folder with the files."""
        folder = os.path.join(self.work, name)
        os.makedirs(folder)
        output(self.encoders, "record", self.pictures(fps), self.sound(fps, rate, delay), fps, delay, first_picture, late,
               folder, *splits)
        return folder


def check_states(media):
    """The same video before, between and after the two finishing steps."""
    folder = media.record("states")
    finished = os.path.join(folder, "0.mp4")
    lists = {stream: packets(finished, stream) for stream in "va"}
    frames = {stream: decoded(finished, stream) for stream in "va"}
    demand((len(lists["v"]), len(lists["a"])) == (1440, 1125), f"{len(lists['v'])} pictures, {len(lists['a'])} packets")
    for state in "unfinished", "index-added":
        path = os.path.join(folder, f"0-{state}.mp4")
        # Between the steps the file has two indexes. ffmpeg warns that it skips the second one, which is right.
        level = "error" if state == "index-added" else "warning"
        for stream in "va":
            demand(packets(path, stream) == lists[stream], f"{state}: other packets in {stream}")
            demand(decoded(path, stream, level) == frames[stream], f"{state}: {stream} decodes to something else")
    demand(frames["v"] == decoded(media.pictures(60), "v"), "the pictures are not those of the stream")

    facts = stream_facts(finished, "v", "r_frame_rate,avg_frame_rate,duration,color_range,color_space,width,height")
    right = {"r_frame_rate": "60/1", "avg_frame_rate": "60/1", "duration": "24.000000", "color_range": "tv",
             "color_space": "bt709", "width": "1280", "height": "720"}
    demand(facts == right, f"ffprobe says {facts}")
    return "1440 pictures and 1125 packets in three states"


def flashes(path):
    """The time in seconds of every first white picture. A file that begins in the middle of a flash does not count it."""
    base = [int(part) for part in stream_facts(path, "v", "time_base")["time_base"].split("/")]
    text = ffmpeg(path, "-map", "0:v", "-fps_mode", "passthrough", "-vf",
                  "scale=64:36,signalstats,metadata=print:key=lavfi.signalstats.YAVG:file=-", "-f", "null").decode()
    found, white = [], True
    for line in text.splitlines():
        if line.startswith("frame:"):
            time = int(line.split("pts:")[1].split()[0]) * base[0] / base[1]
        else:
            before, white = white, float(line.split("=")[1]) > 225
            if white and not before:
                found.append(time)
    return found


def check_flashes(media, limit, fps, rate, delay, first_picture, late):
    """The largest distance in ms, and how many flashes were seen."""
    folder = media.record(f"flash-{fps}-{rate}-{delay}-{first_picture}", fps, rate, delay, first_picture, late,
                          (250, *KEYS_ON_DEMAND))  # there is no key frame at 250, only at 300
    begins = [0, 300, *KEYS_ON_DEMAND, PICTURES[fps]]
    worst = seen = 0
    for n, (begin, end) in enumerate(itertools.pairwise(begins)):
        path = os.path.join(folder, f"{n}.mp4")
        got = len(packets(path, "v"))
        demand(got == end - begin, f"{path}: {got} pictures instead of {end - begin}")
        samples = array.array("f", ffmpeg(path, "-map", "0:a", "-ac", "1", "-f", "f32le"))
        times = flashes(path)
        expected = len([at for at in range(FIRST_FLASH, end, FLASH_EVERY) if at >= begin])
        demand(len(times) == expected, f"{path}: {len(times)} flashes instead of {expected}")
        for time in times:
            nearby = range(max(0, int((time - 0.3) * rate)), min(len(samples), int((time + 0.3) * rate)))
            loudest = max(nearby, key=lambda i: abs(samples[i]))
            demand(abs(samples[loudest]) > 0.3, f"{path}: no click near {time:.3f} s")
            # The click is 3 samples long and its middle is the loudest. In the streams it comes as long after the beginning
            # of the sound as the flash comes after the first picture.
            distance = ((loudest - 1) / rate - time) * 1000 + first_picture / 1e6
            demand(abs(distance) <= limit, f"{path}: the click at {time:.3f} s is {distance:.3f} ms late")
            worst = max(worst, abs(distance))
        seen += len(times)
    shutil.rmtree(folder)  # all of them together would take 2 GB
    return worst, seen


def check_repaired(media, whole, name, data):
    """A damaged copy of the file: after the repair it is a clean beginning of the whole one."""
    path = os.path.join(media.work, name)
    with open(path, "wb") as file:
        file.write(data)
    output(media.encoders, "repair", path)
    ffmpeg(path, "-f", "null")
    for stream in "va":
        got = packets(path, stream)
        demand(got and got == whole[stream][:len(got)], f"{path}: {stream} is not the beginning of the whole file")
    os.remove(path)


def check_repairs(media, pool):
    """40 files that end anywhere, 10 whose end never reached the disk."""
    with open(os.path.join(media.work, "states", "0-unfinished.mp4"), "rb") as file:
        data = file.read()
    data = data[:len(data) * 9 // 24]  # about 9 seconds
    whole = {stream: packets(os.path.join(media.work, "states", "0.mp4"), stream) for stream in "va"}
    dice = random.Random(6)
    first = len(data) // 6  # more than the first fragment
    copies = [(f"cut-{n}.mp4", data[:dice.randrange(first, len(data))]) for n in range(40)]
    for n in range(10):
        at = dice.randrange(first, len(data))
        copies.append((f"zeros-{n}.mp4", data[:at] + bytes(len(data) - at)))
    for done in [pool.submit(check_repaired, media, whole, *copy) for copy in copies]:
        done.result()
    return f"{len(copies)} repaired files"


def check_killed(media, name, after):
    """Records in real time, kills it, repairs the file. Returns how many seconds are missing."""
    path = os.path.join(media.work, name)
    command = [media.encoders, "live", media.pictures(60), media.sound(60, 48000, 2048), path]
    with subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE) as recording:
        try:
            last = 0
            for line in recording.stdout:
                last = int(line) / 1e9
                if last >= after:
                    break
        finally:
            recording.kill()
        # What it did until the signal arrived
        rest = recording.stdout.read().split()
    demand(last >= after, f"{path}: the recording ended by itself after {last:.2f} s")
    if rest:
        last = int(rest[-1]) / 1e9
    output(media.encoders, "repair", path)
    ffmpeg(path, "-f", "null")
    loss = last - float(stream_facts(path, "v", "duration")["duration"])
    demand(0 <= loss <= LARGEST_LOSS, f"{path}: {loss:.2f} s are missing")
    return loss


def main():
    encoders, streams, work, limit = sys.argv[1:]
    media, limit = Media(encoders, streams, work), float(limit)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    with concurrent.futures.ThreadPoolExecutor(AT_ONCE) as pool:
        print(check_states(media))
        print(check_repairs(media, pool))
        # The time of the first picture, and how late the sound comes out
        beginnings = ((0, 50), (3_700_000, 700), (13_456_789, -100))
        runs = [pool.submit(check_flashes, media, limit, fps, rate, delay, *beginning)
                for fps, rate, delay, beginning in itertools.product(PICTURES, (48000, 44100), (2048, 1600, 0), beginnings)]
        results = [run.result() for run in runs]
        worst, seen = max(worst for worst, _ in results), sum(seen for _, seen in results)
        print(f"{seen} flashes in {len(runs)} recordings, at most {worst:.3f} ms from their click")
    # They mostly wait, so all of them run at the same time, and only when the computer has nothing else to do for us.
    dice = random.Random(9)
    with concurrent.futures.ThreadPoolExecutor(12) as pool:
        kills = [pool.submit(check_killed, media, f"killed-{n}.mp4", dice.uniform(1.5, 9)) for n in range(12)]
        losses = [kill.result() for kill in kills]
    print(f"{len(losses)} killed recordings, {min(losses):.2f} to {max(losses):.2f} s lost")
    print(f"flash and click within {worst:.2f} ms, at most {max(losses):.2f} s lost")


try:
    main()
except Wrong as wrong:
    sys.exit(f"WRONG: {wrong}")
