#include "core/awake_clock.hpp"

#include <doctest/doctest.h>

using namespace gdr;

TEST_CASE("of a long time without a look only a part counts") {
    AwakeClock clock(kSecond);
    CHECK(clock.at(100 * kSecond) == 100 * kSecond);  // nothing is missing before the first look
    CHECK(clock.at(101 * kSecond) == 101 * kSecond);
    CHECK(clock.skipped() == 0);
    CHECK(clock.at(105 * kSecond) == 102 * kSecond);
    CHECK(clock.skipped() == 3 * kSecond);
    CHECK(clock.at(105 * kSecond) == 102 * kSecond);
    CHECK(clock.at(105 * kSecond + 1) == 102 * kSecond + 1);
    CHECK(clock.at(107 * kSecond + 1) == 103 * kSecond + 1);
    CHECK(clock.skipped() == 4 * kSecond);
}

TEST_CASE("without a pause it is the steady clock") {
    AwakeClock clock(60 * kSecond);
    for (int i = 0; i < 1000; i += 1) {
        const Nanos before = steadyNow();
        const Nanos now = clock.now();
        CHECK(now >= before);
        CHECK(now <= steadyNow());
    }
}
