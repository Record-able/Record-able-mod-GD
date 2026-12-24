#pragma once
// Collects what is written to the log for as long as it exists. One at a time.
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "core/log.hpp"

namespace gdr::test {

class LogLines {
public:
    LogLines() {
        store().lines.clear();
        setLogSink([](LogLevel level, std::string_view line) {
            constexpr const char* kLevels[] = {"debug ", "info ", "warn ", "error "};
            const std::lock_guard lock(store().mutex);
            store().lines.push_back(kLevels[static_cast<int>(level)] + std::string(line));
        });
    }
    ~LogLines() { setLogSink(nullptr); }
    LogLines(const LogLines&) = delete;
    LogLines& operator=(const LogLines&) = delete;

    std::vector<std::string> lines() const {
        const std::lock_guard lock(store().mutex);
        return store().lines;
    }

private:
    struct Store {
        std::mutex mutex;  // lines come from any thread
        std::vector<std::string> lines;
    };
    static Store& store() {  // the sink is a plain function, so it cannot belong to one object
        static Store all;
        return all;
    }
};

}  // namespace gdr::test
