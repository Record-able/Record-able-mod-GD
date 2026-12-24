"""Plays adb, a phone and the test app for device_tests_test.sh. What the app does depends on the name of the run.
The folder FAKE holds its state: right.mp4 and three others, see file_of(), the folders right and late with sound files to hand
out, gallery with the names of the videos there, and calls, a list of what was asked."""
import os
import re
import shlex
import shutil
import sys
import time

HOME = os.environ["FAKE"]
GALLERY = "/storage/emulated/0/Movies/GD Record-able"
SHARED = "/storage/emulated/0/Android/media/com.capablecreations.gdrtest"
KEPT = SHARED + "/videos"
SOUNDS = ("clicks-48000.aac", "clicks-44100.aac", "second-48000.aac")
QUESTION = "8123456789"  # the number of what the app asks the host
# What the shell says to the scripts for the codecs: how the process is after it was stopped, a moment later, and after it was woken
CODEC_STATES = {"nosleep": "SSS", "wokenearly": "TSS", "nowake": "TTT"}


def path(name):
    return os.path.join(HOME, name)


def read(name, otherwise=""):
    try:
        with open(path(name), newline="") as file:
            return file.read()
    except FileNotFoundError:
        return otherwise


def write(name, text):
    with open(path(name), "w", newline="") as file:
        file.write(text)


def say(text):
    """The real one ends its lines like this too."""
    sys.stdout.write(text.replace("\n", "\r\n"))


def video(name, way="moved", trouble="none", folder=GALLERY):
    return f"video way={way} trouble={trouble} file={folder}/{name}"


def start(words):
    """am start: the app writes its results at once. A pid of 0 means that it is gone."""
    extras = {words[i + 1]: words[i + 2] for i, word in enumerate(words) if word in ("--es", "--ei")}
    run, plan = extras["run"], extras["plan"]
    if run == "nostart":
        say("Error: Activity class does not exist.\n")
        return
    if run == "forever":  # am start -W has done that
        time.sleep(60)
    pid = int(read("pid", "0"))
    if "-S" in words or pid == 0:
        pid = int(read("last", "1000")) + 1
        write("last", str(pid))
    lines = [f"pid {pid}", "Android API 34, plan " + plan]
    question = next((step for step in plan.split(",") if re.match("shade|codec|newactivity", step)), None)
    if run in ("measured", "mismeasured"):
        lines += [f"recorded {3 if run == 'measured' else 5}.004 s", "recorded 3.010 s"]
    if run in ("measured", "mismeasured", "unmeasured", "storm", "stormmore", "stormsilent"):
        lines += [video("one 1.mp4"), video("two 2.mp4")]
    if run in ("storm", "stormmore"):
        lines += ["storm: 5 recordings, 2 of them wanted: 2 videos", f"storm: {2 if run == 'storm' else 3} videos"]
    if run.startswith("resized"):
        lines += ["recorded 6.004 s", video("resized 1.mp4")]
        if run != "resizedsilent":
            lines.insert(-2, f"resized {3 if run == 'resized' else 2.5:.3f} s")
    if run == "soonsaid":
        lines.append(video("soon 1.mp4"))
    if run in ("soonsaid", "soonunsaid"):
        write("gallery", read("gallery") + "soon 1.mp4\n")
    if run == "soontwice":
        write("gallery", read("gallery") + "soon 2.mp4\nsoon 3.mp4\n")
    if run == "rest":
        lines += [video("rest 1.mp4")] * int(plan.split("saved:")[1].split(",")[0])
    if run in ("good", "again", "elsewhere"):
        lines.append(video(f"It's {run} (1).mp4"))
    if run == "two":
        lines += [video("one 1.mp4"), video("two 2.mp4", "copied")]
    if run == "slowphone":
        lines += [video("one 1.mp4"), video("every fourth missing 2.mp4")]
    if run in ("badge", "surprise"):
        lines.append(video("badge 1.mp4"))
    if run == "more":
        lines += [video("one 1.mp4"), video("one more.mp4")]
    if run == "kept":
        lines.append(video("kept 1.mp4", "kept", "noPermission", KEPT))
    if run in ("encoded", "ingallery"):
        lines += [video(f"{run}.mp4", "kept", folder=SHARED + "/encoded"), video(f"{run}-copy.mp4", "kept", folder=SHARED + "/encoded")]
    if run == "onevideo":
        lines.append(video("encode.mp4", "kept", folder=SHARED + "/encoded"))
    if run in ("beeps", "lateclick", "lostsound", "emptysound"):
        lines += [f"sound file={SHARED}/encoded/{name}" for name in SOUNDS]
    if run == "twosounds":
        lines += [f"sound file={SHARED}/encoded/{name}" for name in SOUNDS[:2]]
    if run in ("warned", "allowed"):
        lines += ["! test picture: the noise does not compile", "! recorder: cannot open the encoder"]
    if question:  # it goes on when it gets its answer, see answered()
        lines += [f"5 ms: {question}", f"host {QUESTION} {question}"]
        if run == "early":
            lines += ["54 ms: wait:1"]
    elif run in ("aborted", "wrongabort"):
        pass
    elif run == "notaborted":
        lines.append("DONE failed aborts: waited in vain for the crash")
    elif run == "crash":
        lines.append("3 ms: wait:3")
    elif run == "refused":
        lines.append("DONE failed start: needs the recorder")
    elif run == "samples":
        lines.append("DONE skipped no EGL config with 4 samples")
    elif run != "hangs":
        lines.append("DONE ok")
    if run in ("crash", "crashlater", "dies", "exits", "badexit", "ourthread", "systemexit", "systemthread", "systemtask", "notrace", "aborted",
               "wrongabort", "soonsaid", "soonunsaid", "soonlater", "soontwice"):
        pid = 0
    write("pid", str(pid))
    write(f"{run}.txt", "\n".join(lines) + "\n")
    write("run", run)
    say("Status: ok\nComplete\n")


def answered(answer):
    """setprop debug.gdrtest.host: the app goes on, but only for the answer to its own question."""
    run = read("run")
    number, how = answer.split(".")
    if number == QUESTION:
        end = "2105 ms: wait:1\nDONE ok\n" if how == "ok" else "DONE failed: the phone does not do it\n"
        write(f"{run}.txt", read(f"{run}.txt") + end)


def script(text):
    """The scripts of codec_sleeps, codec_dies and new_activity. Whether it was one of them."""
    run = read("run")
    if "kill -STOP" in text:
        if run == "nocodec":
            say("there is no process with the codecs\n")
            sys.exit(1)
        for state in CODEC_STATES.get(run, "TTS"):
            say(f"512 (media.swcodec) {state} 1 512 0 0 -1 4194560\n")
    elif "kill -KILL" in text:
        if run == "undead":
            say("the process with the codecs is still there\n")
            sys.exit(1)
    elif "getprop ro.build.version.sdk" in text:
        if run == "oldfont":
            say("before Android 12 there is no weight of the font\n")
            sys.exit(1)
    else:
        return False
    return True


def logcat():
    run = read("run")
    text = read(f"{run}.txt")
    pid = text.split()[1] if text else "1"
    say(f"12-22 10:00:00.000  {pid}  {pid} I GdrTest : hello\n")
    for longest in {"shortframes": ("3.10", "11.78"), "longframes": ("25.10", "3.10")}.get(run, ()):
        say(f"12-22 10:00:00.000  {pid}  {pid} I GdrTest : recording: over after 5.012 s, longest frame() {longest} ms, longest order() 90.00 ms\n"
            f"12-22 10:00:00.000  {pid}  {pid} I GdrTest :   copy on the game's thread: {float(longest) / 10:.2f} ms, at worst {longest}; handing in: 2 ms\n")
    say("12-22 10:00:00.000  77  78 F libc    : Fatal signal 11 (SIGSEGV) in some other app\n")
    ours, inside = "/data/app/x==/lib/x86_64/libgdrtest.so (gdrtest::Mixer::run()+9)", "/apex/lib64/bionic/libc.so (exit+14)"
    traces = {"badexit": [ours, inside, ours], "ourthread": [ours], "systemexit": ["/vendor/lib64/egl/libEGL_emulation.so", inside, ours],
              "systemthread": ["/system/lib64/libhwui.so (android::uirenderer::WorkQueue::process()+9)"], "systemtask": [], "notrace": []}
    if run in traces:
        say(f"12-22 10:00:00.000  88  88 F DEBUG   : pid: {pid}, tid: 99, name: gdr-sound  >>> com.capablecreations.gdrtest <<<\n")
        for number, frame in enumerate(traces[run]):
            say(f"12-22 10:00:00.000  88  88 F DEBUG   :       #{number:02} pc 00000000000d01d8  {frame}\n")
    if run in traces or run in ("crashlater", "aborted", "wrongabort"):
        thread = {"systemtask": "hwuiTask1", "aborted": "gdr-save"}.get(run, "gdr-sound")
        say(f"12-22 10:00:00.000  {pid}  99 F libc    : Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 99 ({thread}), pid {pid}\n")
    if run == "jni":
        say(f"12-22 10:00:00.000  {pid}  99 F ample.gdrtes: JNI DETECTED ERROR IN APPLICATION: a thread was not detached\n")


def file_of(name):
    """The video that stands behind this name."""
    return path(next((kind for kind in ("badge", "every fourth missing", "resized") if kind in name), "right") + ".mp4")


def query(words):
    """content query: what other apps see."""
    wanted = re.fullmatch("_data='(.*)'", words[words.index("--where") + 1])[1].replace("''", "'")
    if "elsewhere" in wanted or wanted.startswith(SHARED) and "ingallery" not in wanted:
        say("No result found.\n")
        return
    size = os.path.getsize(file_of(wanted))
    say(f"Row: 0 _size={size}, _display_name={os.path.basename(wanted)}\n")


def pull(source, target):
    run, name = read("run"), os.path.basename(source)
    if name not in SOUNDS:
        shutil.copy(file_of(name), target)
    elif run == "lostsound" and name == SOUNDS[2]:
        sys.exit(f"adb: error: failed to stat remote object '{source}': No such file or directory")
    elif run == "emptysound" and name == SOUNDS[2]:
        open(target, "w").close()
    else:
        shutil.copy(path(("late/" if run == "lateclick" and name == SOUNDS[1] else "right/") + name), target)


def shell(words):
    sys.stdin.read()  # the real one does this too, and would eat a list that is read from there
    if script(" ".join(words)):
        return
    words = shlex.split(" ".join(words))  # a second shell takes the words apart
    if words[:2] == ["am", "start"]:
        start(words)
    elif words[0] == "pidof":
        pid = read("pid", "0")
        if pid == "0":
            sys.exit(1)
        say(pid + "\n")
    elif words[0] == "cat":
        text = read(os.path.basename(words[1]), None)
        if text is None:
            say("cat: no such file\n")
            sys.exit(1)
        say(text)
    elif words[:2] == ["rm", "-f"]:
        if os.path.exists(path(os.path.basename(words[2]))):
            os.remove(path(os.path.basename(words[2])))
    elif words[:3] == ["cmd", "statusbar", "expand-notifications"]:
        if read("run") == "noshade":
            say("cmd: Can't find service: statusbar\n")
            sys.exit(20)
    elif words[:2] == ["setprop", "debug.gdrtest.host"]:
        answered(words[2])
    elif words == ["id", "-u"]:
        say(("0" if os.path.exists(path("root")) else "2000") + "\n")
    elif words == ["ls", "-1", "/sdcard/Movies/GD Record-able"]:
        say(read("gallery"))
    elif words[:2] == ["content", "query"]:
        query(words)
    elif words[0] == "badcommand":
        sys.exit(1)


def main():
    words = sys.argv[1:]
    with open(path("calls"), "a") as file:
        file.write(" ".join(words) + "\n")
    if words[:2] != ["-s", "emulator-5640"]:
        sys.exit(f"error: device '{words[1]}' not found")
    command, rest = words[2], words[3:]
    if command == "get-state":
        say("device\n")
    elif command == "install":
        say("Performing Streamed Install\n" + ("Failure [NO]\n" if os.path.exists(path("noinstall")) else "Success\n"))
    elif command == "shell":
        shell(rest)
    elif command == "root":
        if os.path.exists(path("noroot")):
            say("adbd cannot run as root in production builds\n")
        else:
            write("root", "")
            say("restarting adbd as root\n")
    elif command == "pull":
        pull(*rest)
    elif command == "logcat" and "-d" in rest:
        logcat()


main()
