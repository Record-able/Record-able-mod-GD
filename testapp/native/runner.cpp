#include "runner.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <span>
#include <system_error>
#include <thread>
#include <utility>

#include "android/files.hpp"
#include "android/java.hpp"
#include "core/log.hpp"
#include "core/workfiles.hpp"
#include "encoder_steps.hpp"

namespace gdrtest {

namespace {

using gdr::Nanos;
using gdr::Result;
using gdr::Status;

constexpr Nanos kPatience = 20 * gdr::kSecond;  // with Android, for what takes a moment on a phone
constexpr std::string_view kServiceSteps[] = {"encoders", "threads", "context", "gallery"};
constexpr std::string_view kEncoderSteps[] = {"encode", "copyencode", "profile", "beeps"};
constexpr std::string_view kRecorderSteps[] = {"start", "stop", "stopearly", "level", "best", "complete", "practice", "reset", "leave"};
constexpr std::string_view kEncoderThread = "gdr-encoder";  // as src/android/recording.cpp calls it
constexpr std::string_view kCalm = "calm";  // behind the last step of a storm. No plan can hold it
constexpr const char* kHostSays = "debug.gdrtest.host";  // a system property that adb may set and every app may read
constexpr Nanos kMemorySettles = 10 * gdr::kSecond;
constexpr Nanos kExitWait = 300 * gdr::kMillisecond;
constexpr std::int64_t kStillFull = 32 << 20;  // so much more may be free at the end than was asked for
constexpr int kMixerChannels = 2;
constexpr Nanos kOneBlock = 25 * gdr::kMillisecond;  // of the mixer at most

gdr::Recorder* g_recorder = nullptr;  // for finishBeforeExit() only

// As the mod does it when Geode ends the process with exit().
void finishBeforeExit() {
    gdr::setLogSink(nullptr);
    g_recorder->finish(kExitWait);
}

bool isOneOf(std::string_view name, std::span<const std::string_view> names) { return std::ranges::find(names, name) != names.end(); }

std::string inOneRow(const std::vector<std::string>& names) {
    std::string row;
    for (const std::string& name : names) row += " " + name;
    return row;
}

void sleepFor(Nanos time) { std::this_thread::sleep_for(std::chrono::nanoseconds(time)); }

// Over when `done` says so, a failure when that takes too long.
std::function<Result<bool>()> until(std::string what, std::function<bool()> done) {
    return [what = std::move(what), done = std::move(done), begun = gdr::steadyNow()]() -> Result<bool> {
        if (done()) return true;
        if (gdr::steadyNow() - begun < kPatience) return false;
        return std::unexpected("waited in vain for " + what);
    };
}

// Over when both are, the second one looked at after the first.
std::function<Result<bool>()> both(std::function<Result<bool>()> first, std::function<Result<bool>()> second) {
    return [first = std::move(first), second = std::move(second)]() -> Result<bool> {
        const Result<bool> over = first();
        return over && *over ? second() : over;
    };
}

// The game goes on drawing while this runs.
std::function<Result<bool>()> onThread(std::function<Status()> work) {
    struct Shared {
        std::atomic<bool> over = false;
        Status status;
    };
    const auto shared = std::make_shared<Shared>();
    std::thread([shared, work = std::move(work)] {
        shared->status = work();
        shared->over = true;
    }).detach();
    return [shared]() -> Result<bool> {
        if (!shared->over) return false;
        if (!shared->status) return std::unexpected(shared->status.error());
        return true;
    };
}

// The tests of encoder_steps.hpp. Their files stay in a folder of the app, where the host fetches them.
Status tryEncoder(std::string_view step, const std::string& shared, Results& results) {
    const std::string folder = shared + "/encoded";
    mkdir(folder.c_str(), 0770);  // when that fails, there are no files either
    std::string wrong = "no word about what is wrong";
    const gdr::testapp::Print print = [&](const std::string& line) {
        results.line(line);
        if (!line.starts_with("good: ")) wrong = line;
    };
    const auto files = [&](std::string_view head, std::initializer_list<const char*> names) {
        for (const char* name : names) results.line(std::format("{} file={}/{}", head, folder, name));
    };
    bool good = false;
    if (step == "encode") {
        good = gdr::testapp::encodeTenSeconds(folder, print);
        files("video way=kept trouble=none", {"encode.mp4"});
    } else if (step == "copyencode") {
        good = gdr::testapp::encodeTenSecondsByCopy(folder, print);
        files("video way=kept trouble=none", {"encode-copy.mp4"});
    } else if (step == "profile") {
        good = gdr::testapp::openWithRefusedProfile(folder, print);
    } else {
        good = gdr::testapp::encodeClicks(folder, print);
        files("sound", {"clicks-48000.aac", "clicks-44100.aac", "second-48000.aac"});
    }
    return good ? Status{} : std::unexpected(wrong);
}

}  // namespace

Runner::Runner(JavaVM* vm, Folders folders)
    : vm_(vm), folders_(std::move(folders)), filler_(folders_.internal + "/filler"), room_(folders_.internal + "/room"),
      results_(folders_.shared + "/results") {
    for (const std::string& file : {filler_, room_}) unlink(file.c_str());  // of a run that died
}

void Runner::command(std::string run, std::string plan, std::string switches) {
    const std::lock_guard lock(mutex_);
    next_ = Command{std::move(run), std::move(plan), std::move(switches)};
}

void Runner::skip(std::string why) {
    const std::lock_guard lock(mutex_);
    skip_ = std::move(why);
}

void Runner::newContext() {
    contexts_ += 1;
    scene_.newContext();
}

void Runner::resized(gdr::Size size) { size_ = size; }

void Runner::frame() {
    if (mostPictures_ > 0) sleepFor(lastPicture_ + static_cast<Nanos>(gdr::kSecond / mostPictures_) - gdr::steadyNow());
    lastPicture_ = gdr::steadyNow();
    if (!javaStarted_) {
        javaStarted_ = true;
        if (Status started = gdr::java::start(vm_); !started) gdr::writeLog(gdr::LogLevel::error, started.error());
    }
    std::optional<Command> next;
    {
        const std::lock_guard lock(mutex_);
        next = std::exchange(next_, {});
    }
    if (next) begin(*next);
    goOn(true);

    const Nanos now = gdr::steadyNow();
    if (std::exchange(drawnSize_, size_) != size_ && recordingSince_) {
        results_.line(std::format("resized {:.3f} s", static_cast<double>(now - *recordingSince_) / gdr::kSecond));
    }
    scene_.draw(size_, pictures_, now - appStart_, busy_);
    pictures_ += 1;
    frameTime_ = now;
    if (recorder_) recorder_->frame(now);
    listen();
    if (storm_) storm_->drew(recorder_->state(), now);
    scene_.drawBadge(size_);
}

void Runner::pause() {
    away_ = true;
    carryOut(judge_.background());  // before the sound goes to sleep, as in the mod
    mixer_.sleep(true);
    goOn(false);
}

void Runner::resume() {
    mixer_.sleep(false);
    away_ = false;
    carryOut(judge_.foreground());
}

void Runner::away() {
    listen();
    goOn(false);
}

void Runner::begin(const Command& command) {
    const bool unfinished = !steps_.empty();
    if (unfinished) end("failed another run began");
    results_.begin(command.run);
    results_.line(std::format("Android API {}, picture {}x{}, plan {}", gdr::java::sdk(), size_.width, size_.height, command.plan));
    if (unfinished) return end("failed the run before had not ended");
    {
        const std::lock_guard lock(mutex_);
        if (!skip_.empty()) return end("skipped " + skip_);
    }
    auto steps = parsePlan(command.plan);
    if (!steps) return end("failed " + steps.error());
    // The steps of the services take the way to Java apart and count threads, and those of the encoders want the codec for
    // themselves, so no recorder may be at work beside them.
    const bool services = std::ranges::any_of(
        *steps, [](const Step& step) { return isOneOf(step.name, kServiceSteps) || isOneOf(step.name, kEncoderSteps); });
    if (services && (recorder_ || !command.switches.empty())) return end("failed a plan for the services has no recorder");
    if (!services) {
        if (const Status made = makeRecorder(command.switches); !made) return end("failed " + made.error());
    }
    videos_ = 0;
    openings_ = 0;
    beginnings_.forget();
    steps_ = std::move(*steps);
}

Status Runner::makeRecorder(const std::string& switches) {
    const auto parsed = parseSwitches(switches);
    if (!parsed) return std::unexpected(parsed.error());
    if (recorder_) return switches == switches_ ? Status{} : std::unexpected("the recorder runs with other switches");
    switches_ = switches;
    recorder_ = gdr::makeRecorder({.folder = folders_.shared, .javaVm = vm_, .switches = *parsed});
    g_recorder = recorder_.get();
    if (std::atexit(finishBeforeExit) != 0) return std::unexpected("exit() would not wait for the recorder");
    return {};
}

void Runner::end(std::string_view how) {
    steps_.clear();
    over_.reset();
    storm_.reset();
    messages_.forget();
    muted_ = 0;
    results_.line(std::format("DONE {}", how));
}

void Runner::endWell() {
    if (const std::string said = messages_.unexpected(); !said.empty()) return end("failed the recorder said " + said);
    if (muted_ > 0) {
        const auto inMs = [](Nanos time) { return time / gdr::kMillisecond; };
        results_.line(std::format("mute: the mixer held back {} of {} ms", inMs(mixer_.withheld()), inMs(muted_)));
        if (mixer_.withheld() < muted_ - kOneBlock) return end("failed the mixer was not silent for as long as the step mute wants it");
    }
    end("ok");
}

// Goes through the plan until a step has to wait.
void Runner::goOn(bool drawing) {
    while (!steps_.empty()) {
        const Step step = steps_.front();
        // The rest belongs to the thread that draws.
        constexpr std::string_view kInBackground[] = {"wait", "saved", "told", "unfill", "dies"};
        if (!drawing && !over_ && !isOneOf(step.name, kInBackground)) return;
        if (!over_) {
            results_.line(std::format("{} ms: {}", milliseconds(), step.text()));
            auto begun = begin(step);
            if (!begun) return end(std::format("failed {}: {}", step.text(), begun.error()));
            over_ = std::move(*begun);
        }
        if (*over_) {
            const Result<bool> over = (*over_)();
            if (!over) return end(std::format("failed {}: {}", step.text(), over.error()));
            if (!*over) return;
        }
        over_.reset();
        steps_.erase(steps_.begin());
        if (steps_.empty()) endWell();
    }
}

Result<Runner::Over> Runner::begin(const Step& step) {
    const std::string& name = step.name;
    const auto milliseconds = [&] { return static_cast<Nanos>(step.number() * gdr::kMillisecond); };
    const auto done = [](Status status) -> Result<Over> {
        if (!status) return std::unexpected(status.error());
        return Over{};
    };

    if (name == "encoders") return onThread([step] { return tryEncoders(step); });
    if (name == "threads") return onThread(tryThreads);
    if (name == "context") return done(tryContext(vm_));
    if (name == "gallery") return onThread([this, what = step.values[0]] { return tryGallery(what, folders_, results_); });
    if (isOneOf(name, kEncoderSteps)) {
        return onThread([this, name] { return tryEncoder(name, folders_.shared, results_); });
    }

    if (name == "wait") {
        const Nanos end = gdr::steadyNow() + static_cast<Nanos>(step.number() * gdr::kSecond);
        return [end]() -> Result<bool> { return gdr::steadyNow() >= end; };
    }
    if (name == "home") {
        ask("home");
        return until("the background", [this] { return away_; });
    }
    if (name == "shade") {
        const int before = focus_.losses();
        return both(askHost(step), until("the focus, which the notification shade had", [this, before] { return focus_.wasAwaySince(before); }));
    }
    if (name == "codecsleeps" || name == "codecdies") return askHost(step);
    if (name == "newactivity") {
        return both(askHost(step), until("a new activity with a new OpenGL context", [this, activities = activities_.load(), contexts = contexts_] {
                        return activities_ > activities && contexts_ > contexts && !away_;
                    }));
    }
    if (name == "newcontext") {
        ask("newcontext");
        return until("a new OpenGL context", [this, before = contexts_] { return contexts_ > before; });
    }
    if (name == "resize") {
        ask(step.text());
        return until("another size", [this, size = step.size()] { return size_ == size; });
    }
    if (name == "busy") busy_ = true;
    if (name == "stall") sleepFor(milliseconds());
    if (name == "slow") mostPictures_ = step.number();
    if (name == "mute") mixer_.mute(muted_ = milliseconds());
    if (name == "fill") return done(fillDisk(static_cast<std::int64_t>(step.number() * (1 << 20))));
    if (name == "unfill") return done(unfillDisk());
    if (name == "memory") return lookAtMemory(step);
    if (name == "dies") {
        endWell();
        kill(getpid(), SIGKILL);
    }
    if (name == "exits") {
        endWell();
        std::exit(0);
    }
    if (name == "aborts") return until("the crash", [] { return false; });
    if (name == "saved") return waitForVideos(static_cast<int>(step.number()));
    if (name == "told") return waitForMessages(step);
    if (name == "opened" && openings_ != step.number()) return std::unexpected(std::format("it was {} times", openings_));
    if (name == "begun") {
        if (const std::string later = beginnings_.later(static_cast<int>(step.number())); !later.empty()) return std::unexpected(later);
    }
    if (name == "unfinished") return waitForUnfinished(static_cast<int>(step.number()));
    if (name == "deaths") goOnWith(makeDeaths(static_cast<int>(step.number())));
    if (name == "storm") {
        storm_.emplace();
        std::vector<Step> steps = makeStorm(static_cast<std::uint32_t>(step.number()));
        steps.push_back({std::string(kCalm), {}});
        goOnWith(std::move(steps));
    }
    if (name == kCalm) return waitForCalm();
    if (name == "stopearly" && !step.values.empty()) return stopWhileOpening();
    if (isOneOf(name, kRecorderSteps)) {
        if (const Status played = play(step); !played) return std::unexpected(played.error());
        if (storm_ || std::ranges::find(step.values, "nowait") != step.values.end()) return Over{};
        // So that a step `wait` after it tells how long the video is.
        return until("the first picture", [this] { return recorder_->state() != gdr::RecorderState::starting; });
    }
    return Over{};
}

// The host answers with the number of the question, so that no answer to an earlier one counts.
Runner::Over Runner::askHost(const Step& step) {
    const std::string question = std::to_string(gdr::steadyNow());
    results_.line(std::format("host {} {}", question, step.text()));
    const auto answered = [question](const char* how) {
        char said[PROP_VALUE_MAX] = "";
        __system_property_get(kHostSays, said);
        return said == question + "." + how;
    };
    const Nanos patience = kPatience + static_cast<Nanos>(step.number() * gdr::kMillisecond);
    return [answered, end = gdr::steadyNow() + patience]() -> Result<bool> {
        if (answered("ok")) return true;
        if (answered("refused")) return std::unexpected("the phone does not do it");
        if (gdr::steadyNow() < end) return false;
        return std::unexpected("waited in vain for the host");
    };
}

// Over when the log has shown that the stop came in the middle of it. That line comes when the encoder is open. The recorder writes none
// when it never began to open one.
Runner::Over Runner::stopWhileOpening() {
    lastOpening_.reset();
    return [this, seen = false, stopped = std::optional<Nanos>(), end = gdr::steadyNow() + kPatience]() mutable -> Result<bool> {
        const bool inTime = gdr::steadyNow() < end;
        if (!stopped) {
            if (recorder_->state() != gdr::RecorderState::starting) return std::unexpected("there is no recording before its first picture");
            // The thread has its name a moment before it begins to open the encoder. So the stop comes one frame after it was seen.
            if (!std::exchange(seen, seen || hasThread(kEncoderThread))) {
                if (inTime) return false;
                return std::unexpected("waited in vain for the thread of the encoder");
            }
            stopped = gdr::steadyNow();
            carryOut(judge_.stopByHand());
            return false;
        }
        if (!lastOpening_) {
            if (inTime) return false;
            return std::unexpected("the encoder was not being opened yet when the stop came");
        }
        if (!lastOpening_->had(*stopped)) return std::unexpected("the encoder was not being opened just then when the stop came");
        const auto inMs = [](Nanos time) { return static_cast<double>(time) / gdr::kMillisecond; };
        results_.line(std::format("stopearly: the encoder was being opened for {:.1f} ms, and was open {:.1f} ms after the stop",
                                  inMs(*stopped - lastOpening_->begun), inMs(lastOpening_->ended - *stopped)));
        return true;
    };
}

Runner::Over Runner::waitForVideos(int count) {
    videos_ += count;
    return [this, all = videos_, waiting = until("the videos", [this, all = videos_] { return results_.videos() >= all; })]() -> Result<bool> {
        if (results_.videos() > all) return std::unexpected(std::format("{} videos instead of {}", results_.videos(), all));
        return waiting();
    };
}

Runner::Over Runner::waitForMessages(const Step& step) {
    return [this, step, waiting = until("a message", [] { return false; })]() -> Result<bool> {
        const Result<bool> told = messages_.told(step.values);
        return told && !*told ? waiting() : told;
    };
}

void Runner::goOnWith(std::vector<Step> steps) {
    steps_.insert(steps_.begin() + 1, std::make_move_iterator(steps.begin()), std::make_move_iterator(steps.end()));
}

// Over when every video that has to come is there, and some time after the last file has left the folder for unfinished ones, because
// a video that nobody wanted may come too.
Runner::Over Runner::waitForCalm() {
    constexpr Nanos kNotBefore = gdr::kSecond;  // the last orders have reached the file thread by then
    constexpr Nanos kQuiet = 500 * gdr::kMillisecond;
    return [this, begun = gdr::steadyNow(), calmSince = std::optional<Nanos>()]() mutable -> Result<bool> {
        const Nanos now = gdr::steadyNow();
        if (const std::string said = messages_.unexpected(); !said.empty()) return std::unexpected("the recorder said " + said);
        const std::string missing = storm_->missing();
        const auto files = unfinishedFiles();
        const std::string left = files ? inOneRow(*files) : " it cannot be read, " + files.error();
        if (now - begun < kNotBefore || !missing.empty() || !left.empty()) {
            calmSince.reset();
            if (now - begun < kPatience) return false;
            return std::unexpected(missing.empty() ? "still in the folder for unfinished files:" + left : missing);
        }
        if (!calmSince) calmSince = now;
        if (now - *calmSince < kQuiet) return false;

        results_.line("storm: " + storm_->describe());
        if (const std::string fault = storm_->fault(); !fault.empty()) return std::unexpected(fault);
        if (const std::string unproven = storm_->unproven(); !unproven.empty()) return std::unexpected(unproven);
        videos_ += storm_->videos();
        if (results_.videos() != videos_) {
            return std::unexpected(std::format("{} videos in all, but the recorder's events make it {}", results_.videos(), videos_));
        }
        results_.line(std::format("storm: {} videos", storm_->videos()));
        storm_.reset();
        return true;
    };
}

Runner::Over Runner::waitForUnfinished(int count) {
    return [this, count, end = gdr::steadyNow() + kPatience]() -> Result<bool> {
        const auto files = unfinishedFiles();
        if (!files) return std::unexpected(files.error());
        if (std::ssize(*files) == count) return true;
        if (gdr::steadyNow() < end) return false;
        return std::unexpected("in the folder for unfinished files:" + inOneRow(*files));
    };
}

Result<std::vector<std::string>> Runner::unfinishedFiles() const {
    std::vector<std::string> names;
    std::error_code error;
    const std::filesystem::directory_iterator end;
    for (std::filesystem::directory_iterator file(folders_.shared + "/unfinished", error); !error && file != end; file.increment(error)) {
        names.push_back(file->path().filename().string());
    }
    if (error) return std::unexpected(error.message());
    return names;
}

Result<Runner::Over> Runner::lookAtMemory(const Step& step) {
    const std::string since = step.value("since", "");
    if (!since.empty() && !memories_.contains(since)) return std::unexpected("there was no step memory:" + since);
    return [this, step, since, end = gdr::steadyNow() + kMemorySettles]() -> Result<bool> {
        std::ifstream file("/proc/self/status");
        const Result<Memory> now = readMemory(std::string(std::istreambuf_iterator<char>(file), {}));
        if (!now) return std::unexpected(now.error());
        const std::string grown =
            since.empty() ? "" : growth(memories_.at(since), *now, std::stod(step.value("mib", "0")), std::stoi(step.value("threads", "0")));
        if (!grown.empty() && gdr::steadyNow() < end) return false;
        results_.line(std::format("memory {}: {}", step.values[0], now->describe()));
        memories_[step.values[0]] = *now;
        if (!grown.empty()) return std::unexpected(grown);
        return true;
    };
}

Status Runner::play(const Step& step) {
    if (step.name == "stopearly") {
        if (recorder_->state() != gdr::RecorderState::starting) return std::unexpected("there is no recording before its first picture");
        if (pictures_ == startedAt_) return std::unexpected("there was no frame since the start, so the recorder has done nothing yet");
        carryOut(judge_.stopByHand());
        return {};
    }
    if (recorder_->state() == gdr::RecorderState::idle) startedAt_ = pictures_;
    if (step.name == "start") {
        if (judge_.byHand()) return std::unexpected("a recording runs already");
        const auto number = [&](std::string_view key, int otherwise) { return std::stoi(step.value(key, std::to_string(otherwise))); };
        const std::string quality = step.value("quality", "balanced");
        options_.video = {.quality = quality == "high"          ? gdr::Quality::high
                                     : quality == "performance" ? gdr::Quality::performance
                                                                : gdr::Quality::balanced,
                          .shortSide = number("height", 1080),
                          .fps = number("fps", 60)};
        options_.mixerRate = number("rate", kMixerRate);
        options_.soundOffset = number("offset", 0) * gdr::kMillisecond;
        mixer_.play(options_.mixerRate, number("channels", kMixerChannels));
    }
    if (step.name == "level") flags_ = {};
    if (step.name == "practice") flags_.practice = step.values[0] == "on";
    carryOut(orderOf(step, judge_, localTime(), flags_));
    return {};
}

void Runner::carryOut(const gdr::FileOrder& order) {
    if (order.empty()) return;
    if (order.end && recordingSince_) {
        results_.line(std::format("recorded {:.3f} s", static_cast<double>(gdr::steadyNow() - *recordingSince_) / gdr::kSecond));
        recordingSince_.reset();
    }
    if (storm_) storm_->ordered(order, recorder_->state(), gdr::steadyNow());
    recorder_->order(order, options_);
}

// Answers as the mod does. The recorder's own log says the rest.
void Runner::listen() {
    if (!recorder_) return;
    for (const Results::Heard& heard : results_.takeHeard()) {
        if (storm_) storm_->heard(heard.line, heard.at);
        beginnings_.heard(heard.line);
        if (const auto opening = readOpening(heard.line, heard.at)) {
            lastOpening_ = opening;
            openings_ += 1;
        }
    }
    using Type = gdr::RecorderEvent::Type;
    for (const gdr::RecorderEvent& event : recorder_->takeEvents()) {
        messages_.hear(event);
        if (event.type == Type::started) {
            results_.line("recorder: started " + gdr::workVideoFile(event.id));
            if (storm_) storm_->started(event.id);
            else if (judge_.byHand()) recordingSince_ = frameTime_;
        }
        if (event.type == Type::saved && storm_) storm_->saved(event.id, event.verdict);
        if (event.type == Type::notStarted) results_.line("recorder: not started, " + event.detail);
        if (event.type == Type::ended) results_.line("recorder: ended, " + event.detail);
        if (event.type == Type::noSound) results_.line("recorder: no sound");
        if (event.type == Type::lost) results_.line("recorder: lost " + gdr::workVideoFile(event.id));
        if (event.type == Type::recovered) results_.line(std::format("recorder: recovered {}", event.count));
        if (event.type == Type::notStarted || event.type == Type::ended) carryOut(judge_.stopAll());
    }
}

Status Runner::fillDisk(std::int64_t free) {
    if (Status held = results_.holdRoom(room_); !held) return held;
    const int file = open(filler_.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (file < 0) return std::unexpected("cannot make " + filler_);
    constexpr std::int64_t kSmallest = 1 << 16;
    off64_t size = lseek64(file, 0, SEEK_END);
    // In pieces, because what is free is not all there is to have, and a piece that is too large gives nothing.
    for (std::int64_t piece = std::int64_t{1} << 30; piece >= kSmallest;) {
        const std::int64_t room = gdr::freeSpace(filler_) - free;
        if (room <= 0) break;
        const std::int64_t length = std::min(piece, room);
        if (posix_fallocate64(file, size, length) == 0) size += length;
        else piece /= 2;
    }
    close(file);
    const std::int64_t left = gdr::freeSpace(filler_);
    gdr::writeLog(gdr::LogLevel::info, std::format("disk: {} bytes free", left));
    constexpr std::int64_t kNear = 8 << 20;  // Android itself writes too
    if (left < free - kNear || left > free + kNear) return std::unexpected(std::format("{} bytes are free, not {}", left, free));
    mostFree_ = free + kStillFull;
    return {};
}

// What the plan did in the meantime was only done on a full disk when it is still full now. Android empties caches when it is.
Status Runner::unfillDisk() {
    const std::int64_t left = gdr::freeSpace(filler_);
    if (unlink(filler_.c_str()) != 0) return std::unexpected("the disk was not filled");
    results_.dropRoom();
    if (left > mostFree_) return std::unexpected(std::format("the disk did not stay so full, {} bytes were free", left));
    return {};
}

void Runner::ask(const std::string& what) {
    JNIEnv* env = nullptr;
    vm_->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    gdr::java::Calls java(env);
    java.callStatic<void>("com/capablecreations/gdrtest/TestActivity.ask(Ljava/lang/String;)V", java.text(what));
    if (!java.ok()) gdr::writeLog(gdr::LogLevel::error, java.error());
}

std::int64_t Runner::milliseconds() const { return (gdr::steadyNow() - appStart_) / gdr::kMillisecond; }

}  // namespace gdrtest
