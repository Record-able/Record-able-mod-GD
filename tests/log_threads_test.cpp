#include "core/log.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <string_view>
#include <thread>
#include <vector>

// The encoder, sound and file threads still write when the game closes and the sink is taken away.
TEST_CASE("log: the sink may come and go while other threads write") {
    static std::atomic<int> heard = 0;
    std::atomic<bool> done = false;
    std::vector<std::jthread> writers;
    for (int i = 0; i < 3; i += 1) {
        writers.emplace_back([&done] {
            while (!done) gdr::writeLog(gdr::LogLevel::info, "a picture was copied");
        });
    }
    for (int i = 0; i < 200; i += 1) {
        const int before = heard;
        gdr::setLogSink([](gdr::LogLevel, std::string_view) { heard += 1; });
        while (heard == before) std::this_thread::yield();
        gdr::setLogSink(nullptr);
    }
    done = true;
    CHECK(heard >= 200);
}
