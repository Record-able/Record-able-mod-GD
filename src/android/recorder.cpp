// The recorder on Android: what the game's thread does itself, and how the threads of a recording, the file thread and the publish
// thread hang together. Nothing here waits, except finish().
#include "core/recorder.hpp"

#include <sys/prctl.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <format>
#include <iterator>
#include <mutex>
#include <utility>

#include "android/files.hpp"
#include "android/gl.hpp"
#include "android/java.hpp"
#include "android/phone.hpp"
#include "android/publisher.hpp"
#include "android/recording.hpp"
#include "android/video_encoder.hpp"
#include "core/file_thread.hpp"
#include "core/log.hpp"
#include "core/pacer.hpp"

namespace gdr {

namespace {

constexpr Nanos kOpeningLimit = 8 * kSecond;   // from the first frame after the order until the first picture
constexpr Nanos kNoSoundHeld = kSecond;        // what breaks the sound can end the whole recording a moment later: that is one message
constexpr std::size_t kMostNeverStarted = 32;  // recordings that are remembered. FileDesk may call one lost seconds after its end

double inMilliseconds(Nanos time) { return double(time) / kMillisecond; }

class AndroidRecorder final : public Recorder {
public:
    explicit AndroidRecorder(const RecorderSetup& setup);
    ~AndroidRecorder() override;  // tests only. finish() first

    Problem support() const override { return support_; }
    std::string supportDetail() const override { return androidVersion(); }
    bool needsStoragePermission() const override { return storagePermissionMissing(); }
    RecorderState state() const override;
    void order(const FileOrder& order, const RecordingOptions& options) override;
    void frame(Nanos now) override;
    std::vector<RecorderEvent> takeEvents() override;
    bool finish(Nanos atMost) override;

private:
    // From the order that opens the encoders until it is over. Any number of files can come out of it.
    struct Run {
        FileThread::Stream stream = 0;
        RecordingOptions options;
        std::vector<WorkId> files;                   // ordered before the first picture, the later ones are not needed
        WorkId current{};
        std::uint64_t nextFile = 0;                  // begins with the next picture that is taken. 0: no new file
        Nanos fileOrdered = 0;                       // when that one was
        Nanos ordered = 0;
        std::optional<Nanos> opened{};               // the first frame after the order
        bool waited = false;                         // for the window to have a size
        std::optional<ContextMark> mark{};           // in the game's context, until the recording has it
        bool started = false;                        // changed with the mutex, as is files
        std::optional<Nanos> silentSince{};          // the first frame that found out that there is no sound any more
        bool toldNoSound = false;
        std::shared_ptr<Recording> recording{};      // from one of the first frames on
        std::optional<Recording::Failure> stopped{};  // the file thread could not go on before that
    };

    FileThread::Outside outside();
    void stop(FileThread::Stream stream, Problem problem, const std::string& why);
    void lost(const WorkId& id);
    void tell(RecorderEvent event);

    void begin(const RecordingOptions& options, Nanos now);
    void advance(Nanos now);
    std::optional<Recording::Failure> open(Nanos now);
    bool takeFirst(Nanos now);
    std::string noSize() const;  // right after windowHasSize() has said no
    Status look();
    void describe();
    void logGraphics();
    void part(const char* what, Nanos begun);
    std::optional<Recording::Failure> failure(Nanos now) const;
    void tellNoSound();
    void over(std::optional<Recording::Failure> why, Nanos at);
    void logTimes();

    const std::string unfinished_;
    const RecorderSetup::Switches switches_;
    const Problem support_;
    Egl egl_;
    Gl gl_;
    std::string noGraphics_;  // why the functions could not be found, or empty

    // Of the game's thread.
    FramePacer pacer_;
    std::shared_ptr<Recording> previous_;  // its threads may still be at work. Then the publisher holds it as well
    Nanos longestFrame_ = 0, longestOrder_ = 0;
    std::optional<GameGraphics> known_;  // what the driver has told already
    std::string description_;            // the same in words, or empty
    bool unlogged_ = false;              // these words, for the recording that has just begun
    std::string parts_;                  // for the log: what the start had to do on this thread, and how long each took
    std::string news_;  // for the log, as soon as the time of this frame() or order() is known
    std::string begun_;  // for the log as well: how long a new file has waited for its first picture

    std::mutex mutex_;                              // for the next three
    std::optional<Run> run_;                        // only the game's thread changes it, so there it is read without the mutex
    std::deque<std::vector<WorkId>> neverStarted_;  // the files of the recordings that were over before their first picture
    std::vector<RecorderEvent> events_;
    std::atomic<bool> closing_ = false;
    SilentEncoders silent_;

    const std::unique_ptr<WorkDisk> disk_;
    // In this order: the file thread calls the publisher.
    Publisher publisher_;
    FileThread files_;
};

AndroidRecorder::AndroidRecorder(const RecorderSetup& setup)
    : unfinished_(setup.folder + "/unfinished"), switches_(setup.switches),
      support_(videoEncoderPossible() ? Problem::none : Problem::systemTooOld), disk_(openWorkDisk(unfinished_)),
      publisher_({.unfinished = unfinished_,
                  .kept = setup.folder + "/videos",
                  .disk = disk_.get(),
                  .mayMove = switches_.mayMove,
                  .abortWhileFinishing = switches_.abortWhileFinishing,
                  .tell = [this](RecorderEvent event) { tell(std::move(event)); }}),
      files_(outside()) {
    Result<Egl> egl = Egl::load();
    Result<Gl> gl = egl ? Gl::load(*egl) : std::unexpected(egl.error());
    if (gl) {
        egl_ = *egl;
        gl_ = *gl;
    } else {
        noGraphics_ = gl.error();
        writeLog(LogLevel::error, "recorder: " + noGraphics_);
    }
}

AndroidRecorder::~AndroidRecorder() {
    if (run_) over({}, steadyNow());
    publisher_.finish(steadyNow() + 30 * kSecond);  // the threads of the recordings still use the file thread
}

FileThread::Outside AndroidRecorder::outside() {
    return {.disk = disk_.get(),
            .create = [this](const std::string& name) { return createFile(unfinished_ + "/" + name); },
            .freeSpace = [this] { return gdr::freeSpace(unfinished_); },
            .needsCopyToSave = [this] { return !switches_.mayMove || savingNeedsCopy(); },
            .leftovers =
                [this](std::vector<ReadyVideo> videos) {
                    prctl(PR_SET_NAME, "gdr-files");  // the first call on that thread, and core knows no system
                    publisher_.recover(std::move(videos));
                },
            .save = [this](ReadyVideo video) { publisher_.save(std::move(video)); },
            .lost = [this](const WorkId& id) { lost(id); },
            .stop = [this](FileThread::Stream stream, Problem problem, const std::string& why) { stop(stream, problem, why); }};
}

// File thread. It can mean a recording that is over already.
void AndroidRecorder::stop(FileThread::Stream stream, Problem problem, const std::string& why) {
    std::shared_ptr<Recording> recording;
    {
        const std::lock_guard lock(mutex_);
        if (!run_ || run_->stream != stream) return;
        recording = run_->recording;
        if (!recording) run_->stopped = Recording::Failure{problem, why};
    }
    if (!recording) return;  // the rest writes to the log, so it is done without the mutex
    if (problem == Problem::encoderFailed) recording->encoderGivenUp();  // the file thread only knows that nothing comes out
    recording->end(Recording::Failure{problem, why}, steadyNow());
}

// File thread, and the game's when that one is gone. It knows of an error, but not that there was no picture yet and the player has heard
// of it, or has stopped by then.
void AndroidRecorder::lost(const WorkId& id) {
    const std::lock_guard lock(mutex_);
    // The order to end can get there before the game has heard that the recording could not start.
    const bool starting = run_ && !run_->started && std::ranges::contains(run_->files, id);
    const auto hasIt = [&](const std::vector<WorkId>& files) { return std::ranges::contains(files, id); };
    if (!starting && !std::ranges::any_of(neverStarted_, hasIt)) events_.push_back({.type = RecorderEvent::Type::lost, .id = id});
}

void AndroidRecorder::tell(RecorderEvent event) {
    const std::lock_guard lock(mutex_);
    events_.push_back(std::move(event));
}

std::vector<RecorderEvent> AndroidRecorder::takeEvents() {
    const std::lock_guard lock(mutex_);
    return std::exchange(events_, {});
}

RecorderState AndroidRecorder::state() const {
    if (!run_) return RecorderState::idle;
    return run_->started ? RecorderState::recording : RecorderState::starting;
}

void AndroidRecorder::order(const FileOrder& order, const RecordingOptions& options) {
    if (order.empty()) return;
    const Nanos begun = steadyNow();
    logTimes();
    if (order.start && !run_) begin(options, begun);
    const std::uint64_t file = files_.order(run_ ? run_->stream : 0, order);
    if (order.start) {
        run_->nextFile = file;
        run_->fileOrdered = begun;
        run_->current = order.start->id;
        if (!run_->started) {
            const std::lock_guard lock(mutex_);
            run_->files.push_back(run_->current);
        }
    } else if (order.end && run_ && sameRecording(order.end->id, run_->current)) {
        // The end of this video has no sound, and no later frame would say so. But when the pictures ended as well, that is no news.
        if (run_->started && order.end->how != FileEnd::drop && !run_->recording->failure()) tellNoSound();
        over({}, begun);
    }
    // Then nobody else says what became of the video. What is on the disk is saved at the next start of the game.
    if (order.end && order.end->how == FileEnd::keep && files_.failed()) lost(order.end->id);
    longestOrder_ = std::max(longestOrder_, steadyNow() - begun);
    logTimes();
}

void AndroidRecorder::begin(const RecordingOptions& options, Nanos now) {
    Run run{.stream = files_.begin(options.sound != nullptr), .options = options, .files = {}, .ordered = now};
    longestFrame_ = longestOrder_ = 0;
    parts_.clear();
    const std::lock_guard lock(mutex_);
    run_ = std::move(run);
}

void AndroidRecorder::frame(Nanos now) {
    const Nanos begun = steadyNow();
    logTimes();
    if (run_) {
        advance(now);
    } else {
        pacer_.gameFrame(now);  // so that the game's speed is known at the next start
        // Now nobody minds that the driver takes its time. When only the window has a new size, the next start finds out.
        if (noGraphics_.empty()) {
            if (!known_ || egl_.GetCurrentContext() != known_->context) (void)look();
            else if (description_.empty()) describe();
        }
    }
    longestFrame_ = std::max(longestFrame_, steadyNow() - begun);
}

void AndroidRecorder::advance(Nanos now) {
    Run& run = *run_;
    std::optional<Recording::Failure> why;
    if (files_.failed()) {  // it drops everything from then on
        why = Recording::Failure{Problem::cannotWrite, "the file thread has failed"};
    } else if (!run.recording) {
        pacer_.gameFrame(now);
        if (closing_) return;
        why = open(now);
    } else if (run.started || !takeFirst(now)) {  // the pacer counts the first picture itself
        const Pick pick = pacer_.gameFrame(now);
        if (pick.take && run.recording->picture(pick.slot, run.nextFile) && std::exchange(run.nextFile, 0) != 0) {
            begun_ = std::format("files: {} got its first picture {} ms after its order", workVideoFile(run.current),
                                 (now - run.fileOrdered) / kMillisecond);
        }
        if (unlogged_) logGraphics();
    }
    if (!why) why = failure(now);
    if (!why) {
        if (!run.started || run.recording->hasSound()) return;
        if (!run.silentSince) run.silentSince = now;
        if (now - *run.silentSince >= kNoSoundHeld) tellNoSound();
        return;
    }
    // With hardly any space left the file thread can be faster to say so than the encoder thread.
    if (!run.started && why->problem == Problem::spaceRanOut) why->problem = Problem::noSpace;
    tell({.type = run.started ? RecorderEvent::Type::ended : RecorderEvent::Type::notStarted,
          .id = run.current,
          .problem = why->problem,
          .detail = why->detail});
    over(why, now);
}

// Once, and only when there is none.
void AndroidRecorder::tellNoSound() {
    if (run_->recording->hasSound() || std::exchange(run_->toldNoSound, true)) return;
    tell({.type = RecorderEvent::Type::noSound, .id = run_->current});
}

// One piece of work in each frame, because the game waits for them, and the encoder takes much longer anyway.
std::optional<Recording::Failure> AndroidRecorder::open(Nanos now) {
    Run& run = *run_;
    if (!run.opened) run.opened = now;
    {
        const std::lock_guard lock(mutex_);
        if (run.stopped) return run.stopped;
    }
    if (!noGraphics_.empty()) return Recording::Failure{Problem::graphicsFailed, noGraphics_};
    if (!windowHasSize(egl_)) {  // only for a moment, as when Android changes the window: the next frame looks again
        if (!std::exchange(run.waited, true)) writeLog(LogLevel::info, "recording: the start waits, for " + noSize());
        return {};
    }
    const Nanos begun = steadyNow();
    if (!known_ || !known_->stillTrue(egl_)) {
        if (run.mark) run.mark->remove(egl_, gl_);  // it can be of a context that is gone
        run.mark.reset();
        const Status looked = look();
        part("graphics", begun);
        if (looked) return {};
        return Recording::Failure{Problem::graphicsFailed, looked.error()};
    }
    if (!run.mark) {
        run.mark.emplace(egl_, gl_);
        part("mark", begun);
        return {};
    }
    const Recording::Around around{.egl = &egl_,
                                   .gl = &gl_,
                                   .files = &files_,
                                   .encoders = publisher_.encoders(),
                                   .silent = &silent_,
                                   .freeSpace = [this] { return gdr::freeSpace(unfinished_); },
                                   .switches = switches_};
    auto recording = std::make_shared<Recording>(around, *known_, *std::exchange(run.mark, std::nullopt), run.options, run.stream, previous_);
    unlogged_ = true;
    std::optional<Recording::Failure> stopped;
    bool closing = false;
    {
        const std::lock_guard lock(mutex_);
        run.recording = std::move(recording);
        stopped = run.stopped;
        closing = closing_;  // finish() may have looked for a recording before there was this one
    }
    if (stopped || closing) run.recording->end(std::move(stopped), steadyNow());  // it came in the meantime
    part("threads", begun);
    return {};
}

std::string AndroidRecorder::noSize() const { return "the game's window has no size (" + egl_.lastError() + ")"; }

Status AndroidRecorder::look() {
    known_.reset();
    description_.clear();
    Result<GameGraphics> game = GameGraphics::read(egl_, gl_);
    if (!game) return std::unexpected(game.error());
    if (switches_.copyPath) game->path = CapturePath::copy;
    known_ = *game;
    return {};
}

void AndroidRecorder::describe() { description_ = known_->describe(egl_, gl_); }

// In frames after the one that begins the recording.
void AndroidRecorder::logGraphics() {
    const Nanos begun = steadyNow();
    if (description_.empty()) {
        describe();
        return part("words", begun);
    }
    unlogged_ = false;
    writeLog(LogLevel::info, "game graphics: " + description_);
    writeLog(LogLevel::info, std::format("recording: the game runs at {:.0f} FPS", pacer_.gameFps()));
    part("log", begun);
}

void AndroidRecorder::part(const char* what, Nanos begun) {
    parts_ += std::format("{}{} {:.2f}", parts_.empty() ? "" : ", ", what, inMilliseconds(steadyNow() - begun));
}

bool AndroidRecorder::takeFirst(Nanos now) {
    Run& run = *run_;
    const Nanos begun = steadyNow();
    if (!run.recording->first(now, run.nextFile)) return false;
    part("copy", begun);
    pacer_.begin(now, run.options.video.fps);
    run.nextFile = 0;
    {
        const std::lock_guard lock(mutex_);
        run.started = true;
    }
    tell({.type = RecorderEvent::Type::started, .id = run.current, .software = run.recording->software()});
    news_ = std::format("the first picture came {:.0f} ms after the order, on the game's thread it took {} ms",
                        inMilliseconds(now - run.ordered), parts_);
    return true;
}

// Why the recording has to end, if it has to.
std::optional<Recording::Failure> AndroidRecorder::failure(Nanos now) const {
    if (run_->recording) {
        if (auto why = run_->recording->failure()) return why;
    }
    if (run_->started || now - *run_->opened < kOpeningLimit) return {};
    const std::string late = std::format("no first picture after {:.1f} s", double(now - *run_->opened) / kSecond);
    if (!windowHasSize(egl_)) return Recording::Failure{Problem::graphicsFailed, late + ", " + noSize()};
    return Recording::Failure{Problem::encoderBusy, late};
}

void AndroidRecorder::over(std::optional<Recording::Failure> why, Nanos at) {
    std::optional<Run> run;
    {
        const std::lock_guard lock(mutex_);
        run = std::exchange(run_, std::nullopt);
        if (!run->started) neverStarted_.push_back(run->files);
        if (neverStarted_.size() > kMostNeverStarted) neverStarted_.pop_front();
    }
    pacer_.end();
    unlogged_ = false;
    logTimes();
    news_ = std::format("over after {:.3f} s", double(at - run->ordered) / kSecond);
    if (!run->recording) {
        if (run->mark) run->mark->remove(egl_, gl_);
        files_.end(run->stream);
        files_.videoEnded(run->stream);
        files_.soundEnded(run->stream);
        return;
    }
    run->recording->end(std::move(why), at);
    run->recording->releaseGraphics();  // now, because the next frame may have another context, or never come
    publisher_.keepUntilDone(run->recording, workVideoFile(run->files.front()));
    previous_ = std::move(run->recording);
}

// The game's own log of frame times leaves out the frame in which a recording begins. The line is written in the frame after the one it
// tells of, because writing takes time as well, or with the next order. Each line is about the time since the one before it, so that
// the one at the end shows whether stopping was slow and not how long the start took.
void AndroidRecorder::logTimes() {
    if (!begun_.empty()) writeLog(LogLevel::info, std::exchange(begun_, {}));
    if (news_.empty()) return;
    writeLog(LogLevel::info, std::format("recording: {}, longest frame() {:.2f} ms, longest order() {:.2f} ms", std::exchange(news_, {}),
                                         inMilliseconds(longestFrame_), inMilliseconds(longestOrder_)));
    longestFrame_ = longestOrder_ = 0;
}

// Any thread, see recorder.hpp. The end of the recording is work for its own threads.
bool AndroidRecorder::finish(Nanos atMost) {
    const Nanos until = steadyNow() + atMost;
    closing_ = true;  // before the mutex, see open()
    std::shared_ptr<Recording> recording;
    {
        const std::lock_guard lock(mutex_);
        if (run_) recording = run_->recording;
    }
    if (recording) recording->end({}, steadyNow());
    const bool written = files_.finish(atMost);
    return publisher_.finish(until) && written;
}

}  // namespace

std::unique_ptr<Recorder> makeRecorder(const RecorderSetup& setup) {
    const Status started = java::start(static_cast<JavaVM*>(setup.javaVm));
    if (!started) writeLog(LogLevel::error, "recorder: no way to Java: " + started.error());
    auto recorder = std::make_unique<AndroidRecorder>(setup);
    writeLog(LogLevel::info, std::format("recorder: {}; Java knows API {}, its context is from {}; {}", describePhone(), java::sdk(),
                                         java::contextFrom(), recorder->support() == Problem::none ? "it can record" : "it cannot record"));
    return recorder;
}

}  // namespace gdr
