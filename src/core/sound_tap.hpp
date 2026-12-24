#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/common.hpp"

namespace gdr {

// One portion of the game's sound, already mixed down to stereo.
struct SoundBlock {
    Nanos arrival = 0;             // steady clock at the start of the mixer's callback
    std::uint32_t lostBefore = 0;  // frames thrown away right before this block, because the ring was full
    std::vector<float> stereo;     // left, right, left, right. Not clamped: values beyond -1 to 1 are normal

    std::size_t frames() const noexcept;
};

// Mixes interleaved sound down to stereo exactly as FMOD does for a stereo device (FMOD 2.02 manual, 6.2.2).
//   1: both sides 0.70710678 x M          2: unchanged
//   3: L R C                              4: L R SL SR
//   5: L R C SL SR                        6: L R C LFE SL SR
//   7: L R C SL SR BL BR                  8 and more: L R C LFE SL SR BL BR, the rest is ignored
// C, SL and SR count 0.70710678, BL and BR 0.596, LFE nothing.
// No samples, or a channel count below 1, is silence. `stereo` holds 2 * frames values.
void mixToStereo(const float* samples, std::uint32_t frames, int channels, float* stereo) noexcept;

// Hands the game's sound from FMOD's mixer thread to the sound thread. One writer, one reader, no locks.
// Over 1 MiB: make it with new or as a static, never on a stack. It must outlive every FMOD callback, so the
// one in the game is never freed. Its memory is zeroed when it is made, so the mixer thread meets no page fault.
class SoundTap {
public:
    static constexpr std::uint32_t kRingFrames = 1u << 17;  // 2.97 s at 44100 Hz, 0.68 s at 192000 Hz
    static constexpr std::uint32_t kRingBlocks = 1u << 10;

    SoundTap() = default;
    SoundTap(const SoundTap&) = delete;
    SoundTap& operator=(const SoundTap&) = delete;

    // Writer. Any block size, and a channel count that may differ from call to call. A block that does not fit is
    // counted and dropped as a whole. Never waits, allocates, logs or throws.
    void push(const float* samples, std::uint32_t frames, int channels, Nanos arrival) noexcept;

    // Reader. False when nothing is waiting. Reuses the vector in `block`.
    bool pop(SoundBlock& block);

    // Reader. Forgets everything written so far. The sound thread calls it once before a recording starts.
    void discard() noexcept;

    // Any thread. All frames dropped since the tap was made.
    std::uint32_t lostFrames() const noexcept;

private:
    struct Record {
        Nanos arrival = 0;
        std::uint32_t frames = 0;
        std::uint32_t lostBefore = 0;
    };
    // 32 bit counters that wrap: lock free on both phone types. Differences are taken modulo 2^32.
    alignas(64) std::atomic<std::uint32_t> writtenBlocks_{0};  // published last, with release
    std::uint32_t writeFrame_ = 0;                             // writer only
    std::uint32_t pendingLost_ = 0;                            // writer only
    std::atomic<std::uint32_t> lostFrames_{0};
    alignas(64) std::atomic<std::uint32_t> readBlocks_{0};
    std::atomic<std::uint32_t> readFrames_{0};
    alignas(64) std::array<Record, kRingBlocks> records_{};
    std::array<float, std::size_t(kRingFrames) * 2> ring_{};
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
};

}  // namespace gdr
