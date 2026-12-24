#include "core/log.hpp"

#include <atomic>

namespace gdr {

namespace {

constinit std::atomic<LogSink> g_sink = nullptr;

}  // namespace

void setLogSink(LogSink sink) { g_sink = sink; }

void writeLog(LogLevel level, std::string_view line) {
    // Read once: another thread may take the sink away between a check and a call.
    if (const LogSink sink = g_sink) sink(level, line);
}

}  // namespace gdr
