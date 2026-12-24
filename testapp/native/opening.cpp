#include "opening.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace gdrtest {

std::optional<Opening> readOpening(std::string_view line, gdr::Nanos now) {
    double encoder = 0, surface = 0;  // ms, one after the other
    const std::string text(line);
    if (std::sscanf(text.c_str(), "recording: ready after %lf ms for the encoder and %lf ms for its surface", &encoder, &surface) != 2) return {};
    return Opening{now - static_cast<gdr::Nanos>((encoder + surface) * gdr::kMillisecond), now};
}

bool hasThread(std::string_view name) {
    std::error_code error;  // also for a thread that ends in the meantime
    const std::filesystem::directory_iterator end;
    for (std::filesystem::directory_iterator thread("/proc/self/task", error); !error && thread != end; thread.increment(error)) {
        std::ifstream file(thread->path() / "comm");
        std::string its;
        if (std::getline(file, its) && its == name) return true;
    }
    return false;
}

}  // namespace gdrtest
