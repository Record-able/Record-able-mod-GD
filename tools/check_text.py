"""Keeps long dashes and double hyphens out of our code, comments, texts and documents.
The one exception is a command line flag: inside a code span or a code block of an .md file, at the start of a C++ string, and in
the lists of device tests.
Instead of the decrement operator, write i -= 1.
usage: check_text.py [<project folder>]"""
import os
import re
import sys

ENDINGS = (".hpp", ".cpp", ".java", ".json", ".md", ".txt")
FOLDERS = ("src", "tests", "testapp", "tools", "docs")  # and the files beside them. probe and build are not ours to check
OLD_NOTES = "docs/superpowers/plans/2026-12-22-android"  # the plan's notes and prototypes, older than this check
TEST_LIST = re.compile(r"tools/device_tests\w*\.txt")
LONG_DASH = re.compile("[\u2010-\u2015\u2212]")
# What can hold a quotation mark that begins no string: a comment, a raw string, a character, a number like 1'000. Then a string.
CPP_TOKEN = re.compile(r"""//[^\n]*|/\*.*?\*/|\bR"([^()\\\s]*)\(.*?\)\1"|\b\d(?:'?\w)*|'(?:\\.|[^'\\\n])+'|"(?:\\.|[^"\\\n])*\"""", re.DOTALL)


def files(root):
    """What has to be checked, as paths from the project folder."""
    for folder, folders, names in os.walk(root):
        inside = os.path.relpath(folder, root).replace(os.sep, "/")
        if inside == ".":
            inside = ""
            folders[:] = [f for f in folders if f in FOLDERS]
        else:
            inside += "/"
            folders[:] = [f for f in folders if inside + f != OLD_NOTES]
        folders.sort()
        yield from (inside + name for name in sorted(names) if name.endswith(ENDINGS))


def without_code(text):
    """Markdown with its code blanked out. All other text keeps its line. Also gives the line of a code block without an end."""
    lines = text.split("\n")
    fence, begun = None, 0
    for i, line in enumerate(lines):
        if fence is None:
            begin = re.match(r"\s*(`{3,}(?=[^`]*$)|~{3,})", line)
            if begin:
                fence, begun = begin[1], i + 1
                lines[i] = ""
        else:
            lines[i] = ""
            if re.fullmatch(rf"\s*{fence[0]}{{{len(fence)},}}\s*", line):
                fence = None
    # A code span ends with as many ` as it began with. It may go on in the next line, but not over an empty one.
    span = re.compile(r"(?<!`)(`+)(?!`)(?:(?!\n\s*\n).)+?(?<!`)\1(?!`)", re.DOTALL)
    blank = span.sub(lambda found: re.sub(r"[^\n]", " ", found[0]), "\n".join(lines))
    return blank, begun if fence else None


def without_flags(text):
    """C++ in which every string that begins with a flag has lost the two hyphens there. Every line keeps its number."""
    return CPP_TOKEN.sub(lambda found: re.sub('^"--(?=[A-Za-z])', '"', found[0]), text)


def problems(path, text):
    """The line and what is wrong there, for everything in one file."""
    rest, open_block = text, None
    if path.endswith(".md"):
        rest, open_block = without_code(text)
    elif path.endswith((".hpp", ".cpp")):
        rest = without_flags(text)
    elif TEST_LIST.fullmatch(path):
        rest = re.sub(r"^(?!#).*", lambda line: re.sub(r"(?<=\s)--(?=[a-z])", "", line[0]), text, flags=re.MULTILINE)
    if open_block:
        yield open_block, "this code block has no end"
    for number, (line, outside_code) in enumerate(zip(text.split("\n"), rest.split("\n")), 1):
        shown = line.strip()[:100].encode("ascii", "backslashreplace").decode()
        for dash in LONG_DASH.findall(line):
            yield number, f"a long dash, U+{ord(dash):04X}: {shown}"
        if "--" in outside_code:
            yield number, f"two hyphens in a row: {shown}"


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    checked = bad = 0
    for path in files(root):
        checked += 1
        try:
            with open(os.path.join(root, path), encoding="utf-8", newline="") as file:
                text = file.read()
        except UnicodeDecodeError as error:
            bad += 1
            print(f"{path}: not UTF-8, {error.reason} at byte {error.start}")
            continue
        for number, what in problems(path, text):
            bad += 1
            print(f"{path}:{number}: {what}")
    if not checked:
        print(f"nothing to check in {root}")
    elif not bad:
        print(f"ok: {checked} files")
    return 1 if bad or not checked else 0


sys.exit(main())
