#!/bin/bash
# Builds the test app, runs it on an emulator by a list of tests, and checks every video that comes out. Git Bash on Windows.
# Usage: device_tests.sh <serial, as emulator.sh prints it> <list> [filter]      filter: a regular expression for the names
# Prints ok, skip or FAIL for every test, and at the end how many of each. The exit code is 1 when a test failed or none was run.
#
# A list has one test in each line:
#   name | more for am start | plan, see testapp/native/plan.hpp | options for check_video.py, or none when there must be no video
#   name | ... | ... | ... | texts        with ; between them. Each has to be in the results or in the log, so that it is sure that the thing
#                                         happened which the test is about. They may be parts of warnings and errors, and any other
#                                         warning or error is a fault. With "maybe " before it a text may also be missing. With a
#                                         limit, as in "longest frame() < 20", the number behind every such text has to be smaller
#   +name ...            goes on in the app of the test before, without starting it anew
#   ! shell pm grant ... a command for adb, for the test before it
#   permissions denied   the app gets no permissions when it is installed
# Instead of the length in seconds, --seconds measured takes what the app has measured for each recording by hand, and --resized
# measured:800x540 takes the moment when the picture got this size.
# When the app is gone before it can say that its one video is saved, the options begin with the word soon: the video may be in the
# gallery already, or come at the next start. The test after that has saved:rest in its plan, which stands for saved:0 or saved:1.
#
# A plan with encode, copyencode or beeps has to bring the files of these steps. The sound files are checked by check_clicks.py.
#
# From outside: LIMIT, seconds for one test beside those that its plan waits, and TEST_APP, a finished app. For the tests of this script:
# ADB, RESULTS, ADB_LIMIT, SETTLE and SHADE_OPEN.
set -uo pipefail
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'  # Git Bash must leave the phone's paths alone
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SERIAL=${1:?Usage: device_tests.sh <serial> <list> [filter]}
LIST=${2:?Usage: device_tests.sh <serial> <list> [filter]}
FILTER=${3:-}
RESULTS=${RESULTS:-$ROOT/build/device_tests/$SERIAL}
LIMIT=${LIMIT:-120}
ADB_LIMIT=${ADB_LIMIT:-60}
SHADE_OPEN=${SHADE_OPEN:-2}  # whole seconds
SETTLE=${SETTLE:-0.5}        # seconds. A crash takes a moment to show
APP=com.capablecreations.gdrtest
SHARED=/sdcard/Android/media/$APP/results
GALLERY='/sdcard/Movies/GD Record-able'
HOST_SAYS=debug.gdrtest.host  # the system property with our answers to the app, see askHost() in testapp/native/runner.cpp
FONT_WEIGHT='secure font_weight_adjustment'

TIMEOUT=timeout
if [ "$(uname -s)" = Linux ]; then
    # Ubuntu's timeout looks only ten times a second whether the command is over, and adb is asked hundreds of times.
    ! command -v gnutimeout > /dev/null || TIMEOUT=gnutimeout
    ubuntu() { $TIMEOUT 900 "$@" < /dev/null; }
    for_ubuntu() { echo "$1"; }
    for_adb() { echo "$1"; }
else
    ADB=${ADB:-$(cygpath -u "$LOCALAPPDATA")/Android/Sdk/platform-tools/adb.exe}
    ubuntu() {
        timeout 900 wsl.exe -d Ubuntu-26.04 -u root -- "$@" < /dev/null | tr -d '\000'
        return "${PIPESTATUS[0]}"
    }
    for_ubuntu() { cygpath -m "$1" | sed -E 's#^([A-Za-z]):#/mnt/\L\1#'; }
    for_adb() { cygpath -w "$1"; }
fi

stop() { echo "$1" >&2; exit 1; }

# Without the end of our own input: adb shell would read the list of tests.
adb() {
    $TIMEOUT "$ADB_LIMIT" "$ADB" -s "$SERIAL" "$@" < /dev/null | tr -d '\r'
    return "${PIPESTATUS[0]}"
}

now() { date +%s; }
pid_of_app() { adb shell pidof "$APP" 2> /dev/null; }
read_results() { adb shell cat "$SHARED/$1.txt" 2> /dev/null; }  # <name>

# <problem>: a test goes on after the first one, so that all of them are known.
PROBLEMS=()
problem() { PROBLEMS+=("$1"); }

# <path on the phone>: what other apps are told about this video.
ask_gallery() {
    local where
    where=$(printf %q "_data='${1//\'/\'\'}'")
    adb shell "content query --uri content://media/external/video/media --projection _size:_display_name --where $where" 2>&1
}

# <path on the phone> <our copy>: whether other apps find the video, under its name and with all of its bytes. Android may still
# be looking at it.
in_gallery() {
    local size seen i
    size=$(stat -c %s "$2")
    for i in 1 2 3 4 5; do
        seen=$(ask_gallery "$1")
        [[ "$seen" == *"_size=$size, _display_name=${1##*/}"* ]] && return
        [ "$i" = 5 ] || sleep "0.$i"
    done
    return 1
}

saved_files() { adb shell "ls -1 '$GALLERY'" 2> /dev/null | grep '\.mp4$' | sort; }

# <file with the results> <what saved_files said before>: adds the videos that were saved without a word, because the app was gone.
add_unsaid() {
    local file
    while IFS= read -r file; do
        grep -qF "/$file" "$1" || echo "video way=unsaid trouble=none file=$GALLERY/$file" >> "$1"
    done < <(comm -13 <(printf '%s\n' "$2") <(saved_files))
}

# <name> <file with the results> <options for check_video.py>. Sets VIDEOS.
check_videos() {
    local name=$1 results=$2 options line path copy length moment
    VIDEOS=0
    while IFS= read -r line; do
        VIDEOS=$((VIDEOS + 1))
        options=$3
        [ "$options" != none ] || continue
        if [[ "$options" == *"--seconds measured"* ]]; then
            length=$(sed -nE 's/^recorded ([0-9.]+) s$/\1/p' "$results" | sed -n "${VIDEOS}p")
            if [ -z "$length" ]; then
                problem "the app has not said how long video $VIDEOS has to be"
                continue
            fi
            options=${options/--seconds measured/--seconds $length}
        fi
        if [[ "$options" == *"--resized measured:"* ]]; then
            moment=$(sed -nE 's/^resized ([0-9.]+) s$/\1/p' "$results" | sed -n "${VIDEOS}p")
            if [ -z "$moment" ]; then
                problem "the app has not said when the picture of video $VIDEOS got its new size"
                continue
            fi
            options=${options/--resized measured:/--resized $moment:}
        fi
        path=${line#* file=}
        copy=$RESULTS/$name-$VIDEOS.mp4
        if ! adb pull "$path" "$(for_adb "$copy")" > /dev/null 2>&1 || ! [ -s "$copy" ]; then
            problem "video $VIDEOS cannot be fetched"
            continue
        fi
        # shellcheck disable=SC2086  # the options are separate words
        if ! ubuntu python3 -I "$(for_ubuntu "$ROOT")/tools/check_video.py" "$(for_ubuntu "$copy")" $options > "$copy.txt" 2>&1; then
            grep '^FAIL' "$copy.txt" || tail -n 3 "$copy.txt"
            problem "video $VIDEOS is wrong"
        fi
        if [[ "$line" == *" way=kept "* ]]; then
            [[ "$(ask_gallery "$path")" == "No result found."* ]] || problem "video $VIDEOS is in the gallery"
        elif [[ "$line" != *" way=unsaid "* ]]; then  # Android may only look at that one after the next start
            in_gallery "$path" "$copy" || problem "video $VIDEOS is not in the gallery"
        fi
    done < <(grep '^video .* file=' "$results")
}

# <name>: how many of the places for pictures the encoder has left empty in the worst of its videos, in percent. The lists allow many,
# because the emulator is slow, so it has to be seen.
most_empty() {
    cat "$RESULTS/$1"-*.mp4.txt 2> /dev/null | sed -nE 's/.*"empty": ([0-9]+), "frames": ([0-9]+).*/\1 \2/p' |
        awk '{ share = 100 * $1 / ($1 + $2); if (share > most) most = share } END { printf "%d", most + 0.5 }'
}

# <name> <text in the log>: the largest number behind this text, or nothing when it is not there.
largest() {
    grep -oE "$2 [0-9.]+" "$RESULTS/$1.log" | awk '{ if (!found++ || $NF + 0 > most + 0) most = $NF } END { if (found) print most }'
}

# <name>: how long the game had to wait for the recorder, at worst in one frame, and on average for the copy of a picture. When a copy takes
# much more than half a millisecond, the PC is busy or the emulator has run for more than ten minutes or so. Then its graphics are 10 to 20
# times slower, whatever the recorder does: start a new one.
times_of_frames() {
    local longest copy
    longest=$(largest "$1" 'longest frame\(\)')
    copy=$(largest "$1" "copy on the game's thread:")
    echo "${longest:+, longest frame() $longest ms}${copy:+, a copy $copy ms}"
}

# <name> <file with the results>: all sound files of the step beeps. Which ones there have to be, check_clicks.py knows.
check_sounds() {
    local results=$2 path copy folder=$RESULTS/$1-sounds
    mkdir -p "$folder"
    rm -f "${folder:?}"/*.aac  # an old one must not stand in for one that is missing
    while IFS= read -r path; do
        copy=$folder/${path##*/}
        if ! adb pull "$path" "$(for_adb "$copy")" > /dev/null 2>&1 || ! [ -s "$copy" ]; then problem "${path##*/} cannot be fetched"; fi
    done < <(sed -n 's/^sound file=//p' "$results")
    if ! ubuntu python3 -I "$(for_ubuntu "$ROOT")/tools/check_clicks.py" "$(for_ubuntu "$folder")" > "$folder.txt" 2>&1; then
        grep '^FAILED' "$folder.txt" || tail -n 3 "$folder.txt"
        problem "the sound files are wrong"
    fi
}

# Codecs in software have a process of their own, which only root may touch. Its name is another one on Android 8.0. For the phone's shell:
CODECS='p=$(pidof media.swcodec || pidof media.codec || pidof android.hardware.media.omx@1.0-service) ||
    { echo "there is no process with the codecs"; exit 1; };'

become_root() {
    local i
    for i in {1..20}; do
        [ "$(adb shell id -u 2> /dev/null)" != 0 ] || return 0
        [ "$i" != 1 ] || adb root > /dev/null 2>&1  # it says yes in every case
        sleep "$SETTLE"
    done
    return 1
}

# These four do what the step of the same name needs, and are only content when the phone shows that it was done. Else they say why.
shade() {
    adb shell cmd statusbar expand-notifications || return
    sleep "$SHADE_OPEN"
    adb shell cmd statusbar collapse
}
codec_sleeps() {  # <ms>
    local seconds said states
    seconds=$(awk -v ms="$1" 'BEGIN { print ms / 1000 }')
    # All of it on the phone, so that the time is right. Whatever happens, the process is woken.
    said=$(ADB_LIMIT=$((ADB_LIMIT + ${seconds%.*})) adb shell "$CODECS kill -STOP \$p || exit 1; \
        sleep 0.05; cat /proc/\$p/stat; sleep $seconds; cat /proc/\$p/stat; \
        kill -CONT \$p || exit 1; sleep 0.05; cat /proc/\$p/stat" 2>&1) || { echo "$said"; return 1; }
    states=$(sed -nE 's/^[0-9]+ \(.*\) ([A-Za-z]) .*/\1/p' <<< "$said" | tr -d '\n')  # T is a stopped process
    [[ "$states" =~ ^TT[^T]$ ]] && return
    echo "the codecs did not sleep and wake up: $said"
    return 1
}
codec_dies() {
    adb shell "$CODECS kill -KILL \$p || exit 1; for i in 1 2 3 4 5 6 7 8 9 10; do kill -0 \$p 2> /dev/null || exit 0; sleep 0.1; done; \
        echo 'the process with the codecs is still there'; exit 1" 2>&1
}
new_activity() {
    adb shell "[ \$(getprop ro.build.version.sdk) -ge 31 ] || { echo 'before Android 12 there is no weight of the font'; exit 1; }; \
        new=300; [ \"\$(settings get $FONT_WEIGHT)\" != 300 ] || new=0; settings put $FONT_WEIGHT \$new; \
        [ \"\$(settings get $FONT_WEIGHT)\" = \$new ] || { echo 'the weight of the font stays'; exit 1; }" 2>&1
}

# <name> <file for the results> <number of the question> <step>: does what only the host can do, and tells the app how it went.
answer() {
    local how=ok why early
    case $4 in
        shade) why=$(shade) ;;
        codecsleeps:*) why=$(codec_sleeps "${4#*:}") ;;
        codecdies) why=$(codec_dies) ;;
        newactivity) why=$(new_activity) ;;
        *) why="nobody knows how"; false ;;
    esac || { how=refused; problem "the phone does not do $4: $(tr '\n' ' ' <<< "$why" | cut -c1-200)"; }
    read_results "$1" > "$2"
    early=$(awk '/^host / { open = 1; next } open && /^([0-9]+ ms: |DONE )/ { print; exit }' <(sed -n "/^host $3 /,\$p" "$2"))
    [ -z "$early" ] || problem "the step $4 was over before it was done, then came: $early"
    adb shell setprop "$HOST_SAYS" "$3.$how" || problem "the phone does not take our answer"
}

# <plan>: how many seconds it waits by itself, and one more. Of the step deaths, makeDeaths() in testapp/native/storm.cpp knows how long.
seconds_of_plan() {
    tr , '\n' <<< "$1" | awk -F: '$1 == "wait" { all += $2 } $1 ~ /^(stall|codecsleeps)$/ { all += $2 / 1000 } $1 == "deaths" { all += $2 * 0.6 } END { print int(all) + 1 }'
}

# Waits until the app is done. Leaves what the app wrote in the file.
wait_for_app() {  # <name> <file for the results> <plan>
    local name=$1 results=$2 begun pid="" limit question answered=""
    limit=$((LIMIT + $(seconds_of_plan "$3")))
    begun=$(now)
    while true; do
        read_results "$name" > "$results"
        grep -q '^DONE ' "$results" && return
        [ -n "$pid" ] || pid=$(sed -n 's/^pid //p' "$results")
        if [ -n "$pid" ] && [ "$(pid_of_app)" != "$pid" ]; then
            read_results "$name" > "$results"  # it may have written its last word in the meantime
            grep -q '^DONE ' "$results" || [[ "$3" == *aborts ]] || problem "the app is gone before it was done, after: $(tail -n 1 "$results")"
            return
        fi
        question=$(sed -n 's/^host //p' "$results" | tail -n 1)
        if [ "$question" != "$answered" ]; then
            answered=$question
            answer "$name" "$results" "${question%% *}" "${question#* }"
        fi
        if [ $(($(now) - begun)) -ge $limit ]; then
            problem "not done after $limit s, after: $(tail -n 1 "$results")"
            return
        fi
        sleep 0.3
    done
}

# <texts of the list>: one in each line.
texts() { tr ';' '\n' <<< "$1" | sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//; /^$/d'; }

# <file with the results> <texts of the list>: what the app complained about, each once, without those.
complaints() {
    awk '
        FILENAME == ARGV[1] { sub(/^maybe /, ""); parts[++count] = $0; next }
        !/^! / || seen[$0]++ { next }
        { for (i = 1; i <= count; i++) if (index($0, parts[i])) next; print substr($0, 1, 200) }' <(texts "$2") "$1"
}

# <file with the results> <log> <texts of the list>: what is wrong with those that had to come.
unproven() {
    local text most
    while IFS= read -r text; do
        [[ "$text" != "maybe "* ]] || continue
        if [[ "$text" =~ ^(.+[^ ])\ *\<\ *([0-9.]+)$ ]]; then
            most=$(cat "$1" "$2" | awk -v text="${BASH_REMATCH[1]}" '
                { at = index($0, text); behind = substr($0, at + length(text)) }
                at && behind ~ /^ *[0-9]/ && (!found++ || behind + 0 > most) { most = behind + 0 }
                END { if (found) print most }')
            if [ -z "$most" ]; then
                echo "nothing says: $text"
            elif ! awk -v most="$most" -v limit="${BASH_REMATCH[2]}" 'BEGIN { exit !(most < limit) }'; then
                echo "${BASH_REMATCH[1]} $most, wanted less than ${BASH_REMATCH[2]}"
            fi
        else
            grep -qF -- "$text" "$1" "$2" || echo "nothing says: $text"
        fi
    done < <(texts "$3")
}

# <file with the results> <plan>: how many videos there have to be, as a sum, or nothing when the plan does not say it. Only the app
# knows how many a storm makes.
wanted_videos() {
    { tr , '\n' <<< "$2" | sed -nE 's/^saved:([0-9]+)$/\1/p; s/^(copy)?encode$/1/p'; sed -nE 's/^storm: ([0-9]+) videos$/\1/p' "$1"; } | paste -sd+
}

# <pid> <log> <the line about the signal>: whether the first crash has nothing of ours in it. While exit() takes the system's
# libraries apart, other threads of the system still use them, and the emulator's own graphics fail too when the app ends while it
# draws. Below exit() there is always something of ours: the step that called it. An app that is nearly gone leaves no trace of its
# calls, only the thread's name.
only_system_crashed() {
    [[ "$3" =~ \((hwuiTask[0-9]+|RenderThread)\) ]] && return
    awk -v pid="pid: $1," '
        / DEBUG +: / && index($0, pid) { crash = 1 }
        !crash || !/ DEBUG +: +#[0-9]+ / { next }
        / #00 / && frames { exit }
        /\/libc\.so \(exit\+/ { exit }
        { frames += 1 }
        /libgdrtest\.so/ { ours = 1; exit }
        END { exit ours || !frames }' "$2"
}

LAST_PID=""       # of the app in the test before
REST=""           # how many videos that one has left for the next start, when it had the word soon
FONT_CHANGED=no
run() {           # <name, with its +> <more for am start> <plan> <options for check_video.py> <texts>
    local name=${1#+} plan=$3 options=$4 texts=$5 fresh=-S begun started results done pid i wanted note="" soon=no before="" aborted=no
    begun=$(now)
    PROBLEMS=()
    VIDEOS=0
    results=$RESULTS/$name.txt
    : > "$results"
    if [ "$1" != "$name" ]; then
        fresh=""
        if [ -z "$LAST_PID" ] || [ "$(pid_of_app)" != "$LAST_PID" ]; then problem "the app from the test before is gone"; fi
    fi
    if [[ ",$plan," == *,saved:rest,* ]]; then
        [ -n "$REST" ] || problem "the test before does not say how many videos are left"
        plan=${plan//saved:rest/saved:${REST:-0}}
    fi
    REST=""
    if [[ "$options" == "soon "* ]]; then
        soon=yes
        options=${options#soon }
        before=$(saved_files)
    fi
    if [[ ",$plan" == *,codec* ]] && ! become_root; then problem "adb gets no root, and the codecs need it"; fi
    [[ ",$plan," != *,newactivity,* ]] || FONT_CHANGED=yes
    if [ ${#PROBLEMS[@]} = 0 ]; then
        adb logcat -b all -c > /dev/null 2>&1
        adb shell rm -f "$SHARED/$name.txt"
        # shellcheck disable=SC2086  # what goes to am start are separate words
        started=$(adb shell am start -W $fresh -n "$APP/.TestActivity" --es run "$name" --es plan "$plan" $2 2>&1)
        if [ $? != 0 ] || [[ "$started" == *Error* ]]; then
            problem "the app does not start: $(grep -m 1 Error <<< "$started")"
        else
            wait_for_app "$name" "$results" "$plan"
        fi
    fi

    done=$(sed -n 's/^DONE //p' "$results")
    if [ -n "$done" ]; then
        [[ "$done" == ok* || "$done" == skipped* ]] || problem "the app says: $done"
        LAST_PID=$(sed -n 's/^pid //p' "$results")
        if [[ ",$plan" =~ ,(dies|exits)$ ]]; then
            for i in 1 2 3 4 5 6; do
                pid=$(pid_of_app)
                [ -n "$pid" ] || break
                sleep "$SETTLE"
            done
            [ -z "$pid" ] || problem "the app is still there"
        fi
        [ $soon = no ] || add_unsaid "$results" "$before"
        check_videos "$name" "$results" "$options"
        if [ "$options" = none ]; then
            [ $VIDEOS = 0 ] || problem "$VIDEOS video that should not be there"
        elif [ $soon = yes ]; then
            if [ $VIDEOS -gt 1 ]; then problem "$VIDEOS videos instead of 1"; else REST=$((1 - VIDEOS)); fi
        elif [[ "$done" == ok* ]]; then
            wanted=$(wanted_videos "$results" "$plan")
            i=$(tr , '\n' <<< "$plan" | grep -c '^storm:')
            [ "$i" = "$(grep -c '^storm: [0-9]* videos$' "$results")" ] || problem "the app has not said how many videos the storm made"
            if [ -n "$wanted" ]; then
                [ $VIDEOS = $((wanted)) ] || problem "$VIDEOS videos instead of $((wanted))"
            elif [ $VIDEOS = 0 ]; then
                problem "no video"
            fi
        fi
        [[ "$done" != ok* || ",$plan," != *,beeps,* ]] || check_sounds "$name" "$results"
        if [[ ! ",$plan" =~ ,(dies|exits)$ ]]; then  # some time after its last word the app must still be there
            sleep "$SETTLE"
            [ "$(pid_of_app)" = "$LAST_PID" ] || problem "the app is gone"
        fi
    fi
    while IFS= read -r i; do problem "$i"; done < <(complaints "$results" "$texts")
    adb logcat -b all -d -v threadtime > "$RESULTS/$name.log" 2> /dev/null
    [ -s "$RESULTS/$name.log" ] || problem "there is no log"
    pid=$(sed -n 's/^pid //p' "$results")
    while IFS= read -r i; do
        if [[ "$i" == "Fatal signal"* && "$plan" == *exits ]] && only_system_crashed "$pid" "$RESULTS/$name.log" "$i"; then
            note=", but a part of the system crashed while the app ended"
        elif [[ "$i" == "Fatal signal 6 "*" (gdr-save)"* && "$plan" == *aborts ]]; then
            aborted=yes
        else
            problem "$(cut -c1-200 <<< "$i")"
        fi
    done < <(
        awk -v pid="$pid" '$3 == pid' "$RESULTS/$name.log" | grep -oE -m 3 '(Fatal signal|FATAL EXCEPTION|JNI DETECTED ERROR).*'
        grep -oE -m 1 "ANR in $APP.*" "$RESULTS/$name.log")
    if [[ "$plan" == *aborts ]] && [ $aborted = no ]; then problem "the app did not crash as it should"; fi
    if [[ "$done" == ok* || $aborted = yes ]]; then
        while IFS= read -r i; do problem "$i"; done < <(unproven "$results" "$RESULTS/$name.log" "$texts")
    fi

    if [ ${#PROBLEMS[@]} -gt 0 ]; then
        FAILED+=("$name")
        printf 'FAIL  %s: %s\n' "$name" "$(printf '%s; ' "${PROBLEMS[@]}" | sed 's/; $//')"
        echo "      everything: $RESULTS/$name.*"
    elif [[ "$done" == skipped* ]]; then
        SKIPPED=$((SKIPPED + 1))
        echo "skip  $name: ${done#skipped }"
    else
        OK=$((OK + 1))
        i=$(most_empty "$name")
        note=$(times_of_frames "$name")$note
        [ "$i" = 0 ] || note=", $i % of the places empty$note"
        echo "ok    $name ($VIDEOS videos, $(($(now) - begun)) s)$note" | sed 's/(1 videos/(1 video/'
    fi
}

# Reads the whole list before the first test, so that a slip of the pen shows up at once.
trimmed() { sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//' <<< "$1"; }
[ -f "$LIST" ] || stop "there is no list $LIST"
KNOWN=" $(sed -nE 's/^ *\{\.name = "([a-z]+)".*/\1/p' "$ROOT/testapp/native/plan.cpp" | paste -sd' ') "  # steps
PERMISSIONS=(-g)
NAMES=() MORE=() PLANS=() CHECKS=() TEXTS=() GROUPS_OF=()  # a line that begins with + or ! belongs to the test before
GROUP=-1
while IFS= read -r LINE || [ -n "$LINE" ]; do
    LINE=$(trimmed "${LINE%$'\r'}")
    case $LINE in
        '' | '#'*) continue ;;
        'permissions denied') PERMISSIONS=(); continue ;;
        '!'*) NAMES+=('!') MORE+=("$(trimmed "${LINE#!}")") PLANS+=('') CHECKS+=('') TEXTS+=('') ;;
        *)
            IFS='|' read -r NAME EXTRAS PLAN CHECK TEXT MORE_COLUMNS <<< "$LINE"
            NAME=$(trimmed "$NAME") PLAN=$(trimmed "$PLAN") CHECK=$(trimmed "$CHECK")
            [[ "$NAME" =~ ^\+?[A-Za-z0-9_]+$ && "$PLAN" =~ ^[A-Za-z0-9_:,.=-]+$ && -n "$CHECK" && -z "$MORE_COLUMNS" ]] || stop "cannot read this line: $LINE"
            for STEP in ${PLAN//,/ }; do
                [[ "$KNOWN" == *" ${STEP%%:*} "* ]] || stop "there is no step ${STEP%%:*}, in this line: $LINE"
            done
            NAMES+=("$NAME") MORE+=("$(trimmed "$EXTRAS")") PLANS+=("$PLAN") CHECKS+=("$CHECK")
            TEXTS+=("$(trimmed "$TEXT")")
            [[ "$NAME" == +* ]] || GROUP=${#GROUPS_OF[@]}
            ;;
    esac
    [ "$GROUP" -ge 0 ] || stop "cannot read this line: $LINE"
    GROUPS_OF+=("$GROUP")
done < "$LIST"
declare -A CHOSEN=()
for I in "${!NAMES[@]}"; do
    if [ -z "$FILTER" ] || [[ "${NAMES[$I]}" != '!' && "${NAMES[$I]#+}" =~ $FILTER ]]; then CHOSEN[${GROUPS_OF[$I]}]=yes; fi
done
[ ${#NAMES[@]} -gt 0 ] || stop "no test in $LIST"
[ ${#CHOSEN[@]} -gt 0 ] || stop "no test has '$FILTER' in its name"

[ "$(adb get-state 2> /dev/null)" = device ] || stop "$SERIAL does not answer"
if [ -z "${TEST_APP:-}" ]; then
    BUILT=$ROOT/build/testapp
    mkdir -p "$BUILT"
    if ! ubuntu env JOBS="${JOBS:-6}" bash "$(for_ubuntu "$ROOT")/testapp/build.sh" "$(for_ubuntu "$BUILT")" > "$BUILT/log.txt" 2>&1; then
        tail -n 20 "$BUILT/log.txt"
        stop "the test app does not build"
    fi
    TEST_APP=$BUILT/gdr-test.apk
fi
mkdir -p "$RESULTS"
rm -f "${RESULTS:?}"/*.txt "${RESULTS:?}"/*.log "${RESULTS:?}"/*.mp4
# Anew, so that nothing is left of the last time: no permission, no file.
adb uninstall "$APP" > /dev/null 2>&1
INSTALLED=$(ADB_LIMIT=$((ADB_LIMIT * 5)) adb install "${PERMISSIONS[@]}" "$(for_adb "$TEST_APP")" 2>&1)
[[ "$INSTALLED" == *Success* ]] || stop "cannot install the test app: $(tail -n 1 <<< "$INSTALLED")"
adb logcat -G 16M > /dev/null 2>&1  # room for a long test

OK=0
SKIPPED=0
FAILED=()
for I in "${!NAMES[@]}"; do
    [ -n "${CHOSEN[${GROUPS_OF[$I]}]:-}" ] || continue
    if [ "${NAMES[$I]}" = '!' ]; then
        # shellcheck disable=SC2086  # separate words
        adb ${MORE[$I]}
        CODE=$?
        if [ $CODE != 0 ]; then
            echo "FAIL  ${MORE[$I]}: exit code $CODE"
            FAILED+=("!")
        fi
    else
        run "${NAMES[$I]}" "${MORE[$I]}" "${PLANS[$I]}" "${CHECKS[$I]}" "${TEXTS[$I]}"
    fi
done
[ $FONT_CHANGED = no ] || adb shell settings put $FONT_WEIGHT 0
[ $((OK + ${#FAILED[@]})) -gt 0 ] || echo "no test was run"
echo "$OK ok, $SKIPPED skipped, ${#FAILED[@]} failed${FAILED[*]:+: ${FAILED[*]}}"
[ $OK -gt 0 ] && [ ${#FAILED[@]} = 0 ]
