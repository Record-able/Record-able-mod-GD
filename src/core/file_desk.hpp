#pragma once
// The rules of the file thread, without the thread: which file the pictures of an attempt end up in, what becomes of that file, and
// when a recording has to end. The time is passed in, so that the tests need not wait for a deadline.
//
// A file that was ordered waits until a key frame begins it. Some never begin: the attempt is over before a key frame comes. Such an
// attempt is a guest in the file that was running, which has its pictures at the end. When it is wanted, that file is kept, but not
// the other parts of the attempt that the file was made for.
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/common.hpp"
#include "core/file_thread.hpp"
#include "core/packets.hpp"
#include "core/segments.hpp"
#include "core/workfiles.hpp"

namespace gdr {

class FileDesk : private SegmentStore {
public:
    using Stream = FileThread::Stream;

    // Hands on what earlier runs of the game have left behind. The functions in `outside` must not call the desk.
    explicit FileDesk(FileThread::Outside outside);
    FileDesk(const FileDesk&) = delete;
    FileDesk& operator=(const FileDesk&) = delete;

    // What FileThread is asked for, carried out at once. The caller counts the streams and the files, and says what time it is.
    // Whatever comes for a stream that is over is ignored.
    void beginStream(Stream stream, bool withSound = true);
    void order(Stream stream, const FileOrder& order, std::uint64_t file);  // `file` is the number for order.start
    void cut(Stream stream, Nanos at, std::uint64_t file, Nanos now);
    void video(Stream stream, const VideoHeader& header);
    void video(Stream stream, VideoPacket packet, Nanos now);
    void sound(Stream stream, const SoundHeader& header);
    void sound(Stream stream, Bytes packet);
    void end(Stream stream, Nanos now, bool failed = false);
    void videoEnded(Stream stream);
    void soundEnded(Stream stream);  // also when there never was a sound encoder

    // Looks at free space, silence and deadlines. To be called a few times every second.
    void tick(Nanos now);

    bool idle() const;  // no stream is open, and every file was handed on or removed

private:
    enum class State {
        waiting,  // for a key frame
        open,     // it gets the pictures
        closed,   // and also when it is certain that it never begins
    };
    struct Ordered {
        WorkId id{};
        Stream stream = 0;
        State state = State::waiting;
        bool noted = false;            // its note is on the disk, so there may be a video
        std::optional<Nanos> first{};  // the time of its first picture
        bool cutOff = false;           // an error came before there was one
        std::optional<Verdict> verdict{};
        std::optional<FileEnd> fate{};
        int pictures = 0;    // on the disk, in its own file. Known when that is closed
        Nanos until = 0;     // the recording's time where they end
        bool saved = false;  // as a guest, or another part of it was one
        bool silent = false;  // it should have sound and has none
    };
    // One run of the two encoders.
    struct Run {
        Run(FileDesk& desk, bool sound) : writer(desk), withSound(sound) {}
        SegmentWriter writer;
        const bool withSound;          // it was ordered
        std::optional<Nanos> alive{};  // when the video encoder last gave out a picture. At first, when it got one
        std::optional<Nanos> ended{};  // when end() came
        bool failed = false;           // and it said that there was an error
        bool videoEnded = false;
        bool soundEnded = false;
        bool told = false;     // that the recording has to end
        bool closing = false;  // no file begins any more
    };
    using Files = std::map<std::uint64_t, Ordered>;  // by their numbers, so in the order in which they were ordered
    enum class Wish { no, unknown, yes };            // whether an attempt is wanted, as far as the orders say by now

    // SegmentStore, for the writers. The tags are the numbers of the files.
    Result<std::unique_ptr<File>> begin(std::uint64_t tag) override;
    bool wanted(std::uint64_t tag) override;
    void ended(const SegmentResult& result) override;

    template <class Action>
    void write(Stream stream, Action&& action);
    void finishWhenOver(Stream stream);
    void finish(Stream stream, bool failed);
    Status close(Stream stream, bool failed);
    void neverBegin(Stream stream, Files::iterator before, bool cutOff);
    void tell(Stream stream, Problem problem, const std::string& why);
    void mark(const WorkId& id, Verdict verdict);
    Wish wishFor(const WorkId& id) const;
    Ordered* hostOf(Files::iterator guest);
    std::vector<WorkId> guestsOf(Files::iterator host);
    void passVerdictsOn();
    std::optional<FileEnd> decide(const Ordered& file, const std::vector<WorkId>& guests) const;
    void keepFor(const std::vector<WorkId>& guests, const Ordered& host);
    void settle();
    void handOn(const WorkId& id, FileEnd how, std::vector<ReadyVideo> videos);

    FileThread::Outside outside_;
    WorkShelf shelf_;
    Files files_;  // until they are handed on or removed
    std::map<Stream, Run> streams_;
    std::optional<WorkId> gone_;  // the newest part that had pictures and of which nothing is left, until that is told
};

}  // namespace gdr
