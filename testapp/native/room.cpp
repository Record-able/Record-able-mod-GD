#include "room.hpp"

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>

namespace gdrtest {

gdr::Status Room::hold(const std::string& path, std::int64_t bytes) {
    const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (file < 0) return std::unexpected("cannot make " + path);
    const int error = posix_fallocate64(file, 0, bytes);
    close(file);
    if (error != 0) {
        unlink(path.c_str());
        return std::unexpected("no room for the results: " + std::string(strerror(error)));
    }
    path_ = path;
    bytes_ = bytes;
    return {};
}

void Room::give(std::int64_t bytes) {
    if (!isHeld() || bytes_ == 0) return;
    bytes_ = std::max<std::int64_t>(0, bytes_ - bytes);
    // When it fails there is no more room than before, and the line that needs it says so in the log.
    (void)!truncate64(path_.c_str(), bytes_);
}

void Room::drop() {
    if (isHeld()) unlink(path_.c_str());
    path_.clear();
    bytes_ = 0;
}

}  // namespace gdrtest
