#!/bin/bash
# tools/device_tests.sh must not say ok about an app that crashed, did nothing or made a wrong video, and it always comes to an end.
# Here fake_adb.py plays adb, the phone and the app. The videos are real, and so is the program that checks them.
# Also runs in Git Bash on Windows.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
if [ "$(uname -s)" = Linux ]; then PLACE=/tmp; else PLACE=$ROOT/build; fi  # where Ubuntu sees it too
WORK=$(mktemp -d "$PLACE/device tests XXXXXX") || exit 1  # with spaces in its name
trap 'rm -rf "${WORK:?}"' EXIT
FAKE=$WORK/phone
export ADB="$WORK/adb" TEST_APP="$WORK/app.apk" RESULTS="$WORK/results" LIMIT=4 ADB_LIMIT=4 SETTLE=0 SHADE_OPEN=1
mkdir "$FAKE"
echo app > "$TEST_APP"
cp "$ROOT/tests/tools/fake_adb.py" "$FAKE/"  # it is started hundreds of times, and /mnt/c is slow
if [ "$(uname -s)" = Linux ]; then
    PYTHON=python3
    ubuntu() { "$@"; }
    from_ubuntu() { echo "$1"; }
    for_python() { echo "$1"; }
else
    PYTHON=python
    ubuntu() { MSYS_NO_PATHCONV=1 wsl.exe -d Ubuntu-26.04 -u root -- "$@"; }
    from_ubuntu() { cygpath -m "$1" | sed -E 's#^([A-Za-z]):#/mnt/\L\1#'; }
    for_python() { cygpath -m "$1"; }
fi
printf '#!/bin/bash\nexport FAKE="%s"\nexec %s -I "$FAKE/fake_adb.py" "$@"\n' "$(for_python "$FAKE")" $PYTHON > "$ADB"
chmod +x "$ADB"
for sounds in right late; do
    ubuntu python3 -I "$(from_ubuntu "$ROOT")/tests/tools/make_clicks.py" "$(from_ubuntu "$FAKE")/$sounds" $sounds < /dev/null || exit 1
done
for video in right badge "every fourth missing"; do
    ubuntu python3 -I "$(from_ubuntu "$ROOT")/tools/make_test_video.py" "$(from_ubuntu "$FAKE")/whole.mp4" "$video" < /dev/null || exit 1
    # Half of it is enough here, and is checked in half the time. The badge is in the middle of its third second.
    ubuntu ffmpeg -v error -i "$(from_ubuntu "$FAKE")/whole.mp4" -t 3 -c copy -use_editlist 0 "$(from_ubuntu "$FAKE")/$video.mp4" < /dev/null ||
        exit 1
    rm "${FAKE:?}/whole.mp4"
done
# The picture gets another size at the third second.
ubuntu python3 -I "$(from_ubuntu "$ROOT")/tools/make_test_video.py" "$(from_ubuntu "$FAKE")/resized.mp4" resized < /dev/null || exit 1

CHECK="--seconds 3 --sync 5"
tests() {  # <filter> <line of the list>...
    local filter=$1
    shift
    printf '%s\n' "$@" > "$WORK/a list.txt"
    rm -f "${FAKE:?}"/*.txt "${FAKE:?}"/{pid,run,calls,root}
    echo "old 1.mp4" > "$FAKE/gallery"
    bash "$ROOT/tools/device_tests.sh" emulator-5640 "$WORK/a list.txt" $filter
}
# <exit code> <what the last line has to be> <line of the list>...: the output stays for says().
all() {
    tests "" "${@:3}" > "$WORK/output" 2>&1
    expect "exit code $1" 0 "=$1=" echo "=$?="
    expect "the total" 0 "=$2=" echo "=$(tail -n 1 "$WORK/output")="
}
says() { expect "says $1" 0 "$1" cat "$WORK/output"; }
says_not() { expect "does not say $1" 1 "" grep -F "$1" "$WORK/output"; }
asked() { expect "asked for $1" 0 "" grep -- "$1" "$FAKE/calls"; }
not_asked() { expect "did not ask for $1" 1 "" grep -- "$1" "$FAKE/calls"; }

all 0 "13 ok, 1 skipped, 0 failed" "# good | nothing" "" "  good| --ei width 960 |wait:1,saved:1|$CHECK  " "+again | | wait:1 | $CHECK" \
    "! shell pm grant com.x android.permission.X" "silent | | encoders | none" "two | | start,stop,saved:2 | $CHECK" \
    "kept | | gallery:kept | $CHECK" "samples | --ei samples 4 | start | $CHECK" "shade | | shade | none" "dies | | wait:1,dies | none" \
    "exits | | wait:1,exits | none" "systemexit | | exits | none" "systemthread | | exits | none" "systemtask | | exits | none" \
    "good | | wait:1 | $CHECK" "allowed | | wait:1 | none | noise does not compile; cannot open the encoder ;maybe the disk is full"
says "ok    good (1 video, "
says "ok    again (1 video, "
says "ok    silent (0 videos, "
says "ok    two (2 videos, "
says "skip  samples: no EGL config with 4 samples"
says "ok    systemexit (0 videos, "
says "ok    systemthread (0 videos, "
says "ok    systemtask (0 videos, "
says "s), but a part of the system crashed while the app ended"
says_not "places empty"
asked "am start .*-S.* --es run good --es plan wait:1,saved:1 --ei width 960"
asked "am start .* --es run again"
not_asked "am start .*-S.* --es run again"
asked "install -g"
asked "shell pm grant com.x android.permission.X"
asked "cmd statusbar expand-notifications"

asked "setprop debug.gdrtest.host 8123456789.ok"
not_asked "root"

all 1 "1 ok, 0 skipped, 3 failed: warned allowed silent" "warned | | wait:1 | none" "allowed | | wait:1 | none | cannot open the encoder" \
    "silent | | wait:1 | none | hello; by copy; maybe by blit" "good | | wait:1 | $CHECK | way=moved; GdrTest : hello"
says "FAIL  warned: ! test picture: the noise does not compile; ! recorder: cannot open the encoder"
says "FAIL  allowed: ! test picture: the noise does not compile"
says_not "allowed: ! test picture: the noise does not compile; !"
says "FAIL  silent: nothing says: by copy"
says_not "by blit"

all 0 "1 ok, 0 skipped, 0 failed" "slowphone | | wait:1 | --seconds 3 --sync 5 --keys 1.4 --most-empty 0.6"
says "s), 25 % of the places empty"

# What only the host can do. A phone that does not do it is a failure.
all 0 "4 ok, 0 skipped, 0 failed" "asleep | | wait:1,codecsleeps:200,wait:1 | none" "killed | | codecdies | none" "remade | | newactivity | none" \
    "again | | wait:1 | $CHECK"
asked "^-s emulator-5640 root"
asked "sleep 0.2; cat"
asked "settings put secure font_weight_adjustment 0"
all 1 "0 ok, 0 skipped, 8 failed: early noshade nocodec nosleep wokenearly nowake undead oldfont" "early | | shade,wait:1 | none" \
    "noshade | | shade | none" "nocodec | | codecsleeps:200 | none" "nosleep | | codecsleeps:200 | none" "wokenearly | | codecsleeps:200 | none" \
    "nowake | | codecsleeps:200 | none" "undead | | codecdies | none" "oldfont | | newactivity | none"
says "FAIL  early: the step shade was over before it was done, then came: 54 ms: wait:1"
says "FAIL  noshade: the phone does not do shade: cmd: Can't find service: statusbar ; the app says: failed: the phone does not do it"
says "FAIL  nocodec: the phone does not do codecsleeps:200: there is no process with the codecs"
says "FAIL  nosleep: the phone does not do codecsleeps:200: the codecs did not sleep and wake up"
says "FAIL  wokenearly: the phone does not do codecsleeps:200: the codecs did not sleep and wake up"
says "FAIL  nowake: the phone does not do codecsleeps:200: the codecs did not sleep and wake up"
says "FAIL  undead: the phone does not do codecdies: the process with the codecs is still there"
says "FAIL  oldfont: the phone does not do newactivity: before Android 12 there is no weight of the font"
asked "setprop debug.gdrtest.host 8123456789.refused"
touch "$FAKE/noroot"
all 1 "1 ok, 0 skipped, 1 failed: killed" "killed | | codecdies | none" "silent | | encoders | none"
says "FAIL  killed: adb gets no root, and the codecs need it"
not_asked "am start.*--es run killed"
rm "${FAKE:?}/noroot"

LOOSE="--seconds 3 --any-picture"  # checked in no time

# Lengths that only the app knows, and numbers of videos that only the app knows.
all 1 "2 ok, 0 skipped, 4 failed: mismeasured unmeasured stormmore stormsilent" "measured | | start | --seconds measured --any-picture" \
    "mismeasured | | start | --seconds measured --any-picture" "unmeasured | | start | --seconds measured --any-picture" "storm | | storm:7 | $LOOSE" \
    "stormmore | | storm:7 | $LOOSE" "stormsilent | | storm:7 | $LOOSE"
says "ok    measured (2 videos, "
says "FAIL  length     3.008 s, wanted 5.0"
says "FAIL  mismeasured: video 1 is wrong"
says "FAIL  unmeasured: the app has not said how long video 1 has to be; the app has not said how long video 2 has to be"
says "ok    storm (2 videos, "
says "FAIL  stormmore: 2 videos instead of 3"
says "FAIL  stormsilent: the app has not said how many videos the storm made"

# The moment when the picture got another size is one more thing that only the app knows.
all 1 "1 ok, 0 skipped, 2 failed: resizedlate resizedsilent" "resized | | start | --seconds 6 --sync 5 --resized measured:1040x720" \
    "resizedlate | | start | --seconds 6 --sync 5 --resized measured:1040x720" "resizedsilent | | start | --seconds 6 --sync 5 --resized measured:1040x720"
says "FAIL  bars       black bars on what was drawn from 3.000 s on, none until 2.983 s, wanted from 2.500 s on"
says "FAIL  resizedlate: video 1 is wrong"
says "FAIL  resizedsilent: the app has not said when the picture of video 1 got its new size"

# A number in the log that has a limit.
all 1 "2 ok, 0 skipped, 2 failed: longframes silent" "shortframes | | wait:1 | none | longest frame() < 20" \
    "longframes | | wait:1 | none | longest frame() < 20" "silent | | wait:1 | none | hello; longest frame() < 20" \
    "longframes | | wait:1 | none | longest frame() < 25.2;"
says "FAIL  longframes: longest frame() 25.1, wanted less than 20"
says "FAIL  silent: nothing says: longest frame() < 20"
says "s), longest frame() 11.78 ms, a copy 1.18 ms"
says "s), longest frame() 25.10 ms, a copy 2.51 ms"
all 1 "1 ok, 0 skipped, 1 failed: longframes" "shortframes | | wait:1 | none | copy on the game's thread: < 2" \
    "longframes | | wait:1 | none | copy on the game's thread: < 2"
says "FAIL  longframes: copy on the game's thread: 2.51, wanted less than 2"

# A video that comes before the app is gone, or without a word, or at the next start. But it has to come, and only once.
all 0 "7 ok, 0 skipped, 0 failed" "soonsaid | | start,stop,dies | soon $LOOSE" "rest | | saved:rest | $LOOSE" \
    "soonunsaid | | start,exits | soon $LOOSE" "rest | | saved:rest,wait:1 | $LOOSE" "soonlater | | start,stop,dies | soon $LOOSE" \
    "rest | | saved:rest | $LOOSE" "silent | | encoders | none"
says "ok    soonsaid (1 video, "
says "ok    soonunsaid (1 video, "
says "ok    soonlater (0 videos, "
asked "am start .*--es run rest --es plan saved:0,wait:1"
asked "am start .*--es run rest --es plan saved:1"
all 1 "2 ok, 0 skipped, 3 failed: soontwice rest silent" "soontwice | | start,stop,dies | soon $LOOSE" "rest | | saved:rest | $LOOSE" \
    "soonlater | | start,stop,dies | soon $LOOSE" "silent | | saved:rest | $LOOSE" "again | | wait:1 | $LOOSE"
says "FAIL  soontwice: 2 videos instead of 1"
says "FAIL  rest: the test before does not say how many videos are left"
says "FAIL  silent: 0 videos instead of 1"

# The switch abort: the app has to crash, in the thread that saves and nowhere else.
all 1 "1 ok, 0 skipped, 4 failed: notaborted wrongabort crash aborted" "aborted | | aborts | none" "notaborted | | aborts | none" \
    "wrongabort | | aborts | none" "crash | | aborts | none" "aborted | | wait:1 | none"
says "FAIL  notaborted: the app says: failed aborts: waited in vain for the crash; the app did not crash as it should"
says "FAIL  wrongabort: Fatal signal 6"
says "FAIL  crash: the app did not crash as it should"
says "FAIL  aborted: the app is gone before it was done"

all 1 "1 ok, 0 skipped, 21 failed: refused badge silent surprise more elsewhere crashlater crash hangs jni badexit ourthread notrace systemexit silent nostart forever dies again ! !" \
    "refused | | start | none" "badge | | start | $CHECK" "silent | | encoders | $CHECK" "surprise | | encoders | none" \
    "more | | start,stop,saved:1 | $CHECK" "elsewhere | | start | $CHECK" "crashlater | | encoders | none" "crash | | wait:3 | none" \
    "hangs | | encoders,deaths:5 | none" "jni | | encoders | none" "badexit | | wait:1,exits | none" \
    "ourthread | | wait:1,exits | none" "notrace | | exits | none" "systemexit | | dies | none" "silent | | wait:1,dies | none" \
    "nostart | | wait:1 | none" "forever | | wait:1 | none" "dies | | wait:1 | none" "+again | | wait:1 | $CHECK" "! shell badcommand" \
    "! shell badcommand" "two | | start | $CHECK"
says "FAIL  refused: the app says: failed start: needs the recorder"
says "FAIL  badge      the strongest colour"
says "FAIL  badge: video 1 is wrong"
says "FAIL  silent: no video"
says "FAIL  surprise: 1 video that should not be there"
says "FAIL  more: 2 videos instead of 1"
says "FAIL  elsewhere: video 1 is not in the gallery"
says "FAIL  crashlater: the app is gone; Fatal signal 6"
says "FAIL  crash: the app is gone before it was done, after: 3 ms: wait:3"
says "FAIL  hangs: not done after 8 s"  # 4 for each test, 3 for the deaths, and 1
says "FAIL  jni: JNI DETECTED ERROR"
says "FAIL  badexit: Fatal signal 6"
says "FAIL  ourthread: Fatal signal 6"
says "FAIL  notrace: Fatal signal 6"
says "FAIL  systemexit: Fatal signal 6"
says_not "some other app"
says "FAIL  silent: the app is still there"
says "FAIL  nostart: the app does not start: Error: Activity class does not exist."
says "FAIL  forever: the app does not start"
says "FAIL  dies: the app is gone"
says "FAIL  again: the app from the test before is gone"
says "FAIL  shell badcommand: exit code 1"
says "ok    two (2 videos, "

# The files of the encoders' own tests. A sound file from the last time must not take the place of one that is missing now.
all 0 "2 ok, 0 skipped, 0 failed" "beeps | | beeps | none" "encoded | | encode,copyencode | $CHECK"
says "ok    encoded (2 videos, "
mkdir -p "$RESULTS/twosounds-sounds"
cp "$FAKE/right/second-48000.aac" "$RESULTS/twosounds-sounds/"
all 1 "0 ok, 0 skipped, 7 failed: lateclick lostsound emptysound twosounds silent onevideo ingallery" "lateclick | | beeps | none" \
    "lostsound | | beeps | none" "emptysound | | beeps | none" "twosounds | | beeps | none" "silent | | beeps | none" \
    "onevideo | | encode,copyencode | $CHECK" "ingallery | | encode,copyencode | $CHECK"
says "FAILED: clicks-44100.aac: clicks at [22187, 44401, 88211], found at [22188, 44402, 88212]"
says "FAIL  lateclick: the sound files are wrong"
says "FAIL  lostsound: second-48000.aac cannot be fetched"
says "FAIL  emptysound: second-48000.aac cannot be fetched"
says "FAIL  twosounds: the sound files are wrong"
says "FAIL  silent: the sound files are wrong"
says "FAIL  onevideo: 1 videos instead of 2"
says "FAIL  ingallery: video 1 is in the gallery; video 2 is in the gallery"

all 1 "0 ok, 1 skipped, 0 failed" "samples | | start | none"
says "no test was run"

all 0 "1 ok, 0 skipped, 0 failed" "permissions denied" "silent | | encoders | none"
not_asked "install -g"
asked "install "
SILENT="silent | | encoders | none"
expect "a filter" 0 "2 ok, 0 skipped" tests "silent|shade" "$SILENT" "refused | | start | none" "shade | | shade | none"
expect "a test in the same app brings the one before it" 0 "3 ok, 0 skipped" tests shade \
    "dies | | dies | none" "$SILENT" "+shade | | shade | none" "! shell true" "+samesilent | | encoders | none"
expect "its name counts without the plus" 0 "3 ok, 0 skipped" tests '^samesilent$' \
    "dies | | dies | none" "$SILENT" "+shade | | shade | none" "! shell true" "+samesilent | | encoders | none"

# Before anything is done with the phone.
bad() { expect "not ok: $2" 1 "$1" tests "" "${@:2}"; }  # <text in the output> <line of the list>...
bad "cannot read this line: good | wait:1 | none" "$SILENT" "good | wait:1 | none"
bad "cannot read this line: a b | | wait:1 | none" "a b | | wait:1 | none"
bad "cannot read this line: good | | wait:1;reboot | none" "good | | wait:1;reboot | none"
bad "cannot read this line: +again | | wait:1 | none" "+again | | wait:1 | none"
bad "cannot read this line: good | | wait:1 | none | text | more" "good | | wait:1 | none | text | more"
bad "there is no step codecsleep, in this line: slip | | wait:1,codecsleep:5 | none" "$SILENT" "slip | | wait:1,codecsleep:5 | none"
bad "no test in" "# nothing"
expect "a filter that fits nothing" 1 "no test has 'nothing' in its name" tests nothing "$SILENT"
touch "$FAKE/noinstall"
bad "cannot install the test app: Failure [NO]" "$SILENT"
rm "${FAKE:?}/noinstall"
expect "no such phone" 1 "emulator-5642 does not answer" bash "$ROOT/tools/device_tests.sh" emulator-5642 "$WORK/a list.txt"
expect "no such list" 1 "there is no list" bash "$ROOT/tools/device_tests.sh" emulator-5640 "$WORK/none.txt"
summary
