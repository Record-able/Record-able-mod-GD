#pragma once
// One run of the encoders on Android: the encoder thread and the sound thread, from opening the encoders to their last packet.
// Used only by recorder.cpp. (The game part has a class called Session, so this one is not called that.)
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "android/capture.hpp"
#include "core/file_thread.hpp"
#include "core/pacer.hpp"
#include "core/recorder.hpp"
#include "core/sound_timeline.hpp"

namespace gdr {

// The names of the video encoders that opened and took pictures but never gave a packet, until the game is closed. Any thread.
class SilentEncoders {
public:
    bool add(const std::string& name);   // false: it is there already, or it has given packets in another recording
    void gave(const std::string& name);  // at the first packet of each recording. It does not take back add()
    bool contains(const std::string& name) const;

private:
    mutable std::mutex mutex_;
    std::vector<std::string> names_, working_;
};

class Recording {
public:
    // What every recording uses and what outlives it. The recorder owns these and is never destroyed.
    struct Around {
        const Egl* egl = nullptr;
        const Gl* gl = nullptr;
        FileThread* files = nullptr;
        std::shared_future<std::vector<EncoderLimits>> encoders;  // asked by the publish thread when the game starts
        SilentEncoders* silent = nullptr;  // tried after all others
        std::function<std::int64_t()> freeSpace;  // bytes, less than 0 when not known. Asked on the encoder thread, a disk can be slow
        RecorderSetup::Switches switches;
    };

    // Game thread, inside frame(). Starts both threads and returns. `stream` was opened when the order came. `before` is the
    // recording that is still ending: its encoder and its hold on the SoundTap are waited for on our own threads.
    // `mark` is in the context of `game` already, so that a new context is noticed while the encoder is still being opened.
    Recording(const Around& around, const GameGraphics& game, const ContextMark& mark, const RecordingOptions& options,
              FileThread::Stream stream, std::shared_ptr<Recording> before);
    ~Recording();  // joins; only when phase() is done

    enum class Phase { opening, ready, running, ending, done };
    Phase phase() const;  // any thread
    struct Failure {
        Problem problem = Problem::none;
        std::string detail;
    };
    std::optional<Failure> failure() const;  // why it ended by itself or never started; empty after an order to end
    bool hasSound() const;
    bool software() const;     // from ready on: the video encoder is a software one, because a hardware one of this phone refused
    Nanos lastPacket() const;  // when the video encoder last gave one. 0: never

    // Game thread.
    // In ready: this frame is slot 0 of file `file`, and `now` is the zero of the recording for pictures and sound. False when it
    // was not taken, because the window has no size just now or the copy failed: try again with the next frame, or see failure().
    bool first(Nanos now, std::uint64_t file);
    // In running: copies the frame. False when it was left out: the same file number then goes with the next picture.
    bool picture(std::int64_t slot, std::uint64_t file);
    void releaseGraphics();  // deletes what is ours in the game's context, if it is still current

    // Any thread, returns at once. Everything up to `at` still gets into the file. Only the first call counts.
    void end(std::optional<Failure> why, Nanos at);
    // Any thread. Somebody has waited in vain for its video encoder. When it never gave anything, the next recordings try it last.
    void encoderGivenUp();

    struct Report {
        Size size;
        int fps = 0;
        std::int64_t pictures = 0;    // new pictures handed to the encoder
        std::int64_t repeats = 0;
        std::int64_t leftOut = 0;     // due, but every texture was in use
        std::int64_t leftEmpty = 0;   // slots without any picture
        double grabAverage = 0;       // milliseconds on the game's thread for one copy
        double grabWorst = 0;
        double handInAverage = 0;     // milliseconds on the encoder thread for drawing and swapping
        double handInWorst = 0;
        double lagWorst = 0;          // milliseconds from a slot's time until its picture was handed in
        int inFlightWorst = 0;
        int keyFrames = 0;
        double keyFramesApartWorst = 0;  // milliseconds in the video
        double keyFrameLateWorst = 0; // milliseconds from the picture that was marked until the key frame that began its file
        double opening = 0;           // milliseconds on the encoder thread, from the encoder's turn until the first picture could come
        double ending = 0;            // milliseconds from the end until both encoders were gone
        Nanos length = 0;             // of the pictures
        std::int64_t videoBytes = 0;
        std::int64_t soundPackets = 0;
        SoundStats sound;
        Nanos soundLength = 0;
        std::optional<Nanos> firstBlock;  // when the mixer's first block came, since the zero. Below 0: it was there before
        std::string encoder;
        std::string canvas;
        std::string soundEncoder;
    };
    Report report() const;         // complete when phase() is done
    std::string describe() const;  // the same as one block of lines for the log

private:
    bool grab(std::int64_t slot, std::uint64_t file);

    struct Shared;   // kept alive by both threads as well
    class Pictures;  // the encoder thread
    class Sounds;    // the sound thread
    std::shared_ptr<Shared> shared_;
    std::unique_ptr<FrameGrabber> grabber_;
    std::thread encoder_;
    std::thread sound_;
};

}  // namespace gdr
