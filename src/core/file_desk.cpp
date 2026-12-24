#include "core/file_desk.hpp"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>

#include "core/log.hpp"

namespace gdr {

namespace {

// Picture times come from the encoder in whole microseconds, and a file counts in ticks.
constexpr Nanos kRounding = kMillisecond;

std::string inMilliseconds(Nanos time) { return std::to_string(time / kMillisecond) + " ms"; }

}  // namespace

FileDesk::FileDesk(FileThread::Outside outside) : outside_(std::move(outside)), shelf_(*outside_.disk) {
    auto left = shelf_.leftovers();
    if (!left) writeLog(LogLevel::error, "files: the working folder cannot be read: " + left.error());
    outside_.leftovers(left ? std::move(*left) : std::vector<ReadyVideo>{});
}

void FileDesk::beginStream(Stream stream, bool withSound) { streams_.try_emplace(stream, *this, withSound); }

void FileDesk::order(Stream stream, const FileOrder& order, std::uint64_t file) {
    if (order.mark) {
        // Its own note gets the verdict at once, also when its video has not begun. Whether it is a guest is known in settle().
        mark(order.mark->id, order.mark->verdict);
        for (auto& [number, part] : files_) {
            if (sameRecording(part.id, order.mark->id)) part.verdict = std::max(part.verdict, std::optional(order.mark->verdict));
        }
    }
    if (order.end) {
        const auto ordered = std::ranges::find_if(files_, [&](const auto& entry) { return entry.second.id == order.end->id; });
        if (ordered != files_.end()) {
            ordered->second.fate = order.end->how;
        } else {  // a part that has been on hold
            handOn(order.end->id, order.end->how, shelf_.close(order.end->id, order.end->how, true));
        }
    }
    if (order.start) {
        const Status noted = shelf_.open(*order.start);
        if (!noted) writeLog(LogLevel::error, "files: no note for " + workVideoFile(order.start->id) + ": " + noted.error());
        // The game may not have heard yet that the recording has failed.
        const bool failed = !streams_.contains(stream);
        files_.emplace(file, Ordered{.id = order.start->id,
                                     .stream = stream,
                                     .state = failed ? State::closed : State::waiting,
                                     .noted = noted.has_value(),
                                     .cutOff = failed});
    }
    settle();
}

void FileDesk::cut(Stream stream, Nanos at, std::uint64_t file, Nanos now) {
    const auto run = streams_.find(stream);
    const auto entry = files_.find(file);
    if (run == streams_.end() || entry == files_.end()) return;
    Ordered& ordered = entry->second;
    if (ordered.stream != stream || ordered.state != State::waiting || ordered.first) return;
    ordered.first = at;
    if (!run->second.alive) run->second.alive = now;
    run->second.writer.split(at, file);
}

void FileDesk::video(Stream stream, const VideoHeader& header) {
    write(stream, [&](SegmentWriter& writer) { return writer.startVideo(header); });
}

void FileDesk::video(Stream stream, VideoPacket packet, Nanos now) {
    if (const auto run = streams_.find(stream); run != streams_.end()) run->second.alive = now;
    write(stream, [&](SegmentWriter& writer) { return writer.addPicture(std::move(packet)); });
}

void FileDesk::sound(Stream stream, const SoundHeader& header) {
    const auto run = streams_.find(stream);
    if (run == streams_.end()) return;
    if (const Status started = run->second.writer.startSound(header); !started) {
        writeLog(LogLevel::warn, "files: the video gets no sound: " + started.error());
    }
}

void FileDesk::sound(Stream stream, Bytes packet) {
    write(stream, [&](SegmentWriter& writer) { return writer.addSound(std::move(packet)); });
}

void FileDesk::end(Stream stream, Nanos now, bool failed) {
    const auto run = streams_.find(stream);
    if (run == streams_.end() || run->second.ended) return;
    run->second.ended = now;
    run->second.failed = failed;
    finishWhenOver(stream);
}

void FileDesk::videoEnded(Stream stream) {
    const auto run = streams_.find(stream);
    if (run == streams_.end()) return;
    run->second.videoEnded = true;
    finishWhenOver(stream);
}

void FileDesk::soundEnded(Stream stream) {
    const auto run = streams_.find(stream);
    if (run == streams_.end()) return;
    run->second.writer.endSound();  // otherwise a cut would wait for more
    run->second.soundEnded = true;
    finishWhenOver(stream);
}

void FileDesk::tick(Nanos now) {
    std::vector<Stream> overdue;  // finish() takes them out of streams_
    for (const auto& [stream, run] : streams_) {
        if (run.ended) {
            if (now - std::max(*run.ended, run.alive.value_or(0)) >= FileThread::kEncoderDeadline) overdue.push_back(stream);
            continue;
        }
        const std::int64_t free = outside_.freeSpace();
        const std::int64_t copy = outside_.needsCopyToSave() ? run.writer.bytes() : 0;
        if (free >= 0 && free < FileThread::kKeepFree + copy) {
            tell(stream, Problem::spaceRanOut, "only " + std::to_string(free) + " bytes are free");
        } else if (run.alive && now - *run.alive > FileThread::kSilence) {
            tell(stream, Problem::encoderFailed, "the video encoder gave nothing for " + inMilliseconds(now - *run.alive));
        }
    }
    for (const Stream stream : overdue) {
        const Run& run = streams_.at(stream);
        writeLog(LogLevel::warn, std::string("files: the ") + (run.videoEnded ? "sound" : "video") +
                                     " encoder did not say that it is done, so its last packets are missing");
        // A silent sound encoder takes no picture away.
        finish(stream, run.alive.has_value() && !run.videoEnded);
    }
}

bool FileDesk::idle() const { return streams_.empty() && files_.empty(); }

Result<std::unique_ptr<File>> FileDesk::begin(std::uint64_t tag) {
    const auto ordered = files_.find(tag);
    Ordered& file = ordered->second;
    neverBegin(file.stream, ordered, false);
    if (!file.noted) return std::unexpected("its note could not be written");
    auto video = outside_.create(workVideoFile(file.id));
    if (video) file.state = State::open;
    return video;
}

bool FileDesk::wanted(std::uint64_t tag) {
    const auto ordered = files_.find(tag);
    const Ordered& file = ordered->second;
    if (file.fate != FileEnd::drop) return true;
    // It may have a guest among those that still wait. At a cut, the attempt that is being played gets its own file now. When the
    // stream ends there is no other place left for it.
    const bool last = streams_.at(file.stream).closing;
    return std::any_of(std::next(ordered), files_.end(), [&](const auto& entry) {
        if (entry.second.stream != file.stream) return false;
        const Wish wish = wishFor(entry.second.id);
        return wish == Wish::yes || (wish == Wish::unknown && last);
    });
}

void FileDesk::ended(const SegmentResult& result) {
    Ordered& file = files_.at(result.tag);
    file.state = State::closed;
    file.pictures = result.pictures;
    file.until = result.start + result.length;
    file.silent = streams_.at(file.stream).withSound && result.sounds == 0 && result.length >= kMissingSound;
    const Nanos late = result.start - file.first.value_or(result.start);  // for its key frame
    std::string line = "files: " + workVideoFile(file.id) + " is closed: " + inMilliseconds(result.length) + ", " +
                       std::to_string(result.pictures) + " pictures, " + std::to_string(result.sounds) + " packets of sound, " +
                       std::to_string(result.bytes) + " bytes, begun " + inMilliseconds(late) + " after its first picture";
    if (!result.status) line += ", and it is not finished: " + result.status.error();
    writeLog(result.status ? LogLevel::info : LogLevel::warn, line);
}

// After an error of the writer nothing more can be written, so the stream is over and its later packets are thrown away.
template <class Action>
void FileDesk::write(Stream stream, Action&& action) {
    const auto run = streams_.find(stream);
    if (run == streams_.end()) return;
    if (const Status written = action(run->second.writer); !written) {
        (void)close(stream, true);  // its error is the same one
        const std::int64_t free = outside_.freeSpace();
        tell(stream, free >= 0 && free < FileThread::kKeepFree ? Problem::spaceRanOut : Problem::cannotWrite, written.error());
        streams_.erase(run);
    }
    settle();  // this packet may have closed a file
}

void FileDesk::finishWhenOver(Stream stream) {
    const Run& run = streams_.at(stream);
    if (run.ended && run.videoEnded && run.soundEnded) finish(stream, false);
}

void FileDesk::finish(Stream stream, bool failed) {
    if (const Status closed = close(stream, failed); !closed) {
        writeLog(LogLevel::warn, "files: the end of the recording is missing: " + closed.error());
    }
    streams_.erase(stream);
    settle();
}

// What has not begun by now never will.
Status FileDesk::close(Stream stream, bool failed) {
    Run& run = streams_.at(stream);
    run.closing = true;
    Status finished = run.writer.finish();
    if (const int dropped = run.writer.droppedPictures(); dropped > 0) {
        writeLog(LogLevel::warn, "files: " + std::to_string(dropped) + " pictures came before any file could begin");
    }
    neverBegin(stream, files_.end(), failed || run.told || run.failed);
    return finished;
}

void FileDesk::neverBegin(Stream stream, Files::iterator before, bool cutOff) {
    for (auto entry = files_.begin(); entry != before; ++entry) {
        Ordered& file = entry->second;
        if (file.stream != stream || file.state != State::waiting) continue;
        file.state = State::closed;
        file.cutOff = cutOff && !file.first;
        writeLog(LogLevel::info, "files: " + workVideoFile(file.id) + " never began");
    }
}

void FileDesk::tell(Stream stream, Problem problem, const std::string& why) {
    if (std::exchange(streams_.at(stream).told, true)) return;
    writeLog(LogLevel::warn, "files: the recording has to end: " + why);
    outside_.stop(stream, problem, why);
}

void FileDesk::mark(const WorkId& id, Verdict verdict) {
    if (const Status marked = shelf_.mark(id, verdict); !marked) {
        writeLog(LogLevel::error, "files: the verdict of " + workVideoFile(id) + " is not in its note: " + marked.error());
    }
}

// The parts of an attempt share one fate, and the order for it names the newest one. An attempt that is not wanted can still have a
// verdict here, from a guest.
FileDesk::Wish FileDesk::wishFor(const WorkId& id) const {
    for (const auto& [number, file] : files_) {
        if (!sameRecording(file.id, id)) continue;
        if (file.fate == FileEnd::drop) return Wish::no;
        if (file.fate == FileEnd::keep || file.verdict) return Wish::yes;
    }
    return Wish::unknown;
}

// The file with the pictures of an attempt that has none in a file of its own. That is the one that was running, unless it ended
// before them because of an error, or was handed on or removed already.
FileDesk::Ordered* FileDesk::hostOf(Files::iterator guest) {
    const Ordered& attempt = guest->second;
    if (attempt.state != State::closed || attempt.pictures > 0 || attempt.cutOff) return nullptr;
    for (auto entry = std::make_reverse_iterator(guest); entry != files_.rend(); ++entry) {
        Ordered& file = entry->second;
        if (file.stream != attempt.stream || file.pictures == 0) continue;
        // A best can be without a single picture when the encoder was too late for all of them. The file shows that time as well.
        const bool has = attempt.first ? file.until > *attempt.first + kRounding : attempt.verdict.has_value();
        return has ? &file : nullptr;
    }
    return nullptr;
}

std::vector<WorkId> FileDesk::guestsOf(Files::iterator host) {
    std::vector<WorkId> guests;
    for (auto entry = std::next(host); entry != files_.end(); ++entry) {
        if (hostOf(entry) == &host->second) guests.push_back(entry->second.id);
    }
    return guests;
}

// A file gets the highest verdict of its guests, in its note as soon as it is known that they are there.
void FileDesk::passVerdictsOn() {
    for (auto guest = files_.begin(); guest != files_.end(); ++guest) {
        Ordered* const host = hostOf(guest);
        if (!host || host->verdict >= guest->second.verdict) continue;
        host->verdict = guest->second.verdict;
        mark(host->id, *host->verdict);
    }
}

// What has to happen to a file, or nothing when that is not certain yet.
std::optional<FileEnd> FileDesk::decide(const Ordered& file, const std::vector<WorkId>& guests) const {
    if (file.state != State::closed) return std::nullopt;
    Wish wish = Wish::no;
    for (const WorkId& guest : guests) wish = std::max(wish, wishFor(guest));
    if (wish == Wish::yes) return FileEnd::keep;
    if (wish == Wish::unknown && file.fate != FileEnd::keep) return std::nullopt;
    return file.fate;
}

void FileDesk::keepFor(const std::vector<WorkId>& guests, const Ordered& host) {
    for (const WorkId& guest : guests) {
        writeLog(LogLevel::info, "files: " + workVideoFile(guest) + " is at the end of " + workVideoFile(host.id));
        for (auto& [number, file] : files_) file.saved |= sameRecording(file.id, guest);
    }
    if (host.fate == FileEnd::keep || host.verdict) return;  // its note says already that it is wanted
    // A guest that was recorded by hand has no verdict to pass on.
    if (const Status noted = shelf_.want(host.id); !noted) {
        writeLog(LogLevel::error, "files: the note of " + workVideoFile(host.id) + " does not say that it is wanted: " + noted.error());
    }
}

// Hands on or removes whatever is closed and decided, strictly in the order in which it was ordered. A second recording can be over
// while the first one still waits for its encoder, and WorkShelf gives out all parts of an attempt at once.
void FileDesk::settle() {
    passVerdictsOn();
    while (!files_.empty()) {
        const auto oldest = files_.begin();
        const Ordered& file = oldest->second;
        // Only this part can have guests. The others go now, before a guest's verdict comes: after that, the next start of the game
        // would take them for wanted.
        if (file.fate == FileEnd::drop) shelf_.dropOthers(file.id);
        const std::vector<WorkId> guests = guestsOf(oldest);
        const auto how = decide(file, guests);
        if (!how) return;
        auto ready = shelf_.close(file.id, *how, file.pictures > 0, file.silent);
        if (how == FileEnd::keep) keepFor(guests, file);
        if (!file.saved && file.pictures == 0 && (file.first || file.cutOff)) gone_ = file.id;
        const WorkId id = file.id;
        files_.erase(oldest);
        handOn(id, *how, std::move(ready));
    }
}

// What WorkShelf has given back for a part. When that is nothing although the recording is wanted, an error may be the reason.
void FileDesk::handOn(const WorkId& id, FileEnd how, std::vector<ReadyVideo> videos) {
    if (how == FileEnd::keep && videos.empty() && gone_ && sameRecording(*gone_, id)) {
        gone_.reset();
        writeLog(LogLevel::error, "files: nothing is left of " + workVideoFile(id));
        outside_.lost(id);
    }
    for (ReadyVideo& video : videos) {
        writeLog(LogLevel::info, "files: " + workVideoFile(video.note.id) + " can be saved as " + video.name);
        outside_.save(std::move(video));
    }
}

}  // namespace gdr
