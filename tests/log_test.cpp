#include "core/log.hpp"

#include <doctest/doctest.h>

#include <string>
#include <string_view>
#include <vector>

TEST_CASE("log: lines reach the sink, and no sink is fine") {
    gdr::writeLog(gdr::LogLevel::info, "nobody listens");
    static std::vector<std::string> lines;  // test code may use statics
    gdr::setLogSink([](gdr::LogLevel level, std::string_view line) { lines.push_back(std::to_string(int(level)) + " " + std::string(line)); });
    gdr::writeLog(gdr::LogLevel::warn, "disk is slow");
    gdr::setLogSink(nullptr);
    gdr::writeLog(gdr::LogLevel::error, "gone");
    CHECK(lines == std::vector<std::string>{"2 disk is slow"});
}
