#include "core/pacer.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <functional>
#include <random>
#include <set>
#include <utility>
#include <vector>

using namespace gdr;

namespace {

Nanos ms(double value) { return Nanos(std::llround(value * 1e6)); }

// How early or late frame i is, in milliseconds: the same uneven rhythm in every test.
double unevenMs(int i) {
    constexpr double pattern[16] = {0, 3, -2, 4, -4, 1, -1, 2, -3, 0.5, 2.5, -0.5, 3.5, -3.5, 1.5, -1.5};
    return pattern[((i % 16) + 16) % 16];
}

struct Game {
    double hz = 60;
    int frames = 0;
    double uneven = 0;       // times unevenMs()
    int videoFps = 60;
    int missingFrom = 0;     // frames the game does not draw: from this one
    int missingTo = 0;       // up to the one before this
    int framesBefore = 12;   // drawn before the recording

    Nanos timeOf(int i) const { return 10 * kSecond + std::llround(i * 1e9 / hz) + ms(uneven * unevenMs(i)); }
};

struct Taken {
    int frame;
    std::int64_t slot;
};

std::vector<Taken> record(const Game& game) {
    FramePacer pacer(game.videoFps);
    for (int i = -game.framesBefore; i < 0; i++) CHECK_FALSE(pacer.gameFrame(game.timeOf(i)).take);
    pacer.begin(game.timeOf(0), game.videoFps);
    std::vector<Taken> taken{{0, 0}};
    for (int i = 1; i < game.frames; i++) {
        if (i >= game.missingFrom && i < game.missingTo) continue;
        if (const Pick pick = pacer.gameFrame(game.timeOf(i)); pick.take) taken.push_back({i, pick.slot});
    }
    return taken;
}

// Checks on the way that slots only rise.
std::int64_t emptySlots(const std::vector<Taken>& taken) {
    std::int64_t empty = 0;
    for (std::size_t i = 1; i < taken.size(); i++) {
        REQUIRE(taken[i].slot > taken[i - 1].slot);
        empty += taken[i].slot - taken[i - 1].slot - 1;
    }
    return empty;
}

int longestGap(const std::vector<Taken>& taken) {
    std::int64_t longest = 0;
    for (std::size_t i = 1; i < taken.size(); i++) longest = std::max(longest, taken[i].slot - taken[i - 1].slot - 1);
    return int(longest);
}

// The farthest that a frame was taken before the time of its slot (negative) and after it, in milliseconds.
std::pair<double, double> farthestOff(const Game& game, const std::vector<Taken>& taken) {
    std::pair<double, double> farthest{0, 0};
    for (const Taken& one : taken) {
        const double off = double(game.timeOf(one.frame) - game.timeOf(0) - slotTime(one.slot, game.videoFps)) / 1e6;
        farthest.first = std::min(farthest.first, off);
        farthest.second = std::max(farthest.second, off);
    }
    return farthest;
}

// How often the way from one frame taken to the next is not `frames` game frames.
int otherSteps(const std::vector<Taken>& taken, int frames) {
    int others = 0;
    for (std::size_t i = 1; i < taken.size(); i++) others += taken[i].frame - taken[i - 1].frame != frames;
    return others;
}

std::int64_t slotOfFrame(const std::vector<Taken>& taken, int frame) {
    for (const Taken& one : taken) {
        if (one.frame == frame) return one.slot;
    }
    return -1;
}

// The slots of the first game frames, -1 for a frame that was not taken.
std::vector<std::int64_t> firstSlots(const std::vector<Taken>& taken, int frames) {
    std::vector<std::int64_t> slots;
    for (int i = 0; i < frames; i++) slots.push_back(slotOfFrame(taken, i));
    return slots;
}

// The encoder thread in simulated time: it takes what the game's thread hands over, and repeats pictures as SlotFiller says.
class EncoderThread {
public:
    static constexpr int kTextures = 4;

    EncoderThread(Nanos zero, int fps, std::function<Nanos()> costOfOne)
        : filler(zero, fps), costOfOne_(std::move(costOfOne)), idleFrom_(zero) {}

    // False when every texture is in use at that moment.
    bool hand(std::int64_t slot, bool afterBusy, Nanos now) {
        inUse_ -= int(std::erase_if(givenBack_, [&](Nanos time) { return time <= now; }));
        if (inUse_ == kTextures) return false;
        inUse_ += 1;
        queue_.push_back({slot, afterBusy, now + ms(0.3)});
        return true;
    }

    void workUntil(Nanos time) {
        for (;;) {
            if (!queue_.empty()) {
                const Nanos start = std::max(idleFrom_, queue_.front().arrives);
                if (start >= time) return;
                idleFrom_ = start;
                takeNext();
            } else {
                const Nanos start = std::max(idleFrom_, filler.wakeAt());
                if (!holdsOne_ || start >= time) return;
                idleFrom_ = start;
                const SlotFiller::Fill fill = filler.quiet(start);
                REQUIRE(fill.repeats > 0);  // otherwise wakeAt() was wrong and the thread would spin
                repeat(fill);
            }
        }
    }

    // What is on its way is still shown, then the video is filled up to the end.
    void finish(Nanos end) {
        workUntil(end);
        while (!queue_.empty()) {
            idleFrom_ = std::max(idleFrom_, queue_.front().arrives);
            takeNext();
        }
        repeat(filler.until(end));
    }

    SlotFiller filler;
    std::set<std::int64_t> written;
    int repeats = 0;
    int writtenTwice = 0;
    Nanos longestLag = 0;  // from a slot's time until its picture is with the encoder

private:
    struct Waiting {
        std::int64_t slot;
        bool afterBusy;
        Nanos arrives;
    };

    void takeNext() {
        const Waiting next = queue_.front();
        queue_.pop_front();
        const SlotFiller::Fill fill = filler.picture(next.slot, next.afterBusy);
        repeat(fill);
        if (fill.show) write(next.slot);
        // The new picture is the one to repeat from now on, so the texture of the old one is free.
        if (holdsOne_) givenBack_.push_back(idleFrom_);
        holdsOne_ = true;
    }

    void repeat(const SlotFiller::Fill& fill) {
        for (int i = 0; i < fill.repeats; i++) write(fill.first + i);
        repeats += fill.repeats;
    }

    void write(std::int64_t slot) {
        idleFrom_ += costOfOne_();
        writtenTwice += !written.insert(slot).second;
        longestLag = std::max(longestLag, idleFrom_ - filler.timeOf(slot));
    }

    std::function<Nanos()> costOfOne_;
    std::deque<Waiting> queue_;
    std::vector<Nanos> givenBack_;  // when textures become free
    int inUse_ = 0;
    bool holdsOne_ = false;
    Nanos idleFrom_;
};

struct Recording {
    EncoderThread encoder;
    int taken = 0;
    int leftOut = 0;
};

Recording recordWithEncoder(const Game& game, Nanos length, double leastMs, double mostMs) {
    std::mt19937_64 random(11);
    std::uniform_real_distribution<double> cost(leastMs, mostMs);
    const Nanos zero = game.timeOf(0);
    Recording recording{EncoderThread(zero, game.videoFps, [&] { return ms(cost(random)); })};
    const std::vector<Taken> taken = record(game);
    bool afterBusy = false;
    for (const Taken& one : taken) {
        const Nanos now = game.timeOf(one.frame);
        if (now >= zero + length) break;
        recording.encoder.workUntil(now);
        recording.taken += 1;
        const bool handed = recording.encoder.hand(one.slot, afterBusy, now);
        recording.leftOut += !handed;
        afterBusy = !handed;
    }
    recording.encoder.finish(zero + length);
    return recording;
}

}  // namespace

TEST_CASE("pacer: a 60 Hz game with uneven frames gives every frame its own slot") {
    for (const int before : {12, 0}) {
        CAPTURE(before);
        const auto taken = record({.hz = 60, .frames = 36000, .uneven = 1, .framesBefore = before});
        REQUIRE(taken.size() == 36000);
        CHECK(std::ranges::all_of(taken, [](const Taken& one) { return one.slot == one.frame; }));
    }
}

TEST_CASE("pacer: 59.94 Hz and 60.06 Hz need the least possible corrections") {
    const Game ntsc{.hz = 60000.0 / 1001, .frames = 36000, .uneven = 1};
    const auto slower = record(ntsc);
    CHECK(slower.size() == 36000);
    CHECK(slower.back().slot == 36035);
    CHECK(emptySlots(slower) == 36);
    CHECK(longestGap(slower) == 1);
    const auto [early, late] = farthestOff(ntsc, slower);
    CHECK(early >= -15);  // the frames are 4 ms uneven, and the pacer waits for 10 ms of drift before it takes a step
    CHECK(late <= 15);

    const auto faster = record({.hz = 60.06, .frames = 36036, .uneven = 1});
    CHECK(faster.size() == 36000);
    CHECK(faster.back().slot == 35999);
    CHECK(emptySlots(faster) == 0);
}

TEST_CASE("pacer: 120 Hz gives every second frame") {
    const auto taken = record({.hz = 120, .frames = 72000, .uneven = 0.5});
    REQUIRE(taken.size() == 36000);
    CHECK(std::ranges::all_of(taken, [](const Taken& one) { return one.frame == 2 * one.slot; }));

    const auto slower = record({.hz = 120000.0 / 1001, .frames = 72000, .uneven = 0.5});
    CHECK(slower.size() == 36036);
    CHECK(slower.back().slot == 36035);
    CHECK(emptySlots(slower) == 0);
    CHECK(otherSteps(slower, 2) == 72);
}

TEST_CASE("pacer: 90, 144 and 240 frames per second") {
    const auto at90 = record({.hz = 90, .frames = 5400});
    const auto at144 = record({.hz = 144, .frames = 8640});
    const auto at240 = record({.hz = 240, .frames = 14400, .uneven = 0.25});
    for (const auto* taken : {&at90, &at144, &at240}) {
        CHECK(taken->size() == 3600);
        CHECK(taken->back().slot == 3599);
        CHECK(emptySlots(*taken) == 0);
    }
    CHECK(firstSlots(at90, 16) == std::vector<std::int64_t>{0, -1, 1, 2, -1, 3, 4, -1, 5, 6, -1, 7, 8, -1, 9, 10});
    for (std::size_t i = 1; i < at144.size(); i++) {
        const int step = at144[i].frame - at144[i - 1].frame;
        REQUIRE((step == 2 || step == 3));
    }
    CHECK(otherSteps(at240, 4) == 0);
}

TEST_CASE("pacer: games slower than the video keep an even rhythm") {
    const auto at40 = record({.hz = 40, .frames = 2400});
    CHECK(at40.size() == 2400);
    CHECK(firstSlots(at40, 16) == std::vector<std::int64_t>{0, 1, 3, 4, 6, 7, 9, 10, 12, 13, 15, 16, 18, 19, 21, 22});

    const auto at30 = record({.hz = 30, .frames = 1800, .uneven = 0.5});
    REQUIRE(at30.size() == 1800);
    CHECK(std::ranges::all_of(at30, [](const Taken& one) { return one.slot == 2 * one.frame; }));
}

TEST_CASE("pacer: a video at 30") {
    const auto at60 = record({.hz = 60, .frames = 3600, .uneven = 1, .videoFps = 30});
    const auto at120 = record({.hz = 120, .frames = 7200, .uneven = 0.5, .videoFps = 30});
    for (const auto* taken : {&at60, &at120}) {
        CHECK(taken->size() == 1800);
        CHECK(taken->back().slot == 1799);
        CHECK(emptySlots(*taken) == 0);
    }
    CHECK(otherSteps(at60, 2) == 0);
    CHECK(otherSteps(at120, 4) == 0);
}

TEST_CASE("pacer: a hitch and a freeze cost only the frames that are missing") {
    const auto hitch = record({.hz = 60, .frames = 600, .missingFrom = 300, .missingTo = 303});
    CHECK(slotOfFrame(hitch, 299) == 299);
    CHECK(slotOfFrame(hitch, 303) == 303);
    CHECK(emptySlots(hitch) == 3);

    const auto freeze = record({.hz = 60, .frames = 600, .missingFrom = 300, .missingTo = 360});
    CHECK(slotOfFrame(freeze, 360) == 360);
    CHECK(emptySlots(freeze) == 60);

    const auto at120 = record({.hz = 120, .frames = 1200, .missingFrom = 600, .missingTo = 606});
    CHECK(slotOfFrame(at120, 598) == 299);
    CHECK(slotOfFrame(at120, 606) == 303);
    CHECK(emptySlots(at120) == 3);

    // Five seconds do not make the game look slow afterwards.
    const auto longFreeze = record({.hz = 120, .frames = 2000, .missingFrom = 600, .missingTo = 1200});
    CHECK(emptySlots(longFreeze) == 300);
    CHECK(std::ranges::all_of(longFreeze, [](const Taken& one) { return one.frame == 2 * one.slot; }));

    // Two lost slots are enough to go on in the right one at once.
    const auto shortHitch = record({.hz = 120, .frames = 1200, .missingFrom = 600, .missingTo = 604});
    CHECK(slotOfFrame(shortHitch, 604) == 302);
}

TEST_CASE("pacer: a single late frame at 60 Hz keeps its own slot") {
    const Game game{.hz = 60};
    FramePacer pacer(60);
    pacer.begin(game.timeOf(0), 60);
    for (int i = 1; i < 200; i++) {
        const Pick pick = pacer.gameFrame(game.timeOf(i) + (i == 100 ? 15 * kMillisecond : 0));
        CHECK(pick.take);
        CHECK(pick.slot == i);
    }
}

TEST_CASE("pacer: a new recording begins as if it were the first") {
    const Game game{.hz = 120000.0 / 1001};
    constexpr int again = 680;  // just before a step, when the pacer has followed the drift as far as it goes
    FramePacer pacer(60);
    pacer.begin(game.timeOf(0), 60);
    for (int i = 1; i < again; i++) pacer.gameFrame(game.timeOf(i));
    pacer.begin(game.timeOf(again), 60);
    for (int i = 1; i <= 100; i++) {
        const Pick pick = pacer.gameFrame(game.timeOf(again + i));
        CHECK(pick.take == (i % 2 == 0));
        if (pick.take) CHECK(pick.slot == i / 2);
    }
}

TEST_CASE("pacer: odd calls do no harm") {
    FramePacer pacer(60);
    pacer.begin(kSecond, 60);
    CHECK_FALSE(pacer.gameFrame(kSecond).take);
    CHECK_FALSE(pacer.gameFrame(kSecond - 5 * kMillisecond).take);
    const Pick next = pacer.gameFrame(kSecond + 16'666'667);
    CHECK(next.take);
    CHECK(next.slot == 1);
    CHECK_FALSE(pacer.gameFrame(kSecond + 16'700'000).take);
}

TEST_CASE("pacer: it measures the game all the time and takes frames only between begin and end") {
    const Game game{.hz = 120};
    FramePacer pacer;
    CHECK(pacer.gameFps() == 0);
    CHECK_FALSE(pacer.running());
    for (int i = 0; i < 100; i++) CHECK_FALSE(pacer.gameFrame(game.timeOf(i)).take);
    CHECK(pacer.gameFps() == doctest::Approx(120).epsilon(0.001));
    FramePacer uneven;
    for (int i = 0; i < 200; i++) {
        uneven.gameFrame(Game{.hz = 60, .uneven = 1}.timeOf(i));
        if (i > 20) CHECK(uneven.gameFps() == doctest::Approx(60).epsilon(0.05));
    }

    // Two recordings, the second at another rate. Each has its own zero.
    for (const int fps : {60, 30}) {
        const int first = fps == 60 ? 100 : 200;
        pacer.begin(game.timeOf(first), fps);
        CHECK(pacer.running());
        const int step = 120 / fps;
        for (int i = 1; i <= 40; i++) {
            const Pick pick = pacer.gameFrame(game.timeOf(first + i));
            CHECK(pick.take == (i % step == 0));
            if (pick.take) CHECK(pick.slot == i / step);
        }
        pacer.end();
        CHECK_FALSE(pacer.running());
        for (int i = 41; i < 100; i++) CHECK_FALSE(pacer.gameFrame(game.timeOf(first + i)).take);
    }
}

TEST_CASE("slot times survive the encoder and the file") {
    CHECK(slotTime(1, 60) == 16666666);
    CHECK(slotTime(2, 60) == 33333333);
    CHECK(slotTime(3, 60) == 50000000);
    CHECK(slotTime(648000, 60) == 10800000000000);
    // The encoder keeps whole microseconds on the steady clock, the file 90000 steps a second.
    constexpr Nanos zero = 5123456789;
    int changed = 0;
    for (const int fps : {60, 30}) {
        for (std::int64_t slot = 0; slot < 3'000'000; slot++) {
            const Nanos time = zero + slotTime(slot, fps);
            const std::int64_t microseconds = time / 1000;
            changed += std::llround(double(microseconds * 1000 - zero) * fps / 1e9) != slot;
            changed += std::llround(double(slotTime(slot, fps)) * 90000 / 1e9) != slot * 90000 / fps;
        }
    }
    CHECK(changed == 0);
}

TEST_CASE("filler: who repeats what") {
    constexpr Nanos zero = kSecond;
    SlotFiller filler(zero, 60);
    const auto check = [](const SlotFiller::Fill& fill, std::int64_t first, int repeats, bool show) {
        CHECK(fill.repeats == repeats);
        CHECK(fill.show == show);
        if (repeats > 0 || show) CHECK(fill.first == first);
    };
    check(filler.quiet(5 * kSecond), 0, 0, false);  // there is nothing to repeat yet
    check(filler.until(5 * kSecond), 0, 0, false);
    check(filler.picture(0, false), 0, 0, true);
    check(filler.picture(1, false), 1, 0, true);
    check(filler.picture(4, false), 2, 2, true);
    check(filler.quiet(zero + 180 * kMillisecond), 0, 0, false);
    check(filler.quiet(zero + 184 * kMillisecond), 5, 1, false);
    CHECK(filler.leftEmpty() == 0);
    check(filler.quiet(zero + 500 * kMillisecond), 10, 15, false);
    CHECK(filler.leftEmpty() == 4);
    CHECK(filler.late() == 0);
    check(filler.picture(20, false), 0, 0, false);
    CHECK(filler.late() == 1);
    check(filler.picture(30, true), 30, 0, true);
    CHECK(filler.leftEmpty() == 9);
    check(filler.picture(60, false), 45, 15, true);
    check(filler.until(zero + 1100 * kMillisecond), 61, 5, false);
    CHECK(filler.next() == 66);
    CHECK(filler.leftEmpty() == 23);
    CHECK(filler.wakeAt() == zero + 1200 * kMillisecond);
}

TEST_CASE("filler: a slot begins exactly at its time") {
    constexpr Nanos zero = 5123456789;
    for (const int fps : {60, 30}) {
        CAPTURE(fps);
        SlotFiller filler(zero, fps);
        filler.picture(0, false);
        for (std::int64_t slot = 1; slot < 1000; slot++) {
            // A recording that ends as this slot begins does not have it, one that ends a nanosecond later does.
            REQUIRE(filler.until(filler.timeOf(slot)).repeats == 0);
            REQUIRE(filler.wakeAt() == filler.timeOf(slot) + SlotFiller::kQuiet);
            REQUIRE(filler.quiet(filler.wakeAt() - 1).repeats == 0);
            const SlotFiller::Fill fill = slot % 2 ? filler.until(filler.timeOf(slot) + 1) : filler.quiet(filler.wakeAt());
            REQUIRE(fill.first == slot);
            REQUIRE(fill.repeats == 1);
        }
    }
}

TEST_CASE("filler: slots before the first picture stay empty") {
    SlotFiller filler(kSecond, 60);
    const SlotFiller::Fill fill = filler.picture(3, false);
    CHECK(fill.repeats == 0);
    CHECK(fill.show);
    CHECK(filler.next() == 4);
    CHECK(filler.leftEmpty() == 3);
}

TEST_CASE("pacer and filler together, in simulated time") {
    SUBCASE("an encoder that is fast enough") {
        const Recording recording = recordWithEncoder({.hz = 60, .frames = 3660, .uneven = 1}, 60 * kSecond, 1, 5);
        CHECK(recording.taken == 3600);
        CHECK(recording.leftOut == 0);
        CHECK(recording.encoder.repeats == 0);
        CHECK(recording.encoder.writtenTwice == 0);
        CHECK(recording.encoder.written.size() == 3600);
        CHECK(recording.encoder.filler.next() == 3600);
        CHECK(recording.encoder.filler.leftEmpty() == 0);
    }
    SUBCASE("an encoder that is too slow") {
        const Recording recording = recordWithEncoder({.hz = 60, .frames = 3660, .uneven = 1}, 60 * kSecond, 18, 26);
        const double share = double(recording.leftOut) / recording.taken;
        CHECK(share >= 0.20);
        CHECK(share <= 0.28);
        CHECK(recording.encoder.longestLag <= 100 * kMillisecond);
        CHECK(recording.encoder.writtenTwice == 0);
        CHECK(recording.encoder.filler.next() == 3600);
    }
    SUBCASE("the game stands still for a second") {
        const Recording recording =
            recordWithEncoder({.hz = 60, .frames = 600, .uneven = 1, .missingFrom = 300, .missingTo = 360}, 10 * kSecond, 1, 5);
        CHECK(recording.encoder.repeats >= 60);
        CHECK(recording.encoder.repeats <= 61);
        CHECK(recording.encoder.writtenTwice == 0);
        CHECK(recording.encoder.written.size() == 600);
        CHECK(recording.encoder.filler.next() == 600);
        CHECK(recording.encoder.filler.leftEmpty() == 0);
    }
}
