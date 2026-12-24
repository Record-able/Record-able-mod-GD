#!/bin/bash
# tools/check_package.py has to miss every single file of the package, and each of our pictures in every sprite sheet.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

cat > "$WORK/pack.py" << 'EOF'
import plistlib, sys, zipfile
ID = "capablecreations.gd-record-able"
SHEETS = [f"resources/{ID}/RecordSheet{size}" for size in ("", "-hd", "-uhd")]
pictures = {sheet: ["rec-dot.png", "rec-stop.png"] for sheet in SHEETS}
names = [".geode_cache", "mod.json", "logo.png", "about.md", "changelog.md", f"{ID}.android64.so", f"{ID}.android32.so"]
names += [sheet + ending for sheet in SHEETS for ending in (".png", ".plist")]
exec(sys.argv[2])
with zipfile.ZipFile(sys.argv[1], "w") as package:
    for name in names:
        sheet = name.removesuffix(".plist")
        frames = {f"{ID}/{picture}": {} for picture in pictures.get(sheet, [])}
        package.writestr(name, plistlib.dumps({"frames": frames}) if name.endswith(".plist") else b"x")
EOF
# <Python that changes names or pictures>: checks a package with that change
with() { python3 -I "$WORK/pack.py" "$WORK/our.geode" "$1" && python3 -I "$ROOT/tools/check_package.py" "$WORK/our.geode"; }

ID=capablecreations.gd-record-able
expect "as it has to be" 0 "ok: 13 files" with 'pass'
for name in mod.json logo.png about.md changelog.md $ID.android64.so $ID.android32.so resources/$ID/RecordSheet{,-hd,-uhd}.{png,plist}; do
    expect "without $name" 1 "the package lacks $name" with "names.remove('$name')"
done
expect "without any sheet" 1 "the package lacks resources/$ID/RecordSheet-uhd.plist" with 'del names[7:]'
expect "something else in it" 1 "nobody expects: notes.txt" with 'names.append("notes.txt")'
for size in "" -hd -uhd; do
    expect "a sheet without the dot" 1 "RecordSheet$size.plist has no rec-dot.png" with "pictures['resources/$ID/RecordSheet$size'].pop(0)"
    expect "a sheet without the square" 1 "RecordSheet$size.plist has no rec-stop.png" with "pictures['resources/$ID/RecordSheet$size'].pop()"
done
echo "no package" > "$WORK/text"
expect "not a package" 1 "text: " python3 -I "$ROOT/tools/check_package.py" "$WORK/text"
summary
