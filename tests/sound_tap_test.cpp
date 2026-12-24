#include "core/sound_tap.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>
#include <vector>

using namespace gdr;

namespace {

// What the last of these frames becomes on its way through a tap.
void checkMix(int channels, const std::vector<float>& samples, double left, double right) {
    CAPTURE(channels);
    const auto tap = std::make_unique<SoundTap>();
    const auto frames = std::uint32_t(samples.size()) / std::uint32_t(channels);
    tap->push(samples.data(), frames, channels, 1);
    SoundBlock block;
    REQUIRE(tap->pop(block));
    REQUIRE(block.frames() == frames);
    CHECK(std::abs(block.stereo[2 * frames - 2] - left) <= 0.00001);
    CHECK(std::abs(block.stereo[2 * frames - 1] - right) <= 0.00001);
}

}  // namespace

TEST_CASE("tap: a stereo block comes out unchanged") {
    const auto tap = std::make_unique<SoundTap>();
    std::vector<float> samples(1024);
    std::iota(samples.begin(), samples.end(), 0.0f);
    tap->push(samples.data(), 512, 2, 123);

    SoundBlock block;
    REQUIRE(tap->pop(block));
    CHECK(block.arrival == 123);
    CHECK(block.frames() == 512);
    CHECK(block.lostBefore == 0);
    CHECK(block.stereo == samples);
    CHECK_FALSE(tap->pop(block));
}

TEST_CASE("tap: it mixes down like FMOD") {
    checkMix(1, {1.0f}, 0.70710678, 0.70710678);
    checkMix(1, {-0.5f}, -0.35355339, -0.35355339);
    checkMix(3, {0.1f, 0.2f, 0.4f}, 0.382843, 0.482843);
    checkMix(4, {0.1f, 0.2f, 0.3f, 0.5f}, 0.312132, 0.553553);
    checkMix(5, {0.1f, 0.2f, 0.4f, 0.3f, 0.5f}, 0.594975, 0.836396);
    checkMix(6, {0.1f, 0.2f, 0.4f, 0.9f, 0.3f, 0.5f}, 0.594975, 0.836396);  // 0.9 is the LFE channel
    checkMix(7, {0.1f, 0.2f, 0.4f, 0.3f, 0.5f, 0.6f, 0.7f}, 0.952575, 1.253596);
    checkMix(8, {0.1f, 0.2f, 0.4f, 0.9f, 0.3f, 0.5f, 0.6f, 0.7f}, 0.952575, 1.253596);
    const std::vector<float> twoFramesOf12{0.1f, 0.2f, 0.4f, 0.9f, 0.3f, 0.5f, 0.6f, 0.7f, 5, 5, 5, 5,
                                           0.1f, 0.2f, 0.4f, 0.9f, 0.3f, 0.5f, 0.6f, 0.7f, 5, 5, 5, 5};
    checkMix(12, twoFramesOf12, 0.952575, 1.253596);
}

TEST_CASE("tap: no samples are silence") {
    const auto tap = std::make_unique<SoundTap>();
    const std::vector<float> samples(std::size_t(SoundTap::kRingFrames) * 2, 0.5f);
    SoundBlock block;
    const auto checkSilence = [&](const float* from, int channels) {
        CAPTURE(channels);
        // Something else first, so that the zeros have to be written, and 100 frames more, so that the block goes round the end.
        tap->push(samples.data(), SoundTap::kRingFrames, 2, 1);
        REQUIRE(tap->pop(block));
        tap->push(samples.data(), SoundTap::kRingFrames - 100, 2, 1);
        REQUIRE(tap->pop(block));

        tap->push(from, 512, channels, 9);
        REQUIRE(tap->pop(block));
        CHECK(block.frames() == 512);
        CHECK(block.arrival == 9);
        CHECK(std::ranges::all_of(block.stereo, [](float value) { return value == 0; }));
        CHECK_FALSE(tap->pop(block));
        tap->push(samples.data(), SoundTap::kRingFrames - 412, 2, 1);  // back to the ring's beginning
        REQUIRE(tap->pop(block));
    };
    checkSilence(nullptr, 0);
    checkSilence(nullptr, 2);
    checkSilence(samples.data(), 0);
    checkSilence(samples.data(), -1);
}

TEST_CASE("tap: an empty block stays a block") {
    const auto tap = std::make_unique<SoundTap>();
    const float sample = 1;
    tap->push(&sample, 0, 2, 5);
    SoundBlock block;
    REQUIRE(tap->pop(block));
    CHECK(block.frames() == 0);
    CHECK(block.arrival == 5);
    CHECK_FALSE(tap->pop(block));
}

TEST_CASE("tap: round the ring with changing sizes and channels") {
    const auto tap = std::make_unique<SoundTap>();
    std::uint32_t pushed = 0, popped = 0, wrong = 0;
    std::vector<float> samples;
    SoundBlock block;
    for (int i = 0; i < 3000; i++) {
        const auto frames = std::uint32_t(1 + (i * 37) % 1024);
        const int channels = i % 3 == 0 ? 1 : 2;
        samples.clear();
        for (std::uint32_t k = 0; k < frames; k++, pushed++) {
            samples.insert(samples.end(), std::size_t(channels), float(pushed % 65536));
        }
        tap->push(samples.data(), frames, channels, i);
        if (i % 2 == 0) continue;
        while (tap->pop(block)) {
            const double gain = block.arrival % 3 == 0 ? 0.70710678 : 1;
            for (std::size_t k = 0; k < block.frames(); k++, popped++) {
                const double expected = gain * (popped % 65536);
                wrong += std::abs(block.stereo[2 * k] - expected) > expected * 0.000001;
                wrong += block.stereo[2 * k + 1] != block.stereo[2 * k];
            }
        }
    }
    CHECK(wrong == 0);
    CHECK(popped == pushed);
    CHECK(tap->lostFrames() == 0);
}

TEST_CASE("tap: what a full ring drops is counted") {
    const auto tap = std::make_unique<SoundTap>();
    const std::vector<float> samples(1024, 0.5f);
    for (int i = 0; i < 260; i++) tap->push(samples.data(), 512, 2, i);
    CHECK(tap->lostFrames() == 2048);

    SoundBlock block;
    REQUIRE(tap->pop(block));
    CHECK(block.arrival == 0);
    tap->push(samples.data(), 512, 2, 1000);
    int blocks = 1;
    for (; tap->pop(block); blocks++) CHECK(block.lostBefore == (block.arrival == 1000 ? 2048 : 0));
    CHECK(blocks == 257);
    CHECK(block.arrival == 1000);

    // The loss is reported once, and a block larger than the whole ring can only be lost.
    tap->push(samples.data(), 512, 2, 1001);
    REQUIRE(tap->pop(block));
    CHECK(block.lostBefore == 0);
    tap->push(nullptr, SoundTap::kRingFrames + 1, 2, 1002);
    CHECK_FALSE(tap->pop(block));
    CHECK(tap->lostFrames() == 2048 + SoundTap::kRingFrames + 1);
}

TEST_CASE("tap: it can run out of block records") {
    const auto tap = std::make_unique<SoundTap>();
    const std::vector<float> samples(128, 0.5f);
    for (int i = 0; i < 1030; i++) tap->push(samples.data(), 64, 2, i);
    CHECK(tap->lostFrames() == 384);
}

TEST_CASE("tap: discard forgets the old blocks") {
    const auto tap = std::make_unique<SoundTap>();
    const std::vector<float> old(1024, 0.5f), fresh(1024, 0.25f);
    for (int i = 0; i < 10; i++) tap->push(old.data(), 512, 2, i);
    tap->discard();
    tap->push(fresh.data(), 512, 2, 77);

    SoundBlock block;
    REQUIRE(tap->pop(block));
    CHECK(block.arrival == 77);
    CHECK(block.stereo == fresh);
    CHECK_FALSE(tap->pop(block));

    // The room of the discarded blocks is free again.
    tap->discard();
    for (int i = 0; i < 256; i++) tap->push(old.data(), 512, 2, i);
    tap->discard();
    for (int i = 0; i < 256; i++) tap->push(old.data(), 512, 2, i);
    CHECK(tap->lostFrames() == 0);
}
