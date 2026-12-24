"""Checks that our finished .geode file holds everything it has to, and nothing else.
The Geode CLI leaves out what it does not find, without a word, and the record buttons would have no picture.
usage: check_package.py <package>"""
import plistlib
import sys
import zipfile

ID = "capablecreations.gd-record-able"
SHEETS = [f"resources/{ID}/RecordSheet{size}" for size in ("", "-hd", "-uhd")]
PICTURES = ("rec-dot.png", "rec-stop.png")
FILES = {f"{ID}.android64.so", f"{ID}.android32.so", "mod.json", "logo.png", "about.md", "changelog.md", ".geode_cache",
         *(sheet + ending for sheet in SHEETS for ending in (".png", ".plist"))}


def problems(package):
    names = {name for name in package.namelist() if not name.endswith("/")}
    yield from (f"the package lacks {name}" for name in sorted(FILES - names))
    yield from (f"the package holds what nobody expects: {name}" for name in sorted(names - FILES))
    for sheet in SHEETS:
        if f"{sheet}.plist" in names:
            frames = plistlib.loads(package.read(f"{sheet}.plist")).get("frames", {})
            yield from (f"{sheet}.plist has no {picture}" for picture in PICTURES if f"{ID}/{picture}" not in frames)


def main():
    try:
        with zipfile.ZipFile(sys.argv[1]) as package:
            found = list(problems(package))
    except (OSError, zipfile.BadZipFile, plistlib.InvalidFileException) as error:
        found = [f"{sys.argv[1]}: {error}"]
    print("\n".join(found) if found else f"ok: {len(FILES)} files")
    return 1 if found else 0


sys.exit(main())
