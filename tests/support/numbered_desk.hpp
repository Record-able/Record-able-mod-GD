#pragma once
// A FileDesk that counts streams and files by itself, as FileThread does for its callers.
#include <cstdint>

#include "core/file_desk.hpp"

namespace gdr::test {

class NumberedDesk : public FileDesk {
public:
    using FileDesk::FileDesk;

    Stream nextStream(bool withSound = true) {
        lastStream_ += 1;
        beginStream(lastStream_, withSound);
        return lastStream_;
    }
    // The number of the file that starts, else 0.
    std::uint64_t order(Stream stream, const FileOrder& order) {
        if (order.start) lastFile_ += 1;
        const std::uint64_t file = order.start ? lastFile_ : 0;
        FileDesk::order(stream, order, file);
        return file;
    }

private:
    Stream lastStream_ = 0;
    std::uint64_t lastFile_ = 0;
};

}  // namespace gdr::test
