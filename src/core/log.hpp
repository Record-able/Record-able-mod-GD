#pragma once
// Lets core and src/android write to Geode's log without knowing Geode.
#include <string_view>

namespace gdr {

enum class LogLevel { debug, info, warn, error };
using LogSink = void (*)(LogLevel level, std::string_view line);  // called from any thread

void setLogSink(LogSink sink);  // null: nothing is written. Set in main.cpp, taken away again at the end of gameClosing()
void writeLog(LogLevel level, std::string_view line);

}  // namespace gdr
