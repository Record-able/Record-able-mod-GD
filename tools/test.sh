#!/bin/bash
# Builds and runs everything that can be tested on Ubuntu, without a phone and without the game.
# Usage: test.sh [part of a program's name]      without it: every program, and the checks of our texts and of mod.json
# It compiles 6 files at once, or as many as the environment variable JOBS says: JOBS=2 test.sh
# Prints one line per program. The last line is ALL GOOD, or FAILED and what, and then the exit code is 1.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FILTER=${1:-}
BUILD=/root/build/$(basename "$ROOT")-tests  # on Ubuntu's own disk, /mnt/c is slow
COPY=$BUILD/source                           # what is built, see copy_tree.sh
JOBS=${JOBS:-6}
LIMIT=120                                    # seconds for one program, unless its CTest entry has a TIMEOUT of its own
SCRIPT_LIMIT=300                             # for one script. Only against hanging: a busy PC makes them several times slower
# After a crash the checkers' own reports say more than doctest's crash handler, which can also hang inside them.
export ASAN_OPTIONS=allow_user_segv_handler=0 TSAN_OPTIONS=allow_user_segv_handler=0

# Every program is built and run in each of these ways: a compiler, and what it watches for.
WAYS=(clang address thread)
declare -A HOW=([clang]="clang++" [address]="g++ address,undefined" [thread]="g++ thread")

declare -A PROGRAMS=([clang]="" [address]="" [thread]="")  # their names, for each way
declare -A DOCTEST=()                                      # for each way, the programs that gdr_add_test made
declare -A NOT_BUILT=()                                    # <way>/<name>
FOUND=no                                                   # whether anything has the filter in its name
FAILED=()                                                  # the names of what went wrong
FINISHED=no

finish() {
    [ $FINISHED = yes ] || FAILED+=("test.sh itself: it stopped before the end")
    if [ ${#FAILED[@]} = 0 ]; then
        echo "ALL GOOD"
        exit 0
    fi
    echo "FAILED: $(printf '%s\n' "${FAILED[@]}" | sort -u | paste -sd, | sed 's/,/, /g')"
    exit 1
}
trap finish EXIT

wanted() { [[ $1 == *"$FILTER"* ]] && FOUND=yes; }

good() { printf '%-28s %-22s %s\n' "$1" "$2" "${3:-}"; }

problem() {  # <name> <what is wrong> [file with the output]
    printf '%-28s FAILED %s\n' "$1" "$2"
    FAILED+=("$1")
    [ $# = 3 ] || return
    if [ "$(wc -l < "$3")" -le 40 ]; then cat "$3"; else head -25 "$3"; echo "..."; tail -14 "$3"; fi | sed "s|$COPY/|$ROOT/|g" | cut -c1-240 | sed 's/^/    | /'
    echo "    everything: $3"
}

# <name> <command>...: something that is ready to run. The last line it prints says what it has looked at.
run_script() {
    local name=$1 log=$BUILD/$1.log code
    shift
    wanted "$name" || return 0
    timeout $SCRIPT_LIMIT "$@" > "$log" 2>&1
    code=$?
    case $code in
        0) good "$name" "$(tail -n 1 "$log")" ;;
        124) problem "$name" "to end within $SCRIPT_LIMIT s" "$log" ;;
        *) problem "$name" "with exit code $code" "$log" ;;
    esac
}

# <way> <log> <target>...: the log gets what the compiler says, without the commands and the progress, which only hide it.
build() {
    local way=$1 log=$2 code
    shift 2
    cmake --build "$BUILD/$way" -j $JOBS --target "$@" -- -k 0 > "$log.ninja" 2>&1
    code=$?
    grep -vE '^(\[[0-9]+/[0-9]+\]|FAILED: |: && |/usr/bin/[a-z+]+ |ninja: build stopped)' "$log.ninja" > "$log"
    return $code
}

# <way> <name> <log>: runs a program through CTest. The log gets what the program itself wrote. Says what went wrong, or nothing.
run() {
    local code word
    ctest --test-dir "$BUILD/$1" -R "^$2\$" --no-tests=error --timeout $LIMIT -V > "$3.ctest" 2>&1
    code=$?
    # CTest puts a number before each line of the program, and a few lines of its own on top.
    sed -nE 's/^[0-9]+: //p' "$3.ctest" |
        grep -vE '^(Test command|Working Directory|Environment variables|Test timeout computed to be):' > "$3"
    # A sanitizer's report counts even when the program ends well: it can come from a child process that nobody asks.
    if grep -qE 'runtime error: |(FATAL|ERROR|WARNING): [A-Za-z]+Sanitizer' "$3"; then
        echo "a sanitizer found something"
    elif [ $code != 0 ]; then
        # CTest's result line, as in: 1/1 Test #1: log_test ......***Exception: SegFault  0.15 sec
        word=$(sed -nE 's/^ *[0-9]+\/[0-9]+ Test +#[0-9]+: [A-Za-z0-9_]+ \.*(.*[^ :]):? +[0-9.]+ sec.*/\1/p' "$3.ctest" | sed 's/\*\*\*/ /; s/^ *//')
        [ "$word" = Failed ] && echo "a check failed" || echo "${word:-it did not run}"
    elif [[ " ${DOCTEST[$1]} " == *" $2 "* ]] || grep -q '^\[doctest\]' "$3"; then
        # Only the summary shows that it came to its end. After _exit(0) not even a failed check is in the log.
        grep -qE '^\[doctest\] test cases: +[1-9]' "$3" || echo "it ended early, or without having run a test case"
    elif ! grep -q '[^[:space:]]' "$3"; then
        echo "it ended without a word about what it has looked at"
    fi
}

# <log>: how many test cases ran, or the last line of a program that does not use doctest
looked_at() {
    local cases
    cases=$(sed -nE 's/^\[doctest\] test cases: +([0-9]+) .* ([0-9]+) skipped.*/\1 cases, \2 skipped/p' "$1")
    cases=${cases/#1 cases/1 case}
    if [ -n "$cases" ]; then echo "${cases/%, 0 skipped/}"; else tail -n 1 "$1"; fi
}

# <name>: a program of tests/CMakeLists.txt, in every way it was built.
run_program() {
    local name=$1 way log why seen="" ways="" failed=no
    for way in "${WAYS[@]}"; do
        [[ " ${PROGRAMS[$way]} " == *" $name "* ]] || continue
        log=$BUILD/$way/$name.log
        if [ -n "${NOT_BUILT[$way/$name]:-}" ]; then why="it does not build"; else why=$(run "$way" "$name" "$log"); fi
        if [ -n "$why" ]; then
            problem "$name" "with ${HOW[$way]}: $why" "$log"
            failed=yes
        fi
        ways+="${ways:+ + }${HOW[$way]}"
        seen=$(looked_at "$log")
    done
    [ $failed = yes ] || good "$name" "$seen" "$ways"
}

mkdir -p "$BUILD"
run_script check_text python3 -I "$ROOT/tools/check_text.py"
run_script check_mod_json python3 -I "$ROOT/tools/check_mod_json.py" "$ROOT/mod.json" "$ROOT/src"
run_script check_hooks python3 -I "$ROOT/tools/check_hooks.py" "$ROOT/src"
for file in "$ROOT"/tests/*_test.sh "$ROOT"/tests/tools/*_test.sh; do
    [ ! -f "$file" ] || run_script "$(basename "$file" .sh)" bash "$file"
done

bash "$ROOT/tools/copy_tree.sh" "$ROOT" "$COPY" || exit 1  # old code must not run
for way in "${WAYS[@]}"; do
    read -r compiler sanitize <<< "${HOW[$way]}"
    dir=$BUILD/$way
    mkdir -p "$dir"
    rm -f "$dir/CTestTestfile.cmake"  # the list of programs, which CMake writes anew
    if ! CXX=$compiler cmake -S "$COPY/tests" -B "$dir" -G Ninja -DGDR_SANITIZE="$sanitize" > "$dir/configure.log" 2>&1; then
        problem "tests/CMakeLists.txt" "with ${HOW[$way]}: CMake stops" "$dir/configure.log"
        continue
    fi
    names=$(ctest --test-dir "$dir" -N 2> /dev/null | sed -nE 's/^ *Test +#[0-9]+: //p')
    DOCTEST[$way]=$(ctest --test-dir "$dir" -N -L '^doctest$' 2> /dev/null | sed -nE 's/^ *Test +#[0-9]+: //p' | paste -sd' ')
    [ -n "$names" ] || problem "tests/CMakeLists.txt" "with ${HOW[$way]}: CTest knows no programs"
    # Ninja is content with a name when there is any file called that, so an old program without a target would run and pass.
    targets=$(ninja -C "$dir" -t targets all | sed -nE 's/^([A-Za-z0-9_]+): .*/\1/p')
    for name in $names; do
        wanted "$name" || continue
        if grep -qxF "$name" <<< "$targets"; then PROGRAMS[$way]+=" $name"
        else problem "$name" "with ${HOW[$way]}: there is no target of this name to build it"; fi
    done
    [ -n "${PROGRAMS[$way]}" ] || continue
    if ! build "$way" "$dir/shared.log" gdr_core gdr_test_main; then  # otherwise every program would say the same
        problem "src/core and tests/main.cpp" "with ${HOW[$way]}: they do not build" "$dir/shared.log"
        PROGRAMS[$way]=""
        continue
    fi
    # shellcheck disable=SC2086  # the names are separate words
    build "$way" "$dir/build.log" ${PROGRAMS[$way]} && continue
    # Something does not build. What does must still run, and an old program must not run in place of a new one.
    for name in ${PROGRAMS[$way]}; do
        build "$way" "$dir/$name.log" "$name" || NOT_BUILT[$way/$name]=yes
    done
done
# shellcheck disable=SC2068
for name in $(printf '%s\n' ${PROGRAMS[@]} | sort -u); do run_program "$name"; done

[ $FOUND = yes ] || FAILED+=("nothing has '$FILTER' in its name")
FINISHED=yes
