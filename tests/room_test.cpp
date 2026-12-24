// Room for the results of the test app while the disk is full.
#include "room.hpp"

#include <doctest/doctest.h>
#include <stdlib.h>
#include <sys/stat.h>

#include <filesystem>
#include <string>

using namespace gdrtest;

namespace {

std::int64_t onTheDisk(const std::string& path) {
    struct stat info {};
    return stat(path.c_str(), &info) == 0 ? std::int64_t{info.st_blocks} * 512 : -1;
}

}  // namespace

TEST_CASE("room: it is really taken from the disk, and comes back piece by piece") {
    char name[] = "/var/tmp/gdr-room-XXXXXX";  // a real disk, /tmp may be in memory
    REQUIRE(mkdtemp(name));
    const std::string path = std::string(name) + "/room";
    Room room;
    CHECK(!room.isHeld());
    room.give(100);  // nothing to give
    REQUIRE(room.hold(path, 1 << 20));
    CHECK(room.isHeld());
    CHECK(onTheDisk(path) >= 1 << 20);
    room.give(1 << 18);
    CHECK(onTheDisk(path) <= (3 << 18) + 4096);
    CHECK(onTheDisk(path) >= 3 << 18);
    REQUIRE(room.hold(path, 1 << 20));  // filled up again
    CHECK(onTheDisk(path) >= 1 << 20);
    room.give(1 << 21);
    CHECK(onTheDisk(path) == 0);
    room.give(1);
    CHECK(room.isHeld());
    room.drop();
    CHECK(!room.isHeld());
    CHECK(onTheDisk(path) == -1);
    CHECK(!room.hold(std::string(name) + "/none/room", 1 << 20));
    CHECK(!room.isHeld());
    std::filesystem::remove_all(name);
}
