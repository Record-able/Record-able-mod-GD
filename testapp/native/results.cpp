#include "results.hpp"

#include <android/log.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <format>
#include <utility>

namespace gdrtest {

namespace {

constexpr const char* kTag = "GdrTest";
constexpr std::int64_t kRoom = 4 << 20;
constexpr std::int64_t kRoomForLine = 16 << 10;  // a line needs a block of the disk at most, and the file system some for itself

int priority(gdr::LogLevel level) {
    switch (level) {
        case gdr::LogLevel::debug: return ANDROID_LOG_DEBUG;
        case gdr::LogLevel::info: return ANDROID_LOG_INFO;
        case gdr::LogLevel::warn: return ANDROID_LOG_WARN;
        case gdr::LogLevel::error: return ANDROID_LOG_ERROR;
    }
    return ANDROID_LOG_INFO;
}

void toLogcat(int priority, std::string_view text) {
    __android_log_print(priority, kTag, "%.*s", static_cast<int>(text.size()), text.data());
}

}  // namespace

Results::Results(std::string folder) : folder_(std::move(folder)) { mkdir(folder_.c_str(), 0770); }

void Results::begin(const std::string& run) {
    const std::lock_guard lock(mutex_);
    file_ = std::format("{}/{}.txt", folder_, run);
    unlink(file_.c_str());
    troubles_ = 0;
    videos_ = 0;
    add(std::format("pid {}", getpid()));
}

void Results::line(std::string_view text) {
    toLogcat(ANDROID_LOG_INFO, text);
    const std::lock_guard lock(mutex_);
    add(text);
}

void Results::hear(gdr::LogLevel level, std::string_view text) {
    toLogcat(priority(level), text);
    const gdr::Nanos now = gdr::steadyNow();
    const std::lock_guard lock(mutex_);
    if (text.starts_with("files: ") || text.starts_with("recording: ready ")) heard_.push_back({std::string(text), now});
    if (level >= gdr::LogLevel::warn) {
        troubles_ += 1;
        add(std::format("! {}", text));
    } else if (text.starts_with("video ")) {
        videos_ += 1;
        add(text);
    }
}

gdr::Status Results::holdRoom(const std::string& path) {
    const std::lock_guard lock(mutex_);
    return room_.hold(path, kRoom);
}

void Results::dropRoom() {
    const std::lock_guard lock(mutex_);
    room_.drop();
}

std::vector<Results::Heard> Results::takeHeard() {
    const std::lock_guard lock(mutex_);
    return std::exchange(heard_, {});
}

int Results::troubles() const {
    const std::lock_guard lock(mutex_);
    return troubles_;
}

int Results::videos() const {
    const std::lock_guard lock(mutex_);
    return videos_;
}

void Results::add(std::string_view text) {
    if (file_.empty()) return;
    const int file = open(file_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0660);
    const std::string whole = std::format("{}\n", text);
    room_.give(kRoomForLine);
    const bool written = file >= 0 && write(file, whole.data(), whole.size()) == static_cast<ssize_t>(whole.size());
    // On a full disk at once, before somebody else takes the room. Android's shared storage says only here that there is none.
    if (!written || (room_.isHeld() && fdatasync(file) != 0)) {
        toLogcat(ANDROID_LOG_ERROR, "the results file does not take this: " + whole);
    }
    if (file >= 0) close(file);
}

}  // namespace gdrtest
