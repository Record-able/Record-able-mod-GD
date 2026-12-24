#!/bin/bash
# Starts one Android emulator without a window for the tests, and stops it again. Git Bash on Windows.
#   emulator.sh start <avd> <port>     prints its serial, such as emulator-5640, when Android is ready. An even port from 5554 to 5682
#   emulator.sh stop <port>            stops the one that this copy of the project started there, and no other
#
# Other projects use the same AVDs. With -read-only the emulator throws away everything it wrote, so they stay as they were. Never
# add -wipe-data, and never run adb kill-server: other emulators may be at work.
#
# From outside: GPU, host or swiftshader (software). Without it the first is tried, and the second when that fails.
# BOOT_LIMIT, seconds until Android has to be ready. For the tests of this script: ADB, EMULATOR,
# POWERSHELL.
set -uo pipefail
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'  # Git Bash must leave the phone's paths alone
ROOT=$(cd "$(dirname "$0")/.." && pwd)
USAGE="Usage: emulator.sh start <avd> <port>, or emulator.sh stop <port>"
SDK=$(cygpath -u "$LOCALAPPDATA")/Android/Sdk
ADB=${ADB:-$SDK/platform-tools/adb.exe}
EMULATOR=${EMULATOR:-$SDK/emulator/emulator.exe}
POWERSHELL=${POWERSHELL:-powershell.exe}
BOOT_LIMIT=${BOOT_LIMIT:-240}
STATE=$ROOT/build/emulator  # a file for each port: the number of the process and when it began, for Windows uses numbers again

say() { echo "$1" >&2; }
stop_here() { say "$1"; exit 1; }
adb() { timeout 20 "$ADB" -s "emulator-$PORT" "$@" < /dev/null 2> /dev/null | tr -d '\r'; }
powershell() { timeout 60 "$POWERSHELL" -NoProfile -NonInteractive -Command "$1" < /dev/null; }
for_powershell() { echo "'${1//\'/\'\'}'"; }

# Prints when the process with this number began, or gone. Or other: Windows hides when it began, so it belongs to the system or to
# somebody else and is not ours. Nothing: Windows did not answer.
begun() {
    powershell "\$p = Get-Process -Id $1 -ErrorAction SilentlyContinue; \$began = \$null; try { \$began = \$p.StartTime.Ticks } catch {}; \
        if (!\$p) { 'gone' } elseif (\$began) { \$began } else { 'other' }" | tr -d '\r'
}

# Whether the emulator that was started here still runs. 0: yes. 1: no, also when its number belongs to another process now.
# 2: Windows does not say, although it was asked three times. Then nothing may be stopped, and nothing be taken for gone.
is_running() {
    local pid ticks answer i
    [ -f "$STATE/$PORT" ] || return 1
    read -r pid ticks < "$STATE/$PORT"
    for i in 1 2 3; do
        answer=$(begun "$pid")
        if [[ "$answer" =~ ^[0-9]+$ ]]; then [ "$answer" = "$ticks" ]; return; fi
        [ "$answer" != gone ] && [ "$answer" != other ] || return 1
        [ "$i" = 3 ] || sleep 1
    done
    return 2
}
no_answer() { stop_here "Windows does not say whether the emulator on port $PORT still runs. Try again later"; }

port_in_use() {
    local all
    all=$(netstat.exe -an -p tcp | tr -d '\r')
    grep -qE "[:.]($PORT|$((PORT + 1))) .*LISTENING" <<< "$all"
}

# <avd> <gpu>: starts it and waits for Android. False: it did not work, and nothing of it is left.
launch() {
    local avd=$1 gpu=$2 log=$STATE/$PORT-$2 end waited
    # The emulator inherits what PowerShell writes to. A pipe there would keep us waiting until the emulator ends, so its number
    # comes in a file.
    powershell "\$p = Start-Process -PassThru -WindowStyle Hidden -FilePath $(for_powershell "$(cygpath -w "$EMULATOR")") \
        -ArgumentList '-avd $avd -port $PORT -read-only -no-window -no-audio -no-snapshot -no-boot-anim -gpu $gpu' \
        -RedirectStandardOutput $(for_powershell "$(cygpath -w "$log.log")") -RedirectStandardError $(for_powershell "$(cygpath -w "$log.err")"); \
        if (\$p) { [IO.File]::WriteAllText($(for_powershell "$(cygpath -w "$STATE/$PORT")"), \"\$(\$p.Id) \$(\$p.StartTime.Ticks)\`n\") }" > /dev/null 2>&1
    [ -f "$STATE/$PORT" ] || { say "the emulator cannot be started"; return 1; }
    say "starting $avd on port $PORT, graphics: $gpu"
    waited=$SECONDS
    end=$((SECONDS + BOOT_LIMIT))
    while [ $SECONDS -lt $end ]; do
        is_running
        if [ $? = 1 ]; then
            say "the emulator ended by itself:"
            tail -q -n 5 "$log.log" "$log.err" >&2
            rm -f "${STATE:?}/$PORT"
            return 1
        fi
        # The package manager is the last thing that a test needs.
        if [ "$(adb shell getprop sys.boot_completed)" = 1 ] && [[ "$(adb shell pm path android)" == package:* ]]; then
            say "ready after $((SECONDS - waited)) s"
            return 0
        fi
        sleep 1
    done
    say "Android was not ready after $BOOT_LIMIT s"
    stop
    return 1
}

start() {
    local avd=$1 gpus=(host swiftshader_indirect) gpu all name
    all=$(timeout 60 "$EMULATOR" -list-avds < /dev/null | tr -d '\r')
    grep -qxF -- "$avd" <<< "$all" || stop_here "there is no AVD $avd"
    mkdir -p "$STATE"
    is_running
    case $? in
        0) stop_here "port $PORT is taken by an emulator that was started here" ;;
        2) no_answer ;;
    esac
    rm -f "${STATE:?}/$PORT"
    ! port_in_use || stop_here "port $PORT is taken by another program"
    case ${GPU:-} in
        '') ;;
        swiftshader) gpus=(swiftshader_indirect) ;;
        *) gpus=("$GPU") ;;
    esac
    trap 'stop' EXIT  # nothing is left behind when somebody ends this script while it waits
    trap 'exit 1' INT TERM HUP
    for gpu in "${gpus[@]}"; do
        launch "$avd" "$gpu" || continue
        name=$(adb emu avd name | head -n 1)
        [ "$name" = "$avd" ] || stop_here "emulator-$PORT is $name, not $avd"
        adb shell "settings put global stay_on_while_plugged_in 3; input keyevent KEYCODE_WAKEUP; wm dismiss-keyguard" > /dev/null
        trap - EXIT
        echo "emulator-$PORT"
        return
    done
    exit 1
}

stop() {
    local pid end
    is_running
    case $? in
        1)
            rm -f "${STATE:?}/$PORT"
            say "nothing that was started here runs on port $PORT"
            return
            ;;
        2) no_answer ;;
    esac
    read -r pid _ < "$STATE/$PORT"
    adb emu kill > /dev/null
    end=$((SECONDS + 30))
    while [ $SECONDS -lt $end ]; do
        is_running
        [ $? != 1 ] || break
        sleep 1
    done
    if is_running; then  # still the same process, and not one that has its number now
        taskkill.exe /PID "$pid" /T /F > /dev/null 2>&1
        sleep 1
    fi
    is_running
    case $? in
        0) stop_here "process $pid does not end" ;;
        2) no_answer ;;
    esac
    rm -f "${STATE:?}/$PORT"
    say "stopped emulator-$PORT"
}

COMMAND=${1:-}
PORT=${!#}
[[ "$PORT" =~ ^[0-9]+$ ]] && [ $((PORT % 2)) = 0 ] && [ "$PORT" -ge 5554 ] && [ "$PORT" -le 5682 ] || stop_here "$USAGE"
case $COMMAND/$# in
    start/3) start "$2" ;;
    stop/2) stop ;;
    *) stop_here "$USAGE" ;;
esac
