#include "core/sound_tap.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

using namespace gdr;

namespace {

// Blocks of 1 to 1024 frames, always the same row of sizes. Every frame holds its running number, and the block's arrival is the
// number of its first frame.
class Writer {
public:
    explicit Writer(SoundTap& tap) : tap_(tap), samples_(2048) {}

    void push() {
        random_ = random_ * 1103515245u + 12345u;
        const std::uint32_t frames = 1 + (random_ >> 16) % 1024;
        for (std::uint32_t k = 0; k < frames; k++) samples_[2 * k] = samples_[2 * k + 1] = float((written_ + k) % 65536);
        tap_.push(samples_.data(), frames, 2, Nanos(written_));
        written_ += frames;
    }

    std::uint64_t written() const { return written_; }

private:
    SoundTap& tap_;
    std::vector<float> samples_;
    std::uint32_t random_ = 1;
    std::uint64_t written_ = 0;
};

bool holdsItsNumbers(const SoundBlock& block) {
    for (std::size_t k = 0; k < block.frames(); k++) {
        const auto expected = float((std::uint64_t(block.arrival) + k) % 65536);
        if (block.stereo[2 * k] != expected || block.stereo[2 * k + 1] != expected) return false;
    }
    return block.frames() > 0;
}

}  // namespace

TEST_CASE("tap: one thread writes and another one reads") {
    const auto tap = std::make_unique<SoundTap>();
    std::atomic<bool> done = false;
    std::uint64_t written = 0;
    std::jthread writing([&] {
        Writer writer(*tap);
        for (int i = 0; i < 60000; i++) {
            writer.push();
            if (i % 64 == 0) std::this_thread::yield();
        }
        written = writer.written();
        done = true;
    });

    SoundBlock block;
    std::uint64_t next = 0, read = 0;
    int wrong = 0;
    for (;;) {
        const bool last = done;  // looked at before pop(), so that nothing can come in between
        if (tap->pop(block)) {
            next += block.lostBefore;
            wrong += std::uint64_t(block.arrival) != next || !holdsItsNumbers(block);
            next += block.frames();
            read += block.frames();
        } else if (last) {
            break;
        } else {
            std::this_thread::yield();
        }
    }
    writing.join();
    CHECK(wrong == 0);
    CHECK(read > 0);
    CHECK(read + tap->lostFrames() == written);
}

// A recording is stopped and the next one starts at once, while the mixer goes on. The old sound thread says when it has taken its
// last block, and only then the new one touches the tap.
TEST_CASE("tap: one reader hands over to the next") {
    constexpr int kHandOvers = 1000;
    constexpr int kBlocksEach = 5;
    struct Taken {
        std::vector<Nanos> arrivals;
        bool good = true;
    };
    const auto tap = std::make_unique<SoundTap>();
    std::vector<Taken> readers(kHandOvers + 1);
    std::atomic<int> finished = 0;  // readers that have popped their last block: the flag

    const auto read = [&](int number) {
        while (finished < number) std::this_thread::yield();
        tap->discard();
        Taken& taken = readers[std::size_t(number)];
        SoundBlock block;
        std::uint64_t next = 0;
        while (taken.arrivals.size() < kBlocksEach) {
            if (!tap->pop(block)) {
                std::this_thread::yield();
                continue;
            }
            const bool follows = taken.arrivals.empty() || std::uint64_t(block.arrival) == next + block.lostBefore;
            taken.good = taken.good && follows && holdsItsNumbers(block);
            taken.arrivals.push_back(block.arrival);
            next = std::uint64_t(block.arrival) + block.frames();
        }
        finished = number + 1;
    };
    // Two threads take turns, so that nothing but the flag brings a reader and the one after it in step.
    const auto readEverySecond = [&](int from) {
        for (int number = from; number <= kHandOvers; number += 2) read(number);
    };
    {
        std::jthread writing([&] {
            Writer writer(*tap);
            while (finished <= kHandOvers) writer.push();
        });
        std::jthread even(readEverySecond, 0);
        std::jthread odd(readEverySecond, 1);
    }

    std::vector<Nanos> all;
    int wrong = 0;
    for (const Taken& taken : readers) {
        wrong += !taken.good;
        all.insert(all.end(), taken.arrivals.begin(), taken.arrivals.end());
    }
    CHECK(wrong == 0);
    CHECK(all.size() == (kHandOvers + 1) * kBlocksEach);
    // Rising without a repeat: no block went to two readers, and none came back after the hand over.
    CHECK(std::ranges::adjacent_find(all, std::ranges::greater_equal{}) == all.end());
}
