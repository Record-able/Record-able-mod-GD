#include "core/sinc.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace gdr {

namespace {

constexpr int kSums = 8;  // taps() is a multiple of this

// The modified Bessel function of the first kind and order 0, as a series. libc++ has no std::cyl_bessel_i.
double bessel0(double x) {
    double sum = 1;
    double term = 1;
    for (int k = 1; k < 60; k++) {  // far more than an x of kBeta needs
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

double sinc(double x) {
    const double angle = std::numbers::pi * x;
    return std::abs(angle) < 1e-12 ? 1 : std::sin(angle) / angle;
}

// The window: 1 in the middle, 0 from a distance of 1 on.
double kaiser(double distance, double beta) {
    if (std::abs(distance) >= 1) return 0;
    return bessel0(beta * std::sqrt(1 - distance * distance)) / bessel0(beta);
}

float join(const float (&sums)[kSums]) {
    return ((sums[0] + sums[4]) + (sums[2] + sums[6])) + ((sums[1] + sums[5]) + (sums[3] + sums[7]));
}

}  // namespace

SincFilter::SincFilter(int inputRate, int outputRate) {
    // A lower output rate holds fewer high sounds. The filter takes them away, and grows longer to stay as sharp.
    const double scale = std::max(1.0, double(inputRate) / outputRate);
    taps_ = (int(std::ceil(kTaps * scale)) + kSums - 1) / kSums * kSums;
    const double reach = taps_ / 2.0;
    const double cutOff = 1 / scale;  // 1 is half the input rate
    const auto taps = std::size_t(taps_);
    table_.resize(taps * (kPlaces + 1));
    std::vector<double> row(taps);
    for (std::size_t place = 0; place <= kPlaces; place++) {
        double sum = 0;
        for (std::size_t tap = 0; tap < taps; tap++) {
            const double distance = double(tap) - (reach - 1) - double(place) / kPlaces;
            row[tap] = cutOff * sinc(cutOff * distance) * kaiser(distance / reach, kBeta);
            sum += row[tap];
        }
        for (std::size_t tap = 0; tap < taps; tap++) table_[place * taps + tap] = float(row[tap] / sum);
    }
}

int SincFilter::taps() const noexcept { return taps_; }

StereoFrame SincFilter::at(const float* left, const float* right, double fraction) const noexcept {
    const double exact = fraction * kPlaces;
    const int place = int(exact);
    const auto blend = float(exact - place);
    const float* row = table_.data() + std::ptrdiff_t(place) * taps_;
    const float* next = row + taps_;
    // Separate sums, joined in a fixed order: compilers can work on several at once and still have to give the same result.
    float lefts[kSums] = {};
    float rights[kSums] = {};
    for (int tap = 0; tap < taps_; tap += kSums) {
        for (int i = 0; i < kSums; i++) {
            const float factor = row[tap + i] + blend * (next[tap + i] - row[tap + i]);
            lefts[i] += left[tap + i] * factor;
            rights[i] += right[tap + i] * factor;
        }
    }
    return {join(lefts), join(rights)};
}

}  // namespace gdr
