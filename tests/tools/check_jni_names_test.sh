#!/bin/bash
# tools/check_jni_names.py has to find a name that Android does not have, or not in every version that we run on.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
API=/opt/android/sdk/platforms/android-35/data/api-versions.xml
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

check() { python3 -I "$ROOT/tools/check_jni_names.py" "$API" "$WORK/src" "$@"; }
# <what> <exit code> <text in the output> <the third line of a source file>
line() {
    mkdir -p "$WORK/src/sub"
    printf 'one\ntwo\n%s\n' "$4" > "$WORK/src/sub/a.cpp"
    expect "$1" "$2" "$3" check
}
bad() { line "$1" 1 "sub/a.cpp:3: $2" "$3"; }
good() { line "$1" 0 "1 names good" "$2"; }

good "a method" 'call(uri, "android/net/Uri.toString()Ljava/lang/String;")'
good "a constructor" '"android/content/ContentValues.<init>()V"'
good "a field" '"android/os/Build$VERSION.SDK_INT:I"'
good "from the class above" '"android/app/Activity.getContentResolver()Landroid/content/ContentResolver;"'
good "the hidden one we need" '"android/app/ActivityThread.currentApplication()Landroid/app/Application;"'
good "of the launcher" '"com/customRobTop/BaseRobTopActivity.me:Ljava/lang/ref/WeakReference;"'
good "of the test app" '"com/capablecreations/gdrtest/TestActivity.ask(Ljava/lang/String;)V"'
good "newer, and the line says so" '"android/media/MediaCodecInfo.isAlias()Z"  // API 29'
line "two in one line" 0 "2 names good" '"java/lang/Number.intValue()I" "java/lang/Object.toString()Ljava/lang/String;"'

bad "a wrong signature" "android/net/Uri.parse(I)Landroid/net/Uri; does not exist" '"android/net/Uri.parse(I)Landroid/net/Uri;"'
bad "a wrong class" "android/net/Url.x()V does not exist" '"android/net/Url.x()V"'
bad "a wrong field" "android/os/Build\$VERSION.SDK_NUMBER:I does not exist" '"android/os/Build$VERSION.SDK_NUMBER:I"'
bad "a wrong name in plain Java" "java/lang/Number.intvalue()I does not exist" '"java/lang/Number.intvalue()I"'
bad "newer, and the line does not say so" "android/media/MediaCodecInfo.isAlias()Z needs the comment // API 29" \
    '"android/media/MediaCodecInfo.isAlias()Z"'
bad "newer, and the line says something else" "android/media/MediaCodecInfo.isAlias()Z needs the comment // API 29" '"android/media/MediaCodecInfo.isAlias()Z"  // API 30'
GONE="android/app/Notification.setLatestEventInfo(Landroid/content/Context;Ljava/lang/CharSequence;Ljava/lang/CharSequence;Landroid/app/PendingIntent;)V"
bad "gone in a later version" "$GONE is gone since API 23" "\"$GONE\""
bad "a name without a signature" "android/net/Uri.parse has no signature" '"android/net/Uri.parse"'
bad "a name that goes on in the next line" "android/net/Uri.parse( has no signature" '"android/net/Uri.parse("'

mkdir -p "$WORK/other"
echo '"android/net/Url.x()V"' > "$WORK/other/b.cpp"
good "a good folder" '"android/content/ContentValues.<init>()V"'
expect "and a second one" 1 "other/b.cpp:1: android/net/Url.x()V does not exist" check "$WORK/other"
expect "a folder that is not there" 1 "there is no folder $WORK/none" check "$WORK/none"

line "no names at all" 1 "0 names good" '#include "core/log.hpp"'
rm -r "$WORK/src"
expect "no sources at all" 1 "0 names good" check
summary
