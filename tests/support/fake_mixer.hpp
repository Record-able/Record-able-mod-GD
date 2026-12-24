#pragma once
// A repeatable model of how FMOD makes sound on a phone. The device takes its share out of a ring of a few blocks in a steady
// rhythm, and each time the mixer thread wakes up a little later and fills all blocks that are free. So blocks come in bursts.
#include <cstdint>
#include <vector>

namespace gdr::test {

struct FakeMixer {
    struct Pause {
        double at = 0, length = 0;  // in seconds
    };
    struct Block {
        double mixed = 0;        // in seconds: what the game plays after this is not in the block any more
        double arrival = 0;      // in seconds: the callback, when the block is ready
        std::int64_t first = 0;  // number of its first frame
        bool lost = false;       // a full SoundTap has dropped it
    };

    int rate = 44100;
    int blockFrames = 512;
    int ringBlocks = 4;
    double deviceMs = 20;         // the device takes this much sound at a time
    double devicePpm = 0;         // above 0 the device's clock is faster than the wall clock
    double wakeMs = 0.5;          // the mixer thread wakes at most this late
    double spikeEvery = 0;        // and once in this many times, at random, later still. 0: never
    double spikeMs = 0;           // by at most this much
    double mixMs = 0.8;           // the time for one block
    double lossChance = 0;        // for every block
    double growAt = 1e9;          // from this second on the ring is longer, as with a new output device
    int growBy = 0;               // blocks
    std::vector<Pause> stalls{};    // the mixer thread does not run, but the device goes on
    std::vector<Pause> suspends{};  // both stand still
    std::uint32_t seed = 1;

    // All blocks from second 0 to this one, in order.
    std::vector<Block> run(double seconds) const;
};

}  // namespace gdr::test
