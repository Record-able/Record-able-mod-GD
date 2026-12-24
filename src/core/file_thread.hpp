#pragma once
// Everything that touches the folder for unfinished files, on one thread that lives as long as the recorder: notes, video
// files, free space, and what a crash left behind. Knows no system: the disk and the way into the gallery are handed in, and
// the tests hand in fakes.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/common.hpp"
#include "core/mp4.hpp"
#include "core/packets.hpp"
#include "core/recorder.hpp"
#include "core/workfiles.hpp"

namespace gdr {

class FileThread {
public:
    static constexpr std::int64_t kMostWaitingBytes = 32 * 1024 * 1024;  // about 15 seconds of video
    static constexpr std::int64_t kKeepFree = 500'000'000;               // stays free always
    static constexpr std::int64_t kStartRoom = 100'000'000;              // on top of it, or a recording would stop at once
    static constexpr Nanos kEncoderDeadline = 3 * kSecond;  // without a picture after end(): the file is closed without the rest
    static constexpr Nanos kSilence = 5 * kSecond;          // no picture for this long while recording: the encoder is dead

    // One run of the two encoders, from the order that opens them to their last packet. Any number of files can come out of it.
    using Stream = std::uint32_t;

    struct Outside {
        WorkDisk* disk = nullptr;  // the folder for unfinished files
        std::function<Result<std::unique_ptr<File>>(const std::string& workName)> create;  // a new video file in that folder
        std::function<std::int64_t()> freeSpace;                 // bytes, less than 0 when not known
        std::function<bool()> needsCopyToSave;                   // then room for a second copy of the video stays free as well
        std::function<void(std::vector<ReadyVideo>)> leftovers;  // from earlier runs. Once, before anything else, may be empty
        std::function<void(ReadyVideo)> save;                    // finished and closed: may be moved now
        std::function<void(const WorkId&)> lost;                 // wanted, had pictures, but an error left nothing of it
        std::function<void(Stream, Problem, std::string)> stop;  // the recording has to end: spaceRanOut, cannotWrite, encoderFailed
    };
    explicit FileThread(Outside outside);  // starts the thread
    ~FileThread();                         // tests only. finish() first

    // All of these return at once and may be called from any thread.

    Stream begin(bool withSound = true);  // whether sound was ordered. Then a video without any is marked, see ReadyVideo
    // Orders overtake the packets that wait, so a verdict is on the disk at once. Gives back the number of the file that
    // order.start asks for, else 0. Numbers rise. The stream only matters for order.start.
    std::uint64_t order(Stream stream, const FileOrder& order);
    // The picture with exactly this time is the first of file `file`. The encoder thread calls it before it hands that picture
    // to the encoder, for the very first picture as well. A file that never gets this call, or no key frame before the next
    // one, never comes into being: its pictures are in the file that was running. When such an attempt is wanted, the running
    // file is kept in its place, with its verdict, so a best is never lost; its own note is removed. A verdict that arrives
    // before the file has begun waits for one of the two.
    void cut(Stream stream, Nanos at, std::uint64_t file);
    void video(Stream stream, VideoHeader header);
    bool video(Stream stream, VideoPacket packet);  // false: too much is waiting, the recording has to end with cannotWrite
    void sound(Stream stream, SoundHeader header);
    bool sound(Stream stream, Bytes packet);
    void noSound(Stream stream);  // there is no sound encoder, or it failed
    // Nothing new is captured, the last packets are on their way. failed: because of an error, so when no file has begun by then
    // and the recording is wanted, it is lost.
    void end(Stream stream, bool failed = false);
    void videoEnded(Stream stream);
    void soundEnded(Stream stream);

    // It has died of an error, or could never be started. Whatever is passed in is dropped then, and nobody hears of it.
    bool failed() const;

    // Waits until everything passed in so far is on the disk and every finished file was handed on. False: not in time.
    bool finish(Nanos atMost);

private:
    struct Inside;
    std::unique_ptr<Inside> inside_;
};

}  // namespace gdr
