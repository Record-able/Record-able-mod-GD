#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "core/common.hpp"
#include "core/sinc.hpp"
#include "core/sound_tap.hpp"

namespace gdr {

// The rate of the sound in the video for a mixer rate: 44100 for 44100 and its halves and multiples (11025, 22050,
// 88200, 176400), else 48000.
int soundOutputRate(int mixerRate) noexcept;

struct SoundStats {
    std::int64_t framesIn = 0;       // from the mixer, without lost ones
    std::int64_t framesOut = 0;      // written so far
    std::int64_t silentFrames = 0;   // written as silence because no sound came
    std::int64_t lostFrames = 0;     // dropped by a full SoundTap
    std::int64_t skippedFrames = 0;  // input cut away because the mixer ran ahead
    int gaps = 0;                    // times the sound broke off and came back later
    int skips = 0;                   // times the mixer ran ahead for good
    double clockPpm = 0;             // the correction in use: above 0 the sound card is faster than the wall clock
    double latenessMs = 0;           // how late blocks typically are, against their place in the video
    double worstLatenessMs = 0;
};

// One line for the log: lengths in ms, gaps, skips, lost frames, clock difference, lateness.
std::string describe(const SoundStats& stats, int inputRate, int outputRate);

// Turns blocks into one unbroken stereo stream that stays in step with the wall clock.
// Output frame n belongs to the wall clock time start + n / outputRate. A block belongs where the mixer made it:
// at its arrival time, evened out over the bursts of a normal mixer.
// Used by one thread. Knows nothing about FMOD, threads or encoders.
class SoundTimeline {
public:
    static constexpr Nanos kHold = 250'000'000;       // sound is final this long after it happened
    static constexpr Nanos kJump = 10'000'000;        // all waiting blocks this far off their place: a gap or a skip
    static constexpr Nanos kJumpUnsure = 60'000'000;  // the same while less than kSure of sound is waiting
    static constexpr Nanos kSure = 100'000'000;       // so long a pause before the next block is proof enough too
    static constexpr Nanos kLookBack = 1'000'000'000;   // blocks used to judge the drift
    static constexpr Nanos kCorrectIn = 10'000'000'000; // an offset is worked off over about this time
    static constexpr double kMaxCorrection = 0.001;     // at most 0.1 percent faster or slower: not audible
    static constexpr int kFadeFrames = 64;              // at every edge between sound and silence

    struct Config {
        int inputRate = 44100;   // 8000 to 192000
        int outputRate = 44100;  // 44100 or 48000
        Nanos start = 0;         // wall clock of output frame 0: the time of the first picture
        Nanos offset = 0;        // the player's setting: above 0 the sound comes later
    };
    explicit SoundTimeline(const Config& config);

    // Blocks in the order they came out of the SoundTap.
    void add(const SoundBlock& block);

    // Appends all sound that is final at `now`, as left, right, left, right. Never waits. Without any block it is silence.
    void take(Nanos now, std::vector<std::int16_t>& pcm);

    // Appends the rest up to `end` and fades out. Afterwards framesOut() is exactly
    // round((end - start) * outputRate / 1e9). Nothing may be added or taken after this.
    void finish(Nanos end, std::vector<std::int16_t>& pcm);

    std::int64_t framesOut() const noexcept;
    SoundStats stats() const noexcept;

private:
    struct Waiting {
        double at = 0;               // arrival in output frames since start, with the offset
        std::int64_t first = 0;      // number of its first frame; lost frames are counted too
        std::uint32_t lostBefore = 0;
        std::vector<float> stereo;
    };
    struct Mark {
        double at = 0;
        std::int64_t first = 0;
    };

    void run(std::int64_t limit, std::vector<std::int16_t>& pcm);  // produce up to output frame `limit`
    double placeOfNext();                                          // where the next block belongs after a break
    bool nextContinues() const;                                    // does the next block follow what is playing?
    void joinNext();                                               // move the next block under the filter
    void steer();                                                  // set the speed from the typical lateness
    static double typical(std::vector<double>& values);            // mean of the middle half
    static std::int16_t toPcm(float value) noexcept;               // clamp to -1 to 1, times 32767, rounded

    Config config_;
    SincFilter filter_;
    std::deque<Waiting> waiting_;
    std::deque<Mark> marks_;
    std::vector<float> left_, right_, held_;
    std::vector<double> scratch_;
    double step_ = 1, position_ = 0;  // input frames per output frame, and the input frame at the output's end
    std::int64_t inputEnd_ = 0, outputEnd_ = 0, base_ = 0, nextSteer_ = 0;
    bool playing_ = false;
    SoundStats stats_;
};

}  // namespace gdr
