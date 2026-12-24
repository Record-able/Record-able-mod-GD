#include "core/sound_timeline.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

#include "support/fake_mixer.hpp"

using namespace gdr;
using test::FakeMixer;

namespace {

using Pcm = std::vector<std::int16_t>;  // left, right, left, right

Nanos nanos(double seconds) { return Nanos(std::llround(seconds * 1e9)); }

// The sound thread in simulated time: every 20 ms it adds the blocks that have arrived and takes what is final. The video begins at
// second 0. `sample` gives the sound of an input frame, `hear` gets every portion of the output.
template <class Sample, class Hear>
SoundStats play(const FakeMixer& mixer, const std::vector<FakeMixer::Block>& blocks, double seconds, Nanos offset, Sample sample,
                Hear hear) {
    SoundTimeline timeline({.inputRate = mixer.rate, .outputRate = soundOutputRate(mixer.rate), .start = 0, .offset = offset});
    SoundBlock block;
    std::uint32_t lost = 0;
    std::size_t next = 0;
    const auto addUntil = [&](double time) {
        for (; next < blocks.size() && blocks[next].arrival <= time; next++) {
            if (blocks[next].lost) {
                lost += std::uint32_t(mixer.blockFrames);
                continue;
            }
            block.arrival = nanos(blocks[next].arrival);
            block.lostBefore = lost;
            lost = 0;
            block.stereo.clear();
            for (int i = 0; i < mixer.blockFrames; i++) block.stereo.insert(block.stereo.end(), 2, sample(blocks[next].first + i));
            timeline.add(block);
        }
    };
    Pcm pcm;
    std::int64_t frames = 0;
    const auto passOn = [&] {
        frames += std::int64_t(pcm.size() / 2);
        hear(pcm);
        pcm.clear();
    };
    for (int tick = 1; tick * 0.02 < seconds; tick++) {
        addUntil(tick * 0.02);
        timeline.take(nanos(tick * 0.02), pcm);
        REQUIRE(timeline.framesOut() == frames + std::int64_t(pcm.size() / 2));
        passOn();
    }
    addUntil(std::numeric_limits<double>::infinity());
    timeline.finish(nanos(seconds), pcm);
    passOn();
    CHECK(timeline.framesOut() == frames);
    CHECK(timeline.stats().framesOut == frames);
    return timeline.stats();
}

struct Recorded {
    Pcm pcm;
    SoundStats stats;

    std::size_t frames() const { return pcm.size() / 2; }
    int left(std::size_t frame) const { return pcm[2 * frame]; }
    int right(std::size_t frame) const { return pcm[2 * frame + 1]; }
    // The largest difference between two neighbouring values of a side. A click is a large one.
    int largestStep() const {
        int most = 0;
        for (std::size_t i = 2; i < pcm.size(); i++) most = std::max(most, std::abs(pcm[i] - pcm[i - 2]));
        return most;
    }
    // The loudest left value between two moments, in seconds of 44100 frames.
    int loudest(double from, double to) const {
        int most = 0;
        for (auto i = std::size_t(from * 44100); i < std::size_t(to * 44100); i++) most = std::max(most, std::abs(left(i)));
        return most;
    }
};

template <class Sample>
Recorded record(const FakeMixer& mixer, const std::vector<FakeMixer::Block>& blocks, double seconds, Sample sample) {
    Recorded recorded;
    recorded.stats = play(mixer, blocks, seconds, 0, sample,
                          [&](const Pcm& pcm) { recorded.pcm.insert(recorded.pcm.end(), pcm.begin(), pcm.end()); });
    return recorded;
}

auto constant(float value) {
    return [value](std::int64_t) { return value; };
}

auto tone(int rate) {
    return [rate](std::int64_t frame) { return float(0.5 * std::sin(2 * std::numbers::pi * 1000 * double(frame % rate) / rate)); };
}

// Blocks of 512 frames at 44100 Hz without any unevenness.
std::vector<FakeMixer::Block> evenBlocks(double from, double to) {
    std::vector<FakeMixer::Block> blocks;
    for (std::int64_t frame = 0; from + double(frame) / 44100 <= to; frame += 512) {
        const double time = from + double(frame) / 44100;
        blocks.push_back({.mixed = time, .arrival = time, .first = frame});
    }
    return blocks;
}

// Finds the short sounds of listen() in the output, each at its loudest frame.
class TopFinder {
public:
    void hear(const Pcm& pcm) {
        for (std::size_t i = 0; i < pcm.size(); i += 2, frame_++) {
            const int level = std::abs(int(pcm[i]));
            if (level > 8000) {
                if (quiet_ > 60) tops.push_back(frame_);
                if (quiet_ > 60 || level > best_) {
                    tops.back() = frame_;
                    best_ = level;
                }
                quiet_ = 0;
            } else {
                quiet_ += 1;
            }
        }
    }

    std::vector<std::int64_t> tops;

private:
    std::int64_t frame_ = 0;
    int quiet_ = 1000;
    int best_ = 0;
};

struct Listening {
    struct Sound {
        double call = 0;   // when the game played it, in seconds
        double error = 0;  // how much later than that, and than the sound offset, it is in the video, in ms
    };
    std::vector<Sound> found;
    int played = 0;
    std::int64_t tops = 0;  // sounds in the output
    std::int64_t frames = 0;
    double silentMs = 0;
    std::int64_t lostBlocks = 0;
    SoundStats stats;

    double mean(double from, double to) const {
        double sum = 0;
        int count = 0;
        for (const Sound& sound : found) {
            if (sound.call < from || sound.call >= to) continue;
            sum += sound.error;
            count += 1;
        }
        REQUIRE(count > 0);
        return sum / count;
    }
};

// The game plays a sound of 2 ms every 0.5037 s. FMOD mixes it into the next block that it begins.
Listening listen(const FakeMixer& mixer, double seconds, Nanos offset = 0) {
    const std::vector<FakeMixer::Block> blocks = mixer.run(seconds);
    const int outputRate = soundOutputRate(mixer.rate);
    Listening result;

    struct Played {
        double call;
        std::int64_t first;
    };
    std::vector<Played> played;
    for (int i = 1; i * 0.5037 < seconds - 0.7; i++) {
        const double call = i * 0.5037;
        const auto block = std::ranges::lower_bound(blocks, call, {}, &FakeMixer::Block::mixed);
        if (block == blocks.end() || block->lost || block->mixed - call > 0.1) continue;  // nobody could hear it in time
        played.push_back({call, block->first});
    }

    const int length = mixer.rate / 500;
    std::size_t next = 0;
    const auto sample = [&](std::int64_t frame) {
        while (next < played.size() && frame >= played[next].first + length) next++;
        if (next == played.size() || frame < played[next].first) return 0.0f;
        return float(0.45 * (1 - std::cos(2 * std::numbers::pi * double(frame - played[next].first) / length)));
    };
    TopFinder finder;
    result.stats = play(mixer, blocks, seconds, offset, sample, [&](const Pcm& pcm) {
        finder.hear(pcm);
        result.frames += std::int64_t(pcm.size() / 2);
    });

    std::size_t top = 0;
    for (const Played& sound : played) {
        const double wanted = sound.call + double(offset) / 1e9;
        const auto time = [&] { return double(finder.tops[top]) / outputRate - 0.001; };  // the top is 1 ms after the start
        while (top < finder.tops.size() && time() < wanted - 0.2) top++;
        if (top == finder.tops.size() || time() >= wanted + 0.2) continue;
        result.found.push_back({sound.call, (time() - wanted) * 1000});
        top++;
    }
    result.played = int(played.size());
    result.tops = std::int64_t(finder.tops.size());
    result.silentMs = double(result.stats.silentFrames) * 1000 / outputRate;
    result.lostBlocks = std::ranges::count_if(blocks, &FakeMixer::Block::lost);
    return result;
}

// Every sound is there once, and at most so many ms early (negative) or late.
void checkErrors(const Listening& heard, double earliest, double latest) {
    CHECK(heard.played > 0);
    CHECK(int(heard.found.size()) == heard.played);
    CHECK(heard.tops == heard.played);
    if (heard.found.empty()) return;
    const auto [least, most] = std::ranges::minmax(heard.found, {}, &Listening::Sound::error);
    CHECK(least.error >= earliest);
    CHECK(most.error <= latest);
}

void checkBreaks(const SoundStats& stats, int gaps, int skips) {
    CHECK(stats.gaps == gaps);
    CHECK(stats.skips == skips);
}

// How much later than it was mixed each block from between two moments is in the video, in ms. The sound rises steadily for a second
// from 0.2 s before them, so each level of the output tells which input frame it is.
std::vector<double> blockErrors(const FakeMixer& mixer, const std::vector<FakeMixer::Block>& blocks, double from, double to,
                                SoundStats& stats) {
    constexpr double rise = 0.9 / 44100;
    const std::int64_t zero = std::ranges::lower_bound(blocks, from - 0.2, {}, &FakeMixer::Block::mixed)->first;
    const Recorded recorded = record(mixer, blocks, 5, [&](std::int64_t frame) {
        return frame < zero || frame >= zero + 44100 ? 0.0f : float(double(frame - zero) * rise);
    });
    stats = recorded.stats;
    std::vector<double> errors;
    for (const FakeMixer::Block& block : blocks) {
        if (block.mixed < from || block.mixed >= to) continue;
        const std::int64_t middle = block.first + mixer.blockFrames / 2;
        const double level = double(middle - zero) * rise * 32767;
        for (std::size_t i = 16; i + 16 < recorded.frames(); i++) {
            if (std::abs(recorded.left(i) - level) > 0.7) continue;
            // A fade also passes through this level, but not at this pace.
            if (std::abs(recorded.left(i + 16) - recorded.left(i - 16) - 32 * rise * 32767) > 3) continue;
            errors.push_back((double(i) / 44100 - block.mixed) * 1000 - mixer.blockFrames / 2 / 44.1);
            break;
        }
    }
    return errors;
}

std::vector<FakeMixer::Pause> stallsEveryFiveSeconds(double length) {
    std::vector<FakeMixer::Pause> stalls;
    for (int i = 1; i <= 11; i++) stalls.push_back({5.0 * i + 0.0013, length});
    return stalls;
}

}  // namespace

TEST_CASE("timeline: the rate of the sound in the video") {
    for (const int rate : {11025, 22050, 44100, 88200, 176400}) CHECK(soundOutputRate(rate) == 44100);
    for (const int rate : {8000, 16000, 24000, 32000, 48000, 96000, 192000}) CHECK(soundOutputRate(rate) == 48000);
}

TEST_CASE("timeline: without any block it is silence") {
    SoundTimeline timeline({});
    Pcm pcm;
    timeline.take(kSecond, pcm);
    CHECK(pcm.size() / 2 == 33011);  // 0.75 s, without the 64 frames that wait for a fade
    CHECK(timeline.framesOut() == 33011);
    timeline.finish(10 * kSecond, pcm);
    CHECK(pcm.size() / 2 == 441000);
    CHECK(timeline.framesOut() == 441000);
    CHECK(timeline.stats().silentFrames == 441000);
    CHECK(std::ranges::all_of(pcm, [](int value) { return value == 0; }));

    // With an offset, sound that has yet to arrive may belong up to that much before now, but never after it.
    for (const auto& [offset, frames] : {std::pair{200 * kMillisecond, 33011}, {-500 * kMillisecond, 10961}}) {
        SoundTimeline moved({.offset = offset});
        Pcm some;
        moved.take(kSecond, some);
        CHECK(some.size() / 2 == std::size_t(frames));
    }

    SoundTimeline later({.start = 5 * kSecond});
    Pcm none;
    later.take(kSecond, none);
    CHECK(none.empty());
    CHECK(later.framesOut() == 0);
    later.finish(5100 * kMillisecond, none);
    CHECK(none.size() / 2 == 4410);
}

TEST_CASE("timeline: a first block that comes late") {
    const Recorded recorded = record({}, evenBlocks(3, 5), 5, constant(0.5f));
    REQUIRE(recorded.frames() == 220500);
    const auto first = std::ranges::find_if(recorded.pcm, [](int value) { return value != 0; }) - recorded.pcm.begin();
    CHECK(std::abs(first / 2 - 132300) <= 3);
    CHECK(std::abs(recorded.stats.silentFrames - 132300) <= 1);
    checkBreaks(recorded.stats, 0, 0);
    CHECK(recorded.left(140000) == 16384);
    CHECK(recorded.right(140000) == 16384);
    CHECK(recorded.left(220499) == 0);
    CHECK(recorded.right(220499) == 0);
}

TEST_CASE("timeline: a mixer that starts unevenly does not move its sound") {
    std::vector<FakeMixer::Block> blocks = evenBlocks(3, 5);
    for (int i = 0; i < 3; i++) blocks[std::size_t(i)].arrival = blocks[3].arrival;
    const Recorded recorded = record({}, blocks, 5, constant(0.5f));
    CHECK(std::abs(recorded.stats.silentFrames - 132300) <= 1);
    checkBreaks(recorded.stats, 0, 0);
}

TEST_CASE("timeline: no click where sound begins and ends") {
    std::vector<FakeMixer::Block> blocks = evenBlocks(1, 3);
    blocks.erase(blocks.begin() + 50, blocks.begin() + 100);
    const Recorded recorded = record({}, blocks, 4, constant(0.5f));
    checkBreaks(recorded.stats, 1, 0);
    CHECK(recorded.loudest(0, 4) >= 16384);
    CHECK(recorded.largestStep() <= 512);  // a straight fade over 64 frames has steps of 256
}

TEST_CASE("timeline: a sound thread that comes late finds everything in its place") {
    SoundTimeline timeline({});
    const std::vector<float> loud(1024, 0.5f);
    for (const auto& [from, to] : {std::pair{0.5, 0.6}, {1.5, 2.0}}) {
        for (const FakeMixer::Block& block : evenBlocks(from, to)) timeline.add({.arrival = nanos(block.arrival), .stereo = loud});
    }
    Pcm pcm;
    timeline.finish(2 * kSecond, pcm);
    REQUIRE(pcm.size() / 2 == 88200);
    checkBreaks(timeline.stats(), 1, 0);
    CHECK(pcm[2 * 22000] == 0);
    CHECK(pcm[2 * 22150] == 16384);
    CHECK(pcm[2 * 27000] == 0);
    CHECK(pcm[2 * 66100] == 0);
    CHECK(pcm[2 * 66250] == 16384);
}

TEST_CASE("timeline: a block that comes after its place was written is left out") {
    SoundTimeline timeline({});
    const std::vector<float> loud(1024, 0.5f);
    Pcm pcm;
    timeline.add({.arrival = 0, .stereo = loud});
    timeline.take(kSecond, pcm);
    const std::size_t before = pcm.size();
    timeline.add({.arrival = 500 * kMillisecond, .stereo = loud});
    timeline.finish(2 * kSecond, pcm);
    CHECK(pcm.size() / 2 == 88200);
    CHECK(std::all_of(pcm.begin() + std::ptrdiff_t(before), pcm.end(), [](int value) { return value == 0; }));
    CHECK(timeline.stats().skippedFrames == 512);
}

TEST_CASE("timeline: sound from before the first picture is left out") {
    const Recorded recorded = record({}, evenBlocks(-1, 5), 5, constant(0.5f));
    REQUIRE(recorded.frames() == 220500);
    CHECK(recorded.left(100) == 16384);  // after the fade
    CHECK(recorded.stats.silentFrames == 0);
    CHECK(recorded.stats.skippedFrames == 0);  // the mixer did not run ahead
    checkBreaks(recorded.stats, 0, 0);
}

TEST_CASE("timeline: a lost block becomes silence") {
    std::vector<FakeMixer::Block> blocks = evenBlocks(0, 2);
    blocks[40].lost = true;
    const Recorded recorded = record({}, blocks, 2, constant(0.5f));
    CHECK(recorded.stats.lostFrames == 512);
    checkBreaks(recorded.stats, 0, 0);
    std::size_t from = 10000;
    while (from < 40000 && recorded.left(from) != 0) from++;
    CHECK(std::abs(double(from) - 20480) <= 70);
    int silent = 0;
    for (std::size_t i = 10000; i < 40000; i++) silent += recorded.left(i) == 0;
    CHECK(silent >= 440);
    CHECK(silent <= 520);
    CHECK(recorded.left(from + 600) == 16384);
    CHECK(recorded.largestStep() <= 512);  // no click on either side

    // More input frames than output frames.
    const FakeMixer fast{.rate = 192000, .blockFrames = 1024, .deviceMs = 10};
    std::vector<FakeMixer::Block> many = fast.run(2);
    many[200].lost = true;
    const Recorded slower = record(fast, many, 2, constant(0.5f));
    CHECK(slower.stats.lostFrames == 1024);
    checkBreaks(slower.stats, 0, 0);
    CHECK(slower.largestStep() <= 512);
}

TEST_CASE("timeline: the time of lost blocks is no pause of the mixer") {
    std::vector<FakeMixer::Block> blocks = evenBlocks(0, 1);
    for (std::size_t i = 40; i < 60; i++) blocks[i].lost = true;
    blocks.resize(62);
    for (std::size_t i = 60; i < 62; i++) blocks[i].arrival += 0.02;  // one half of a burst
    checkBreaks(record({}, blocks, 2, constant(0.5f)).stats, 0, 0);
}

TEST_CASE("timeline: what was lost before the first block is no sound to wait for") {
    SoundTimeline timeline({});
    // The tap was full for hours before this recording. As silence in front of the block it would need gigabytes.
    timeline.add({.arrival = 0, .lostBefore = 4'000'000'000, .stereo = std::vector<float>(88200, 0.5f)});
    Pcm pcm;
    timeline.finish(kSecond, pcm);
    CHECK(pcm.size() / 2 == 44100);
    CHECK(pcm[2 * 22050] == 16384);
}

TEST_CASE("timeline: it keeps level and length") {
    const FakeMixer mixer;
    const Recorded recorded = record(mixer, mixer.run(60), 60, tone(44100));
    REQUIRE(recorded.frames() == 2646000);
    const int loudest = recorded.loudest(0, 60);
    CHECK(loudest >= 16300);
    CHECK(loudest <= 16420);
    checkBreaks(recorded.stats, 0, 0);
    CHECK(std::abs(recorded.stats.latenessMs) <= 3);
    CHECK(recorded.stats.worstLatenessMs >= std::abs(recorded.stats.latenessMs));
    CHECK(recorded.stats.worstLatenessMs <= 5);
}

TEST_CASE("timeline: it clamps, and bad numbers do no harm") {
    const FakeMixer mixer;
    const std::vector<FakeMixer::Block> blocks = mixer.run(60);
    for (const float level : {1.7f, -1.7f}) {
        const Recorded recorded = record(mixer, blocks, 60, constant(level));
        const int expected = level > 0 ? 32767 : -32767;
        int others = 0;
        for (std::size_t i = 44100; i < 441000; i++) others += recorded.left(i) != expected || recorded.right(i) != expected;
        CHECK(others == 0);
    }

    const Recorded recorded = record(mixer, blocks, 60, [](std::int64_t frame) {
        if (frame % 1000 == 0) return std::numeric_limits<float>::quiet_NaN();
        if (frame % 1000 == 2) return std::numeric_limits<float>::infinity();
        return 0.25f;
    });
    int harmed = 0;
    for (std::size_t i = 44100; i < 441000; i++) harmed += std::abs(recorded.left(i) - 8192) > 8000;
    CHECK(harmed <= 397 * 32);  // for each pair of bad numbers. Unchanged, each would spoil all 64 frames that it reaches
}

TEST_CASE("timeline: the pitch is right at every rate") {
    for (const int rate : {22050, 24000, 44100, 48000, 96000, 192000}) {
        CAPTURE(rate);
        FakeMixer mixer{.rate = rate};
        if (rate >= 96000) {
            mixer.blockFrames = 1024;
            mixer.deviceMs = 10;
        }
        const auto outputRate = std::size_t(soundOutputRate(rate));
        const Recorded recorded = record(mixer, mixer.run(10), 10, tone(rate));
        REQUIRE(recorded.frames() == 10 * outputRate);
        int waves = 0;
        for (std::size_t i = outputRate; i < 9 * outputRate; i++) waves += recorded.left(i) < 0 && recorded.left(i + 1) >= 0;
        CHECK(std::abs(waves - 8000) <= 2);
        checkBreaks(recorded.stats, 0, 0);
    }
}

TEST_CASE("timeline: a normal mixer is taken as it is") {
    // 10 ms gives the rhythm of the first phone test: blocks 8 to 22 ms apart.
    for (const double deviceMs : {4.0, 10.0, 20.0, 2048 / 44.1}) {
        CAPTURE(deviceMs);
        const Listening heard = listen({.deviceMs = deviceMs}, 120);
        CHECK(heard.played == 236);
        checkErrors(heard, -20, 32);
        checkBreaks(heard.stats, 0, 0);
        CHECK(heard.mean(0, 120) >= 3);
        CHECK(heard.mean(0, 120) <= 11);
    }
    for (const FakeMixer& mixer : {FakeMixer{.blockFrames = 1024}, FakeMixer{.rate = 24000}}) {
        CAPTURE(mixer.rate);
        const Listening heard = listen(mixer, 120);
        CHECK(heard.played == 236);
        checkErrors(heard, -20, 40);
        checkBreaks(heard.stats, 0, 0);
    }
}

TEST_CASE("timeline: no drift in 30 minutes") {
#ifdef __SANITIZE_ADDRESS__
    constexpr double seconds = 180;  // the whole length takes two minutes with the address checker and shows it nothing new
#else
    constexpr double seconds = 1800;
#endif
    for (const double ppm : {200.0, -200.0}) {
        CAPTURE(ppm);
        const Listening heard = listen({.devicePpm = ppm}, seconds);
        CHECK(std::abs(heard.mean(seconds - 60, seconds) - heard.mean(0, 60)) <= 1);
        checkErrors(heard, -20, 30);
        checkBreaks(heard.stats, 0, 0);
        const double inUse = ppm > 0 ? heard.stats.clockPpm : -heard.stats.clockPpm;
        CHECK(inUse >= 100);
        CHECK(inUse <= 300);
    }
}

TEST_CASE("timeline: a clock that is off by more than the correction may be") {
    const Listening heard = listen({.devicePpm = -3000}, 58);  // ends shortly before one of the jumps
    CHECK(heard.stats.clockPpm == doctest::Approx(-1000));
    CHECK(heard.stats.gaps > 0);  // a short one now and then keeps the sound in its place
    CHECK(heard.stats.gaps <= 8);
    CHECK(heard.stats.skips == 0);
    checkErrors(heard, -30, 30);
}

TEST_CASE("timeline: a suspension of 5 seconds becomes silence") {
    const FakeMixer mixer{.suspends = {{10.003, 5}}};
    const Listening heard = listen(mixer, 30);
    checkBreaks(heard.stats, 1, 0);
    CHECK(heard.frames == 1323000);
    CHECK(heard.silentMs >= 4990);
    CHECK(heard.silentMs <= 5030);
    checkErrors(heard, -20, 30);

    const Recorded recorded = record(mixer, mixer.run(30), 30, tone(44100));
    CHECK(recorded.loudest(9.8, 9.95) >= 16300);
    CHECK(recorded.loudest(10.1, 14.9) == 0);
    CHECK(recorded.loudest(15.1, 15.3) >= 16300);
}

TEST_CASE("timeline: a starved mixer") {
    SUBCASE("100 ms, longer than the ring") {
        const Listening heard = listen({.stalls = stallsEveryFiveSeconds(0.1)}, 60);
        checkBreaks(heard.stats, 11, 0);
        CHECK(heard.silentMs >= 550);
        CHECK(heard.silentMs <= 700);
        checkErrors(heard, -20, 45);
        CHECK(heard.stats.worstLatenessMs <= 5);  // blocks from before a gap do not count after it
    }
    SUBCASE("30 ms, which the ring covers") {
        const Listening heard = listen({.stalls = stallsEveryFiveSeconds(0.03)}, 60);
        checkBreaks(heard.stats, 0, 0);
        checkErrors(heard, -20, 30);
    }
    SUBCASE("late now and then") {
        const Listening heard = listen({.spikeEvery = 20, .spikeMs = 15}, 60);
        checkBreaks(heard.stats, 0, 0);
        checkErrors(heard, -30, 30);
    }
}

TEST_CASE("timeline: sound between two breaks that are close together") {
    for (const double deviceMs : {10.0, 20.0}) {
        for (const double length : {0.1, 0.15}) {
            for (const double between : {0.04, 0.06, 0.08, 0.1}) {
                CAPTURE(deviceMs);
                CAPTURE(length);
                CAPTURE(between);
                const std::vector<FakeMixer::Pause> breaks{{3.0013, length}, {3.0013 + length + between, length}};
                const double from = breaks[0].at + length;
                for (const bool suspended : {true, false}) {
                    CAPTURE(suspended);
                    FakeMixer mixer{.deviceMs = deviceMs};
                    (suspended ? mixer.suspends : mixer.stalls) = breaks;
                    const std::vector<FakeMixer::Block> blocks = mixer.run(5);
                    SoundStats stats;
                    const std::vector<double> errors = blockErrors(mixer, blocks, from, from + between, stats);
                    checkBreaks(stats, 2, 0);
                    REQUIRE(errors.size() >= 2);
                    CHECK(std::ranges::min(errors) >= (suspended ? -12 : -45));  // a stalled mixer fills its ring at once afterwards
                    CHECK(std::ranges::max(errors) <= (suspended ? 12 : 20));
                }
            }
        }
    }
}

TEST_CASE("timeline: a new output device takes more blocks at once") {
    const Listening heard = listen({.growAt = 20, .growBy = 8}, 60);
    checkBreaks(heard.stats, 0, 1);
    CHECK(std::abs(heard.stats.skippedFrames - 8 * 512) <= 1024);
    checkErrors(heard, -20, 30);
    CHECK(heard.stats.worstLatenessMs <= 5);
}

TEST_CASE("timeline: 1 block in 100 is lost") {
    const Listening heard = listen({.lossChance = 0.01}, 120);
    CHECK(heard.lostBlocks > 0);
    CHECK(heard.stats.lostFrames == 512 * heard.lostBlocks);
    checkBreaks(heard.stats, 0, 0);
    checkErrors(heard, -20, 30);
}

TEST_CASE("timeline: the sound offset") {
    const Listening later = listen({}, 60, 200 * kMillisecond);
    checkErrors(later, -20, 32);
    CHECK(later.silentMs >= 195);
    CHECK(later.frames == 2646000);

    const Listening earlier = listen({}, 60, -500 * kMillisecond);
    checkErrors(earlier, -20, 32);
    CHECK(earlier.frames == 2646000);
}

TEST_CASE("timeline: the line for the log") {
    const SoundStats stats{.framesIn = 48000, .framesOut = 96000, .silentFrames = 4800, .lostFrames = 512, .skippedFrames = 240,
                           .gaps = 3, .skips = 1, .clockPpm = -12.4, .latenessMs = 1.25, .worstLatenessMs = 20.04};
    CHECK(describe(stats, 24000, 48000) ==
          "sound: 2000 ms at 24000 Hz in, 2000 ms at 48000 Hz out, 100 ms silent, 3 gaps, 1 skips with 10 ms cut, 512 frames lost, "
          "clock -12 ppm, blocks 1.2 ms late, at worst 20.0 ms");
}
