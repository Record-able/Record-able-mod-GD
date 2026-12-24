#include "core/sound_tap.hpp"

#include <algorithm>
#include <cstring>

namespace gdr {

namespace {

constexpr float kHalfPower = 0.70710678f;  // mono, centre and surround
constexpr float kBack = 0.596f;

}  // namespace

std::size_t SoundBlock::frames() const noexcept { return stereo.size() / 2; }

void mixToStereo(const float* samples, std::uint32_t frames, int channels, float* stereo) noexcept {
    const std::size_t bytes = std::size_t(frames) * 2 * sizeof(float);
    if (samples == nullptr || channels < 1) {
        std::memset(stereo, 0, bytes);
        return;
    }
    if (channels == 2) {
        std::memcpy(stereo, samples, bytes);
        return;
    }
    // One plain loop for each count, which compilers turn into fast code.
    const auto mix = [&](auto left, auto right) {
        const float* in = samples;
        for (std::uint32_t i = 0; i < frames; i++, in += channels, stereo += 2) {
            stereo[0] = left(in);
            stereo[1] = right(in);
        }
    };
    constexpr float h = kHalfPower;
    constexpr float b = kBack;
    using In = const float*;
    switch (channels) {
        case 1: return mix([](In in) { return h * in[0]; }, [](In in) { return h * in[0]; });
        case 3: return mix([](In in) { return in[0] + h * in[2]; }, [](In in) { return in[1] + h * in[2]; });
        case 4: return mix([](In in) { return in[0] + h * in[2]; }, [](In in) { return in[1] + h * in[3]; });
        case 5: return mix([](In in) { return in[0] + h * (in[2] + in[3]); }, [](In in) { return in[1] + h * (in[2] + in[4]); });
        case 6: return mix([](In in) { return in[0] + h * (in[2] + in[4]); }, [](In in) { return in[1] + h * (in[2] + in[5]); });
        case 7:
            return mix([](In in) { return in[0] + h * (in[2] + in[3]) + b * in[5]; },
                       [](In in) { return in[1] + h * (in[2] + in[4]) + b * in[6]; });
        default:
            return mix([](In in) { return in[0] + h * (in[2] + in[4]) + b * in[6]; },
                       [](In in) { return in[1] + h * (in[2] + in[5]) + b * in[7]; });
    }
}

void SoundTap::push(const float* samples, std::uint32_t frames, int channels, Nanos arrival) noexcept {
    const std::uint32_t written = writtenBlocks_.load(std::memory_order_relaxed);
    // Acquire: what the reader has copied out before it moved its counters may be written over.
    const std::uint32_t waitingBlocks = written - readBlocks_.load(std::memory_order_acquire);
    const std::uint32_t waitingFrames = writeFrame_ - readFrames_.load(std::memory_order_acquire);
    if (waitingBlocks == kRingBlocks || frames > kRingFrames - waitingFrames) {
        pendingLost_ += frames;
        lostFrames_.fetch_add(frames, std::memory_order_relaxed);
        return;
    }

    const std::uint32_t at = writeFrame_ % kRingFrames;
    const std::uint32_t untilEnd = std::min(frames, kRingFrames - at);
    mixToStereo(samples, untilEnd, channels, ring_.data() + 2 * std::size_t(at));
    if (untilEnd < frames) {
        const bool silent = samples == nullptr || channels < 1;
        const float* rest = silent ? nullptr : samples + std::size_t(untilEnd) * std::size_t(channels);
        mixToStereo(rest, frames - untilEnd, channels, ring_.data());
    }
    records_[written % kRingBlocks] = {arrival, frames, pendingLost_};
    pendingLost_ = 0;
    writeFrame_ += frames;
    writtenBlocks_.store(written + 1, std::memory_order_release);  // last: from here on the reader sees the block
}

bool SoundTap::pop(SoundBlock& block) {
    const std::uint32_t read = readBlocks_.load(std::memory_order_relaxed);
    if (read == writtenBlocks_.load(std::memory_order_acquire)) return false;

    const Record& record = records_[read % kRingBlocks];
    const std::uint32_t frames = record.frames;
    const std::uint32_t firstFrame = readFrames_.load(std::memory_order_relaxed);
    const std::uint32_t at = firstFrame % kRingFrames;
    const std::uint32_t untilEnd = std::min(frames, kRingFrames - at);
    block.arrival = record.arrival;
    block.lostBefore = record.lostBefore;
    block.stereo.resize(std::size_t(frames) * 2);
    const auto rest = std::copy_n(ring_.data() + 2 * std::size_t(at), 2 * std::size_t(untilEnd), block.stereo.begin());
    std::copy_n(ring_.data(), 2 * std::size_t(frames - untilEnd), rest);

    readFrames_.store(firstFrame + frames, std::memory_order_release);
    readBlocks_.store(read + 1, std::memory_order_release);
    return true;
}

void SoundTap::discard() noexcept {
    const std::uint32_t written = writtenBlocks_.load(std::memory_order_acquire);
    std::uint32_t frame = readFrames_.load(std::memory_order_relaxed);
    for (std::uint32_t block = readBlocks_.load(std::memory_order_relaxed); block != written; block++) {
        frame += records_[block % kRingBlocks].frames;
    }
    readFrames_.store(frame, std::memory_order_release);
    readBlocks_.store(written, std::memory_order_release);
}

std::uint32_t SoundTap::lostFrames() const noexcept { return lostFrames_.load(std::memory_order_relaxed); }

}  // namespace gdr
