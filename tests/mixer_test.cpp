// The test app's sound has to be right, or a good recording looks wrong. This runs on the real clock.
#include "mixer.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

using namespace gdr;

namespace {

// A mixer never ends, so neither may its tap.
struct Sound {
    SoundTap& tap = *new SoundTap;
    const Nanos appStart = steadyNow();
    gdrtest::Mixer& mixer = *new gdrtest::Mixer(tap, appStart);
};

struct Heard {
    std::vector<double> beeps;  // when each begins on the app's clock, in ms, by the arrival of its block
    std::vector<double> lengths;
    double longestGap = 0;  // between two blocks, in ms
    std::int64_t frames = 0;
    float loudest = 0;
};

// Everything that has come by the end of so many milliseconds. On a busy PC the sleep takes longer, and so does what follows it,
// while the mixer goes on: that is left out.
Heard listen(Sound& sound, int rate, int milliseconds) {
    const double end = static_cast<double>(steadyNow() - sound.appStart) / kMillisecond + milliseconds;
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    Heard heard;
    SoundBlock block;
    double last = -1, lastLoud = -1000;
    while (sound.tap.pop(block)) {
        const double arrival = static_cast<double>(block.arrival - sound.appStart) / kMillisecond;
        if (arrival >= end) break;
        if (last >= 0) heard.longestGap = std::max(heard.longestGap, arrival - last);
        last = arrival;
        heard.frames += static_cast<std::int64_t>(block.frames());
        for (std::size_t frame = 0; frame < block.frames(); frame += 1) {
            CHECK(block.stereo[frame * 2] == block.stereo[frame * 2 + 1]);
            const float value = std::abs(block.stereo[frame * 2]);
            heard.loudest = std::max(heard.loudest, value);
            if (value < 0.1f) continue;
            const double time = arrival + static_cast<double>(frame) * 1000 / rate;
            if (time - lastLoud > 50) {
                heard.beeps.push_back(time);
                heard.lengths.push_back(0);
            }
            lastLoud = time;
            heard.lengths.back() = time - heard.beeps.back();
        }
    }
    return heard;
}

void checkBeeps(const Heard& heard, std::vector<double> times) {
    REQUIRE(heard.beeps.size() == times.size());
    for (std::size_t i = 0; i < times.size(); i += 1) {
        CHECK(std::abs(heard.beeps[i] - times[i]) < 50);  // a busy PC wakes the thread late
        CHECK(std::abs(heard.lengths[i] - 100) < 50);
    }
}

}  // namespace

TEST_CASE("mixer: a beep in every full second, and silence in between") {
    Sound sound;
    const Heard heard = listen(sound, 44100, 2300);
    checkBeeps(heard, {0, 1000, 2000});
    CHECK(heard.loudest == doctest::Approx(0.5).epsilon(0.01));
    CHECK(std::abs(static_cast<double>(heard.frames) - 2.3 * 44100) < 0.05 * 44100);
}

TEST_CASE("mixer: another rate, and six channels with the beep in the middle one") {
    Sound sound;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    sound.mixer.play(24000, 6);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    sound.tap.discard();
    const Heard heard = listen(sound, 24000, 1000);
    checkBeeps(heard, {1000});
    CHECK(heard.loudest == doctest::Approx(0.5 * 0.7071).epsilon(0.01));
    CHECK(std::abs(static_cast<double>(heard.frames) - 24000) < 0.05 * 24000);
}

TEST_CASE("mixer: mute gives nothing, and leaves every beep whole") {
    Sound sound;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    sound.mixer.mute(700 * kMillisecond);
    const Heard heard = listen(sound, 44100, 2000);
    checkBeeps(heard, {0, 1000, 2000});
    CHECK(std::abs(heard.longestGap - 700) < 50);
    CHECK(std::abs(static_cast<double>(sound.mixer.withheld()) / kMillisecond - 700) < 15);  // whole blocks of 12 ms
}

// The step mute is between two beeps, where nobody hears it. So the mixer has to say itself that it gave nothing.
TEST_CASE("mixer: says how much it held back for the last mute") {
    Sound sound;
    CHECK(sound.mixer.withheld() == 0);
    sound.mixer.mute(300 * kMillisecond);  // from 1150 ms on
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    CHECK(sound.mixer.withheld() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    CHECK(std::abs(static_cast<double>(sound.mixer.withheld()) / kMillisecond - 300) < 15);
    sound.mixer.mute(300 * kMillisecond);
    CHECK(sound.mixer.withheld() == 0);
}

TEST_CASE("mixer: asleep it gives nothing, and it keeps its clock") {
    Sound sound;
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    sound.mixer.sleep(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    sound.tap.discard();
    CHECK(listen(sound, 44100, 200).frames == 0);
    sound.mixer.sleep(false);
    checkBeeps(listen(sound, 44100, 400), {1000});
}
