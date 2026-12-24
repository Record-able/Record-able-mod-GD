// The way of a finished video into the gallery. Above all: no failure may cost a video.
#include <doctest/doctest.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <ctime>
#include <string>
#include <vector>

#include "android/files.hpp"
#include "android/java.hpp"
#include "services/phone.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

using Way = Published::Way;
using Trouble = Published::Trouble;
using Names = std::vector<std::string>;

const std::string kName = "Stereo Madness 20261222-153012.mp4";
const std::string kNumber1 = "Stereo Madness 20261222-153012 (1).mp4";
const std::string kNumber2 = "Stereo Madness 20261222-153012 (2).mp4";

// A phone that does not let us move anything: there is a file where the Movies folder should be.
void refuseMoves(Phone& phone) {
    phone.set("android.os.Environment.root", phone.root + "/refused");
    openWorkDisk(phone.root + "/refused");
    phone.write(phone.root + "/refused/Movies", "");
}

std::string scanned(Phone& phone) { return phone.get("android.media.MediaScannerConnection.scanned"); }

// A video that was finished so long ago.
void makeOld(const std::string& path, std::int64_t seconds) {
    const timespec then{time(nullptr) - static_cast<time_t>(seconds), 0};
    const timespec times[] = {then, then};
    REQUIRE(utimensat(AT_FDCWD, path.c_str(), times, 0) == 0);
}

}  // namespace

// The answer changes once and for the rest of the program, so this case has to be the first one of this file.
TEST_CASE("gallery: room for a copy is needed on Android 10, and later only when a move has failed") {
    Phone phone(29);
    CHECK(savingNeedsCopy());
    phone.changeSdk(28);  // has no way to copy
    CHECK(!savingNeedsCopy());
    phone.changeSdk(30);
    CHECK(!savingNeedsCopy());
    const auto save = [&](const std::string& name) { return publish(phone.write(phone.work + "/a", "one"), name, phone.kept).way; };
    CHECK(save("one.mp4") == Way::moved);
    CHECK(publish(phone.work + "/none", kName, phone.kept).way == Way::kept);  // says nothing about moving
    CHECK(!savingNeedsCopy());
    refuseMoves(phone);
    CHECK(save("two.mp4") == Way::copied);
    CHECK(savingNeedsCopy());
    phone.changeSdk(28);
    CHECK(!savingNeedsCopy());
}

TEST_CASE("gallery: moves a video, gives it its name and asks for a scan") {
    Phone phone;
    const std::string file = phone.write(phone.work + "/20261222-153012-h0001-p1.mp4.work", "one");
    const Published done = publish(file, kName, phone.kept);
    CHECK(done.way == Way::moved);
    CHECK(done.trouble == Trouble::none);
    CHECK(done.name == kName);
    CHECK(done.path == phone.gallery + kName);
    CHECK(done.why == "");
    CHECK(Phone::content(done.path) == "one");
    CHECK(Phone::names(phone.work).empty());
    CHECK(!Phone::exists(phone.kept));
    CHECK(scanned(phone) == "[" + done.path + " video/mp4]");
    CHECK(phone.storeWords() == "");  // it does not wait until other apps can see it
}

TEST_CASE("gallery: a name that is taken gets a number, and nothing is replaced") {
    Phone phone;
    Names given;
    for (const char* content : {"one", "two", "three"}) {
        given.push_back(publish(phone.write(phone.work + "/a.mp4.work", content), kName, phone.kept).name);
    }
    CHECK(given == Names{kName, kNumber1, kNumber2});
    CHECK(Phone::content(phone.gallery + kName) == "one");
    CHECK(Phone::content(phone.gallery + kNumber1) == "two");
    CHECK(Phone::content(phone.gallery + kNumber2) == "three");
}

TEST_CASE("gallery: a link that leads nowhere is a taken name too") {
    Phone phone;
    openWorkDisk(phone.gallery);
    REQUIRE(symlink("/nowhere", (phone.gallery + kName).c_str()) == 0);
    CHECK(publish(phone.write(phone.work + "/a", "one"), kName, phone.kept).name == kNumber1);
}

TEST_CASE("gallery: when all numbers are taken the video is kept") {
    Phone phone(28);
    openWorkDisk(phone.gallery);
    phone.write(phone.gallery + "a.mp4", "");
    for (int i = 1; i <= 99; i += 1) phone.write(phone.gallery + "a (" + std::to_string(i) + ").mp4", "");
    phone.set("android.content.Context.storageGranted", "true");
    const Published done = publish(phone.write(phone.work + "/a", "one"), "a.mp4", phone.kept);
    CHECK(done.way == Way::kept);
    CHECK(done.trouble == Trouble::refused);
    CHECK(done.why == "no free name for a.mp4 in " + phone.root + "/Movies/GD Record-able");
    CHECK(Phone::content(phone.kept + "/a.mp4") == "one");
}

TEST_CASE("gallery: a scan that fails does not matter, the next start asks again") {
    Phone phone;
    phone.set("android.media.MediaScannerConnection.refuse", "true");
    CHECK(publish(phone.write(phone.work + "/a", "one"), kName, phone.kept).way == Way::moved);
    CHECK(phone.heard().contains("! gallery: MediaScannerConnection.scanFile: java.lang.IllegalStateException: no scanner\n"));
}

TEST_CASE("gallery: copies when it cannot move") {
    Phone phone;
    refuseMoves(phone);
    openWorkDisk(phone.gallery);
    phone.write(phone.gallery + kName, "an older one");
    const std::string content(3'000'000, 'x');
    const std::string file = phone.write(phone.work + "/a.mp4.work", content);
    const Published done = publish(file, kName, phone.kept);
    CHECK(done.way == Way::copied);
    CHECK(done.trouble == Trouble::none);
    CHECK(done.name == kNumber1);  // the number comes from MediaStore
    CHECK(done.path == "Movies/GD Record-able/" + kNumber1);
    CHECK(done.why.contains("/refused/Movies"));
    CHECK(Phone::content(phone.root + "/" + done.path) == content);
    CHECK(Phone::content(phone.gallery + kName) == "an older one");
    CHECK(Phone::names(phone.work).empty());
    const std::string item = "content://media/external_primary/video/media/1";
    CHECK(phone.storeCalls() == Names{
        "insert content://media/external_primary/video/media {_display_name=" + kName +
            ", is_pending=1, mime_type=video/mp4, relative_path=Movies/GD Record-able}",
        "open " + item + " w",
        "update " + item + " {is_pending=0}",
        "query " + item + " [_display_name] null null",
        "close cursor",
    });
    CHECK(scanned(phone) == "[]");  // MediaStore does that itself
}

TEST_CASE("gallery: the copy is on the disk before our file goes") {
    Phone phone;
    refuseMoves(phone);
    const std::string file = phone.write(phone.work + "/a", "one");
    flushed();
    CHECK(publish(file, kName, phone.kept).way == Way::copied);
    CHECK(flushed() == Names{phone.gallery + ".pending-1800000000-" + kName});
}

TEST_CASE("gallery: a phone with another disk under Movies copies too") {
    Phone phone;
    const OtherDisk disk(phone.root + "/Movies", "size=8m");
    const Published done = publish(phone.write(phone.work + "/a", "one"), kName, phone.kept);
    CHECK(done.way == Way::copied);
    CHECK(done.why == "moving to " + phone.gallery + kName + ": Invalid cross-device link (18)");
    CHECK(Phone::names(phone.gallery) == Names{kName});
}

TEST_CASE("gallery: a test may forbid to move") {
    Phone phone;
    const Published done = publish(phone.write(phone.work + "/a", "one"), kName, phone.kept, false);
    CHECK(done.way == Way::copied);
    CHECK(done.why == "told not to move");
}

TEST_CASE("gallery: the copy keeps its wanted name when MediaStore does not tell which one it got") {
    Phone phone;
    refuseMoves(phone);
    struct Case {
        const char* fault;
        const char* why;
    };
    for (const auto& [fault, why] : std::vector<Case>{
             {"query", "ContentResolver.query: java.lang.IllegalArgumentException: "},
             {"query null", "ContentResolver.query: nothing came back"},
             {"cursor", "Cursor.moveToFirst: java.lang.IllegalArgumentException: "},
             {"no row", "Cursor.moveToFirst: no row"},
         }) {
        CAPTURE(fault);
        phone.heard();
        phone.failAt(fault);
        const Published done = publish(phone.write(phone.work + "/a", "one"), std::string(fault) + ".mp4", phone.kept);
        CHECK(done.way == Way::copied);
        CHECK(done.name == std::string(fault) + ".mp4");
        CHECK(!Phone::exists(phone.work + "/a"));
        const std::string calls = phone.storeWords();
        CHECK(calls == (std::string(fault).starts_with("query") ? "insert open update query" : "insert open update query close"));
        CHECK(phone.heard().contains(std::string("! gallery: the copy's own name is not known: ") + why));
    }
}

TEST_CASE("gallery: no failure of MediaStore loses a video") {
    Phone phone;
    refuseMoves(phone);
    struct Case {
        const char* fault;
        const char* calls;
        const char* why;
    };
    for (const auto& [fault, calls, why] : std::vector<Case>{
             {"insert", "insert", "ContentResolver.insert: java.lang.IllegalArgumentException: Primary directory insert not allowed"},
             {"insert security", "insert", "ContentResolver.insert: java.lang.SecurityException: no access in insert"},
             {"insert null", "insert", "ContentResolver.insert: nothing came back"},
             {"open", "insert open delete", "ContentResolver.openFileDescriptor: java.lang.IllegalArgumentException: "},
             {"open missing", "insert open delete", "ContentResolver.openFileDescriptor: java.io.FileNotFoundException: No item at "},
             {"open null", "insert open delete", "ContentResolver.openFileDescriptor: nothing came back"},
             {"update", "insert open update delete", "ContentResolver.update: java.lang.IllegalArgumentException: "},
             {"update nothing", "insert open update delete", "ContentResolver.update: 0 rows changed"},
         }) {
        CAPTURE(fault);
        phone.failAt(fault);
        const std::string file = phone.write(phone.work + "/a.mp4.work", fault);
        const Published done = publish(file, "Level 1.mp4", phone.kept);
        CHECK(done.way == Way::kept);
        CHECK(done.trouble == Trouble::refused);
        CHECK(done.path == phone.kept + "/" + done.name);
        CHECK(Phone::content(done.path) == fault);
        CHECK(!Phone::exists(file));
        CHECK(done.why.contains(why));
        CHECK(phone.storeWords() == calls);
        CHECK(Phone::names(phone.gallery).empty());
    }
    CHECK(Phone::names(phone.kept).size() == 8);  // and none replaced another
}

TEST_CASE("gallery: a copy that cannot be flushed does not count") {
    Phone phone;
    refuseMoves(phone);
    const std::string file = phone.write(phone.work + "/a", "one");
    failFlush(ENOSPC);
    const Published done = publish(file, kName, phone.kept);
    failFlush(0);
    CHECK(done.way == Way::kept);
    CHECK(done.trouble == Trouble::noSpace);
    CHECK(Phone::content(done.path) == "one");
    CHECK(Phone::names(phone.gallery).empty());
}

TEST_CASE("gallery: the disk fills up in the middle of the copy") {
    Phone phone;
    const OtherDisk disk(phone.root + "/Movies", "size=2m");  // our own folder has room, so only the copy itself finds out
    const std::string content(3'000'000, 'x');
    const Published done = publish(phone.write(phone.work + "/a", content), kName, phone.kept);
    CHECK(done.way == Way::kept);
    CHECK(done.trouble == Trouble::noSpace);
    CHECK(done.why.contains("No space left on device (28)"));
    CHECK(Phone::content(done.path) == content);
    CHECK(phone.storeWords() == "insert open delete");
    CHECK(Phone::names(phone.gallery).empty());
}

TEST_CASE("gallery: without room for a second copy MediaStore is not even asked") {
    Phone phone;
    refuseMoves(phone);
    const std::string small = phone.root + "/small";
    const OtherDisk disk(small, "size=40m");  // less than the 50 MB that a copy has to leave
    const Published done = publish(phone.write(small + "/a", "one"), kName, small + "/videos");
    CHECK(done.way == Way::kept);
    CHECK(done.trouble == Trouble::noSpace);
    CHECK(done.path == small + "/videos/" + kName);
    CHECK(done.why.contains("a copy needs 3 bytes, free are "));
    CHECK(phone.storeWords() == "");
}

TEST_CASE("gallery: a broken copy that MediaStore does not take back is logged, our file is still safe") {
    Phone phone;
    refuseMoves(phone);
    failFlush(EIO);
    phone.failAt("delete");
    const Published done = publish(phone.write(phone.work + "/a", "one"), kName, phone.kept);
    failFlush(0);
    CHECK(done.trouble == Trouble::refused);
    CHECK(Phone::content(done.path) == "one");
    CHECK(phone.heard().contains("! gallery: ContentResolver.delete: java.lang.IllegalArgumentException: "));
}

TEST_CASE("gallery: when even our own folder is not to be had, the video stays where it is") {
    Phone phone;
    refuseMoves(phone);
    phone.failAt("insert");
    const std::string file = phone.write(phone.work + "/a.mp4.work", "one");
    phone.write(phone.kept, "a file, not a folder");
    const Published done = publish(file, kName, phone.kept);
    CHECK(done.way == Way::kept);
    CHECK(done.path == file);
    CHECK(done.name == "a.mp4.work");
    CHECK(done.why.contains("making " + phone.kept + ": "));
    CHECK(Phone::content(file) == "one");
}

TEST_CASE("gallery: a file that is not there says so and changes nothing") {
    Phone phone;
    const Published done = publish(phone.work + "/none", kName, phone.kept);
    CHECK(done.way == Way::kept);
    CHECK(done.trouble == Trouble::refused);
    CHECK(done.why == "looking at " + phone.work + "/none: No such file or directory (2)");
    CHECK(phone.storeWords() == "");
    CHECK(!Phone::exists(phone.kept));
}

TEST_CASE("gallery: without Java the video is kept") {
    Phone phone;
    java::forget();
    const Published done = publish(phone.write(phone.work + "/a", "one"), kName, phone.kept);
    CHECK(done.way == Way::kept);
    CHECK(done.trouble == Trouble::refused);
    CHECK(done.why == "no Java on this thread");
    CHECK(Phone::content(phone.kept + "/" + kName) == "one");
    CHECK(rescanGallery(3600) == 0);
    CHECK(visibleAfter(phone.gallery + kName, kSecond) < 0);
}

TEST_CASE("gallery: Android 8 and 9 without the permission, and then with it") {
    Phone phone(26);
    CHECK(storagePermissionMissing());
    refuseMoves(phone);
    const Published first = publish(phone.write(phone.work + "/a.mp4.work", "one"), kName, phone.kept);
    CHECK(first.way == Way::kept);
    CHECK(first.trouble == Trouble::noPermission);
    CHECK(first.path == phone.kept + "/" + kName);
    const Published again = publish(first.path, first.name, phone.kept + "/");  // the slash does not make it another folder
    CHECK(again.way == Way::kept);
    CHECK(again.path == first.path);
    CHECK(Phone::names(phone.kept) == Names{kName});
    CHECK(phone.storeWords() == "");  // MediaStore of these versions does not take videos this way

    phone.set("android.content.Context.storageGranted", "true");
    phone.set("android.os.Environment.root", phone.root);
    CHECK(!storagePermissionMissing());
    const Published last = publish(first.path, first.name, phone.kept);
    CHECK(last.way == Way::moved);
    CHECK(Phone::content(phone.gallery + kName) == "one");
    CHECK(Phone::names(phone.kept).empty());
}

TEST_CASE("gallery: Android 10 and later need no permission") {
    for (const int sdk : {29, 30, 36}) {
        CAPTURE(sdk);
        Phone phone(sdk);
        CHECK(!storagePermissionMissing());
    }
}

TEST_CASE("visible: waits until the scan is through") {
    Phone phone;
    const std::string path = publish(phone.write(phone.work + "/a", "one"), kName, phone.kept).path;
    phone.set("android.media.MediaScannerConnection.slow", "3");
    const std::int64_t took = visibleAfter(path, 5 * kSecond);
    CHECK(took >= 150);
    CHECK(took < 3000);
    CHECK(phone.storeCalls().front() ==
          "query content://media/external_primary/video/media [_id, is_pending] _data=? [" + path + "]");
}

TEST_CASE("visible: gives up in time") {
    Phone phone;
    const Nanos before = steadyNow();
    CHECK(visibleAfter(phone.gallery + "nothing.mp4", 120 * kMillisecond) < 0);
    CHECK(steadyNow() - before >= 120 * kMillisecond);
    CHECK(phone.storeWords().starts_with("query close query close"));  // no open cursor is left behind
    CHECK(visibleAfter(phone.gallery + "nothing.mp4", 0) < 0);
    CHECK(phone.storeWords() == "query close");
}

TEST_CASE("visible: does not go on asking when MediaStore refuses") {
    Phone phone;
    phone.failAt("query");
    CHECK(visibleAfter(phone.gallery + kName, 5 * kSecond) < 0);
    CHECK(phone.storeWords() == "query");
    CHECK(phone.heard().contains("! gallery: ContentResolver.query: java.lang.IllegalArgumentException: "));
}

TEST_CASE("visible: before Android 10 there is no mark for pending videos") {
    Phone phone(28);
    phone.set("android.content.Context.storageGranted", "true");
    const std::string path = publish(phone.write(phone.work + "/a", "one"), kName, phone.kept).path;
    CHECK(visibleAfter(path, 0) >= 0);
    CHECK(phone.storeCalls().front() == "query content://media/external/video/media [_id] _data=? [" + path + "]");
}

TEST_CASE("kept videos: oldest first, and only videos") {
    Phone phone;
    CHECK(keptVideos(phone.kept).empty());
    CHECK(phone.heard() == "");  // no folder is the usual case
    openWorkDisk(phone.kept);
    makeOld(phone.write(phone.kept + "/b.mp4", ""), 10);
    makeOld(phone.write(phone.kept + "/c.mp4", ""), 30);
    makeOld(phone.write(phone.kept + "/a.mp4", ""), 20);
    phone.write(phone.kept + "/notes.txt", "");
    phone.write(phone.kept + "/.nomedia", "");
    openWorkDisk(phone.kept + "/folder.mp4");
    CHECK(keptVideos(phone.kept) == Names{phone.kept + "/c.mp4", phone.kept + "/a.mp4", phone.kept + "/b.mp4"});
    CHECK(keptVideos(phone.kept + "/").front() == phone.kept + "/c.mp4");
}

TEST_CASE("rescan: only the newer videos") {
    Phone phone;
    CHECK(rescanGallery(3600) == 0);
    openWorkDisk(phone.gallery);
    makeOld(phone.write(phone.gallery + "old.mp4", ""), 4000);
    makeOld(phone.write(phone.gallery + "new.mp4", ""), 3000);
    makeOld(phone.write(phone.gallery + "future.mp4", ""), -3000);  // the clock was set back
    phone.write(phone.gallery + "picture.jpg", "");
    phone.write(phone.gallery + ".pending-1800000000-x.mp4", "");
    CHECK(rescanGallery(3600) == 2);
    const std::string asked = scanned(phone);
    CHECK(asked.contains(phone.gallery + "new.mp4 video/mp4"));
    CHECK(asked.contains(phone.gallery + "future.mp4 video/mp4"));
    CHECK(phone.get("android.media.MediaScannerConnection.requests") == "1");  // each one makes a connection to Android's scanner
    phone.set("android.media.MediaScannerConnection.refuse", "true");
    CHECK(rescanGallery(3600) == 0);
}

TEST_CASE("rescan: hundreds of videos, and names that are not plain") {
    Phone phone;
    openWorkDisk(phone.gallery);
    for (int i = 0; i < 300; i += 1) phone.write(phone.gallery + std::to_string(i) + ".mp4", "");
    phone.write(phone.gallery + "a, b; \xc3\xa9 \xf0\x9f\x8e\xae (1)\nnew line.mp4", "");
    phone.heard();
    CHECK(rescanGallery(3600) == 301);
    CHECK(phone.get("android.media.MediaScannerConnection.requests") == "1");
    const std::string asked = scanned(phone);
    CHECK(asked.contains(phone.gallery + "0.mp4 video/mp4"));
    CHECK(asked.contains(phone.gallery + "299.mp4 video/mp4"));
    CHECK(asked.contains(phone.gallery + "a, b; "));
    CHECK(asked.contains(" (1)\nnew line.mp4 video/mp4"));
    CHECK(phone.heard() == "");
}
