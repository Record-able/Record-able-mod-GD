#!/bin/bash
# tools/check_text.py has to find what is planted here beside a copy of a source file, and name the file and the line.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
TREE=$(mktemp -d)
trap 'rm -rf "$TREE"' EXIT
mkdir -p "$TREE/src/core"
cp "$ROOT/src/core/log.cpp" "$TREE/src/core/"

check() { python3 -I "$ROOT/tools/check_text.py" "$TREE"; }
# <file> <text>: a new file with the text as its third line. \x stands for a byte, so that no dash has to be in this script.
plant() { mkdir -p "$(dirname "$TREE/$1")" && printf 'one\ntwo\n%b\nlast\n' "$2" > "$TREE/$1"; }
refused() { plant "$1" "$2"; expect "refused in $1: $2" 1 "$1:3: " check; rm "$TREE/$1"; }
allowed() { plant "$1" "$2"; expect "allowed in $1: $2" 0 "ok: " check; rm "$TREE/$1"; }

expect "the copy as it is" 0 "ok: " check

line=$(($(wc -l < "$TREE/src/core/log.cpp") + 1))
echo 'void countDown(int i) { while (i > 0) i--; }' >> "$TREE/src/core/log.cpp"
expect "a decrement operator in a source file" 1 "src/core/log.cpp:$line: " check
cp "$ROOT/src/core/log.cpp" "$TREE/src/core/log.cpp"

# Every kind of dash, every ending, every folder.
refused src/a.hpp '// \xe2\x80\x90'
refused src/game/a.cpp '// \xe2\x80\x91'
refused testapp/java/dev/A.java '// \xe2\x80\x92'
refused docs/a.txt '\xe2\x80\x93'
refused docs/superpowers/plans/a.md '\xe2\x80\x94'
refused tests/media/a.json '"\xe2\x80\x95"'
refused changelog.md '\xe2\x88\x92'
refused tools/a.txt 'add_custom_command(-- x)'
refused CMakeLists.txt '# ----'
refused tests/a.java 'for (int i = 9; i > 0; --i) {}'
refused tests/a.json '{"a": "b -- c"}'

# C++: a string may begin with a flag, for the JVM of the tests. Only there, and only with one.
allowed src/a.cpp 'option = "--add-opens=java.base/java.io=ALL-UNNAMED";  // for the tests'
allowed src/a.hpp 'char c = \x27"\x27; f(R"(a "quoted" text)", "\\"", "--fast", 1\x27000);'
refused src/a.cpp 'f("x --fast");'
refused src/a.cpp 'f("--fast --slow");'
refused src/a.cpp 'f("--fast--slow");'
refused src/a.cpp 'f("-- fast");'
refused src/a.cpp 'f("---fast");'
refused src/a.cpp 'f("--");'
refused src/a.cpp 'f("--1");'
refused src/a.cpp 'f("a"--b);'
refused src/a.cpp 'f("a", \x27"\x27, b--, "c");'
refused src/a.cpp '// start it with "--fast"'
refused src/a.cpp '/* start it with "--fast" */'
refused src/a.cpp 'f(R"(a "--fast" b)");'
refused src/a.cpp '"--fast"; i--;'
refused tests/a.java 'f("--fast");'
refused tests/a.json '"--fast"'
refused CMakeLists.txt 'f("--fast")'

# Markdown: flags may stand in code, and nowhere else.
refused docs/a.md 'Run it with --fast.'
refused docs/a.md 'Run `x --fast` -- twice.'
refused docs/a.md 'A long dash is no flag: `a \xe2\x80\x94 b`'
allowed docs/a.md 'Run it with `--fast`, or with ``x `y` --slow`` or `a flag on\nthe next line, --fast`.'
allowed docs/a.md '```bash\nx --fast\n```\nEnd.'
allowed docs/a.md '- a list\n   ~~~~\n   x --fast\n   ~~~\n   y --slow\n   ~~~~\n'
refused docs/a.md 'Before --the block.\n```\nx --fast\n```'
plant docs/a.md '```\nx --fast\n```\nAfter --the block.'
expect "text after a code block" 1 "docs/a.md:6: " check
plant docs/a.md '```\nx --fast'
expect "a code block without an end would hide the rest of the file" 1 "docs/a.md:3: " check
rm "$TREE/docs/a.md"

# The lists of device tests hold flags for adb and for the checker.
allowed tools/device_tests.txt 'basic | --ei width 960 | start,wait:3 | --size 960x540 --most-empty 0.6'
allowed tools/device_tests_a8.txt 'basic | | encoders | --matrix 601'
refused tools/device_tests.txt '# without --size'
refused tools/device_tests.txt 'basic | | encoders | -- none'
refused tools/device_tests.txt 'basic | | encoders | --fast--slow'
refused tools/device_tests.txt 'basic | | encoders-- | none'
refused tools/device_tests.txt 'basic | --size \xe2\x80\x94'
refused tools/other.txt 'basic | --size 1'
refused docs/device_tests.txt 'basic | --size 1'

# What is not ours to check.
allowed docs/superpowers/plans/2026-12-22-android/parts/a.txt '--'
allowed probe/a.cpp 'i--;'
allowed build/a.txt '--'
allowed tools/a.py 'x = "--fast"'

plant docs/a.txt '\xff\xfe'
expect "a file that is not UTF-8" 1 "docs/a.txt: " check
rm "$TREE/docs/a.txt"
plant docs/a.txt '--'
plant src/b.hpp '--'
expect "two files, the first" 1 "src/b.hpp:3: " check
expect "two files, the second" 1 "docs/a.txt:3: " check
expect "a folder without anything of ours" 1 "nothing to check" python3 -I "$ROOT/tools/check_text.py" "$TREE/probe"
summary
