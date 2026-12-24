#pragma once
// One H.264 encoder that takes its pictures from a surface. Used by one thread, the encoder thread.
#include "core/awake_clock.hpp"
#include "core/key_frames.hpp"
#include "core/packets.hpp"
#include "core/quality.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>

struct AMediaCodec;
struct ANativeWindow;

namespace gdr {

// Whether the native calls this needs exist here: Android 8 and later.
bool videoEncoderPossible();

class VideoEncoder {
public:
    static constexpr int kMostInFlight = 8;  // more than this: wait a little for output before the next picture

    struct Options {
        std::string name;  // from EncoderLimits. Empty: AMediaCodec_createEncoderByType
        Size size;
        int fps = 60;
        std::int64_t bitrate = 0;
        bool high = false;  // ask for the High profile. EncoderLimits::high is false on Android 8.0 for a reason
        bool vbr = true;
    };
    using Sink = std::function<void(VideoPacket&&)>;

    // Creates, configures and starts it. When the settings are refused, tries again without profile and level, then with
    // the bare minimum. The error text holds every answer.
    static Result<std::unique_ptr<VideoEncoder>> open(const Options& options);
    ~VideoEncoder();  // stops and deletes the codec, then releases the window. The EGL surface on it must be gone by then

    ANativeWindow* window() const;
    // The time of slot 0 on the steady clock. Pictures must be handed in with zero + slotTime(slot, fps). Before the first one.
    void setZero(Nanos zero);

    // The first picture at or after this slot should be a key frame. Call it right before that picture is drawn. The wish goes
    // to the encoder at once and can land on an older picture that is still inside. So whenever a packet with this slot or a
    // later one comes out without being a key frame, the wish is repeated until one is. The rules are in core/key_frames.hpp.
    void wantKeyFrame(std::int64_t slot);
    // Call right after a picture has been drawn onto the window. The encoder counts its key frame interval in pictures: when
    // some were left out, this asks for a key frame by itself once the last one is fps + 15 slots old.
    void handedIn(std::int64_t slot);
    // Pictures handed in and not yet out. Those the encoder dropped are forgotten when a later one comes out.
    int inFlight() const;

    // Passes on everything that is ready and waits at most `wait` for the first piece. An error is final: taken away by the
    // system, stopped, ended without having been asked (that goes into the log too, with the number of pictures inside), pictures
    // out of order or later than the last one handed in, a different picture size, or silent for more than 3 seconds with
    // pictures inside. Every later call returns it again. Time in which the process was frozen is no silence, for that this has to be
    // called several times a second.
    // A new output format alone is no error: the encoder may repeat it at any time. Buffer numbers of 1000 and more are errors.
    Status drain(Nanos wait, const Sink& sink);
    // Signals the end and drains until the encoder confirms it. `atMost` is the longest time without a packet and begins again with
    // each one, so a slow encoder can take that long for every picture inside. When it is over without the end, that is an error, but
    // every packet that came out has been passed on. A freeze of the process does not count here either.
    Status finish(Nanos atMost, const Sink& sink);
    // The error is that it was silent for too long or did not confirm the end, and not one that the system has told.
    bool gaveUp() const;

    const std::optional<VideoHeader>& header() const;  // set before the first packet
    const std::string& description() const;            // name, settings and the output format, for the log

private:
    VideoEncoder() = default;
    std::unexpected<std::string> over(std::string why);  // keeps the error
    Status readFormat();
    void compareParameterSets(ByteView data);
    void askForKeyFrame();

    struct Inside {
        std::int64_t slot;
        Nanos since;  // on clock_: when it was handed in, or when the picture before it came out if that was later
    };

    AMediaCodec* codec_ = nullptr;
    ANativeWindow* window_ = nullptr;
    Options options_;
    Nanos zero_ = 0;
    std::optional<VideoHeader> header_;
    std::deque<Inside> inside_;
    AwakeClock clock_{200 * kMillisecond};  // between two calls are at most 100 ms
    std::int64_t newestIn_ = -1;  // the last slot that was handed in
    std::int64_t lastSlot_ = -1;  // and the last one that came out
    bool askedToEnd_ = false;
    bool ended_ = false;
    Status failed_;
    bool gaveUp_ = false;
    bool toldOtherSets_ = false;     // each of these two goes into the log once
    bool toldRefusedWish_ = false;
    std::string description_;
    std::optional<KeyFrameWish> wish_;
};

}  // namespace gdr
