// How the test app knows from the log when an encoder was being opened. storm_threads_test.cpp has the lines of the real recorder.
#include "opening.hpp"

#include <doctest/doctest.h>

using namespace gdrtest;
using gdr::kMillisecond;
using gdr::kSecond;

TEST_CASE("opening: from the line that comes when it is over") {
    const auto opening = readOpening(
        "recording: ready after 74.8 ms for the encoder and 54.5 ms for its surface: c2.android.avc.encoder; surface recordable, version 2", 10 * kSecond);
    REQUIRE(opening);
    CHECK(opening->ended == 10 * kSecond);
    CHECK((opening->ended - opening->begun) / kMillisecond == 129);
    CHECK(opening->had(10 * kSecond - 100 * kMillisecond));
    CHECK(!opening->had(10 * kSecond - 130 * kMillisecond));  // before
    CHECK(!opening->had(10 * kSecond));                       // after
}

TEST_CASE("opening: nothing else is one") {
    for (const char* line : {"", "recording: ready", "recording: ready after a while", "recording: ready after 74.8 ms", "files: all done",
                             "recording: the first picture came 148 ms after the order"}) {
        CAPTURE(line);
        CHECK(!readOpening(line, kSecond));
    }
}

TEST_CASE("opening: a thread is known by its name") {
    CHECK(hasThread("opening_test"));  // the main thread has the program's
    CHECK(!hasThread("opening_tes"));
    CHECK(!hasThread("gdr-encoder"));
}
