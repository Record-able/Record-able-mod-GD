#pragma once
// When an encoder was being opened. The recorder writes a line about it when that is over, and nothing when it never began with it. So
// this is how a test knows that a stop came in the middle of it, and not while something else was waited for.
#include <optional>
#include <string_view>

#include "core/common.hpp"

namespace gdrtest {

struct Opening {
    gdr::Nanos begun = 0, ended = 0;
    bool had(gdr::Nanos time) const { return begun < time && time < ended; }
};
// From a line of the log that came at this moment. Nothing from any other line.
std::optional<Opening> readOpening(std::string_view line, gdr::Nanos now);

bool hasThread(std::string_view name);  // this process, now

}  // namespace gdrtest
