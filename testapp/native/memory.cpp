#include "memory.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <system_error>

namespace gdrtest {

namespace {

// The number in a line like "VmRSS:	  181236 kB".
std::optional<std::int64_t> numberAfter(std::string_view status, std::string_view name) {
    while (!status.empty()) {
        std::string_view line = status.substr(0, status.find('\n'));
        status.remove_prefix(std::min(line.size() + 1, status.size()));
        if (!line.starts_with(name)) continue;
        line.remove_prefix(name.size());
        line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
        std::int64_t number = 0;
        if (std::from_chars(line.data(), line.data() + line.size(), number).ec != std::errc()) return std::nullopt;
        return number;
    }
    return std::nullopt;
}

double inMib(std::int64_t kib) { return static_cast<double>(kib) / 1024; }

}  // namespace

std::string Memory::describe() const {
    return std::format("VmRSS {:.1f} MiB, RssAnon {}, {} threads", inMib(resident), own ? std::format("{:.1f} MiB", inMib(*own)) : "unknown", threads);
}

gdr::Result<Memory> readMemory(std::string_view status) {
    const auto resident = numberAfter(status, "VmRSS:");
    const auto threads = numberAfter(status, "Threads:");
    if (!resident || !threads) return std::unexpected("the system does not tell the app's memory and threads");
    return Memory{.resident = *resident, .own = numberAfter(status, "RssAnon:"), .threads = static_cast<int>(*threads)};
}

std::string growth(const Memory& before, const Memory& now, double mostMib, int mostThreads) {
    const auto grown = [&](const char* name, std::int64_t from, std::int64_t to) {
        const double more = inMib(to - from);
        return more > mostMib ? std::format("{} has grown by {:.1f} MiB, more than {}", name, more, mostMib) : "";
    };
    if (std::string own = before.own && now.own ? grown("RssAnon", *before.own, *now.own) : ""; !own.empty()) return own;
    if (std::string all = grown("VmRSS", before.resident, now.resident); !all.empty()) return all;
    const int more = now.threads - before.threads;
    return more > mostThreads ? std::format("there are {} more threads, more than {}", more, mostThreads) : "";
}

}  // namespace gdrtest
