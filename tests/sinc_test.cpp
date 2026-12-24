#include "core/sinc.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

using namespace gdr;

namespace {

struct Rates {
    int input;
    int output;
    int taps;
};
constexpr Rates kAllRates[] = {
    {24000, 48000, 64},  {44100, 44100, 64},  {48000, 48000, 64},   {48000, 44100, 72},   {88200, 44100, 128},
    {96000, 48000, 128}, {96000, 44100, 144}, {192000, 48000, 256}, {192000, 44100, 280},
};

constexpr double kLevel = 0.5;

double decibels(double ratio) { return 20 * std::log10(ratio); }

// Half a second of a sine, read with a speed that is off by this factor.
std::vector<double> readSine(int input, int output, double hertz, double speed) {
    const SincFilter filter(input, output);
    std::vector<float> sine(std::size_t(input / 2 + 4 * filter.taps()));
    for (std::size_t i = 0; i < sine.size(); i++) {
        sine[i] = float(kLevel * std::sin(2 * std::numbers::pi * hertz * double(i) / input));
    }
    std::vector<double> heard;
    double position = filter.taps();
    for (int i = 0; i < output / 2 - 200; i++) {
        const double whole = std::floor(position);
        const float* from = sine.data() + std::ptrdiff_t(whole) - filter.taps() / 2 + 1;
        heard.push_back(filter.at(from, from, position - whole).left);
        position += double(input) / output * speed;
    }
    return heard;
}

struct Tone {
    double level;  // both in decibels, against the sine that went in
    double noise;  // everything that is not the sine
};

// The sine of this frequency that fits best, by least squares.
Tone fitTone(const std::vector<double>& heard, double hertz, int rate) {
    const auto angle = [&](std::size_t i) { return 2 * std::numbers::pi * hertz * double(i) / rate; };
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0;
    for (std::size_t i = 0; i < heard.size(); i++) {
        const double s = std::sin(angle(i)), c = std::cos(angle(i));
        ss += s * s;
        cc += c * c;
        sc += s * c;
        ys += heard[i] * s;
        yc += heard[i] * c;
    }
    const double both = ss * cc - sc * sc;
    const double a = (ys * cc - yc * sc) / both, b = (yc * ss - ys * sc) / both;
    double rest = 0;
    for (std::size_t i = 0; i < heard.size(); i++) rest += std::pow(heard[i] - a * std::sin(angle(i)) - b * std::cos(angle(i)), 2);
    return {decibels(std::hypot(a, b) / kLevel), decibels(std::sqrt(2 * rest / double(heard.size())) / kLevel)};
}

}  // namespace

TEST_CASE("sinc: lengths") {
    for (const Rates& rates : kAllRates) {
        CAPTURE(rates.input);
        CAPTURE(rates.output);
        CHECK(SincFilter(rates.input, rates.output).taps() == rates.taps);
    }
}

TEST_CASE("sinc: it keeps a constant and finds the frame itself") {
    for (const Rates& rates : kAllRates) {
        CAPTURE(rates.input);
        CAPTURE(rates.output);
        const SincFilter filter(rates.input, rates.output);
        const auto taps = std::size_t(filter.taps());
        const std::vector<float> constant(taps, 0.25f);
        double farthest = 0;
        for (int i = 0; i < 1000; i++) {
            const StereoFrame frame = filter.at(constant.data(), constant.data(), i / 1000.0);
            farthest = std::max({farthest, std::abs(frame.left - 0.25), std::abs(frame.right - 0.25)});
        }
        CHECK(farthest <= 0.000001);

        if (rates.input > rates.output) continue;  // the filter then also takes away what the output cannot hold
        std::vector<float> left(taps), right(taps);
        for (std::size_t i = 0; i < taps; i++) {
            left[i] = float(0.9 * std::sin(0.7 * double(i)));
            right[i] = -left[i] / 2;
        }
        const StereoFrame frame = filter.at(left.data(), right.data(), 0);
        CHECK(std::abs(frame.left - left[taps / 2 - 1]) <= 0.000001);
        CHECK(std::abs(frame.right - right[taps / 2 - 1]) <= 0.000001);
    }
}

TEST_CASE("sinc: flat and clean") {
    constexpr double speed = 1.000137;  // as a drift correction would have it, so that every place between two frames is used
    const std::vector<double> upTo20000{100, 1000, 5000, 10000, 15000, 18000, 20000};
    const std::vector<double> upTo11000{100, 1000, 5000, 10000, 11000};
    for (const auto& [input, output] : {std::pair{24000, 48000}, {44100, 44100}, {48000, 48000}, {96000, 48000}, {192000, 48000}}) {
        for (const double hertz : input == 24000 ? upTo11000 : upTo20000) {
            CAPTURE(input);
            CAPTURE(hertz);
            const Tone tone = fitTone(readSine(input, output, hertz, speed), hertz * speed, output);
            CHECK(std::abs(tone.level) <= 0.05);
            CHECK(tone.noise <= -80);
        }
    }
}

TEST_CASE("sinc: nothing is folded back") {
    for (const auto& [input, hertz] : {std::pair{96000, 28000.0}, {96000, 30000.0}, {96000, 40000.0}, {192000, 28000.0},
                                       {192000, 30000.0}, {192000, 40000.0}, {192000, 60000.0}, {192000, 90000.0}}) {
        CAPTURE(input);
        CAPTURE(hertz);
        double power = 0;
        const std::vector<double> heard = readSine(input, 48000, hertz, 1);
        for (const double value : heard) power += value * value;
        CHECK(decibels(std::sqrt(2 * power / double(heard.size())) / kLevel) <= -80);
    }
}
