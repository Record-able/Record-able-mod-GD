// The step memory of the test app: what it reads, and when something has grown too much.
#include "memory.hpp"

#include <doctest/doctest.h>

#include <string>

using namespace gdrtest;

namespace {

constexpr const char* kStatus =
    "Name:\tblecreations.gdrtest\nState:\tR (running)\nVmPeak:\t 1500000 kB\nVmHWM:\t  190000 kB\nVmRSS:\t  181236 kB\nRssAnon:\t   60112 kB\n"
    "RssFile:\t  120000 kB\nRssShmem:\t    1124 kB\nThreads:\t41\nSigQ:\t0/5000\n";

}  // namespace

TEST_CASE("memory: read from the system") {
    const auto memory = readMemory(kStatus);
    REQUIRE(memory);
    CHECK(memory->resident == 181236);
    CHECK(memory->own == 60112);
    CHECK(memory->threads == 41);
    CHECK(memory->describe() == "VmRSS 177.0 MiB, RssAnon 58.7 MiB, 41 threads");
    const auto old = readMemory("VmRSS:\t  2048 kB\nThreads:\t3\n");
    REQUIRE(old);
    CHECK(!old->own);
    CHECK(old->describe() == "VmRSS 2.0 MiB, RssAnon unknown, 3 threads");
}

TEST_CASE("memory: a text without the numbers is no memory of 0") {
    CHECK(!readMemory(""));
    CHECK(!readMemory("VmRSS:\t  2048 kB\n"));
    CHECK(!readMemory("Threads:\t3\n"));
    CHECK(!readMemory("VmRSS:\t many kB\nThreads:\t3\n"));
    CHECK(!readMemory("XVmRSS:\t  2048 kB\nThreads:\t3\n"));
}

TEST_CASE("memory: growth of each of the three alone is found, and less of it is fine") {
    const Memory before{.resident = 100 * 1024, .own = 50 * 1024, .threads = 40};
    CHECK(growth(before, before, 0, 0) == "");
    CHECK(growth(before, {.resident = 108 * 1024, .own = 58 * 1024, .threads = 42}, 8, 2) == "");
    CHECK(growth(before, {.resident = 90 * 1024, .own = 40 * 1024, .threads = 10}, 0, 0) == "");
    CHECK(growth(before, {.resident = 108 * 1024 + 1, .own = 50 * 1024, .threads = 40}, 8, 2) == "VmRSS has grown by 8.0 MiB, more than 8");
    CHECK(growth(before, {.resident = 100 * 1024, .own = 60 * 1024, .threads = 40}, 8.5, 2) == "RssAnon has grown by 10.0 MiB, more than 8.5");
    CHECK(growth(before, {.resident = 100 * 1024, .own = 50 * 1024, .threads = 43}, 8, 2) == "there are 3 more threads, more than 2");
    CHECK(growth({.resident = 1, .threads = 1}, {.resident = 1, .threads = 1}, 0, 0) == "");
}
