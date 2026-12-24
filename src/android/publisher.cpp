#include "android/publisher.hpp"

#include <sys/prctl.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <format>
#include <utility>

#include "android/encoders.hpp"
#include "android/java.hpp"
#include "core/file_thread.hpp"
#include "core/log.hpp"

namespace gdr {

namespace {

constexpr const char* kName = "gdr-save";
constexpr Nanos kLookAgain = 20 * kMillisecond;     // at a recording that is ending
constexpr Nanos kLate = 10 * kSecond;               // without a packet. Then its threads hang, and one look a second is enough
constexpr Nanos kVisibleStep = 250 * kMillisecond;  // so that a new video does not wait for long
constexpr Nanos kVisibleLimit = 3 * kSecond;
constexpr std::int64_t kRescan = 2 * 24 * 3600;     // seconds. What Android has missed for longer stays as it is

const char* nameOf(Published::Way way) {
    switch (way) {
        case Published::Way::moved: return "moved";
        case Published::Way::copied: return "copied";
        case Published::Way::kept: return "kept";
    }
    return "unknown";
}

const char* nameOf(Published::Trouble trouble) {
    switch (trouble) {
        case Published::Trouble::none: return "none";
        case Published::Trouble::noPermission: return "noPermission";
        case Published::Trouble::noSpace: return "noSpace";
        case Published::Trouble::refused: return "refused";
    }
    return "unknown";
}

Problem problemOf(Published::Trouble trouble) {
    switch (trouble) {
        case Published::Trouble::noPermission: return Problem::noPermission;
        case Published::Trouble::noSpace: return Problem::noSpace;
        case Published::Trouble::none:
        case Published::Trouble::refused: break;
    }
    return Problem::notInGallery;
}

std::string lastPart(const std::string& path) { return path.substr(path.rfind('/') + 1); }
std::string folderOf(const std::string& path) { return path.substr(0, path.rfind('/')); }

// A copy only tells its place inside the shared storage.
std::string wholePath(const std::string& path) {
    if (path.starts_with('/')) return path;
    const java::Attached thread(kName);
    java::Calls java(thread.env());
    const jobject storage = java.callStatic("android/os/Environment.getExternalStorageDirectory()Ljava/io/File;");
    return java.read(java.call(storage, "java/io/File.getAbsolutePath()Ljava/lang/String;")) + "/" + path;
}

}  // namespace

Publisher::Publisher(Setup setup) : setup_(std::move(setup)) {
    // The system can refuse a thread. Then the videos stay in the working folder until the next start.
    try {
        thread_ = std::thread([this] { run(); });
    } catch (const std::exception& error) {
        writeLog(LogLevel::error, std::string("saving: no thread: ") + error.what());
        found_.set_value({EncoderLimits{}});
    }
}

Publisher::~Publisher() {
    {
        const std::lock_guard lock(mutex_);
        closing_ = true;
    }
    news_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::shared_future<std::vector<EncoderLimits>> Publisher::encoders() const { return encoders_; }

void Publisher::recover(std::vector<ReadyVideo> leftovers) {
    add([this, leftovers = std::move(leftovers)] { recoverNow(leftovers); });
}

void Publisher::save(ReadyVideo video) {
    add([this, video = std::move(video)] {
        if (const auto done = put(video, false); done && done->way != Published::Way::kept) {
            setup_.tell({.type = RecorderEvent::Type::saved,
                         .id = video.note.id,
                         .verdict = video.note.verdict,
                         .fileName = done->name,
                         .silent = video.silent});
        }
    });
}

void Publisher::keepUntilDone(std::shared_ptr<Recording> recording, std::string name) {
    const std::lock_guard lock(mutex_);
    endings_.push_back({.recording = std::move(recording), .name = std::move(name), .since = steadyNow()});
    news_.notify_all();
}

bool Publisher::finish(Nanos until) {
    const std::chrono::steady_clock::time_point time{std::chrono::nanoseconds(until)};
    std::unique_lock lock(mutex_);
    finishing_ = true;
    const bool saved = news_.wait_until(lock, time, [this] { return jobs_.empty() && !busy_; });
    // A codec that is still at work while the process is taken apart could crash.
    news_.wait_until(lock, time, [this] { return endings_.empty(); });
    return saved;
}

void Publisher::add(std::function<void()> job) {
    const std::lock_guard lock(mutex_);
    jobs_.push_back(std::move(job));
    news_.notify_all();
}

void Publisher::run() {
    prctl(PR_SET_NAME, kName);
    const java::Attached thread(kName);
    findThem();
    Lock lock(mutex_);
    while (!closing_) {
        lookAtRecordings(lock);
        if (!jobs_.empty()) {
            carryOut(lock);
        } else if (!unseen_.empty() && !finishing_) {
            lookAtGallery(lock);
        } else if (endings_.empty()) {
            news_.wait(lock);
        } else {
            const bool late = std::ranges::all_of(endings_, &Ending::late);
            news_.wait_for(lock, std::chrono::nanoseconds(late ? kSecond : kLookAgain));
        }
    }
}

// A recording may wait for the answer already, so there is one in any case.
void Publisher::findThem() {
    std::vector<EncoderLimits> encoders;
    try {
        const Nanos begun = steadyNow();
        encoders = findEncoders();
        writeLog(LogLevel::info, std::format("saving: found the encoders after {} ms", (steadyNow() - begun) / kMillisecond));
    } catch (const std::exception& error) {
        writeLog(LogLevel::error, std::string("saving: the encoders are not known: ") + error.what());
    }
    if (encoders.empty()) encoders.emplace_back();  // Android's own choice
    found_.set_value(std::move(encoders));
}

void Publisher::carryOut(Lock& lock) {
    const std::function<void()> job = std::move(jobs_.front());
    jobs_.pop_front();
    busy_ = true;
    lock.unlock();
    try {
        job();
    } catch (const std::exception& error) {
        writeLog(LogLevel::error, std::string("saving: it has failed, the next start tries again: ") + error.what());
    }
    lock.lock();
    busy_ = false;
    news_.notify_all();
}

void Publisher::lookAtRecordings(Lock& lock) {
    std::vector<Ending> done;
    std::vector<std::string> late;
    for (Ending& ending : endings_) {
        if (ending.recording->phase() == Recording::Phase::done) {
            done.push_back(std::exchange(ending, {}));
        } else if (!ending.late && steadyNow() - std::max(ending.since, ending.recording->lastPacket()) > kLate) {
            ending.late = true;
            late.push_back(ending.name);
        }
    }
    if (done.empty() && late.empty()) return;
    lock.unlock();
    for (const std::string& name : late) writeLog(LogLevel::error, "recording: the encoders of " + name + " do not come to an end");
    for (const Ending& ending : done) writeLog(LogLevel::info, "report of " + ending.name + ": " + ending.recording->describe());
    done.clear();  // joins its threads, which are at their last line
    lock.lock();
    std::erase_if(endings_, [](const Ending& ending) { return !ending.recording; });
    news_.notify_all();
}

// Only for the log: whether other apps see a video, and how soon.
void Publisher::lookAtGallery(Lock& lock) {
    const Moved video = unseen_.front();
    unseen_.pop_front();
    lock.unlock();
    const Nanos asked = steadyNow();
    const std::int64_t seen = visibleAfter(video.path, kVisibleStep);
    const bool noAnswer = seen < 0 && steadyNow() - asked < kVisibleStep;  // Android does not know, and will not know later
    const Nanos passed = steadyNow() - video.since;
    if (seen >= 0) {
        writeLog(LogLevel::info, std::format("gallery: other apps see {} after {} ms", video.path, passed / kMillisecond));
    } else if (noAnswer || passed > kVisibleLimit) {
        writeLog(LogLevel::info, std::format("gallery: other apps do not see {} after {} ms", video.path, passed / kMillisecond));
    }
    lock.lock();
    if (seen < 0 && !noAnswer && passed <= kVisibleLimit) unseen_.push_back(video);
}

void Publisher::recoverNow(const std::vector<ReadyVideo>& leftovers) {
    int count = 0;
    std::string last;
    const auto arrived = [&](const Published& done) {
        if (done.way == Published::Way::kept) return;
        count += 1;
        last = done.name;
    };
    // Looked for first, or a leftover that has to be kept would be tried twice.
    const std::vector<std::string> kept = keptVideos(setup_.kept);
    if (!leftovers.empty() || !kept.empty()) {
        writeLog(LogLevel::info, std::format("saving: {} videos from earlier, {} were kept", leftovers.size() + kept.size(), kept.size()));
    }
    for (const ReadyVideo& video : leftovers) {
        if (const auto done = put(video, true)) arrived(*done);
    }
    std::optional<Published> outside;  // the newest one that still is not in the gallery
    for (const std::string& path : kept) {
        const Published done = bring(path, lastPart(path));
        arrived(done);
        if (done.way == Published::Way::kept) outside = done;
    }
    // At every start, because the game may have ended before the player saw the first message. Only one for all of them, and none after
    // that of a leftover: the game shows only the newest, and this one comes again.
    if (outside && !toldKept_) {
        setup_.tell({.type = RecorderEvent::Type::saved,
                     .problem = problemOf(outside->trouble),
                     .fileName = outside->name,
                     .folder = folderOf(outside->path)});
    }
    if (count > 0) setup_.tell({.type = RecorderEvent::Type::recovered, .fileName = last, .count = count});
    writeLog(LogLevel::info, std::format("gallery: Android looks at {} videos again", rescanGallery(kRescan)));
}

// Nothing when the video stays in the working folder or was none. A video that is not in the gallery is told from here.
std::optional<Published> Publisher::put(const ReadyVideo& video, bool leftover) {
    const std::string work = workVideoFile(video.note.id);
    if (leftover) {
        if (const Status counted = countTry(*setup_.disk, video); !counted) {
            writeLog(LogLevel::warn, "saving: the note of " + work + " cannot be written, so it is left alone at this start: " + counted.error());
            // No space would help a video that has been tried too often.
            tellKept(video, triedTooOften(video) ? Problem::notInGallery : whyNotWritten(), work, setup_.unfinished);
            return {};
        }
    }
    if (video.care == Care::leave) {
        writeLog(LogLevel::warn, "saving: " + work + " could not be saved at several starts and is left alone now");
        tellKept(video, Problem::notInGallery, work, setup_.unfinished);
        return {};
    }
    if (video.care == Care::asIs && !readable(work)) {
        writeLog(LogLevel::error, "saving: " + work + " is too damaged to read at every start and is left alone from now on");
        tellKept(video, Problem::notInGallery, work, setup_.unfinished);
        if (const Status noted = setup_.disk->append(workNoteFile(video.note.id), noteLeaveLines()); !noted) {
            writeLog(LogLevel::warn, "saving: the note of " + work + " does not say so, the next start tells it again: " + noted.error());
        }
        return {};
    }
    if (video.care == Care::finish && !finishFile(video, leftover)) return {};

    const std::string file = setup_.unfinished + "/" + work;
    const Published done = bring(file, video.name);
    if (done.path != file) {
        if (const Status removed = setup_.disk->remove(workNoteFile(video.note.id)); !removed) {
            writeLog(LogLevel::warn, "saving: the note of " + work + " stays: " + removed.error());
        }
    }
    if (done.way == Published::Way::kept) tellKept(video, problemOf(done.trouble), done.name, folderOf(done.path));
    return done;
}

// Changes nothing. A file that only cannot be read just now counts as readable: bringing it into the gallery does not need that.
bool Publisher::readable(const std::string& work) const {
    const auto file = openFile(setup_.unfinished + "/" + work);
    const Result<Mp4Scan> scan = file ? scanMp4(**file) : std::unexpected(file.error());
    return !scan || scan->state != Mp4State::notOurs;
}

// False: there is nothing to save, or not now.
bool Publisher::finishFile(const ReadyVideo& video, bool leftover) {
    const std::string work = workVideoFile(video.note.id);
    const auto file = openFile(setup_.unfinished + "/" + work);
    if (leftover && setup_.abortWhileFinishing) std::abort();
    const Result<Mp4Scan> scan = file ? repairMp4(**file) : std::unexpected(file.error());
    if (!scan) {
        writeLog(LogLevel::error, "saving: " + work + " cannot be finished, the next start tries again: " + scan.error());
        tellKept(video, whyNotWritten(), work, setup_.unfinished);
        return false;
    }
    switch (scan->state) {
        case Mp4State::empty:
            writeLog(LogLevel::info, "saving: there is no picture in " + work);
            // The video first: a note without a video harms nobody, a video without its note would be saved.
            if (setup_.disk->remove(work)) (void)setup_.disk->remove(workNoteFile(video.note.id));
            return false;
        case Mp4State::notOurs:
            writeLog(LogLevel::error, "saving: " + work + " is too damaged to read and is left alone");
            return false;
        case Mp4State::unfinished:
        case Mp4State::indexAdded:
            writeLog(LogLevel::info, std::format("saving: {} is finished now, {} ms with {} pictures", work, scan->length / kMillisecond, scan->pictures));
            return true;
        case Mp4State::finished: return true;
    }
    return false;
}

// After an error in the working folder. With more space the next start can do better, and only the player can make some.
Problem Publisher::whyNotWritten() const {
    const std::int64_t free = freeSpace(setup_.unfinished);
    return free >= 0 && free < FileThread::kKeepFree ? Problem::noSpace : Problem::notInGallery;
}

Published Publisher::bring(const std::string& file, const std::string& name) {
    const Nanos begun = steadyNow();
    Published done = publish(file, name, setup_.kept, setup_.mayMove);
    const Nanos now = steadyNow();
    const std::string path = wholePath(done.path);
    // The test app's host reads this line, and takes everything after file= for the path.
    writeLog(LogLevel::info, std::format("video way={} trouble={} ms={} work={} file={}", nameOf(done.way), nameOf(done.trouble),
                                         (now - begun) / kMillisecond, lastPart(file), path));
    if (!done.why.empty()) {
        const LogLevel level = done.way == Published::Way::kept ? LogLevel::warn : LogLevel::info;
        writeLog(level, std::format("saving: {} was {}: {}", lastPart(file), nameOf(done.way), done.why));
    }
    if (done.way == Published::Way::moved) {
        const std::lock_guard lock(mutex_);
        unseen_.push_back({path, now});
    }
    return done;
}

void Publisher::tellKept(const ReadyVideo& video, Problem problem, std::string fileName, std::string folder) {
    toldKept_ = true;
    setup_.tell({.type = RecorderEvent::Type::saved,
                 .id = video.note.id,
                 .problem = problem,
                 .verdict = video.note.verdict,
                 .fileName = std::move(fileName),
                 .folder = std::move(folder),
                 .silent = video.silent});
}

}  // namespace gdr
