#pragma once

#include <vector>

namespace gdr {

struct StereoFrame {
    float left = 0;
    float right = 0;
};

// Reads sound between two input frames: a Kaiser windowed sinc, stored for 256 places between two frames and
// blended linearly in between. One filter fits one pair of rates; a slightly changed speed needs no new filter.
class SincFilter {
public:
    static constexpr int kPlaces = 256;
    static constexpr int kTaps = 64;         // when the output rate is not lower than the input rate
    static constexpr double kBeta = 8.0;     // Kaiser window

    SincFilter(int inputRate, int outputRate);

    // Input frames under the filter, a multiple of 8: 64, 128 for 96000 to 48000, 256 for 192000 to 48000.
    int taps() const noexcept;

    // The sound at frame k + fraction, 0 <= fraction < 1. Both pointers stand on frame k - taps() / 2 + 1 and have
    // taps() frames.
    StereoFrame at(const float* left, const float* right, double fraction) const noexcept;

private:
    int taps_ = 0;
    std::vector<float> table_;  // (kPlaces + 1) rows of taps_ values, each row adds up to 1
};

}  // namespace gdr
