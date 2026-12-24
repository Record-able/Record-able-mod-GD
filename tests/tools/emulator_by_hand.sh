#!/bin/bash
# tools/emulator.sh may only stop what it has started, must leave nothing behind and must come to an end. It works with processes of
# Windows, so this runs in Git Bash and not with tools/test.sh: bash tests/tools/emulator_by_hand.sh
# A small program takes the place of the emulator. It listens on the port, and ends when the stand-in for adb tells it to.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
mkdir -p "$ROOT/build"
WORK=$(mktemp -d "$ROOT/build/emulator test XXXXXX") || exit 1
PORT=5668
export ADB="$WORK/adb" EMULATOR="$WORK/emulator.cmd" BOOT_LIMIT=20
STATE=$ROOT/build/emulator/$PORT
emulator() { timeout 100 bash "$ROOT/tools/emulator.sh" "$@"; }
trap 'emulator stop $PORT 2> /dev/null; rm -rf "${WORK:?}"' EXIT

cat > "$WORK/emulator.py" << 'END'
import os
import socket
import sys
import time

home = os.path.dirname(os.path.abspath(__file__))
if "-list-avds" in sys.argv:
    print("phone_a\nphone_b")
    sys.exit()
gpu = sys.argv[sys.argv.index("-gpu") + 1]
with open(os.path.join(home, "started"), "a") as file:
    file.write(" ".join(sys.argv[1:]) + "\n")
if os.path.exists(os.path.join(home, "no " + gpu)):
    sys.exit("no graphics here")
listening = socket.create_server(("127.0.0.1", int(sys.argv[sys.argv.index("-port") + 1])))
while not os.path.exists(os.path.join(home, "kill")):
    time.sleep(0.1)
END
printf '@python -I "%%~dp0emulator.py" %%*\r\n' > "$WORK/emulator.cmd"
cat > "$ADB" << 'END'
#!/bin/bash
HERE=$(dirname "$0")
echo "$*" >> "$HERE/calls"
case "$*" in
    *"emu kill") [ -f "$HERE/deaf" ] || touch "$HERE/kill" ;;
    *"emu avd name") printf '%s\r\nOK\r\n' "$(cat "$HERE/name")" ;;
    *sys.boot_completed) [ -f "$HERE/slow" ] || printf '1\r\n' ;;
    *"pm path android") printf 'package:/system/framework/framework-res.apk\r\n' ;;
esac
END
chmod +x "$ADB"
echo phone_a > "$WORK/name"
again() { rm -f "${WORK:?}"/kill "${WORK:?}"/started "${WORK:?}"/deaf "${WORK:?}"/slow "${WORK:?}"/calls "${WORK:?}"/no*; }
not_asked_to_end() { expect "no emulator was asked to end: $1" 1 "" grep "emu kill" "$WORK/calls"; }
listening() { netstat.exe -an -p tcp | grep -q ":$PORT .*LISTENING"; }
free() { expect "nothing is left on the port: $1" 1 "" listening; }

expect "start" 0 "emulator-$PORT" emulator start phone_a $PORT
expect "it runs after the script has ended" 0 "" listening
expect "with graphics of the PC, and without a trace" 0 \
    "-avd phone_a -port $PORT -read-only -no-window -no-audio -no-snapshot -no-boot-anim -gpu host" cat "$WORK/started"
expect "the port is taken" 1 "taken by an emulator that was started here" emulator start phone_a $PORT
expect "the first one still runs" 0 "" listening
expect "stop another port" 0 "nothing that was started here runs on port 5670" emulator stop 5670
expect "the first one still runs" 0 "" listening
expect "stop" 0 "stopped emulator-$PORT" emulator stop $PORT
free "stop"
expect "stop again" 0 "nothing that was started here" emulator stop $PORT

again
touch "$WORK/no host"
expect "software graphics when the others fail" 0 "emulator-$PORT" emulator start phone_a $PORT
expect "both were tried" 0 "-gpu swiftshader_indirect" cat "$WORK/started"
touch "$WORK/deaf"
expect "one that does not listen is ended all the same" 0 "stopped emulator-$PORT" emulator stop $PORT
free "one that does not listen"

again
touch "$WORK/no swiftshader_indirect"
GPU=swiftshader expect "one that ends by itself" 1 "no graphics here" emulator start phone_a $PORT
expect "only that was tried" 1 "" grep host "$WORK/started"

again
touch "$WORK/slow"
GPU=host BOOT_LIMIT=4 expect "Android never gets ready" 1 "not ready after 4 s" emulator start phone_a $PORT
free "Android never gets ready"

again
expect "another emulator than the wanted one" 1 "is phone_a, not phone_b" emulator start phone_b $PORT
free "another emulator"

again
touch "$WORK/slow"
expect "somebody ends the script while it waits" 124 "stopped emulator-$PORT" timeout 8 bash "$ROOT/tools/emulator.sh" start phone_a $PORT
free "somebody ends the script"

# A program that has nothing to do with us, and has the number that our emulator once had.
python -I -c 'import time; time.sleep(120)' &
OTHER=$!
NUMBER=$(cat "/proc/$OTHER/winpid")
echo "$NUMBER 638000000000000000" > "$STATE"
again
touch "$WORK/calls"
expect "another program with the same number" 0 "nothing that was started here" emulator stop $PORT
not_asked_to_end "another program"
expect "it still runs" 0 "" kill -0 $OTHER
kill $OTHER

# Windows does not say when a process of the system began: its answer is no answer about ours. 4 is always there.
echo "4 638000000000000000" > "$STATE"
expect "a process of the system with the same number" 0 "nothing that was started here" emulator stop $PORT
not_asked_to_end "a process of the system"
expect "its number is forgotten" 1 "" test -e "$STATE"
echo "4 638000000000000000" > "$STATE"
expect "start in spite of such a number" 0 "emulator-$PORT" emulator start phone_a $PORT
emulator stop $PORT 2> /dev/null
free "start in spite of such a number"

# Windows does not answer at all.
again
expect "start for a Windows that falls silent" 0 "emulator-$PORT" emulator start phone_a $PORT
rm -f "${WORK:?}/calls"
touch "$WORK/calls"
printf '#!/bin/bash\necho >> "%s/questions"\n' "$WORK" > "$WORK/silent"
chmod +x "$WORK/silent"
POWERSHELL="$WORK/silent" expect "stop without an answer" 1 "Windows does not say" emulator stop $PORT
not_asked_to_end "stop without an answer"
expect "it was asked again" 0 "3" grep -c "" "$WORK/questions"
expect "it still runs" 0 "" listening
POWERSHELL="$WORK/silent" expect "start without an answer" 1 "Windows does not say" emulator start phone_a $PORT
expect "it is not forgotten" 0 "stopped emulator-$PORT" emulator stop $PORT
free "Windows did not answer"

python -I -c "import socket, time; s = socket.create_server(('127.0.0.1', $PORT + 1)); time.sleep(120)" &
OTHER=$!
sleep 2
expect "the port of another program" 1 "taken by another program" emulator start phone_a $PORT
kill $OTHER
expect "an AVD that is not there" 1 "there is no AVD phone" emulator start phone $PORT
expect "an odd port" 1 "Usage" emulator start phone_a 5641
expect "no port" 1 "Usage" emulator start phone_a
expect "no AVD" 1 "Usage" emulator start $PORT
expect "nothing" 1 "Usage" emulator
summary
