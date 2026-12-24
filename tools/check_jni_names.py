"""Checks every Java name in our C++ sources against Android's own list of what each version has.
A name looks like "android/net/Uri.parse(Ljava/lang/String;)Landroid/net/Uri;" and stands whole in one line. When it is newer than
Android 8.0 (API 26), the same line has to say so, as in // API 29. Then nobody forgets to ask for the version before the call.
The list does not say which names are static, nor the type of a field. The tests with the stand-ins for Android's classes do.
usage: check_jni_names.py <api-versions.xml of the SDK> <source folder>..."""
import os
import re
import sys
import xml.etree.ElementTree as ET

OLDEST = 26  # the first version we record on
NOT_ANDROIDS = ("com/customRobTop/", "org/fmod/", "com/capablecreations/gdrtest/")  # the launcher's, and those of our test app
# Not public, but not blocked in any version so far. Only the last of three ways to a Context.
HIDDEN = "android/app/ActivityThread.currentApplication()Landroid/app/Application;"
NAME = re.compile(r'"((?:[\w$]+/)+[\w$]+)\.([\w$<>]+)([^"]*)"')


def read_classes(path):
    """For every class: when it came, when it went, its members with the same, and what it is made from."""
    def span(element):
        since, removed = element.get("since"), element.get("removed")
        return int(since.split(".")[0]) if since else 1, int(removed) if removed else None

    classes = {}
    for found in ET.parse(path).getroot().iter("class"):
        members = {member.get("name"): span(member) for kind in ("method", "field") for member in found.findall(kind)}
        above = [parent.get("name") for kind in ("extends", "implements") for parent in found.findall(kind)]
        classes[found.get("name")] = (span(found), members, above)
    return classes


def look_up(classes, owner, member):
    """Since when the class has this member, its own or from above, and when it went. Nothing when there is none."""
    if owner not in classes:
        return None
    (since, removed), members, above = classes[owner]
    if member in members:
        found = [members[member]]
    else:
        found = sorted(filter(None, (look_up(classes, parent, member) for parent in above)), key=lambda span: span[0])
    if not found:
        return None
    return max(since, found[0][0]), removed or found[0][1]


def problem(classes, owner, name, rest, line):
    """What is wrong with one name, or nothing."""
    if not re.match(r"\([^()]*\)\S+$|:\S+$", rest):
        return "has no signature"
    if owner.startswith(NOT_ANDROIDS) or f"{owner}.{name}{rest}" == HIDDEN:
        return None
    span = look_up(classes, owner, name + rest if rest[0] == "(" else name)
    if not span:
        return "does not exist"
    if span[1]:
        return f"is gone since API {span[1]}"
    if span[0] > OLDEST and not re.search(rf"// API {span[0]}\b", line):
        return f"needs the comment // API {span[0]}"
    return None


def main():
    classes = read_classes(sys.argv[1])
    folders = sys.argv[2:]
    for folder in folders:
        if not os.path.isdir(folder):
            sys.exit(f"0 names good, there is no folder {folder}")
    paths = sorted(os.path.join(here, name) for folder in folders for here, _, names in os.walk(folder)
                   for name in names if name.endswith((".cpp", ".hpp")))
    good = bad = 0
    for path in paths:
        with open(path, encoding="utf-8") as file:
            lines = file.read().split("\n")
        for number, line in enumerate(lines, 1):
            if line.startswith("#include"):
                continue
            for owner, name, rest in NAME.findall(line):
                wrong = problem(classes, owner, name, rest, line)
                if wrong:
                    bad += 1
                    print(f"{path}:{number}: {owner}.{name}{rest} {wrong}")
                else:
                    good += 1
    print(f"{good} names good, {bad} bad")
    return 1 if bad or not good else 0


sys.exit(main())
