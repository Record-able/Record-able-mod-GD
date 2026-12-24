#pragma once
// Included everywhere. Standard library only. The include folder is src: #include "core/common.hpp"
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace gdr {

// Nanoseconds of std::chrono::steady_clock, which is CLOCK_MONOTONIC on Android.
using Nanos = std::int64_t;
inline constexpr Nanos kMillisecond = 1'000'000;
inline constexpr Nanos kSecond = 1'000'000'000;

// The one clock for pictures, sound blocks and the end of a recording. Any thread, the audio thread too.
inline Nanos steadyNow() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Size {
    int width = 0;
    int height = 0;
    bool operator==(const Size&) const = default;
};

// How the picture's colours are meant, in the numbers of ISO/IEC 23091-2. The default is BT.709 with limited range.
struct Colour {
    int primaries = 1;
    int transfer = 1;
    int matrix = 1;
    bool fullRange = false;
    bool operator==(const Colour&) const = default;
};

// The error is a short sentence for the log.
template <class T>
using Result = std::expected<T, std::string>;
using Status = Result<void>;

using Bytes = std::vector<std::uint8_t>;
using ByteView = std::span<const std::uint8_t>;

}  // namespace gdr
