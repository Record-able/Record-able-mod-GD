// A whole game in virtual time: a player, the judge, the rules of the recorder, two model encoders, the file thread with a disk
// that can be slow, and the saving of the videos. Random games, games with dead encoders and a full disk, and games that end at
// any moment.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/attempts.hpp"
#include "core/file_desk.hpp"
#include "core/key_frames.hpp"
#include "core/pacer.hpp"
#include "support/fake_media.hpp"
#include "support/memory_folder.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

constexpr int kFps = 60;
constexpr Nanos kStep = 2 * kMillisecond;  // of the virtual clock

class Random {
public:
    explicit Random(std::uint64_t seed) : engine_(seed) {}
    double between(double low, double high) { return std::uniform_real_distribution<double>(low, high)(engine_); }
    int number(int low, int high) { return std::uniform_int_distribution<int>(low, high)(engine_); }
    Nanos ms(double low, double high) { return static_cast<Nanos>(between(low, high) * 1e6); }
    bool chance(double of) { return between(0, 1) < of; }

private:
    std::mt19937_64 engine_;
};

// FileThread in virtual time with its folder, and the thread that saves the videos. While the disk is busy with a sync everything
// waits, and afterwards the orders go first.
class Files {
public:
    using Stream = FileThread::Stream;

    std::unique_ptr<MemoryFolder> folder = std::make_unique<MemoryFolder>();
    Gallery gallery;
    std::vector<WorkId> lost;
    std::vector<std::pair<Stream, Problem>> stops;  // for the recorder, which empties it
    std::int64_t free = 5'000'000'000;
    bool full = false;     // nothing can be added to the disk
    int stepsLeft = 0;     // the game ends at the step on the disk that makes this 0
    int steps = 0;
    std::size_t mostFiles = 0;  // at once in the folder

    explicit Files(Random& random) : random_(random) {}

    // The start of the game, with whatever is in the folder.
    void start(Nanos now) {
        folder->before = [this](Step step, const std::string&) { return luck(step); };
        now_ = nextLook_ = diskBusyUntil_ = now;
        desk_ = std::make_unique<FileDesk>(outside());
    }
    void makeRoom() {
        free = 5'000'000'000;
        full = false;
    }
    void stop() {
        desk_.reset();
        orders_.clear();
        packets_.clear();
        jobs_.clear();
        stops.clear();
    }
    void step(Nanos now) {
        now_ = now;
        while (now >= diskBusyUntil_ && !(orders_.empty() && packets_.empty())) {
            auto& queue = orders_.empty() ? packets_ : orders_;
            const std::function<void()> work = std::move(queue.front());
            queue.pop_front();
            carryOut(work);
        }
        if (now >= nextLook_ && now >= diskBusyUntil_) {
            nextLook_ = now + 250 * kMillisecond;
            carryOut([&] { desk_->tick(now); });
        }
        if (!jobs_.empty() && now >= jobs_.front().due) {
            const Job job = std::move(jobs_.front());
            jobs_.pop_front();
            gallery.publish(*folder, job.video, job.leftover);
        }
    }
    bool idle() const { return desk_->idle() && orders_.empty() && packets_.empty() && jobs_.empty(); }

    Stream begin() {
        const Stream stream = ++lastStream_;
        post(orders_, [=, this] { desk_->beginStream(stream); });
        return stream;
    }
    // Calls `then` when the order has been carried out, unless the game has ended by then.
    std::uint64_t order(Stream stream, const FileOrder& order, std::function<void()> then) {
        const std::uint64_t file = order.start ? ++lastFile_ : 0;
        post(orders_, [=, this] {
            desk_->order(stream, order, file);
            if (!folder->dead) then();
        });
        return file;
    }
    // The packets are only copied when they have to wait.
    void packet(auto&& work) {
        const Nanos arrived = now_;
        post(packets_, [work = std::forward<decltype(work)>(work), arrived, this]() mutable { work(*desk_, arrived); });
    }

private:
    struct Job {
        ReadyVideo video;
        Nanos due = 0;
        bool leftover = false;
    };

    void post(std::deque<std::function<void()>>& queue, auto&& work) {
        if (now_ >= diskBusyUntil_ && orders_.empty() && packets_.empty()) carryOut(work);
        else queue.push_back(std::forward<decltype(work)>(work));
    }
    void carryOut(auto&& work) {
        synced_ = false;
        work();
        if (synced_) diskBusyUntil_ = now_ + (random_.chance(0.01) ? random_.ms(100, 400) : random_.ms(1, 20));
    }
    Luck luck(Step step) {
        steps += 1;
        mostFiles = std::max(mostFiles, folder->files.size());
        if (stepsLeft > 0) {
            stepsLeft -= 1;
            if (stepsLeft == 0) return Luck::dies;
        }
        synced_ |= step == Step::sync || step == Step::note;
        const bool adds = step != Step::list && step != Step::remove && step != Step::truncate;
        return full && adds ? Luck::fails : Luck::good;
    }
    void save(ReadyVideo video, bool leftover) {
        const Nanos begins = jobs_.empty() ? now_ : jobs_.back().due;
        jobs_.push_back({std::move(video), begins + random_.ms(1, 300), leftover});
    }
    FileThread::Outside outside() {
        return {
            .disk = folder.get(),
            .create = [this](const std::string& name) { return folder->create(name); },
            .freeSpace = [this] { return free; },
            .needsCopyToSave = [] { return false; },
            .leftovers = [this](std::vector<ReadyVideo> videos) { for (ReadyVideo& video : videos) save(std::move(video), true); },
            .save = [this](ReadyVideo video) { save(std::move(video), false); },
            .lost = [this](const WorkId& id) { lost.push_back(id); },
            .stop = [this](Stream stream, Problem problem, const std::string&) { stops.push_back({stream, problem}); },
        };
    }

    Random& random_;
    std::unique_ptr<FileDesk> desk_;
    Stream lastStream_ = 0;
    std::uint64_t lastFile_ = 0;
    Nanos now_ = 0, nextLook_ = 0, diskBusyUntil_ = 0;
    bool synced_ = false;
    std::deque<std::function<void()>> orders_, packets_;
    std::deque<Job> jobs_;
};

// How the video encoder of a phone behaves.
struct Codec {
    double quickest = 4, slowest = 12;  // milliseconds for one picture
    int inside = 1;                     // 4 ms each between a picture and its packet
    double deaf = 0;                    // so many of the wishes for a key frame are ignored
    double dies = 0;                    // so many runs end with an encoder that does not give anything any more
};

// One run of the two encoders with their threads, as on the phone: pictures wait for the encoder's thread, then inside the codec,
// and their packets come out later. A wish for a key frame hits the next picture that the codec begins with, whichever that is.
class Encoders {
public:
    Encoders(Files& files, Random& random, const Codec& codec, std::shared_ptr<Encoders> before, Nanos now)
        : stream(files.begin()),
          files_(files),
          random_(random),
          codec_(codec),
          before_(std::move(before)),
          openAt_(now + random.ms(60, 500)) {
        if (random.chance(codec.dies)) deadFrom_ = now + random.ms(0, 8'000);
    }

    const FileThread::Stream stream;

    // The game's thread.
    // Takes a frame of the game, or leaves it out: while the encoder is being opened, when it is not due, when three still wait.
    bool frame(int number, std::uint64_t file, Nanos now) {
        if (!zero_) {
            if (now < openAt_ || (before_ && !before_->letsGo(now))) return false;
            before_.reset();
            zero_ = now;
        }
        const std::int64_t slot = ((now - *zero_) * kFps + kSecond / 2) / kSecond;
        if (slot <= lastSlot_ || waiting_.size() == 3) return false;
        waiting_.push_back({slot, number, file});
        lastSlot_ = slot;
        return true;
    }
    void end(Nanos now) {
        ended_ = now;
        files_.packet([this_ = stream](FileDesk& desk, Nanos at) { desk.end(this_, at); });
        if (!zero_) videoEnded(), soundEnded();
    }

    // All other threads.
    void step(Nanos now) {
        if (!zero_) return;
        const bool dead = now >= deadFrom_;
        handIn(now);
        if (!dead) encode(now);
        while (!dead && !out_.empty() && now >= out_.front().due) takeOut(now);
        passSound(now);
        if (ended_ && !videoOver_ && waiting_.empty() && inside_.empty() && !working_ && out_.empty()) videoEnded();
    }
    // Finished, or it never will be.
    bool over(Nanos now) const { return (videoOver_ && soundOver_) || (ended_ && now - *ended_ > 4 * kSecond); }
    int newestOut() const { return newestOut_; }  // the newest picture whose packet went to the file thread
    const std::vector<int>& keyFrames() const { return keyFrames_; }

private:
    struct Picture {
        std::int64_t slot = 0;
        int number = 0;
        std::uint64_t file = 0;  // that begins with it
        bool key = false;
        Nanos due = 0;  // when its packet comes out
    };

    // The next run waits for this one, but not for ever.
    bool letsGo(Nanos now) const { return over(now) || now - *ended_ > 3 * kSecond; }

    void handIn(Nanos now) {
        for (; !waiting_.empty() && inside_.size() < 8; waiting_.pop_front()) {
            const Picture& picture = waiting_.front();
            if (picture.file != 0) {
                files_.packet([this_ = stream, picture](FileDesk& desk, Nanos at) {
                    desk.cut(this_, slotTime(picture.slot, kFps), picture.file, at);
                });
                asked_ |= wish_.want(picture.slot, now);
            }
            inside_.push_back(picture);
            asked_ |= wish_.handedIn(picture.slot, now);
        }
    }
    void encode(Nanos now) {
        if (working_ && now >= working_->due) {
            working_->due = now + codec_.inside * 4 * kMillisecond;
            out_.push_back(*working_);
            working_.reset();
        }
        if (working_ || inside_.empty()) return;
        working_ = inside_.front();
        inside_.pop_front();
        const bool obeys = asked_ && !random_.chance(codec_.deaf);
        working_->key = sinceKey_ % kFps == 0 || obeys;
        sinceKey_ = working_->key ? 1 : sinceKey_ + 1;
        asked_ = false;
        working_->due = now + random_.ms(codec_.quickest, codec_.slowest);
    }
    void takeOut(Nanos now) {
        const Picture picture = out_.front();
        out_.pop_front();
        if (newestOut_ == 0) {
            files_.packet([this_ = stream](FileDesk& desk, Nanos) {
                desk.video(this_, VideoHeader{{1280, 720}, kFps, {}, parameterSets()});
            });
        }
        newestOut_ = picture.number;
        if (picture.key) keyFrames_.push_back(picture.number);
        asked_ |= wish_.cameOut(picture.slot, picture.key, now);
        files_.packet([this_ = stream, picture](FileDesk& desk, Nanos at) {
            desk.video(this_, VideoPacket{fakePicture(picture.number, picture.key), slotTime(picture.slot, kFps), picture.key}, at);
        });
    }
    // The sound is final a quarter of a second after it was played. At the end 3072 samples of silence push the rest out.
    void passSound(Nanos now) {
        if (soundOver_) return;
        const Nanos until = ended_ ? *ended_ + 3072 * kSecond / 48000 : now - 250 * kMillisecond;
        for (; *zero_ + aacPacketTime(sounds_ + 1, 0, 48000) <= until; ++sounds_) {
            if (sounds_ == 0) {
                files_.packet([this_ = stream](FileDesk& desk, Nanos) { desk.sound(this_, SoundHeader{kAac48, 2048}); });
            }
            files_.packet([this_ = stream, n = sounds_](FileDesk& desk, Nanos) { desk.sound(this_, fakeSound(n)); });
        }
        if (ended_) soundEnded();
    }
    void videoEnded() {
        videoOver_ = true;
        files_.packet([this_ = stream](FileDesk& desk, Nanos) { desk.videoEnded(this_); });
    }
    void soundEnded() {
        soundOver_ = true;
        files_.packet([this_ = stream](FileDesk& desk, Nanos) { desk.soundEnded(this_); });
    }

    Files& files_;
    Random& random_;
    Codec codec_;
    std::shared_ptr<Encoders> before_;
    Nanos openAt_;
    Nanos deadFrom_ = std::numeric_limits<Nanos>::max();
    std::optional<Nanos> zero_, ended_;
    std::int64_t lastSlot_ = -1;
    std::deque<Picture> waiting_, inside_, out_;
    std::optional<Picture> working_;
    KeyFrameWish wish_{kFps};
    bool asked_ = false;  // a wish that no picture has taken yet
    int sinceKey_ = 0;
    int newestOut_ = 0;
    std::vector<int> keyFrames_;
    int sounds_ = 0;
    bool videoOver_ = false, soundOver_ = false;
};

// What really happened to everything that was ordered, to compare the videos with.
struct Attempt {
    struct Picture {
        int number = 0;  // counts up through the whole game
        Nanos taken = 0;
    };
    WorkId id{};
    std::string level{};
    FileThread::Stream stream = 0;
    std::vector<Picture> pictures{};
    std::optional<Verdict> counted{};  // what the game has said
    std::optional<Verdict> verdict{};  // and what is on the disk for certain
    // What came out of the encoder, when that was over: the newest picture of the whole run, and the first key frame that could
    // begin the file of this attempt.
    int newestOut = 0;
    int keyFrame = std::numeric_limits<int>::max();

    bool byHand() const { return id.mode == Mode::byHand; }
    bool wanted() const { return byHand() || verdict; }
};

// The recorder's rules between the judge and the threads, and the clock.
class Game {
public:
    Random random;
    Codec codec;
    Nanos now = kSecond;
    AttemptJudge judge;
    Files files{random};
    std::deque<Attempt> attempts;
    std::vector<Nanos> kills;
    int pictures = 0;
    std::vector<Problem> problems;  // why recordings ended by themselves

    explicit Game(std::uint64_t seed, const Codec& kind = {}) : random(seed), codec(kind) { files.start(now); }

    LocalTime clock() const {
        const auto seconds = static_cast<int>(now / kSecond);
        return {2026, 12, 22, 15 + seconds / 3600, seconds / 60 % 60, seconds % 60};
    }

    void carryOut(const FileOrder& order) {
        if (order.empty()) return;
        if (order.start && !active_) {
            active_ = std::make_shared<Encoders>(files, random, codec, runs_.empty() ? nullptr : runs_.back(), now);
            runs_.push_back(active_);
        }
        if (order.start) attempts.push_back({.id = order.start->id, .level = order.start->level, .stream = active_->stream});
        const auto note = [this, mark = order.mark](std::optional<Verdict> Attempt::* where) {
            for (Attempt& attempt : attempts) {
                if (!mark || !sameRecording(attempt.id, mark->id)) continue;
                attempt.*where = std::max(attempt.*where, std::optional(mark->verdict));
            }
        };
        note(&Attempt::counted);
        const std::uint64_t file = files.order(active_ ? active_->stream : 0, order, [note] { note(&Attempt::verdict); });
        if (order.start) nextFile_ = file;
        else if (order.end && active_) endRecording();
    }
    // The game has drawn a frame.
    void frame() {
        if (active_ && active_->frame(pictures + 1, nextFile_, now)) {
            pictures += 1;
            attempts.back().pictures.push_back({pictures, now});
            nextFile_ = 0;
        }
        for (const auto& [stream, problem] : std::exchange(files.stops, {})) {
            if (!active_ || active_->stream != stream) continue;
            problems.push_back(problem);
            endRecording();
            carryOut(judge.stopAll());
        }
    }
    void pass(Nanos time) {
        for (const Nanos until = now + time; now < until; now += kStep) {
            for (const auto& run : runs_) run->step(now);
            files.step(now);
            if (!runs_.empty() && runs_.front() != active_ && runs_.front()->over(now)) forgetFirstRun();
            if (files.folder->dead) nextStart(false);
        }
    }
    // The process ends here and now, and the game is started again. After a power cut everything since the last sync is a gamble.
    void nextStart(bool powerCut) {
        kills.push_back(now);
        while (!runs_.empty()) forgetFirstRun();
        active_ = nullptr;
        nextFile_ = 0;
        judge = AttemptJudge{};
        files.stop();
        auto left = files.folder->copy();
        for (const auto& [name, content] : files.folder->files) {
            Bytes& bytes = left->files.at(name)->bytes;
            const auto synced = static_cast<int>(content->synced), all = static_cast<int>(bytes.size());
            if (!powerCut || synced == all) continue;
            const auto lost = bytes.begin() + random.number(synced, all);
            if (random.chance(0.5)) bytes.erase(lost, bytes.end());
            else std::fill(lost, bytes.end(), std::uint8_t{0});
        }
        files.folder = std::move(left);
        files.stepsLeft = 0;
        now += 5 * kSecond;
        files.start(now);
    }
    // Lets everything come to its end.
    void settle() {
        carryOut(judge.stopAll());
        pass(8 * kSecond);
    }

private:
    void endRecording() {
        active_->end(now);
        active_ = nullptr;
        nextFile_ = 0;
    }
    void forgetFirstRun() {
        const Encoders& run = *runs_.front();
        for (Attempt& attempt : attempts) {
            if (attempt.stream != run.stream || attempt.pictures.empty()) continue;
            attempt.newestOut = run.newestOut();
            const auto key = std::ranges::lower_bound(run.keyFrames(), attempt.pictures.front().number);
            if (key != run.keyFrames().end()) attempt.keyFrame = *key;
        }
        runs_.pop_front();
    }

    std::deque<std::shared_ptr<Encoders>> runs_;  // the last one can be active
    std::shared_ptr<Encoders> active_;
    std::uint64_t nextFile_ = 0;  // goes with the next picture that is taken
};

// A player without any patience, so that one minute has everything in it.
class Player {
public:
    explicit Player(Game& game) : g_(game), random_(game.random) {}

    void play(Nanos time) {
        for (const Nanos until = g_.now + time; g_.now < until;) {
            act();
            g_.frame();
            g_.pass(random_.ms(14, 19));
        }
    }

private:
    void act() {
        if (!inLevel_) {
            if (random_.chance(0.02)) enter();
        } else if (!alive_) {
            if (resetAt_ && g_.now >= *resetAt_) reset();
            else if (random_.chance(0.003)) leave();
        } else {
            playOn();
        }
        if (random_.chance(g_.judge.byHand() ? 0.005 : 0.001)) {
            g_.carryOut(g_.judge.byHand() ? g_.judge.stopByHand() : g_.judge.startByHand(g_.clock(), inLevel_ ? level_.name : ""));
        }
        if (random_.chance(0.0007)) {
            keepBest_ = !keepBest_;
            g_.carryOut(g_.judge.setEnabled(keepBest_));
        }
        if (random_.chance(0.0025)) {  // another app
            g_.carryOut(g_.judge.background());
            g_.pass(random_.ms(30, 4000));
            g_.carryOut(g_.judge.foreground());
        }
    }
    void enter() {
        level_.platformer = random_.chance(0.3);
        level_.name = level_.platformer ? "The Tower" : "Stereo Madness";
        best_ = random_.number(0, 90);
        checkpoints_ = 0;
        flags_ = {.testMode = random_.chance(0.1)};
        inLevel_ = alive_ = true;
        g_.carryOut(g_.judge.setEnabled(keepBest_));
        g_.carryOut(g_.judge.enter(level_, flags_, g_.clock()));
    }
    void leave() {
        inLevel_ = false;
        g_.carryOut(g_.judge.leave());
    }
    void reset() {
        const bool fromStart = checkpoints_ == 0 || random_.chance(0.2);
        if (fromStart) checkpoints_ = 0;
        flags_.ignoreDamage = random_.chance(0.05);
        resetAt_.reset();
        alive_ = true;
        g_.carryOut(g_.judge.reset(fromStart, flags_, g_.clock()));
    }
    void playOn() {
        if (random_.chance(0.012)) {  // dies
            alive_ = false;
            resetAt_ = g_.now + (random_.chance(0.3) ? 500 * kMillisecond : random_.ms(1000, 1600));
            const int before = best_;
            const bool raises = !level_.platformer && !flags_.practice && !flags_.testMode && random_.chance(0.4);
            if (raises) best_ = std::min(99, best_ + random_.number(1, 9));
            g_.carryOut(g_.judge.died(before, best_, flags_));
        } else if (random_.chance(0.002)) {  // reaches the end
            alive_ = false;
            if (random_.chance(0.7)) resetAt_ = g_.now + random_.ms(500, 4000);
            g_.carryOut(g_.judge.completed(flags_));
        } else if (random_.chance(0.004)) {
            checkpoints_ += level_.platformer ? 1 : 0;
        } else if (random_.chance(0.002)) {
            flags_.practice = !flags_.practice;
            g_.carryOut(g_.judge.flagsChanged(flags_));
            if (!flags_.practice) g_.carryOut(g_.judge.reset(true, flags_, g_.clock()));
        } else if (random_.chance(0.003)) {  // restarts from the pause menu
            g_.carryOut(g_.judge.reset(true, flags_, g_.clock()));
        } else if (random_.chance(0.0015)) {
            leave();
        }
    }

    Game& g_;
    Random& random_;
    LevelInfo level_;
    RunFlags flags_;
    int best_ = 0;
    int checkpoints_ = 0;
    bool keepBest_ = true;
    bool inLevel_ = false;
    bool alive_ = false;
    std::optional<Nanos> resetAt_;
};

// What went wrong in a game, and so what can be asked of its videos.
enum class Trouble {
    none,
    encoders,  // some died, or the recording was stopped for lack of space
    disk,      // it was full at times
    kill,
};

struct Totals {
    int videos = 0, byHand = 0, laterParts = 0;
    int guests = 0;  // wanted attempts at the end of the file before them
    int lost = 0;
    int recovered = 0;           // recordings that a kill has cut off
    Nanos worstLoss = 0;         // and what was missing of them
    Nanos latestStart = 0;       // from the first picture of an attempt to the first one in its file
    std::size_t mostFiles = 0;  // at once in the folder
};

// Compares the videos with what really happened.
class Check {
public:
    Check(const Game& game, Trouble trouble, Totals& totals)
        : g_(game), gallery_(game.files.gallery), trouble_(trouble), t_(totals) {}

    void run() {
        CHECK(g_.files.idle());
        for (const auto& [name, content] : g_.files.folder->files) {
            CAPTURE(name);
            CHECK(std::ranges::contains(gallery_.damaged, readWorkName(name)->id));
        }
        for (const std::string& wrong : gallery_.wrong) FAIL_CHECK(wrong);
        shownIn_.resize(static_cast<std::size_t>(g_.pictures) + 1);
        for (const Gallery::Saved& video : gallery_.videos) {
            bool twice = false;
            for (const int n : video.seen.pictures) {
                const Gallery::Saved*& shown = shownIn_.at(static_cast<std::size_t>(n));
                twice |= shown != nullptr;
                shown = &video;
            }
            CAPTURE(video.name);
            CHECK(!twice);
        }
        for (const Gallery::Saved& video : gallery_.videos) checkVideo(video);
        for (const Attempt& attempt : g_.attempts) checkAttempt(attempt);
        t_.videos += static_cast<int>(gallery_.videos.size());
        t_.lost += static_cast<int>(g_.files.lost.size());
        t_.mostFiles = std::max(t_.mostFiles, g_.files.mostFiles);
    }

private:
    // The video in which a wanted attempt without a video of its own is a guest: the one that has its pictures. A best can be
    // without a single picture, when the encoder was too late for all of them. Then it is the one that was running.
    const Gallery::Saved* host(const Attempt& guest) const {
        if (!isWanted(guest) || gallery_.find(guest.id)) return nullptr;
        if (!guest.pictures.empty()) return shownIn_[static_cast<std::size_t>(guest.pictures.front().number)];
        if (!guest.verdict || isLost(guest)) return nullptr;
        const Gallery::Saved* running = nullptr;
        for (const Attempt& earlier : g_.attempts) {
            if (&earlier == &guest) break;
            if (earlier.stream != guest.stream) continue;
            if (const Gallery::Saved* const video = gallery_.find(earlier.id)) running = video;
        }
        return running;
    }
    bool isLost(const Attempt& attempt) const {
        return std::ranges::any_of(g_.files.lost, [&](const WorkId& id) { return sameRecording(id, attempt.id); });
    }
    // The game can end in the middle of writing down that an attempt counts. Then both is right.
    bool isWanted(const Attempt& attempt) const { return attempt.wanted() || (trouble_ == Trouble::kill && attempt.counted); }

    void checkVideo(const Gallery::Saved& video) {
        CAPTURE(video.name);
        const auto of = std::ranges::find(g_.attempts, video.id, &Attempt::id);
        REQUIRE(of != g_.attempts.end());
        const std::vector<int>& shown = video.seen.pictures;
        CHECK(video.seen.startsWithKey);
        CHECK((video.seen.sounds > 0 || shown.size() < 3));  // a packet of sound is longer than one picture
        CHECK(shown.back() - shown.front() == std::ssize(shown) - 1);
        CHECK(std::ranges::is_sorted(shown));
        REQUIRE(!of->pictures.empty());
        CHECK(shown.front() >= of->pictures.front().number);  // it never begins in the attempt before
        CHECK(shown.front() <= of->pictures.back().number);

        // Wanted for itself, or for the guests in this very video. The parts of a recording that is wanted share the verdict in
        // their names. Of one that is not, a part is only saved for its own guests.
        const bool forItself = isWanted(*of);
        bool wanted = forItself;
        std::set<std::optional<Verdict>> verdicts{of->verdict, of->counted};
        std::optional<Verdict> least = of->verdict;
        for (const Attempt& part : g_.attempts) {
            const bool counts = forItself ? sameRecording(part.id, of->id) : part.id == of->id;
            const Gallery::Saved* const itsVideo = counts ? gallery_.find(part.id) : nullptr;
            for (const Attempt& guest : g_.attempts) {
                if (!itsVideo || host(guest) != itsVideo) continue;
                wanted = true;
                verdicts.insert(guest.counted);
                // After an app switch the verdict can come long after this video was saved.
                const bool goesOn = std::ranges::any_of(g_.attempts, [&](const Attempt& other) {
                    return sameRecording(other.id, guest.id) && other.id.part > guest.id.part;
                });
                if (!goesOn && trouble_ != Trouble::kill) least = std::max(least, guest.verdict);
            }
        }
        CHECK(wanted);
        const auto named = [&](const std::optional<Verdict>& verdict) {
            const VideoName name{.level = of->level, .verdict = verdict, .started = of->id.started, .part = of->id.part};
            return verdict >= least && video.name == videoFileName(name);
        };
        if (trouble_ != Trouble::disk) CHECK(std::ranges::any_of(verdicts, named));
        t_.byHand += of->byHand() ? 1 : 0;
        t_.laterParts += of->id.part > 1 ? 1 : 0;
    }

    void checkAttempt(const Attempt& attempt) {
        CAPTURE(workVideoFile(attempt.id));
        CAPTURE(attempt.pictures.size());
        const Gallery::Saved* const own = gallery_.find(attempt.id);
        const bool lost = isLost(attempt);
        if (!attempt.wanted()) {
            CHECK(!lost);
            return;
        }
        if (attempt.pictures.empty()) return;
        if (own && trouble_ != Trouble::disk) {
            const auto first = std::ranges::find(attempt.pictures, own->seen.pictures.front(), &Attempt::Picture::number);
            REQUIRE(first != attempt.pictures.end());
            t_.latestStart = std::max(t_.latestStart, first->taken - attempt.pictures.front().taken);
        }
        if (!own && host(attempt)) t_.guests += 1;

        switch (trouble_) {
            case Trouble::none:
                CHECK(!lost);
                checkSaved(attempt, attempt.pictures.back().number);
                break;
            case Trouble::encoders:
                // Whatever came out of the encoder is saved.
                if (attempt.newestOut >= attempt.pictures.front().number && !lost) {
                    checkSaved(attempt, std::min(attempt.newestOut, attempt.pictures.back().number));
                }
                [[fallthrough]];
            case Trouble::disk: {
                const bool saved = std::ranges::any_of(g_.attempts, [&](const Attempt& part) {
                    return sameRecording(part.id, attempt.id) && (gallery_.find(part.id) || host(part));
                });
                CHECK((saved || lost));
                if (own) CHECK(!lost);
                break;
            }
            case Trouble::kill:
                checkAfterKill(attempt);
                break;
        }
    }
    // Everything up to this picture is in its own video, or else at the end of the one before.
    void checkSaved(const Attempt& attempt, int last) {
        const Gallery::Saved* const own = gallery_.find(attempt.id);
        const Gallery::Saved* const video = own ? own : host(attempt);
        REQUIRE(video);
        CHECK(video->seen.pictures.back() >= last);
    }
    // Only what was taken in the last two seconds before the end of the game may be missing, and as always what came before the
    // key frame that begins the file.
    void checkAfterKill(const Attempt& attempt) {
        const auto kill = std::ranges::find_if(g_.kills, [&](Nanos when) { return when >= attempt.pictures.front().taken; });
        if (kill == g_.kills.end()) return checkSaved(attempt, attempt.pictures.back().number);
        const auto isNew = [&](const Attempt::Picture& picture) { return picture.taken > *kill - 2 * kSecond; };
        const auto uncertain = std::ranges::find_if(attempt.pictures, isNew);
        if (uncertain != attempt.pictures.begin()) {
            const int certain = std::prev(uncertain)->number;
            const bool ownFile = attempt.keyFrame <= attempt.pictures.back().number;
            if (!ownFile || certain >= attempt.keyFrame) checkSaved(attempt, certain);
        }
        const Gallery::Saved* const own = gallery_.find(attempt.id);
        if (!own || own->seen.pictures.back() >= attempt.pictures.back().number) return;
        t_.recovered += 1;
        const auto last = std::ranges::find(attempt.pictures, own->seen.pictures.back(), &Attempt::Picture::number);
        t_.worstLoss = std::max(t_.worstLoss, *kill - last->taken);
    }

    const Game& g_;
    const Gallery& gallery_;
    Trouble trouble_;
    Totals& t_;
    std::vector<const Gallery::Saved*> shownIn_;  // for every picture of the game
};

}  // namespace

TEST_CASE("400 random games without faults: every wanted attempt is saved, and nothing else") {
    // An encoder that keeps up, one that is too slow, and two that do not listen to wishes for a key frame.
    const Codec codecs[] = {
        {}, {.quickest = 25, .slowest = 45, .inside = 2}, {.inside = 4, .deaf = 0.5}, {.inside = 12, .deaf = 1}};
    Totals totals[std::size(codecs)];
    for (std::uint64_t seed = 1; seed <= 400; ++seed) {
        CAPTURE(seed);
        const std::size_t kind = seed % std::size(codecs);
        Game game(seed, codecs[kind]);
        Player(game).play(60 * kSecond);
        game.settle();
        CHECK(game.problems.empty());
        Check(game, Trouble::none, totals[kind]).run();
    }
    // When the encoder listens, attempts begin on time and nothing piles up: a video and its note for the running file, the one
    // before it, and those that wait to be saved.
    CHECK(totals[0].latestStart <= 100 * kMillisecond);
    CHECK(totals[0].mostFiles <= 12);
    for (const Totals& kind : totals) {  // the games have what they are meant to test
        CHECK(kind.videos > 300);
        CHECK(kind.byHand > 100);
        CHECK(kind.laterParts > 10);
    }
    CHECK(totals[3].guests > 20);
}

TEST_CASE("400 games with encoders that die and a disk that is full") {
    Totals dying, full;
    std::map<Problem, int> problems;
    for (std::uint64_t seed = 1; seed <= 400; ++seed) {
        CAPTURE(seed);
        const bool fullDisk = seed % 2 == 0;
        Game game(100'000 + seed, {.deaf = seed % 3 == 0 ? 1.0 : 0.0, .dies = fullDisk ? 0.0 : 0.2});
        Player player(game);
        for (int second = 0; second < 60; ++second) {
            if (game.random.chance(0.03)) game.files.free = 100'000'000;
            if (fullDisk && game.random.chance(0.05)) game.files.full = true;
            if (game.random.chance(0.5)) game.files.makeRoom();
            player.play(kSecond);
        }
        game.files.makeRoom();
        game.settle();
        if (fullDisk) {  // what could not be finished then is finished at the next start
            game.nextStart(false);
            game.settle();
        }
        Check(game, fullDisk ? Trouble::disk : Trouble::encoders, fullDisk ? full : dying).run();
        for (const Problem problem : game.problems) problems[problem] += 1;
    }
    CHECK(problems[Problem::encoderFailed] > 3);
    CHECK(problems[Problem::spaceRanOut] > 100);
    CHECK(problems[Problem::cannotWrite] > 50);
    for (const Totals& kind : {dying, full}) {
        CHECK(kind.videos > 500);
        CHECK(kind.guests > 10);
        CHECK(kind.lost > 20);
    }
}

TEST_CASE("300 games that are killed or lose their power") {
    Totals totals;
    for (std::uint64_t seed = 1; seed <= 300; ++seed) {
        CAPTURE(seed);
        Game game(200'000 + seed, {.deaf = seed % 3 == 0 ? 1.0 : 0.0});
        Player(game).play(game.random.ms(1'000, 40'000));
        game.pass(game.random.ms(0, 17));
        game.nextStart(seed % 2 == 0);
        Player(game).play(15 * kSecond);
        game.settle();
        Check(game, Trouble::kill, totals).run();
    }
    CHECK(totals.worstLoss <= 2 * kSecond);
    CHECK(totals.recovered > 10);
    CHECK(totals.guests > 10);
}

TEST_CASE("a game that ends at any single step on the disk") {
    Totals totals;
    for (std::uint64_t seed = 1; seed <= 8; ++seed) {
        CAPTURE(seed);
        for (int last = 0, steps = 1; last <= steps; ++last) {  // 0: it does not end. That counts the steps
            CAPTURE(last);
            Game game(300'000 + seed, {.deaf = 1});
            game.files.stepsLeft = last;
            Player(game).play(15 * kSecond);
            game.settle();
            if (last == 0) steps = game.files.steps;
            Check(game, Trouble::kill, totals).run();
        }
    }
    CHECK(totals.worstLoss <= 2 * kSecond);
    CHECK(totals.recovered > 5);
    CHECK(totals.laterParts > 10);
    CHECK(totals.guests > 10);
}
