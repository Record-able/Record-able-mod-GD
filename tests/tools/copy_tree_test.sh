#!/bin/bash
# tools/copy_tree.sh has to give a file a new time exactly when there is something else in it, whatever its time was before.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
FROM=$WORK/from
TO=$WORK/deep/down/to
mkdir -p "$FROM/src/build" "$FROM/build" "$FROM/docs" "$FROM/.git"
echo one > "$FROM/src/a.cpp"
echo two > "$FROM/src/b.cpp"
touch "$FROM/src/build/kept" "$FROM/build/big" "$FROM/docs/text.md" "$FROM/.git/HEAD"

copy() { bash "$ROOT/tools/copy_tree.sh" "$FROM" "$TO"; }
# Copies, and says which files of the copy were written. Before that everything in the copy is made an hour old.
written() {
    find "$TO" -type f -exec touch -d '1 hour ago' {} +
    copy && echo "written: $(cd "$TO" && find . -type f -mmin -30 | sort | paste -sd' ')."
}

expect "the first time" 0 "" copy
expect "what a build needs" 0 "./src/a.cpp ./src/b.cpp ./src/build/kept." eval 'cd "$TO" && echo "$(find . -type f | sort | paste -sd" ")."'
expect "nothing changed" 0 "written: ." written
touch "$FROM/src/a.cpp"
expect "a new time alone" 0 "written: ." written

cp "$FROM/src/a.cpp" "$FROM/a.bak"
echo ONE > "$FROM/src/a.cpp"  # as long as before
expect "a change" 0 "written: ./a.bak ./src/a.cpp." written
touch -d '1 day ago' "$FROM/a.bak"
mv "$FROM/a.bak" "$FROM/src/a.cpp"
expect "the old file put back with mv" 0 "written: ./src/a.cpp." written
expect "its content" 0 "one" cat "$TO/src/a.cpp"
expect "a file that is gone" 1 "No such file" cat "$TO/a.bak"

expect "no such folder" 23 "nothing" bash "$ROOT/tools/copy_tree.sh" "$WORK/nothing" "$TO"
expect "then the copy stays" 0 "one" cat "$TO/src/a.cpp"
summary
