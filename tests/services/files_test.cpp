// The working files: POSIX files for the MP4 writer, and the folder with the notes.
#include "android/files.hpp"

#include <doctest/doctest.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "services/phone.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

ByteView bytes(std::string_view text) { return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}; }

std::string readAt(File& file, std::int64_t at, std::size_t count) {
    std::string text(count, '?');
    const Status read = file.read(at, {reinterpret_cast<std::uint8_t*>(text.data()), count});
    return read ? text : "error: " + read.error();
}

std::int64_t sizeOnDisk(const std::string& path) {
    struct stat info {};
    REQUIRE(stat(path.c_str(), &info) == 0);
    return info.st_size;
}

using Paths = std::vector<std::string>;

}  // namespace

TEST_CASE("files: append, overwrite, read, shorten") {
    Phone phone;
    const std::string path = phone.work + "/a.mp4.work";
    auto file = createFile(path);
    REQUIRE(file);
    CHECK((*file)->size() == 0);
    CHECK((*file)->append(bytes("hello world")));
    CHECK((*file)->overwrite(6, bytes("earth")));
    CHECK((*file)->append(bytes("!")));  // still at the end
    CHECK((*file)->append({}));
    CHECK((*file)->size() == 12);
    CHECK(Phone::content(path) == "hello earth!");

    CHECK(!(*file)->overwrite(10, bytes("too long")));
    CHECK(!(*file)->overwrite(-1, bytes("a")));
    CHECK(!(*file)->overwrite(INT64_MAX, bytes("a")));
    CHECK(Phone::content(path) == "hello earth!");

    CHECK((*file)->truncate(5));
    CHECK((*file)->size() == 5);
    CHECK(readAt(**file, 3, 2) == "lo");
    CHECK(readAt(**file, 5, 0) == "");
    CHECK(readAt(**file, 3, 10) == "error: reading " + path + ": it ends at 5");
    CHECK((*file)->append(bytes("...")));
    CHECK(Phone::content(path) == "hello...");
}

TEST_CASE("files: a name that is taken, and one that is not there") {
    Phone phone;
    const std::string path = phone.write(phone.work + "/a", "mine");
    CHECK(createFile(path).error() == "creating " + path + ": File exists (17)");
    CHECK(Phone::content(path) == "mine");
    CHECK(openFile(phone.work + "/b").error() == "opening " + phone.work + "/b: No such file or directory (2)");
    CHECK(!Phone::exists(phone.work + "/b"));
    auto file = openFile(path);
    REQUIRE(file);
    CHECK((*file)->size() == 4);
    CHECK(readAt(**file, 0, 4) == "mine");
    CHECK((*file)->append(bytes("!")));
    CHECK(Phone::content(path) == "mine!");
}

TEST_CASE("files: sync flushes, and says when that fails") {
    Phone phone;
    const std::string path = phone.work + "/a";
    auto file = createFile(path);
    REQUIRE(file);
    CHECK((*file)->append(bytes("a")));
    flushed();
    CHECK((*file)->sync());
    CHECK(flushed() == Paths{path});
    failFlush(ENOSPC);  // where shared storage writes later, a full disk shows up here and not in append
    CHECK((*file)->sync().error() == "flushing " + path + ": No space left on device (28)");
}

TEST_CASE("files: a full disk leaves a part behind, and size() counts it") {
    Phone phone;
    const std::string small = phone.root + "/small";
    const OtherDisk disk(small, "size=2m");
    const std::string path = small + "/a";
    auto file = createFile(path);
    REQUIRE(file);
    const std::string block(300'000, 'x');
    for (int i = 0; i < 6; i += 1) REQUIRE((*file)->append(bytes(block)));
    const Status last = (*file)->append(bytes(block));
    REQUIRE(!last);
    CHECK(last.error() == "writing " + path + ": No space left on device (28)");
    CHECK((*file)->size() > 1'800'000);
    CHECK((*file)->size() == sizeOnDisk(path));
    CHECK(freeSpace(small) == 0);
    CHECK((*file)->truncate(1'800'000));
    CHECK((*file)->size() == 1'800'000);
    CHECK(sizeOnDisk(path) == 1'800'000);
    CHECK(freeSpace(small) > 0);
}

TEST_CASE("files: more than 4 GB") {
    Phone phone;
    const std::string path = phone.work + "/large";
    auto file = createFile(path);
    REQUIRE(file);
    constexpr std::int64_t kLarge = 5'000'000'000;
    REQUIRE((*file)->truncate(kLarge));  // a hole, so it takes no room
    CHECK((*file)->append(bytes("end")));
    CHECK((*file)->overwrite(kLarge, bytes("E")));
    CHECK(readAt(**file, kLarge, 3) == "End");
    CHECK((*openFile(path))->size() == kLarge + 3);
}

TEST_CASE("free space: what the disk has, or less than 0") {
    Phone phone;
    const OtherDisk disk(phone.root + "/small", "size=8m");
    CHECK(freeSpace(phone.root + "/small") == 8 << 20);
    CHECK(freeSpace(phone.root + "/nothing") < 0);
}

TEST_CASE("notes: a line is on the disk when append returns, and so is a new file's place in the folder") {
    Phone phone;
    const std::string folder = phone.root + "/new/unfinished";
    const auto disk = openWorkDisk(folder);
    CHECK(Phone::exists(folder));
    flushed();
    CHECK(disk->append("a.note", "one\n"));
    CHECK(flushed() == Paths{folder + "/a.note", folder});
    CHECK(disk->append("a.note", "two\n"));
    CHECK(flushed() == Paths{folder + "/a.note"});
    CHECK(Phone::content(folder + "/a.note") == "one\ntwo\n");
}

TEST_CASE("notes: a removal is as lasting as an append, and nothing to remove is no error") {
    Phone phone;
    const auto disk = openWorkDisk(phone.work);
    CHECK(disk->append("a.note", "one\n"));
    flushed();
    CHECK(disk->remove("a.note"));
    CHECK(!Phone::exists(phone.work + "/a.note"));
    CHECK(flushed() == Paths{phone.work});
    CHECK(disk->remove("a.note"));
    CHECK(phone.heard() == "");
}

TEST_CASE("notes: every failure is logged") {
    Phone phone;
    const auto disk = openWorkDisk(phone.work);
    phone.write(phone.root + "/file", "");
    phone.heard();
    const auto wrong = [&](const Status& status, const std::string& why) {
        CHECK(status.error() == why);
        CHECK(phone.heard() == "! working folder: " + why + "\n");
    };
    const std::string note = phone.work + "/a.note";
    failFlush(EIO, note);
    wrong(disk->append("a.note", "one\n"), "flushing " + note + ": Input/output error (5)");
    failFlush(0);
    CHECK(disk->remove("a.note"));
    REQUIRE(openWorkDisk(note));  // a folder where the note should be
    wrong(disk->append("a.note", "one\n"), "opening " + note + ": Is a directory (21)");
    wrong(disk->remove("a.note"), "removing " + note + ": Is a directory (21)");
    CHECK(!openWorkDisk(phone.root + "/file/sub")->append("a", "b"));
    CHECK(phone.heard().starts_with("! working folder: making " + phone.root + "/file/sub: Not a directory (20)\n"));
}

TEST_CASE("notes: a folder that cannot be flushed does not stop anything") {
    Phone phone;
    const auto disk = openWorkDisk(phone.work);
    const auto both = [&](int error) {
        failFlush(error, phone.work);
        CHECK(disk->append("a.note", "one\n"));
        CHECK(disk->remove("a.note"));
        CHECK(!Phone::exists(phone.work + "/a.note"));
    };
    for (const int error : {EINVAL, ENOSYS, ENOTSUP}) both(error);  // the file system has no such thing
    CHECK(phone.heard() == "");
    // Anything else is worth one line, but not the recording, and not a line for every note.
    both(EIO);
    CHECK(phone.heard() == "! working folder: flushing " + phone.work + ": Input/output error (5)\n");
    both(EACCES);
    CHECK(phone.heard() == "");
}

TEST_CASE("notes: a full disk is an error") {
    Phone phone;
    const std::string small = phone.root + "/small";
    const OtherDisk full(small, "size=4k");
    const auto disk = openWorkDisk(small);
    CHECK(!disk->append("a.note", std::string(5000, 'x')));
    CHECK(phone.heard() == "! working folder: writing " + small + "/a.note: No space left on device (28)\n");
    CHECK(disk->remove("a.note"));
    CHECK(disk->append("a.note", std::string(4000, 'x')));
}

TEST_CASE("notes: the folder comes back when somebody deleted it while the game ran") {
    Phone phone;
    const auto disk = openWorkDisk(phone.root + "/work");
    REQUIRE(std::rename((phone.root + "/work").c_str(), (phone.root + "/away").c_str()) == 0);
    CHECK(disk->list()->empty());
    CHECK(disk->append("a.note", "one\n"));
    CHECK(Phone::content(phone.root + "/work/a.note") == "one\n");
}

TEST_CASE("notes: the list has sizes of all files and the text of notes, at most 4096 bytes") {
    Phone phone;
    const auto disk = openWorkDisk(phone.work);
    CHECK(disk->list()->empty());
    CHECK(disk->append("a.note", "one\n"));
    CHECK(disk->append("b.note", std::string(5000, 'x')));
    phone.write(phone.work + "/a.mp4.work", "12345");
    phone.write(phone.work + "/empty.mp4.work", "");
    openWorkDisk(phone.work + "/folder.note");
    const auto files = disk->list();
    REQUIRE(files);
    std::map<std::string, DiskFile> byName;
    for (const DiskFile& file : *files) byName[file.name] = file;
    CHECK(files->size() == 4);
    CHECK(byName["a.note"].text == "one\n");
    CHECK(byName["a.note"].size == 4);
    CHECK(byName["b.note"].text == std::string(4096, 'x'));
    CHECK(byName["b.note"].size == 5000);
    CHECK(byName["a.mp4.work"].size == 5);
    CHECK(byName["a.mp4.work"].text == "");
    CHECK(byName.contains("empty.mp4.work"));
}

TEST_CASE("notes: a folder that cannot be read is an error, never an empty list") {
    Phone phone;
    phone.write(phone.root + "/file", "");
    const auto files = openWorkDisk(phone.root + "/file")->list();
    REQUIRE(!files);  // an empty list would mean that no video was left behind
    CHECK(files.error() == "listing " + phone.root + "/file: Not a directory (20)");
}
