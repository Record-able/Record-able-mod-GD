#include "mixer.hpp"

#include <sys/prctl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <thread>
#include <vector>

namespace gdrtest {

using gdr::Nanos;

Mixer::Mixer(gdr::SoundTap& tap, Nanos appStart) : tap_(tap), appStart_(appStart) {
    std::thread([this] {
        prctl(PR_SET_NAME, "test-mixer");
        run();
    }).detach();
}

void Mixer::play(int rate, int channels) {
    rate_ = rate;
    channels_ = channels;
}

void Mixer::mute(Nanos length) {
    constexpr Nanos kAfterBeep = 150 * gdr::kMillisecond;
    const Nanos clock = gdr::steadyNow() - appStart_;
    withheld_ = 0;  // what it is about begins later
    muteFrom_ = (clock / gdr::kSecond + 1) * gdr::kSecond + kAfterBeep;
    muteUntil_ = muteFrom_ + length;
}

void Mixer::run() {
    constexpr std::uint32_t kBlock = 512;  // frames
    constexpr double kBeep = 100;          // ms of every second
    constexpr double kTone = 2 * std::numbers::pi * 1000;
    std::vector<float> block;
    Nanos begun = 0;      // on the app's clock, the first frame in this format
    std::int64_t at = 0;  // the next frame since then
    int rate = 0;
    for (;;) {
        if (const int wanted = rate_; wanted != rate) {
            begun = gdr::steadyNow() - appStart_;
            at = 0;
            rate = wanted;
        }
        const int channels = channels_;
        const Nanos start = begun + at * gdr::kSecond / rate;
        std::this_thread::sleep_for(std::chrono::nanoseconds(start - (gdr::steadyNow() - appStart_)));

        block.assign(static_cast<std::size_t>(kBlock) * channels, 0);
        for (std::uint32_t frame = 0; frame < kBlock; frame += 1) {
            const double inSecond = std::fmod(static_cast<double>(begun) / gdr::kSecond + static_cast<double>(at + frame) / rate, 1);
            if (inSecond * 1000 >= kBeep) continue;
            const auto value = static_cast<float>(0.5 * std::sin(kTone * inSecond));
            float* const side = block.data() + static_cast<std::size_t>(frame) * channels;
            if (channels == 6) side[2] = value;
            else std::fill_n(side, channels, value);
        }
        at += kBlock;
        const bool muted = start >= muteFrom_ && start < muteUntil_;
        if (muted) withheld_ += kBlock * gdr::kSecond / rate;
        if (asleep_ || muted) continue;
        tap_.push(block.data(), kBlock, channels, gdr::steadyNow());
    }
}

}  // namespace gdrtest
