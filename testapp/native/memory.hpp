#pragma once
// The app's memory and its threads, for the step memory.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/common.hpp"

namespace gdrtest {

struct Memory {
    std::int64_t resident = 0;          // KiB in all, VmRSS
    std::optional<std::int64_t> own{};  // KiB of it that no file stands behind, RssAnon. The kernel of Android 8.0 does not tell it
    int threads = 0;

    std::string describe() const;
};

gdr::Result<Memory> readMemory(std::string_view status);  // the text of /proc/self/status

// What has grown by more than this, in words, or nothing.
std::string growth(const Memory& before, const Memory& now, double mostMib, int mostThreads);

}  // namespace gdrtest
