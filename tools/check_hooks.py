"""Finds hooks in our sources that are not made with $modify.
Only $modify leaves a line in the library that says which function is hooked, and check_symbols.sh needs it to look up how long that
function is. The library does not show that there are others: $modify itself uses Hook::create and Mod::claimHook.
usage: check_hooks.py <source folder>"""
import os
import re
import sys

# Comments count too. That is simple, and it hides nothing.
BY_HAND = re.compile(r"(?:->|\.)\s*hook\s*[(<]|\bMod\s*::\s*hook\b|\bHook\s*::\s*create\b|\bclaimHook\b|\bGEODE_MOD_STATIC_HOOK\b"
                     r"|\btulip\s*::\s*hook\b")


def main():
    files = [os.path.join(here, name) for here, _, names in os.walk(sys.argv[1]) for name in names]
    if not files:
        print(f"nothing to check in {sys.argv[1]}")
        return 1
    found = 0
    for path in sorted(files):
        with open(path, encoding="utf-8", errors="replace") as file:
            code = file.read()
        for match in BY_HAND.finditer(code):
            line = code.count("\n", 0, match.start()) + 1
            print(f"{path}:{line}: a hook made by hand. Use $modify, nothing else lets us check that the function is long enough")
            found += 1
    if not found:
        print(f"ok: {len(files)} files")
    return 1 if found else 0


sys.exit(main())
