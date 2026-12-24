#include "core/key_frames.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <random>
#include <vector>

using namespace gdr;

namespace {

constexpr int kFps = 60;
constexpr int kAttempts = 500;

Nanos at(std::int64_t slot) { return slot * kSecond / kFps; }

// An encoder that keeps some pictures inside. A wish lands on a random one of them or on the next picture that comes in, and
// every 60th picture that comes in is a key frame anyway.
class PretendEncoder {
public:
    PretendEncoder(int inside, std::mt19937& random) : inside_(std::size_t(inside)), random_(random) {}

    struct Picture {
        std::int64_t slot;
        bool key;
    };

    void wish() {
        const std::size_t at = pictures_.empty() ? 0 : std::uniform_int_distribution<std::size_t>(0, pictures_.size())(random_);
        if (at < pictures_.size()) pictures_[at].key = true;
        else nextIsKey_ = true;
    }

    void take(std::int64_t slot) {
        sinceKey_ += 1;
        const bool key = nextIsKey_ || sinceKey_ >= 60;
        if (key) sinceKey_ = 0;
        nextIsKey_ = false;
        pictures_.push_back({slot, key});
    }

    bool hasPacket() const { return pictures_.size() > inside_; }

    Picture packet() {
        const Picture first = pictures_.front();
        pictures_.pop_front();
        return first;
    }

private:
    std::size_t inside_;
    std::mt19937& random_;
    std::deque<Picture> pictures_;
    bool nextIsKey_ = false;
    int sinceKey_ = 0;
};

struct Outcome {
    double worstMs = 0;  // from the first picture of an attempt to the key frame its file begins with
    double averageMs = 0;
    double extraWishes = 0;  // per attempt, besides the one that every attempt needs
};

// Attempts that begin 20 to 180 slots after each other. slotsPerPicture is 2 when the encoder needs 30 ms for a picture: every
// second one is left out then.
Outcome play(int inside, int slotsPerPicture, std::mt19937& random) {
    KeyFrameWish wish(kFps);
    PretendEncoder encoder(inside, random);
    std::uniform_int_distribution<int> pause(20, 180);
    Outcome outcome;
    double sumMs = 0;
    int extra = 0;
    std::int64_t slot = 0;
    std::int64_t begins = -1;        // the first slot of an attempt whose key frame has not come out
    std::int64_t nextAttempt = 30;
    for (int done = 0; done < kAttempts;) {
        slot += slotsPerPicture;
        const Nanos now = at(slot);
        if (begins < 0 && slot >= nextAttempt) {
            begins = slot;
            nextAttempt = slot + pause(random);
            if (wish.want(slot, now)) encoder.wish();
        }
        encoder.take(slot);
        if (wish.handedIn(slot, now)) {
            encoder.wish();
            extra += 1;
        }
        while (encoder.hasPacket()) {
            const auto [out, key] = encoder.packet();
            if (key && begins >= 0 && out >= begins) {
                const double lateMs = double(out - begins) * 1000 / kFps;
                outcome.worstMs = std::max(outcome.worstMs, lateMs);
                sumMs += lateMs;
                begins = -1;
                done += 1;
            }
            if (wish.cameOut(out, key, now)) {
                encoder.wish();
                extra += 1;
            }
        }
    }
    outcome.averageMs = sumMs / kAttempts;
    outcome.extraWishes = double(extra) / kAttempts;
    return outcome;
}

}  // namespace

TEST_CASE("key frames: attempts start on time, whichever picture a wish lands on") {
    constexpr unsigned kSeeds = 12;
    for (const int inside : {0, 1, 2, 3, 4, 5}) {
        CAPTURE(inside);
        double averageMs = 0;
        double extraWishes = 0;
        for (unsigned seed = 1; seed <= kSeeds; seed += 1) {
            CAPTURE(seed);
            std::mt19937 random(seed);
            const Outcome fast = play(inside, 1, random);
            CHECK(fast.worstMs <= 100);
            averageMs += fast.averageMs / kSeeds;
            extraWishes += fast.extraWishes / kSeeds;
            const Outcome slow = play(inside, 2, random);
            CHECK(slow.worstMs <= 200);
            if (inside == 0) {
                CHECK(fast.worstMs == 0);
                CHECK(slow.worstMs == 0);
            }
        }
        CHECK(averageMs <= 50);
        CHECK(extraWishes <= 1.3);
    }
}

TEST_CASE("key frames: the regular one is asked for when it is overdue") {
    KeyFrameWish wish(kFps);
    CHECK_FALSE(wish.cameOut(0, true, 0));
    CHECK_FALSE(wish.handedIn(74, at(74)));
    CHECK_FALSE(wish.open());
    CHECK(wish.handedIn(75, at(75)));
    CHECK(wish.open());
    CHECK_FALSE(wish.handedIn(76, at(76)));  // one wish is enough

    // It counts from the last key frame that came out.
    CHECK_FALSE(wish.cameOut(75, true, at(78)));
    CHECK_FALSE(wish.open());
    CHECK_FALSE(wish.handedIn(149, at(149)));
    CHECK(wish.handedIn(150, at(150)));

    // The wish can land on a picture that was already inside. That is as good, so nothing is asked for again.
    CHECK_FALSE(wish.cameOut(148, false, at(152)));
    CHECK_FALSE(wish.cameOut(149, true, at(153)));
    CHECK_FALSE(wish.open());
    CHECK_FALSE(wish.cameOut(150, false, at(160)));
    CHECK_FALSE(wish.handedIn(223, at(223)));
    CHECK(wish.handedIn(224, at(224)));

    // But an attempt that begins meanwhile still needs a key frame of its own.
    CHECK(wish.want(226, at(226)));
    CHECK_FALSE(wish.cameOut(224, true, at(228)));
    CHECK(wish.open());
    CHECK_FALSE(wish.cameOut(226, true, at(230)));
    CHECK_FALSE(wish.open());

    KeyFrameWish at30(30);
    CHECK_FALSE(at30.handedIn(44, 44 * kSecond / 30));
    CHECK(at30.handedIn(45, 45 * kSecond / 30));
}

TEST_CASE("key frames: a second wish within 50 ms is not sent") {
    KeyFrameWish wish(kFps);
    CHECK(wish.want(100, kSecond));
    CHECK_FALSE(wish.cameOut(99, false, kSecond + 60 * kMillisecond));  // an older picture says nothing about the wish
    CHECK_FALSE(wish.cameOut(99, true, kSecond + 60 * kMillisecond));   // nor does a key frame that is too early
    CHECK(wish.open());
    CHECK_FALSE(wish.cameOut(100, false, kSecond + 50 * kMillisecond - 1));
    CHECK(wish.cameOut(101, false, kSecond + 50 * kMillisecond));
    CHECK_FALSE(wish.cameOut(102, false, kSecond + 100 * kMillisecond - 1));  // counted from the last wish
    CHECK(wish.cameOut(103, false, kSecond + 100 * kMillisecond));
    CHECK_FALSE(wish.cameOut(104, true, kSecond + 200 * kMillisecond));  // it has come true, one slot is as good as another
    CHECK_FALSE(wish.open());
    CHECK_FALSE(wish.cameOut(105, false, 2 * kSecond));

    // A new attempt never waits.
    CHECK(wish.want(110, 3 * kSecond));
    CHECK(wish.want(111, 3 * kSecond + 1));
    CHECK_FALSE(wish.cameOut(110, true, 3 * kSecond + 2));  // the key frame of the attempt before
    CHECK(wish.open());
    CHECK_FALSE(wish.cameOut(111, true, 3 * kSecond + 3));
    CHECK_FALSE(wish.open());
}
