#pragma once
// Turns what the two encoders give out into one or more MP4 files. Everything here runs on the file thread.
//
// Time in a file: AAC packet n starts to play at (1024 n - delay) / rate after the recording's zero. A file begins with the
// last packet that starts at or before its first picture, and that picture is shown earlier by the difference (at most
// 24 ms). All other pictures are where they belong, without an edit list.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>

#include "core/common.hpp"
#include "core/mp4.hpp"
#include "core/packets.hpp"

namespace gdr {

// When packet n (0, 1, 2, ...) starts to play, since the recording's zero.
Nanos aacPacketTime(std::int64_t n, int delay, int rate);

struct SegmentResult {
    std::uint64_t tag = 0;
    Status status;  // an error: the file is unfinished but whole, and the publisher or the next start can finish it
    Nanos start = 0, length = 0;  // the recording's time that its pictures show. Playing it takes up to 24 ms longer
    std::int64_t bytes = 0;
    int pictures = 0, sounds = 0;
};

// Makes the files and gets them back. Called on the file thread only.
class SegmentStore {
public:
    virtual ~SegmentStore() = default;
    // A new file starts. An error ends the recording.
    virtual Result<std::unique_ptr<File>> begin(std::uint64_t tag) = 0;
    // Asked right before a file is closed. False: it will be deleted, so it is closed without its index and without syncs.
    virtual bool wanted(std::uint64_t tag) = 0;
    // The file is finished and closed, so it can be moved or deleted. Comes for every file that begin() gave, also when not even
    // its start could be written.
    virtual void ended(const SegmentResult& result) = 0;
};

class SegmentWriter {
public:
    explicit SegmentWriter(SegmentStore& store);

    // Once, before the first picture.
    Status startVideo(const VideoHeader& header);
    // The first file waits up to five seconds of pictures for one of these two calls. After an error from startSound the
    // recording goes on without sound.
    Status startSound(const SoundHeader& header);
    void endSound();  // there is no sound, or its encoder failed. Not for sound that is only late

    // After an error every later call returns the same error, and only finish() is left to do.
    Status addPicture(VideoPacket packet);
    Status addSound(Bytes packet);

    // The first key frame whose time is `at` or later starts a new file with this tag. Until it comes the running file goes
    // on. `at` is the exact time of the picture that begins the new attempt, never a clock reading; half a picture earlier
    // still counts as that picture, against rounding only. The first file is made the same way, with at = 0. When several
    // splits wait for the same key frame, the newest tag wins and the others never get a file. Must be called before that
    // picture's packet is added.
    void split(Nanos at, std::uint64_t tag);

    // The end of the recording, after both encoders were emptied. Splits that still wait are forgotten.
    Status finish();

    std::int64_t bytes() const;   // of the file that is being written, 0 when there is none
    int droppedPictures() const;  // came before any file could start. More than 0 belongs in the log as a sign of a bug

private:
    struct Picture {
        AvcPicture avc;
        Nanos time = 0;
    };
    struct Split {
        Nanos at = 0;
        std::uint64_t tag = 0;
    };
    struct Open {
        Mp4Writer writer;
        std::uint64_t tag = 0;
        Nanos start = 0;
        Nanos lead = 0;  // how much earlier the first picture is shown
        bool sound = false;
        std::int64_t nextSound = 0;      // the number of the next packet for this file
        std::int64_t frame = 0;          // place of the newest picture, in frames after the first
        std::int64_t fragmentFrame = 0;  // place of the first picture in the fragment that is being filled
        Mp4Fragment fragment;
    };

    Status pump(bool end);
    Status open(const Picture& first);
    Status flush(Nanos until, std::int64_t nextFrame);
    Status close(Nanos until, std::int64_t nextFrame);
    std::int64_t place(Nanos time) const;
    Nanos soundTime(std::int64_t n) const;

    SegmentStore& store_;
    VideoHeader header_;
    std::optional<std::uint64_t> tag_;
    std::deque<Split> splits_;
    std::optional<AvcConfig> video_;
    std::optional<AacConfig> aac_;
    int delay_ = 0;
    bool soundOver_ = false;
    std::deque<Picture> pictures_;  // not yet in a fragment: they wait for the old file's last sound
    std::deque<Bytes> sounds_;      // not yet written, plus the last written one, which the next file may need too
    std::int64_t firstSound_ = 0;   // the number of sounds_.front()
    std::optional<Open> open_;
    int dropped_ = 0;
    int withoutPicture_ = 0;  // packets that held none, and what the first of them looked like
    std::string firstWithoutPicture_;
    Status failed_;
};

}  // namespace gdr
