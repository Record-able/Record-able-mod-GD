#pragma once
// One AAC LC encoder, stereo, 16 bit in, raw packets out. Used by one thread, the sound thread.
#include "core/awake_clock.hpp"
#include "core/packets.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

struct AMediaCodec;

namespace gdr {

inline constexpr int kSoundBitrate = 192'000;
inline constexpr int kAacDelay = 2048;      // samples Google's encoder starts late, on every Android version. Assumed for others
inline constexpr Nanos kSoundPatience = 2 * kSecond;  // Google's encoder is software: a hot or busy phone can leave it waiting
inline constexpr int kFlushSamples = 3072;  // silence fed before the end: Android 8's encoder does not empty itself

class SoundEncoder {
public:
    using Sink = std::function<void(Bytes&&)>;  // one packet. Empty buffers and settings are never passed on

    // rate: 44100 or 48000. Asks for Google's encoder by name, because its start delay is known, then for any other.
    static Result<std::unique_ptr<SoundEncoder>> open(int rate);
    ~SoundEncoder();

    // Takes any number of stereo samples, interleaved, and passes on the packets that are ready. The first sample ever
    // passed in belongs to the recording's zero. Waits for room and passes packets on meanwhile. Only an error of the codec
    // itself, its end without having been asked (that goes into the log too, with the number of samples inside), or
    // kSoundPatience without any progress, is an error: the samples wait safely in the SoundTap until then.
    // Every later call returns the error again. Time in which the process was frozen does not count, here and in finish().
    Status encode(std::span<const std::int16_t> stereo, const Sink& sink);
    // Feeds kFlushSamples of silence and the end, and drains. Afterwards the packets cover every sample that was passed in,
    // and there are up to four more: SegmentWriter leaves out what plays after the last picture.
    Status finish(Nanos atMost, const Sink& sink);

    // Set before the first packet.
    const std::optional<SoundHeader>& header() const;
    const std::string& description() const;

private:
    SoundEncoder() = default;
    std::unexpected<std::string> over(std::string why);  // keeps the error
    // Gives the encoder one buffer with as many samples as fit, or the end, and cuts them off `stereo`. Passes on what is
    // ready. False: it had no room yet, so the caller decides how long to go on.
    Result<bool> feed(std::span<const std::int16_t>& stereo, bool last, const Sink& sink);
    Status drain(Nanos wait, const Sink& sink);

    AMediaCodec* codec_ = nullptr;
    AwakeClock clock_{200 * kMillisecond};  // while something is waited for it is asked every 10 ms
    int rate_ = 48000;
    std::int64_t samplesIn_ = 0;
    std::int64_t packetsOut_ = 0;
    std::optional<SoundHeader> header_;
    bool askedToEnd_ = false;
    bool ended_ = false;
    Status failed_;
    std::string description_;
};

}  // namespace gdr
