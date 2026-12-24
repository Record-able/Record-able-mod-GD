#pragma once
// Room on the disk that is held back before the disk is filled, so that the results can still be written.
#include <cstdint>
#include <string>

#include "core/common.hpp"

namespace gdrtest {

class Room {
public:
    gdr::Status hold(const std::string& path, std::int64_t bytes);  // in a file of its own
    bool isHeld() const { return !path_.empty(); }
    void give(std::int64_t bytes);  // so much of it becomes free, for something that is written right after this
    void drop();

private:
    std::string path_;  // empty: nothing is held
    std::int64_t bytes_ = 0;
};

}  // namespace gdrtest
