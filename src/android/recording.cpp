#include "android/recording.hpp"

#include <sys/prctl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <mutex>
#include <utility>

#include "android/sound_encoder.hpp"
#include "android/video_encoder.hpp"
#include "core/log.hpp"
#include "core/quality.hpp"
#include "core/sound_tap.hpp"

namespace gdr {

namespace {

constexpr Nanos kLookAgain = 10 * kMillisecond;     // while waiting for something that nobody announces
constexpr Nanos kPatience = 3 * kSecond;            // with the recording before, which may hang for ever. Each of its last pictures renews it
constexpr Nanos kMostPatience = 6 * kSecond;        // but no longer than this: a start has 8 s in all, and opening the encoder takes some
constexpr Nanos kIdle = 100 * kMillisecond;         // the longest sleep of the encoder thread
constexpr Nanos kFullStep = 5 * kMillisecond;       // the same while the encoder is full
constexpr int kFullSteps = 20;                      // then the picture goes in all the same, for some encoders want more of them first
constexpr int kMostInside = 12;                     // but never more: a full surface (about 17) makes the thread wait without a limit
constexpr Nanos kTooLate = SlotFiller::kQuiet + 50 * kMillisecond;  // for a repeat. They are due when a place is kQuiet old
constexpr Nanos kVideoEnd = 2 * kSecond;            // without a packet after the end was asked for. It begins again with each one
static_assert(kVideoEnd < FileThread::kEncoderDeadline);  // that does too, and the encoder has to give up before the file thread
constexpr Nanos kNeverEnds = FileThread::kEncoderDeadline + kSecond;  // for the switch encoderNeverEnds
constexpr Nanos kSoundStep = 20 * kMillisecond;
constexpr Nanos kSoundBefore = kSecond;             // of sound is kept until the first picture comes
constexpr Nanos kSoundEnd = kSecond;                // for the sound encoder to give out the rest
constexpr Nanos kMostSilence = 2 * kSecond;         // without a packet of sound, then the recording goes on without it
constexpr Nanos kMostAtOnce = 2 * kIdle;            // of it counts from one look to the next: a process that Android had stopped is not silent

double inMilliseconds(Nanos time) { return double(time) / kMillisecond; }

std::string encoderName(const std::string& name) { return name.empty() ? "that is Android's own choice" : name; }

void sleepFor(Nanos time) { std::this_thread::sleep_for(std::chrono::nanoseconds(time)); }

// Only one recording at a time may have the encoder, and only one may read the SoundTap. The one before can still be busy with it, or
// hang. A recording that ended before its turn came has let go as well, and then the ones before it still count.
class Turn {
public:
    explicit Turn(std::shared_ptr<Turn> before) : before_(std::move(before)) {}

    bool hasCome() {
        const std::lock_guard lock(mutex_);
        if (before_ && before_->letGo_ && before_->hasCome()) before_.reset();
        return !before_;
    }
    void letGo() { letGo_ = true; }
    void gave(Nanos now) { lastPacket_ = now; }  // whoever has the encoder, with each packet
    Nanos lastPacket() const { return lastPacket_; }
    // The same of the one that is waited for. 0: nobody is waited for any more, or it never gave one.
    Nanos lastPacketBefore() {
        const std::shared_ptr<Turn> holder = holderFrom(before());
        return holder ? holder->lastPacket_.load() : 0;
    }
    // Called on the thread of a later recording that has waited in vain for this one. Set before there is a later one.
    void whenInVain(std::function<void()> told) { inVain_ = std::move(told); }
    void waitNoLonger() {
        const std::shared_ptr<Turn> holder = holderFrom(takeBefore());
        if (holder && holder->inVain_) holder->inVain_();
    }

private:
    // Whoever has let go and still has somebody before it never got its turn itself.
    static std::shared_ptr<Turn> holderFrom(std::shared_ptr<Turn> turn) {
        while (turn && turn->letGo_) turn = turn->before();
        return turn;
    }
    std::shared_ptr<Turn> before() {
        const std::lock_guard lock(mutex_);
        return before_;
    }
    std::shared_ptr<Turn> takeBefore() {
        const std::lock_guard lock(mutex_);
        return std::exchange(before_, nullptr);
    }

    std::atomic<bool> letGo_ = false;
    std::atomic<Nanos> lastPacket_ = 0;
    std::function<void()> inVain_;
    std::mutex mutex_;
    std::shared_ptr<Turn> before_;
};

}  // namespace

bool SilentEncoders::add(const std::string& name) {
    const std::lock_guard lock(mutex_);
    if (std::ranges::contains(names_, name) || std::ranges::contains(working_, name)) return false;
    names_.push_back(name);
    return true;
}

void SilentEncoders::gave(const std::string& name) {
    const std::lock_guard lock(mutex_);
    if (!std::ranges::contains(working_, name)) working_.push_back(name);
}

bool SilentEncoders::contains(const std::string& name) const {
    const std::lock_guard lock(mutex_);
    return std::ranges::contains(names_, name);
}

struct Recording::Shared {
    Shared(const Around& all, const GameGraphics& graphics, const RecordingOptions& wanted, FileThread::Stream number, const Shared* before)
        : around(all), game(graphics), options(wanted), stream(number),
          encoderTurn(std::make_shared<Turn>(before ? before->encoderTurn : nullptr)),
          tapTurn(std::make_shared<Turn>(before ? before->tapTurn : nullptr)) {
        report.fps = options.video.fps;
    }

    bool over(std::optional<Failure> why, Nanos at);  // false: it was over before, and nobody hears of this reason
    void threadDone();
    // No sound comes any more. Only the first call counts, and says so to the log if there is a reason.
    void soundOver(const std::string& why = {});
    void encoderGivenUp();
    std::optional<Nanos> ended() const;
    // Sleeps until then, or until the recording is over. True: it is over.
    bool waitForEnd(Nanos until);

    const Around around;
    const GameGraphics game;
    const RecordingOptions options;
    const FileThread::Stream stream;
    const std::shared_ptr<Turn> encoderTurn, tapTurn;
    PictureQueue queue;

    std::string encoder;  // the name of the one for the pictures. Set before it takes the first one
    std::atomic<bool> encoderTook = false, encoderGave = false;  // a picture, and a packet

    mutable std::mutex mutex;  // for all that follows
    std::condition_variable news;
    Phase phase = Phase::opening;
    Nanos zero = 0;             // set before the first picture is on its way
    bool begun = false;         // it has been taken, so zero counts
    Nanos lastFrame = 0;        // when the game last had a picture for us
    bool leftOut = false;       // that picture, because the encoder is behind
    std::optional<Nanos> end{};
    std::optional<Failure> failure{};
    bool sound = true;
    bool software = false;      // see Recording::software()
    int threads = 2;            // that are not done
    Report report{};
    std::int64_t grabs = 0;
    double grabbing = 0;        // all of them together, in milliseconds

    // For all that follows, and for reading the tap, which is only allowed until soundDone. The file thread is spoken to while it is held,
    // so that no sound comes after the end of the sound. The game's thread does not need it.
    std::mutex soundMutex;
    bool soundTurn = false;         // the sound thread has the tap, and from now on it has to give something
    bool soundDone = false;         // the file thread knows that no more comes
    std::int64_t soundPackets = 0;  // that the file thread has got
};

bool Recording::Shared::over(std::optional<Failure> why, Nanos at) {
    const std::string detail = why ? why->detail : "";
    const bool failed = why.has_value();
    {
        const std::lock_guard lock(mutex);
        if (end) return false;
        end = std::max(at, zero);
        failure = std::move(why);
        phase = Phase::ending;
    }
    news.notify_all();
    around.files->end(stream, failed);  // from here, because the encoder's own thread may hang
    queue.wake();
    if (!detail.empty()) writeLog(LogLevel::warn, "recording: it ends by itself: " + detail);
    return true;
}

void Recording::Shared::threadDone() {
    const std::lock_guard lock(mutex);
    threads -= 1;
    if (threads > 0) return;
    if (end) report.ending = inMilliseconds(steadyNow() - *end);
    phase = Phase::done;
}

void Recording::Shared::soundOver(const std::string& why) {
    {
        const std::lock_guard lock(soundMutex);
        if (std::exchange(soundDone, true)) return;
        around.files->soundEnded(stream);  // or a cut would wait for more
        tapTurn->letGo();  // the thread that read the tap may hang, but it does not read it any more
    }
    if (why.empty()) return;
    const bool over = [&] {
        const std::lock_guard lock(mutex);
        if (!end) sound = false;
        return end.has_value();
    }();
    writeLog(LogLevel::warn, (over ? "recording: the end of the sound: " : "recording: it goes on without sound: ") + why);
}

// An error that the system has told is not meant: after a restart of its codec service the same encoder is fine again.
void Recording::Shared::encoderGivenUp() {
    if (!encoderTook || encoderGave || !around.silent->add(encoder)) return;
    writeLog(LogLevel::warn, "recording: the encoder " + encoderName(encoder) + " took pictures and never gave anything, from now on it is tried last");
}

std::optional<Nanos> Recording::Shared::ended() const {
    const std::lock_guard lock(mutex);
    return end;
}

bool Recording::Shared::waitForEnd(Nanos until) {
    std::unique_lock lock(mutex);
    const std::chrono::steady_clock::time_point time{std::chrono::nanoseconds(until)};
    return news.wait_until(lock, time, [this] { return end.has_value(); });
}

// The encoder thread. Everything that takes time is made here, because the game's thread must not wait for it.
class Recording::Pictures {
public:
    explicit Pictures(Shared& shared) : shared_(shared), fps_(shared.options.video.fps) {}
    void run();

private:
    using Step = std::expected<void, Failure>;

    void failed(Failure why);
    Step record();
    bool waitForTurn();
    Nanos stillFrom() const;
    void watchSound();
    Step fillUntil(Nanos end);
    Step open();
    Step openEncoder(const std::vector<EncoderLimits>& encoders);
    Step take(const SharedPicture& picture);
    Step repeat(const SlotFiller::Fill& fill, bool end = false);
    Step draw(std::int64_t slot);
    Step drain(Nanos wait);
    void finish();
    void pass(VideoPacket&& packet);
    void writeReport();

    Shared& shared_;
    const int fps_;
    std::unique_ptr<VideoEncoder> encoder_;
    std::unique_ptr<EncoderCanvas> canvas_;  // after the encoder, so that it goes first: it has a surface on the encoder's window
    std::optional<SlotFiller> filler_;       // from the first picture on
    std::uint64_t file_ = 0;                 // begins with the picture on show, as soon as that is drawn
    bool undrawn_ = false;                   // the picture on show came too late for its own place, and is in no other one yet
    std::deque<Nanos> marks_;                // the times where files should begin and have no key frame yet
    bool headerPassed_ = false;
    bool refused_ = false;                   // by the file thread
    bool broken_ = false;                    // the encoder has given an error, and only repeats it from then on
    std::optional<Nanos> lastKey_;
    Nanos soundLook_ = 0, soundSilent_ = 0;  // when it was last looked at, and for how long nothing had come by then
    std::int64_t soundPackets_ = 0;
    double drawing_ = 0;
    std::int64_t draws_ = 0;
    Report report_;                          // the part of this thread
};

void Recording::Pictures::run() {
    prctl(PR_SET_NAME, "gdr-encoder");
    try {
        if (Step recorded = record(); !recorded) failed(std::move(recorded.error()));
        finish();
    } catch (const std::exception& error) {
        failed({Problem::encoderFailed, std::string("the encoder thread has failed: ") + error.what()});
    }
    // Before the encoder goes away, which can take its time.
    shared_.around.files->videoEnded(shared_.stream);
    writeReport();
    canvas_.reset();
    encoder_.reset();
    shared_.encoderTurn->letGo();
}

// The last pictures are still made after the end. When that fails, the recording is over already and its video is only shorter. When there
// never was a picture, nothing is.
void Recording::Pictures::failed(Failure why) {
    const std::string detail = why.detail;
    if (shared_.over(std::move(why), steadyNow())) return;
    const bool begun = [&] {
        const std::lock_guard lock(shared_.mutex);
        return shared_.begun;
    }();
    if (begun) writeLog(LogLevel::warn, "recording: the end of the pictures: " + detail);
}

Recording::Pictures::Step Recording::Pictures::record() {
    if (!waitForTurn()) return {};
    if (Step opened = open(); !opened || !canvas_) return opened;  // without either it was over before
    for (;;) {
        // Asked before the queue: whatever the game's thread took before the end is in the queue by then.
        const std::optional<Nanos> end = shared_.ended();
        const Nanos now = steadyNow();
        Nanos until = now + (encoder_->inFlight() > 0 ? kLookAgain : kIdle);
        if (filler_) until = std::min(until, std::max(filler_->wakeAt(), stillFrom()));
        const std::optional<SharedPicture> picture = shared_.queue.receive(end ? now : until);
        Step done;
        if (picture) done = take(*picture);
        else if (end) return filler_ ? fillUntil(*end) : Step{};
        else if (filler_ && steadyNow() >= stillFrom()) done = repeat(filler_->quiet(steadyNow()));
        if (!done) return done;
        // Not only in draw(): while all textures but the one on show are late, nothing comes that would be drawn.
        if (const Status read = canvas_->takeBackLate(); !read) return std::unexpected(Failure{Problem::graphicsFailed, read.error()});
        done = drain(0);
        if (!done) return done;
        if (filler_) watchSound();
    }
}

// On this thread, because the one of the sound can hang inside its encoder.
void Recording::Pictures::watchSound() {
    const Nanos now = steadyNow();
    const Nanos since = now - std::exchange(soundLook_, now);
    {
        const std::lock_guard lock(shared_.soundMutex);
        if (shared_.soundDone) return;
        if (!shared_.soundTurn || std::exchange(soundPackets_, shared_.soundPackets) != shared_.soundPackets) {
            soundSilent_ = 0;
            return;
        }
    }
    soundSilent_ += std::min(since, kMostAtOnce);
    if (soundSilent_ >= kMostSilence) shared_.soundOver("the sound encoder gives nothing");
}

// From when on the game stands still, unless it draws before that. Old places that are empty while it goes on drawing are there because
// the encoder is behind, and repeats would give it even more to do.
Nanos Recording::Pictures::stillFrom() const {
    const std::lock_guard lock(shared_.mutex);
    return shared_.lastFrame + SlotFiller::kQuiet;
}

// The last picture is shown until the end.
Recording::Pictures::Step Recording::Pictures::fillUntil(Nanos end) {
    const bool behind = [&] {
        const std::lock_guard lock(shared_.mutex);
        return shared_.leftOut;
    }();
    if (!behind) return repeat(filler_->until(end), true);
    // One repeat in the last place does the same for the length of the video.
    const std::int64_t last = (end - 1 - filler_->timeOf(0)) * fps_ / kSecond;
    return repeat({.first = last, .repeats = filler_->picture(last, true).show ? 1 : 0}, true);
}

// False: the recording is over already.
bool Recording::Pictures::waitForTurn() {
    Turn& turn = *shared_.encoderTurn;
    const Nanos begun = steadyNow();
    // Some phones have only one encoder and would refuse a second one while the first still gives its last pictures. When it last did is
    // asked before hasCome(): the other way round it could let go in between, and would seem never to have given any.
    for (Nanos last = turn.lastPacketBefore(); !turn.hasCome(); last = turn.lastPacketBefore()) {
        if (shared_.waitForEnd(steadyNow() + kLookAgain)) return false;
        if (steadyNow() < std::min(std::max(begun, last) + kPatience, begun + kMostPatience)) continue;
        writeLog(LogLevel::warn, "recording: the encoder of the recording before does not go away, so a second one is opened beside it");
        turn.waitNoLonger();
    }
    return !shared_.ended();
}

Recording::Pictures::Step Recording::Pictures::open() {
    // The publish thread asks the phone, which can take half a second after the start of the game.
    while (shared_.around.encoders.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (shared_.waitForEnd(steadyNow() + kLookAgain)) return {};
    }
    const Nanos begun = steadyNow();
    if (const std::int64_t free = shared_.around.freeSpace(); free >= 0 && free < FileThread::kKeepFree + FileThread::kStartRoom) {
        return std::unexpected(Failure{Problem::noSpace, std::format("only {} bytes are free", free)});
    }
    if (Step opened = openEncoder(shared_.around.encoders.get()); !opened || !encoder_) return opened;
    const Nanos encoder = steadyNow();
    auto canvas = EncoderCanvas::open(*shared_.around.egl, *shared_.around.gl, shared_.game,
                                      reinterpret_cast<EGLNativeWindowType>(encoder_->window()), report_.size, shared_.queue);
    if (!canvas) return std::unexpected(Failure{Problem::graphicsFailed, canvas.error()});
    canvas_ = std::move(*canvas);
    const Nanos ready = steadyNow();
    report_.opening = inMilliseconds(ready - begun);
    writeLog(LogLevel::info, std::format("recording: ready after {:.1f} ms for the encoder and {:.1f} ms for its surface: {}; surface {}",
                                         inMilliseconds(encoder - begun), inMilliseconds(ready - encoder), encoder_->description(),
                                         canvas_->description()));
    const std::lock_guard lock(shared_.mutex);
    if (!shared_.end) shared_.phase = Phase::ready;
    return {};
}

// Without an error and without an encoder: the recording was over before.
Recording::Pictures::Step Recording::Pictures::openEncoder(const std::vector<EncoderLimits>& encoders) {
    const VideoSettings& wanted = shared_.options.video;
    std::vector<EncoderLimits> order = encoders;
    for (const EncoderLimits& last : std::ranges::stable_partition(order, [&](const EncoderLimits& limits) {
             return !shared_.around.silent->contains(limits.name);
         })) {
        writeLog(LogLevel::info, "recording: the encoder " + encoderName(last.name) + " is skipped while there are others, because it gave nothing before");
    }
    std::string answers;
    bool refused = false;  // by one that is hardware
    for (const EncoderLimits& limits : order) {
        for (const Size size : sizesToTry(shared_.game.picture, wanted, limits)) {
            if (shared_.ended()) return {};
            auto encoder = VideoEncoder::open({.name = limits.name,
                                               .size = size,
                                               .fps = fps_,
                                               .bitrate = videoBitrate(size, fps_, wanted.quality, kPhoneFactors, limits.maxBitrate),
                                               .high = limits.high,
                                               .vbr = limits.vbr});
            if (encoder) {
                encoder_ = std::move(*encoder);
                shared_.encoder = limits.name;
                report_.size = size;
                const std::lock_guard lock(shared_.mutex);
                shared_.software = refused && !limits.hardware && !limits.name.empty();  // Android's own choice can be of either kind
                return {};
            }
            answers += (answers.empty() ? "" : "; ") + encoder.error();
        }
        refused |= limits.hardware;
    }
    // The last entry of the list is Android's own choice and always there. It does not mean that the phone has an encoder.
    const bool some = std::ranges::any_of(encoders, [](const EncoderLimits& limits) { return !limits.name.empty(); });
    return std::unexpected(Failure{some ? Problem::encoderBusy : Problem::noEncoder, "no encoder could be opened: " + answers});
}

Recording::Pictures::Step Recording::Pictures::take(const SharedPicture& picture) {
    if (!filler_) {
        const Nanos zero = [&] {
            const std::lock_guard lock(shared_.mutex);
            return shared_.zero;
        }();
        filler_.emplace(zero, fps_);
        encoder_->setZero(zero);
    }
    const SlotFiller::Fill fill = filler_->picture(picture.slot, picture.afterBusy);
    if (Step repeated = repeat(fill); !repeated) return repeated;
    canvas_->show(picture);
    undrawn_ = true;
    report_.pictures += 1;
    // A picture that came after its slot was filled is shown in the next one, and the file begins there.
    if (picture.file != 0) file_ = picture.file;
    return fill.show ? draw(picture.slot) : Step{};
}

// Whoever watches cannot tell a repeat from an empty place. So one that comes too late is left out: when the game and the encoder are
// both slow, up to 15 repeats for each new picture would put the encoder seconds behind. But a picture that nobody has seen yet is shown
// at once. `end`: the last of them says how long the video is, so that one always comes.
Recording::Pictures::Step Recording::Pictures::repeat(const SlotFiller::Fill& fill, bool end) {
    for (int i = 0; i < fill.repeats; i += 1) {
        const std::int64_t slot = fill.first + i;
        if (steadyNow() - filler_->timeOf(slot) > kTooLate && !undrawn_ && !(end && i == fill.repeats - 1)) {
            report_.leftEmpty += 1;
            continue;
        }
        if (Step drawn = draw(slot); !drawn) return drawn;
        report_.repeats += 1;
    }
    return {};
}

Recording::Pictures::Step Recording::Pictures::draw(std::int64_t slot) {
    // Handing in a picture waits for as long as the encoder has no free buffer, and it may only get one when its packets are taken.
    // An encoder that gives nothing any more is found out by drain(), also after the end: a slow one still has the last pictures.
    if (Step drained = drain(0); !drained) return drained;
    for (int i = 0; encoder_->inFlight() >= VideoEncoder::kMostInFlight && (i < kFullSteps || encoder_->inFlight() >= kMostInside); i += 1) {
        if (Step drained = drain(kFullStep); !drained) return drained;
    }
    if (file_ != 0) {
        const Nanos time = slotTime(slot, fps_);
        shared_.around.files->cut(shared_.stream, time, std::exchange(file_, 0));
        if (slot > 0) encoder_->wantKeyFrame(slot);  // the very first picture is one anyway
        marks_.push_back(time);
    }
    const Nanos begun = steadyNow();
    if (Status drawn = canvas_->draw(filler_->timeOf(slot)); !drawn) {
        return std::unexpected(Failure{Problem::graphicsFailed, drawn.error()});
    }
    encoder_->handedIn(slot);
    undrawn_ = false;
    shared_.encoderTook = true;
    const Nanos now = steadyNow();
    draws_ += 1;
    drawing_ += inMilliseconds(now - begun);
    report_.handInWorst = std::max(report_.handInWorst, inMilliseconds(now - begun));
    report_.lagWorst = std::max(report_.lagWorst, inMilliseconds(now - filler_->timeOf(slot)));
    report_.inFlightWorst = std::max(report_.inFlightWorst, encoder_->inFlight());
    if (const int nap = shared_.around.switches.encoderNapMs; nap > 0) sleepFor(nap * kMillisecond);
    return {};
}

Recording::Pictures::Step Recording::Pictures::drain(Nanos wait) {
    const Status drained = encoder_->drain(wait, [this](VideoPacket&& packet) { pass(std::move(packet)); });
    broken_ = !drained;
    if (encoder_->gaveUp()) shared_.encoderGivenUp();
    if (broken_) return std::unexpected(Failure{Problem::encoderFailed, drained.error()});
    if (refused_) return std::unexpected(Failure{Problem::cannotWrite, "the file thread takes no more pictures"});
    return {};
}

// The last packets, also after an error of anything but the encoder.
void Recording::Pictures::finish() {
    if (!encoder_ || broken_) return;
    if (shared_.around.switches.encoderNeverEnds) return sleepFor(kNeverEnds);
    if (const Status finished = encoder_->finish(kVideoEnd, [this](VideoPacket&& packet) { pass(std::move(packet)); }); !finished) {
        writeLog(LogLevel::warn, "recording: the end of the pictures: " + finished.error());
        if (encoder_->gaveUp()) shared_.encoderGivenUp();
    }
}

void Recording::Pictures::pass(VideoPacket&& packet) {
    FileThread& files = *shared_.around.files;
    shared_.encoderTurn->gave(steadyNow());
    if (!shared_.encoderGave.exchange(true)) shared_.around.silent->gave(shared_.encoder);
    if (!std::exchange(headerPassed_, true)) files.video(shared_.stream, *encoder_->header());
    if (packet.key) {
        report_.keyFrames += 1;
        if (lastKey_) report_.keyFramesApartWorst = std::max(report_.keyFramesApartWorst, inMilliseconds(packet.time - *lastKey_));
        lastKey_ = packet.time;
        for (; !marks_.empty() && marks_.front() <= packet.time; marks_.pop_front()) {
            report_.keyFrameLateWorst = std::max(report_.keyFrameLateWorst, inMilliseconds(packet.time - marks_.front()));
        }
    }
    report_.videoBytes += std::ssize(packet.data);
    if (!files.video(shared_.stream, std::move(packet))) refused_ = true;
}

void Recording::Pictures::writeReport() {
    const std::lock_guard lock(shared_.mutex);
    Report& report = shared_.report;
    report.size = report_.size;
    report.pictures = report_.pictures;
    report.repeats = report_.repeats;
    report.handInAverage = draws_ > 0 ? drawing_ / double(draws_) : 0;
    report.handInWorst = report_.handInWorst;
    report.lagWorst = report_.lagWorst;
    report.inFlightWorst = report_.inFlightWorst;
    report.keyFrames = report_.keyFrames;
    report.keyFramesApartWorst = report_.keyFramesApartWorst;
    report.keyFrameLateWorst = report_.keyFrameLateWorst;
    report.opening = report_.opening;
    report.videoBytes = report_.videoBytes;
    if (filler_) {
        report.leftEmpty = report_.leftEmpty + filler_->leftEmpty();
        report.length = slotTime(filler_->next(), fps_);
    }
    if (encoder_) report.encoder = encoder_->description();
    if (canvas_) report.canvas = canvas_->description();
}

// The sound thread.
class Recording::Sounds {
public:
    explicit Sounds(Shared& shared) : shared_(shared), rate_(soundOutputRate(shared.options.mixerRate)) {}
    void run();

private:
    Status record();
    Result<bool> waitForTurn();
    void hear();
    void add(const SoundBlock& block);
    Status encode();
    bool givenUp();
    void pass(Bytes&& packet);
    void writeReport();

    Shared& shared_;
    const int rate_;
    std::unique_ptr<SoundEncoder> encoder_;
    std::deque<SoundBlock> before_;  // the picture
    std::optional<SoundTimeline> timeline_;
    Nanos zero_ = 0;
    std::optional<Nanos> firstBlock_;
    std::vector<std::int16_t> pcm_;
    std::int64_t packets_ = 0;
    bool refused_ = false;           // by the file thread
};

void Recording::Sounds::run() {
    prctl(PR_SET_NAME, "gdr-sound");
    Status recorded = std::unexpected("the game's sound cannot be reached");
    try {
        if (shared_.options.sound && shared_.options.mixerRate > 0) recorded = record();
    } catch (const std::exception& error) {
        recorded = std::unexpected(std::string("the sound thread has failed: ") + error.what());
    }
    shared_.soundOver(recorded ? "" : recorded.error());
    writeReport();
    encoder_.reset();
}

Status Recording::Sounds::record() {
    if (const Result<bool> turn = waitForTurn(); !turn || !*turn) return turn ? Status{} : std::unexpected(turn.error());
    {
        const std::lock_guard lock(shared_.soundMutex);
        shared_.soundTurn = true;
    }
    auto encoder = SoundEncoder::open(rate_);
    if (!encoder) return std::unexpected(encoder.error());
    encoder_ = std::move(*encoder);
    writeLog(LogLevel::info, "recording: " + encoder_->description());
    if (givenUp()) return {};  // before any sound is made: all the time that has passed would come as silence in one piece

    for (;;) {
        // The clock first, then the tap: sound that arrives during a pause between the two would else be taken for missing. And the
        // end before both, because no sound may be taken past it.
        const Nanos now = steadyNow();
        const std::optional<Nanos> end = shared_.ended();
        hear();
        if (end) {
            shared_.tapTurn->letGo();  // before the encoder is emptied, for the next recording waits already
            if (!timeline_) return {};
            timeline_->finish(*end, pcm_);
        } else if (timeline_) {
            timeline_->take(now, pcm_);
        }
        if (Status encoded = encode(); !encoded) return encoded;
        if (givenUp()) return {};
        if (end) return encoder_->finish(kSoundEnd, [this](Bytes&& packet) { pass(std::move(packet)); });
        shared_.waitForEnd(now + kSoundStep);
    }
}

// False: the recording was over before its first picture. The tap has one reader at a time, so before the turn there is no sound.
Result<bool> Recording::Sounds::waitForTurn() {
    const auto tooLate = [this]() -> Result<bool> {
        const std::lock_guard lock(shared_.mutex);
        if (!shared_.begun) return false;
        return std::unexpected("it was over before the recording before let go of it");
    };
    const Nanos patience = steadyNow() + kPatience;
    while (!shared_.tapTurn->hasCome()) {
        if (shared_.waitForEnd(steadyNow() + kLookAgain)) return tooLate();
        if (steadyNow() < patience) continue;
        writeLog(LogLevel::warn, "recording: the sound encoder of the recording before does not come back, so a second one is opened beside it");
        shared_.tapTurn->waitNoLonger();
    }
    if (shared_.ended()) return tooLate();
    const std::lock_guard sound(shared_.soundMutex);
    const std::lock_guard lock(shared_.mutex);
    // What waits there is old. When the first picture was faster than the turn, some of it belongs to this recording, and hear() sorts
    // out the rest by its time.
    if (!shared_.begun && !shared_.soundDone) shared_.options.sound->discard();
    return true;
}

// Empties the tap. Until the first picture is taken the sound is kept, because a block can come later than its place.
void Recording::Sounds::hear() {
    const bool begun = [&] {
        const std::lock_guard lock(shared_.mutex);
        if (shared_.begun) zero_ = shared_.zero;
        return shared_.begun;
    }();
    if (begun && !timeline_) {  // after the lock, because its filter takes a while to make, and every picture of the game needs the lock
        timeline_.emplace(SoundTimeline::Config{
            .inputRate = shared_.options.mixerRate, .outputRate = rate_, .start = zero_, .offset = shared_.options.soundOffset});
    }
    {
        // This thread can come back from its encoder when nobody waits for it any more, and by then a later recording reads the tap.
        const std::lock_guard lock(shared_.soundMutex);
        SoundBlock block;
        while (!shared_.soundDone && shared_.options.sound->pop(block)) before_.push_back(block);
    }
    const Nanos oldest = (timeline_ ? zero_ : steadyNow()) - kSoundBefore;
    while (!before_.empty() && before_.front().arrival < oldest) before_.pop_front();
    if (!timeline_) return;
    for (const SoundBlock& next : std::exchange(before_, {})) add(next);
}

void Recording::Sounds::add(const SoundBlock& block) {
    if (firstBlock_) return timeline_->add(block);
    firstBlock_ = block.arrival - zero_;
    SoundBlock first = block;
    first.lostBefore = 0;  // that was before this recording
    timeline_->add(first);
}

Status Recording::Sounds::encode() {
    const Status encoded = encoder_->encode(pcm_, [this](Bytes&& packet) { pass(std::move(packet)); });
    pcm_.clear();
    if (!encoded) return encoded;
    if (refused_) shared_.over(Failure{Problem::cannotWrite, "the file thread takes no more sound"}, steadyNow());
    return {};
}

// The encoder took too long, and the recording goes on without it.
bool Recording::Sounds::givenUp() {
    const std::lock_guard lock(shared_.soundMutex);
    return shared_.soundDone;
}

void Recording::Sounds::pass(Bytes&& packet) {
    const std::lock_guard lock(shared_.soundMutex);
    if (shared_.soundDone) return;
    FileThread& files = *shared_.around.files;
    if (packets_ == 0) files.sound(shared_.stream, *encoder_->header());
    packets_ += 1;
    shared_.soundPackets = packets_;
    if (!files.sound(shared_.stream, std::move(packet))) refused_ = true;
}

void Recording::Sounds::writeReport() {
    const std::lock_guard lock(shared_.mutex);
    Report& report = shared_.report;
    report.soundPackets = packets_;
    report.firstBlock = firstBlock_;
    if (timeline_) {
        report.sound = timeline_->stats();
        report.soundLength = timeline_->framesOut() * kSecond / rate_;
    }
    if (encoder_) report.soundEncoder = encoder_->description();
}

// From here on it is the game's thread, unless the header says otherwise.

Recording::Recording(const Around& around, const GameGraphics& game, const ContextMark& mark, const RecordingOptions& options,
                     FileThread::Stream stream, std::shared_ptr<Recording> before)
    : shared_(std::make_shared<Shared>(around, game, options, stream, before ? before->shared_.get() : nullptr)),
      grabber_(std::make_unique<FrameGrabber>(*around.egl, *around.gl, game, mark, shared_->queue)) {
    // After an order to end nobody else notices that a thread hangs in its encoder: the file thread only closes the file.
    shared_->encoderTurn->whenInVain([weak = std::weak_ptr(shared_)] {
        if (const std::shared_ptr<Shared> shared = weak.lock()) shared->encoderGivenUp();
    });
    // From then on the tap belongs to the later recording, see hear().
    shared_->tapTurn->whenInVain([weak = std::weak_ptr(shared_)] {
        if (const std::shared_ptr<Shared> shared = weak.lock()) shared->soundOver("the next recording has waited for it in vain");
    });
    // The system can refuse a thread. Then its part of the work is over at once.
    try {
        encoder_ = std::thread([shared = shared_] {
            Pictures(*shared).run();
            shared->threadDone();
        });
    } catch (const std::exception& error) {
        shared_->over(Failure{Problem::encoderBusy, std::string("no thread for the encoder: ") + error.what()}, steadyNow());
        shared_->around.files->videoEnded(stream);
        shared_->encoderTurn->letGo();
        shared_->threadDone();
    }
    try {
        sound_ = std::thread([shared = shared_] {
            Sounds(*shared).run();
            shared->threadDone();
        });
    } catch (const std::exception& error) {
        shared_->soundOver(std::string("no thread for the sound: ") + error.what());
        shared_->threadDone();
    }
}

Recording::~Recording() {
    if (encoder_.joinable()) encoder_.join();
    if (sound_.joinable()) sound_.join();
}

Recording::Phase Recording::phase() const {
    const std::lock_guard lock(shared_->mutex);
    return shared_->phase;
}

std::optional<Recording::Failure> Recording::failure() const {
    const std::lock_guard lock(shared_->mutex);
    return shared_->failure;
}

bool Recording::hasSound() const {
    const std::lock_guard lock(shared_->mutex);
    return shared_->sound;
}

bool Recording::software() const {
    const std::lock_guard lock(shared_->mutex);
    return shared_->software;
}

Nanos Recording::lastPacket() const { return shared_->encoderTurn->lastPacket(); }

bool Recording::first(Nanos now, std::uint64_t file) {
    {
        const std::lock_guard lock(shared_->mutex);
        if (shared_->phase != Phase::ready) return false;
        shared_->zero = now;  // the encoder thread needs it as soon as the picture is on its way
    }
    if (!grab(0, file)) return false;
    const std::lock_guard lock(shared_->mutex);
    shared_->begun = true;
    if (shared_->phase == Phase::ready) shared_->phase = Phase::running;
    return true;
}

bool Recording::picture(std::int64_t slot, std::uint64_t file) { return phase() == Phase::running && grab(slot, file); }

bool Recording::grab(std::int64_t slot, std::uint64_t file) {
    const Nanos begun = steadyNow();
    const FrameGrabber::Outcome outcome = grabber_->grab(slot, file);
    const double took = inMilliseconds(steadyNow() - begun);
    if (outcome == FrameGrabber::Outcome::failed) {
        shared_->over(Failure{Problem::graphicsFailed, grabber_->failure()}, steadyNow());
        return false;
    }
    if (outcome == FrameGrabber::Outcome::noSize) return false;  // for the video the game stands still
    const bool taken = outcome == FrameGrabber::Outcome::taken;
    const std::lock_guard lock(shared_->mutex);
    shared_->lastFrame = begun;
    shared_->leftOut = !taken;
    if (!taken) shared_->report.leftOut += 1;
    shared_->grabs += 1;
    shared_->grabbing += took;
    shared_->report.grabWorst = std::max(shared_->report.grabWorst, took);
    return taken;
}

void Recording::releaseGraphics() {
    if (grabber_ && grabber_->sameContext()) grabber_->release();
    grabber_.reset();
}

void Recording::end(std::optional<Failure> why, Nanos at) { shared_->over(std::move(why), at); }
void Recording::encoderGivenUp() { shared_->encoderGivenUp(); }

Recording::Report Recording::report() const {
    const std::lock_guard lock(shared_->mutex);
    Report report = shared_->report;
    if (shared_->grabs > 0) report.grabAverage = shared_->grabbing / double(shared_->grabs);
    return report;
}

std::string Recording::describe() const {
    const Report all = report();
    const double seconds = double(all.length) / kSecond;
    const RecordingOptions& options = shared_->options;
    std::string text = std::format("{}x{} at {} FPS, {:.3f} s, {} bytes of pictures, {:.2f} Mbps", all.size.width, all.size.height, all.fps, seconds,
                                   all.videoBytes, seconds > 0 ? double(all.videoBytes) * 8 / seconds / 1e6 : 0);
    text += std::format("\n  pictures: {} new, {} repeats, {} left out, {} places empty", all.pictures, all.repeats, all.leftOut, all.leftEmpty);
    text += std::format("\n  copy on the game's thread: {:.2f} ms, at worst {:.2f}; handing in: {:.2f} ms, at worst {:.2f}", all.grabAverage,
                        all.grabWorst, all.handInAverage, all.handInWorst);
    text += std::format("\n  encoder: at worst {:.0f} ms behind, at most {} pictures inside, open after {:.0f} ms, gone {:.0f} ms after the end",
                        all.lagWorst, all.inFlightWorst, all.opening, all.ending);
    text += std::format("\n  key frames: {}, at most {:.0f} ms apart, at most {:.0f} ms after the start of an attempt", all.keyFrames,
                        all.keyFramesApartWorst, all.keyFrameLateWorst);
    if (all.soundPackets > 0) {
        text += "\n  sound: " + gdr::describe(all.sound, options.mixerRate, soundOutputRate(options.mixerRate));
        text += std::format("\n  sound: {} packets, {:.3f} s, {:+.1f} ms against the pictures", all.soundPackets, double(all.soundLength) / kSecond,
                            inMilliseconds(all.soundLength - all.length));
        text += all.firstBlock ? std::format(", first block {:+.1f} ms from the first picture", inMilliseconds(*all.firstBlock)) : ", no block came";
    } else {
        text += "\n  sound: none";
    }
    const auto named = [](const std::string& name) { return name.empty() ? "none" : name; };
    text += std::format("\n  video encoder: {}\n  surface: {}\n  sound encoder: {}", named(all.encoder), named(all.canvas), named(all.soundEncoder));
    return text;
}

}  // namespace gdr
