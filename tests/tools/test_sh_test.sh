#!/bin/bash
# tools/test.sh must not say ALL GOOD about old code, nor about a program that ended before it could tell what it found.
# It runs here in a small copy of the project, where a test and a core file can be broken.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
WORK=$(mktemp -d)
COPY=$WORK/$(basename "$WORK")  # test.sh names its build folder after this one
trap 'rm -rf "$WORK" "/root/build/$(basename "$COPY")-tests"' EXIT
mkdir -p "$COPY/tests" "$COPY/src/core" "$WORK/bin"
cp -r "$ROOT/tools" "$COPY/"
cp "$ROOT"/tests/{CMakeLists.txt,main.cpp,log_test.cpp,log_threads_test.cpp} "$COPY/tests/"
cp "$ROOT"/src/core/{common.hpp,log.hpp,log.cpp} "$COPY/src/core/"

tests() { bash "$COPY/tools/test.sh" "$1"; }

# A cmake that writes down what it was asked, and then does it.
printf '#!/bin/bash\necho "$*" >> "%s/asked"\nexec "%s" "$@"\n' "$WORK" "$(command -v cmake)" > "$WORK/bin/cmake"
chmod +x "$WORK/bin/cmake"
JOBS=2 PATH=$WORK/bin:$PATH expect "a good test" 0 "ALL GOOD" tests log_test
expect "JOBS from outside" 0 " -j 2 " cat "$WORK/asked"
expect "no other number of jobs" 1 "" grep -E -- '-j ([013-9]|2[0-9])' "$WORK/asked"

# A file that is put back, or comes out of an archive, has an old time. What counts is what is in it.
LOG=$COPY/src/core/log.cpp
cp -p "$LOG" "$WORK/log.cpp"
sed -i 's/sink(level, line);/sink(level, line.substr(1));/' "$LOG"
touch -d '10 minutes ago' "$LOG"
expect "a broken file with an old time" 1 "FAILED: log_test" tests log_test
expect "its message names the file in the project, not the one in the build folder" 1 "$COPY/tests/log_test.cpp" tests log_test
mv "$WORK/log.cpp" "$LOG"
expect "the good file put back with its old time" 0 "ALL GOOD" tests log_test

for leave in '_exit(0)' 'std::quick_exit(0)' 'std::exit(0)'; do
    printf '#include <doctest/doctest.h>\n#include <cstdlib>\n#include <unistd.h>\nTEST_CASE("a") { CHECK(1 == 2); }\nTEST_CASE("b") { %s; }\n' \
        "$leave" > "$COPY/tests/early_test.cpp"
    expect "a failed check, and then $leave" 1 "FAILED: early_test" tests early_test
done

# Programs without doctest say in their last line what they have looked at.
echo 'int main() {}' > "$COPY/tests/quiet.cpp"
printf '#include <cstdio>\nint main() { std::puts("3 files"); }\n' > "$COPY/tests/talks.cpp"
printf '%s\n' 'foreach(name quiet talks)' 'add_executable(${name} ${name}.cpp)' 'add_test(NAME ${name} COMMAND ${name})' 'endforeach()' \
    >> "$COPY/tests/CMakeLists.txt"
expect "a program without doctest that says nothing" 1 "FAILED: quiet" tests quiet
expect "one that says something" 0 "3 files" tests talks
summary
