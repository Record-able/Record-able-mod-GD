#include "support/fake_mixer.hpp"

#include <algorithm>
#include <cmath>

namespace gdr::test {

namespace {

constexpr double kNever = 1e300;

class Random {
public:
    explicit Random(std::uint32_t seed) : state_(seed) {}
    // From 0 up to 1, without the 1.
    double next() {
        state_ = state_ * 1664525u + 1013904223u;
        return double(state_ >> 8) / 16777216.0;
    }

private:
    std::uint32_t state_;
};

}  // namespace

std::vector<FakeMixer::Block> FakeMixer::run(double seconds) const {
    std::vector<Block> made;
    Random random(seed);
    const double period = deviceMs / 1000 / (1 + devicePpm * 1e-6);
    double ringSize = double(blockFrames) * ringBlocks;
    double inRing = ringSize;
    double owed = 0;       // the part of a frame that the device has not taken yet
    double suspended = 0;  // all suspensions so far
    double wake = kNever;  // when the mixer thread runs next
    std::int64_t nextFrame = 0;

    const auto mix = [&] {
        double time = wake;
        wake = kNever;
        if (time > growAt) ringSize = double(blockFrames) * (ringBlocks + growBy);
        for (; inRing + blockFrames <= ringSize; inRing += blockFrames) {
            const double begun = time;
            time += mixMs / 1000;
            made.push_back({begun, time, nextFrame, random.next() < lossChance});
            nextFrame += blockFrames;
        }
    };

    for (std::int64_t portion = 0;; portion++) {
        double time = suspended + double(portion) * period;
        for (const Pause& pause : suspends) {
            if (time < pause.at || time >= pause.at + pause.length) continue;
            suspended += pause.length;
            time += pause.length;
        }
        // In order of time: a mixer thread that was late sees only what the device had taken until then.
        if (wake <= time) mix();
        if (time > seconds) return made;

        owed += deviceMs / 1000 * rate;
        const double taken = std::floor(owed);
        owed -= taken;
        inRing = std::max(0.0, inRing - taken);  // what is missing was silence for the player, and that time is lost

        double woken = time + random.next() * wakeMs / 1000;
        if (spikeEvery > 0 && random.next() * spikeEvery < 1) woken += random.next() * spikeMs / 1000;
        for (const Pause& stall : stalls) {
            if (woken >= stall.at && woken < stall.at + stall.length) woken = stall.at + stall.length;
        }
        wake = std::min(wake, woken);
    }
}

}  // namespace gdr::test
