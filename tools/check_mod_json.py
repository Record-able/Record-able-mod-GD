"""Checks a mod.json against what Geode 6.1.0's own parser accepts (read in ModMetadataImpl.cpp and SettingV3.cpp).
The Geode CLI packs a setting with a typing mistake without a word, and in the game that setting is simply missing.
The same goes for a sprite sheet without files. With a source folder it also checks that every setting the code asks for exists.
usage: check_mod_json.py <mod.json> [<source folder>]"""
import glob
import json
import os
import re
import sys

GEODE = "6.1.0"
GAME = "2.2091"
PLATFORMS = {"win", "mac", "android", "ios"}
TOP = {"geode", "gd", "id", "version", "name", "developer", "developers", "description", "repository", "early-load",
       "requires-patching", "api", "load-priority", "dependencies", "incompatibilities", "settings", "resources",
       "issues", "links", "tags"}
LABEL = {"type", "platforms", "name", "description"}
VALUE = LABEL | {"requires-restart", "enable-if", "enable-if-description", "default"}
KINDS = {
    "title": LABEL,
    "info": LABEL | {"color"},
    "button": VALUE - {"default"} | {"buttons"},
    "bool": VALUE,
    "int": VALUE | {"min", "max", "control"},
    "float": VALUE | {"min", "max", "control"},
    "string": VALUE | {"match", "filter", "one-of"},
    "file": VALUE | {"control"},
    "folder": VALUE,
    "rgb": VALUE,
    "color": VALUE,
    "rgba": VALUE,
    "keybind": VALUE | {"category", "migrate-from", "priority", "allow-in-text-inputs"},
}
NUMBER_CONTROL = {"arrows", "big-arrows", "arrow-step", "big-arrow-step", "slider", "slider-step", "input"}
RESOURCES = {"libraries", "files", "folders", "spritesheets", "sprites", "fonts"}  # ModResources in mod_file.rs of the CLI 4.0.2
OUR_ID = "capablecreations.gd-record-able"
OUR_SHEET = "RecordSheet"  # the pictures of the record buttons
KEY_NAMES = {"OEMMinus"}  # looked up in Geode's Keyboard.cpp. A name that it does not know leaves the setting empty


def plain(text):
    """The game's fonts have only ASCII, and we do not use dashes as punctuation."""
    return all(32 <= ord(c) < 127 for c in text) and "--" not in text and " - " not in text


def fits(kind, setting, value):
    if kind == "bool":
        return isinstance(value, bool)
    if kind in ("int", "float"):
        number = isinstance(value, int if kind == "int" else (int, float)) and not isinstance(value, bool)
        return number and setting.get("min", value) <= value <= setting.get("max", value)
    if kind == "string":
        return isinstance(value, str) and value in setting.get("one-of", [value])
    if kind == "keybind":
        return value in KEY_NAMES
    return True


def setting_problems(setting, platforms):
    kind = setting.get("type")
    if kind not in KINDS:
        yield f"unknown type: {kind}" if kind else "no type"
        return
    for key in sorted(set(setting) - KINDS[kind]):
        yield f"unknown key: {key}"
    if "default" in KINDS[kind]:
        default = setting.get("default")
        if default is None:
            yield "no default"
        elif isinstance(default, dict):
            for platform in sorted(platforms - set(default)):
                yield f"no default for {platform}"
        values = list(default.values()) if isinstance(default, dict) else [default] if default is not None else []
        if not all(fits(kind, setting, value) for value in values):
            yield "the default does not fit"
    if kind in ("int", "float"):
        for key in sorted(set(setting.get("control", {})) - NUMBER_CONTROL):
            yield f"unknown control: {key}"
    if kind == "button" and not setting.get("buttons"):
        yield "no buttons"
    if not all(plain(setting.get(key, "")) for key in ("name", "description")):
        yield "the text is not plain"


def resource_problems(resources, folder):
    for key in sorted(set(resources) - RESOURCES):
        yield f"unknown key: {key}"
    for name, patterns in resources.get("spritesheets", {}).items():
        if not patterns:
            yield f"{name}: no pictures"
        for pattern in patterns:
            if not glob.glob(pattern, root_dir=folder, recursive=True):
                yield f"{name}: no file fits {pattern}"


def problems(mod, code, folder):
    for key in sorted(set(mod) - TOP):
        yield f"at the top: unknown key: {key}"
    if mod.get("geode") != GEODE:
        yield f"geode has to be {GEODE}, the version of the SDK"
    game = mod.get("gd")
    if not isinstance(game, dict) or not game or not set(game) <= PLATFORMS or set(game.values()) != {GAME}:
        yield f"gd has to name {GAME} for platforms out of {', '.join(sorted(PLATFORMS))}"
        game = {}
    if not re.fullmatch(r"[a-z0-9_-]+\.[a-z0-9_-]+", mod.get("id", "")) or len(mod["id"]) > 64:
        yield "the id has to be two parts of a to z, 0 to 9, _ and - with one dot between them, 64 characters at most"
    if not re.fullmatch(r"v\d+\.\d+\.\d+", mod.get("version", "")):
        yield "the version has to look like v0.1.0"
    for key in ("name", "description"):
        if not plain(mod.get(key, "")):
            yield f"the {key} is not plain text"
    resources = mod.get("resources", {})
    yield from (f"resources: {what}" for what in resource_problems(resources, folder))
    if mod.get("id") == OUR_ID and OUR_SHEET not in resources.get("spritesheets", {}):
        yield f"resources: no sprite sheet {OUR_SHEET}"
    settings = mod.get("settings", {})
    for name, setting in settings.items():
        yield from (f"{name}: {what}" for what in setting_problems(setting, set(game)))
    for name in sorted(set(re.findall(r'\b\w*Setting\w*(?:<[^()]*>)?\(\s*"([^"]+)"', code)) - set(settings)):
        yield f"the code asks for a setting that does not exist: {name}"


def no_doubles(pairs):
    """json keeps only the last of two equal keys. A setting that was copied and not renamed would be gone."""
    names = [name for name, _ in pairs]
    doubles = {name for name in names if names.count(name) > 1}
    if doubles:
        raise ValueError(f"twice in the same place: {', '.join(sorted(doubles))}")
    return dict(pairs)


def source_code(folder):
    for here, _, names in os.walk(folder):
        for name in names:
            if name.endswith((".cpp", ".hpp")):
                with open(os.path.join(here, name), encoding="utf-8") as file:
                    yield file.read()


def main():
    try:
        with open(sys.argv[1], encoding="utf-8") as file:
            mod = json.load(file, object_pairs_hook=no_doubles)
    except (OSError, ValueError) as error:
        print(f"{sys.argv[1]}: {error}")
        return 1
    code = "\n".join(source_code(sys.argv[2])) if len(sys.argv) > 2 else ""
    found = list(problems(mod, code, os.path.dirname(os.path.abspath(sys.argv[1]))))
    print("\n".join(found) if found else f"ok: {len(mod.get('settings', {}))} settings")
    return 1 if found else 0


sys.exit(main())
