#pragma once
// Catches what is written to the log while it lives.
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "core/log.hpp"

namespace gdr::test {

class Listener {
public:
    Listener() {
        lines().clear();
        setLogSink([](LogLevel, std::string_view line) { lines().emplace_back(line); });
    }
    ~Listener() { setLogSink(nullptr); }
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    // How many lines hold this text.
    static int count(std::string_view text) {
        return int(std::ranges::count_if(lines(), [&](const std::string& line) { return line.contains(text); }));
    }

private:
    static std::vector<std::string>& lines() {
        static std::vector<std::string> all;
        return all;
    }
};

}  // namespace gdr::test
