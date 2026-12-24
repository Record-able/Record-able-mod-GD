#!/bin/bash
# tools/check_mod_json.py has to find the mistakes that the Geode CLI packs without a word.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir "$WORK/src" "$WORK/resources"
touch "$WORK/resources/rec-dot.png"
echo 'auto quality = mod->getSettingValue<std::string>("quality");' > "$WORK/src/good.cpp"

cat > "$WORK/change.py" << 'EOF'
import json, sys
mod = json.load(open(sys.argv[1], encoding="utf-8"))
settings = mod["settings"]
exec(sys.argv[2])
json.dump(mod, open(sys.argv[3], "w", encoding="utf-8"))
EOF
# <Python that changes mod or settings>: checks our mod.json with that change
with() {
    python3 -I "$WORK/change.py" "$ROOT/mod.json" "$1" "$WORK/mod.json" &&
        python3 -I "$ROOT/tools/check_mod_json.py" "$WORK/mod.json" "$WORK/src"
}
refused() { expect "$2" 1 "$1" with "$2"; }  # <what has to be said> <the change>

expect "as it is" 0 "ok: 11 settings" with 'pass'

refused 'at the top: unknown key: setings' 'mod["setings"] = {}'
refused 'geode has to be 6.1.0' 'mod["geode"] = "6.0.0"'
refused 'gd has to name 2.2091' 'mod["gd"] = {"android": "2.208"}'
refused 'gd has to name 2.2091' 'mod["gd"] = {}'
refused 'gd has to name 2.2091' 'mod["gd"] = {"phone": "2.2091"}'
refused 'the id ' 'mod["id"] = "capable.creations.gd-record-able"'
refused 'the version ' 'mod["version"] = "0.1"'
refused 'the description is not plain text' 'mod["description"] = "Records \u2014 everything"'

refused 'quality: unknown key: defualt' 'settings["quality"]["defualt"] = settings["quality"].pop("default")'
refused 'quality: no default' 'del settings["quality"]["default"]'
refused 'show-badge: unknown type: boool' 'settings["show-badge"]["type"] = "boool"'
refused 'show-badge: no type' 'del settings["show-badge"]["type"]'
refused 'show-badge: the default does not fit' 'settings["show-badge"]["default"] = 1'
refused 'quality: the default does not fit' 'settings["quality"]["default"] = "Good"'
refused 'sound-offset: the default does not fit' 'settings["sound-offset"]["default"] = 501'
refused 'sound-offset: unknown control: slide' 'settings["sound-offset"]["control"]["slide"] = True'
refused 'floating-button: no default for android' 'settings["floating-button"]["default"] = {"win": False}'
refused 'quality: the text is not plain' 'settings["quality"]["description"] = "Good - or better"'
refused 'quality: the text is not plain' 'settings["quality"]["name"] = "Qualit\u00e9"'

refused 'resources: unknown key: spritesheet' 'mod["resources"]["spritesheet"] = mod["resources"].pop("spritesheets")'
refused 'resources: no sprite sheet RecordSheet' 'mod["resources"]["spritesheet"] = mod["resources"].pop("spritesheets")'
refused 'resources: no sprite sheet RecordSheet' 'del mod["resources"]'
refused 'resources: no sprite sheet RecordSheet' 'sheets = mod["resources"]["spritesheets"]; sheets["RecordSheets"] = sheets.pop("RecordSheet")'
refused 'RecordSheet: no file fits resource/*.png' 'mod["resources"]["spritesheets"]["RecordSheet"] = ["resources/*.png", "resource/*.png"]'
refused 'RecordSheet: no pictures' 'mod["resources"]["spritesheets"]["RecordSheet"] = []'
expect "every kind of resource that the CLI knows" 0 "ok: " with 'mod["resources"].update(libraries=[], files=[], folders=[], sprites=[], fonts={})'
expect "another mod needs no pictures" 0 "ok: " with 'mod["id"] = "capablecreations.other"; del mod["resources"]'

printf '{"id": "a.b", "id": "a.c"}' > "$WORK/twice.json"
expect "the same key twice" 1 'twice in the same place: id' python3 -I "$ROOT/tools/check_mod_json.py" "$WORK/twice.json"
printf '{\n"id": "a.b",\n}' > "$WORK/broken.json"
expect "no JSON" 1 'broken.json: ' python3 -I "$ROOT/tools/check_mod_json.py" "$WORK/broken.json"

for ask in 'mod->getSettingValue<std::string>("qualty")' 'listenForSettingChanges<bool>("qualty", changed)' 'mod->getSetting( "qualty" )'; do
    echo "auto it = $ask;" > "$WORK/src/bad.cpp"
    expect "$ask" 1 'the code asks for a setting that does not exist: qualty' with 'pass'
done
expect "code that asks for a setting, and a mod.json without any" 1 'does not exist: quality' with 'del mod["settings"]'
summary
