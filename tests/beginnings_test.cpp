// The step begun of the test app: how late the saved videos begin. The lines are from the log of a real recording.
#include "beginnings.hpp"

#include <doctest/doctest.h>

#include <format>

using gdrtest::Beginnings;

namespace {

std::string closed(const char* name, int late) {
    return std::format("files: {} is closed: 616 ms, 37 pictures, 28 packets of sound, 58525 bytes, begun {} ms after its first picture", name, late);
}
std::string first(const char* name, int late) {
    return std::format("files: {} got its first picture {} ms after its order", name, late);
}
std::string saved(const char* name) { return std::format("files: {} can be saved as Test 1% 20261223-151707.mp4", name); }

}  // namespace

TEST_CASE("beginnings: only what is saved counts, and the worst of it is told") {
    Beginnings all;
    CHECK(all.later(100) == "no video was saved");
    all.heard(closed("a", 266));  // thrown away
    CHECK(all.later(100) == "no video was saved");
    all.heard(closed("b", 50));
    all.heard(saved("b"));
    all.heard(closed("c", 100));
    all.heard(saved("c"));
    CHECK(all.later(100) == "");
    CHECK(all.later(99) == "c begins 100 ms after its attempt");
    all.heard(closed("d", 101) + ", and it is not finished: the disk is full");
    all.heard(saved("d"));
    CHECK(all.later(100) == "d begins 101 ms after its attempt");
    all.forget();
    CHECK(all.later(100) == "no video was saved");
}

TEST_CASE("beginnings: the wait for the first picture and the one for the key frame are added up") {
    Beginnings all;
    for (const char* line : {"game", "files"}) {  // these lines come from two threads, so either can be the first
        CAPTURE(line);
        all.forget();
        if (*line == 'g') all.heard(first("a", 70));
        all.heard(closed("a", 33));
        all.heard(saved("a"));
        if (*line == 'f') all.heard(first("a", 70));
        CHECK(all.later(103) == "");
        CHECK(all.later(102) == "a begins 103 ms after its attempt");
    }
    all.heard(first("b", 438));  // thrown away
    all.heard(closed("b", 0));
    CHECK(all.later(103) == "");
    all.forget();
    all.heard(closed("a", 33));
    all.heard(saved("a"));
    CHECK(all.later(33) == "");
}

TEST_CASE("beginnings: an attempt without a video of its own is wrong, however much may be late") {
    Beginnings all;
    all.heard(closed("a", 0));
    all.heard("files: b never began");
    CHECK(all.later(100) == "no video was saved");
    all.heard("files: b is at the end of a");
    all.heard("files: a can be saved as Test 1% 20261223-151707.mp4");
    CHECK(all.later(1'000'000) == "b has no video of its own, it is at the end of a");
    all.forget();
    all.heard(closed("a", 0));
    all.heard(saved("a"));
    all.heard("files: b never began");  // nothing of it was recorded, as when the level is left at once
    CHECK(all.later(0) == "");
}

TEST_CASE("beginnings: other lines say nothing about it") {
    Beginnings all;
    for (const char* line : {"", "files: ", "files: a never began", "files: a can be saved as Test.mp4",
                             "files: a is closed: 616 ms", "recording: the first picture came 148 ms after the order", "files: all done, at most 16980 bytes had to wait, the longest step took 211 ms",
                             "recording: ready after 74.8 ms for the encoder and 54.5 ms for its surface"}) {
        CAPTURE(line);
        all.heard(line);
        CHECK(all.later(0) == "no video was saved");
    }
}
