#pragma once
// Files in memory. One can be as full as a real disk, and a test can look at it before every operation.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <span>

#include "core/mp4.hpp"

namespace gdr::test {

enum class Op { append, overwrite, truncate, sync };

class MemoryFile : public File {
public:
    std::shared_ptr<Bytes> data = std::make_shared<Bytes>();  // stays when the file object is gone. Copies share it
    std::int64_t room = INT64_MAX;                            // appends past this size fail after writing what fits
    std::function<void(Op op, std::int64_t at, ByteView bytes)> before;

    Status append(ByteView bytes) override {
        if (before) before(Op::append, size(), bytes);
        const auto wanted = static_cast<std::int64_t>(bytes.size());
        const auto fits = std::clamp<std::int64_t>(room - size(), 0, wanted);
        data->insert(data->end(), bytes.begin(), bytes.begin() + fits);
        if (fits < wanted) return std::unexpected("no space left on the device");
        return {};
    }
    Status overwrite(std::int64_t at, ByteView bytes) override {
        if (before) before(Op::overwrite, at, bytes);
        if (!holds(at, bytes.size())) return std::unexpected("overwrite outside the file");
        std::copy(bytes.begin(), bytes.end(), data->begin() + at);
        return {};
    }
    Status read(std::int64_t at, std::span<std::uint8_t> into) override {
        if (!holds(at, into.size())) return std::unexpected("read past the end");
        std::copy_n(data->begin() + at, into.size(), into.begin());
        return {};
    }
    Status truncate(std::int64_t size) override {
        if (before) before(Op::truncate, size, {});
        data->resize(static_cast<std::size_t>(size));
        return {};
    }
    Status sync() override {
        if (before) before(Op::sync, size(), {});
        return {};
    }
    std::int64_t size() const override { return static_cast<std::int64_t>(data->size()); }

private:
    bool holds(std::int64_t at, std::size_t n) const { return at >= 0 && at + static_cast<std::int64_t>(n) <= size(); }
};

// Pretends to hold gigabytes: of a large append only the first bytes are kept, the rest reads as 0x7f. No zeros, because those
// mean that something never reached the disk.
class SparseFile : public File {
public:
    Status append(ByteView bytes) override {
        const auto n = static_cast<std::int64_t>(bytes.size());
        if (bytes.size() < kLarge) parts_[size_] = Bytes(bytes.begin(), bytes.end());
        else parts_[size_] = Bytes(bytes.begin(), bytes.begin() + 16);
        size_ += n;
        return {};
    }
    Status overwrite(std::int64_t at, ByteView bytes) override {
        for (std::uint8_t byte : bytes) {
            auto part = parts_.upper_bound(at);
            if (part == parts_.begin()) return std::unexpected("overwrite in a hole");
            part = std::prev(part);
            const auto inside = static_cast<std::size_t>(at - part->first);
            if (inside >= part->second.size()) return std::unexpected("overwrite in a hole");
            part->second[inside] = byte;
            at += 1;
        }
        return {};
    }
    Status read(std::int64_t at, std::span<std::uint8_t> into) override {
        const std::int64_t end = at + static_cast<std::int64_t>(into.size());
        if (at < 0 || end > size_) return std::unexpected("read past the end");
        std::ranges::fill(into, 0x7f);
        auto part = parts_.upper_bound(at);
        if (part != parts_.begin()) part = std::prev(part);
        for (; part != parts_.end() && part->first < end; ++part) {
            std::int64_t place = part->first;
            for (std::uint8_t byte : part->second) {
                if (place >= at && place < end) into[static_cast<std::size_t>(place - at)] = byte;
                place += 1;
            }
        }
        return {};
    }
    // Only between two appends, which is all the writer needs.
    Status truncate(std::int64_t size) override {
        parts_.erase(parts_.lower_bound(size), parts_.end());
        size_ = size;
        return {};
    }
    Status sync() override { return {}; }
    std::int64_t size() const override { return size_; }

private:
    static constexpr std::size_t kLarge = 1024 * 1024;
    std::map<std::int64_t, Bytes> parts_;  // by their place in the file
    std::int64_t size_ = 0;
};

}  // namespace gdr::test
