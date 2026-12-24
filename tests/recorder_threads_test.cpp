// The whole recorder with all of its threads, on the pretend phone of recorder/phone.hpp.
#include <doctest/doctest.h>
#include <stdlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "android/files.hpp"
#include "core/recorder.hpp"
#include "core/sound_tap.hpp"
#include "recorder/phone.hpp"
#include "support/fake_media.hpp"
#include "support/freeze.hpp"
#include "support/log_lines.hpp"
#include "support/mp4_reader.hpp"

using namespace gdr;
using namespace gdr::test;
using Type = RecorderEvent::Type;

namespace {

constexpr int kRate = 44100;
constexpr LocalTime kClock{2026, 12, 22, 15, 30, 12};

// No call on the game's thread may take longer. A frame has 16 ms, but this PC is often busy. Waiting for a thread of ours would take
// several times as long.
constexpr Nanos kNoWait = 50 * kMillisecond;

struct Video {
    std::vector<int> pictures;  // the numbers of the game's pictures
    std::vector<Nanos> times;
    Nanos length = 0;
    std::int64_t sounds = 0;
};

Video watch(const std::string& path) {
    const auto file = openFile(path);
    REQUIRE_MESSAGE(file, path);
    const auto movie = readFinished(**file);
    REQUIRE_MESSAGE(movie, path);
    REQUIRE(movie->video);
    Video video;
    for (const ReadSample& sample : movie->video->samples) {
        video.pictures.push_back(fakeNumber(**file, sample.at, true));
        video.times.push_back(Nanos(sample.time) * kSecond / movie->video->scale);
    }
    video.length = Nanos(movie->video->length) * kSecond / movie->video->scale;
    video.sounds = movie->sound ? std::ssize(movie->sound->samples) : 0;
    return video;
}

// The game, its sound and the player. All of it on this thread but the mixer.
class Game {
public:
    explicit Game(RecorderSetup::Switches switches = {}) : switches_(switches) {
        newPhone();
        char name[] = "/tmp/gdr-recorder-XXXXXX";
        REQUIRE(mkdtemp(name));
        folder = name;
        phone().gallery = folder + "/gallery";
        phone().makeGameCurrent();
        options = {.video = {.shortSide = 1080, .fps = 60}, .sound = tap_.get(), .mixerRate = kRate};
        mixer_ = std::thread([this] { mix(); });
    }
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;
    ~Game() {
        phone().encoderStuck = false;
        phone().chipStuck = false;
        for (Gate* gate : {&phone().list, &phone().opening, &phone().ending, &phone().drawing, &phone().soundOpening,
                           &phone().soundEncoding, &phone().saving}) {
            gate->open();
        }
        if (recorder) (void)recorder->finish(30 * kSecond);
        recorder.reset();
        mixing_ = false;
        mixer_.join();
        for (const std::string& fault : phone().faults()) FAIL_CHECK(fault);
        CHECK(phone().encoders == 0);
        CHECK(phone().soundEncoders == 0);
        std::filesystem::remove_all(folder);
    }

    void open() { recorder = makeRecorder({.folder = folder, .javaVm = nullptr, .switches = switches_}); }
    // As after a crash or a restart: the new one knows only what is on the disk.
    void openAgain() {
        recorder.reset();
        events.clear();
        open();
    }

    // One picture of the game, in time.
    void frame() {
        next_ = std::max(next_ + kSecond / 60, steadyNow());
        std::this_thread::sleep_for(std::chrono::nanoseconds(next_ - steadyNow()));
        const Nanos now = steadyNow();
        picture += 1;
        drawn[picture] = now;
        phone().draw(picture);
        recorder->frame(now);
        longest = std::max(longest, steadyNow() - now);
        listen();
    }
    void listen() {
        for (RecorderEvent& event : recorder->takeEvents()) events.push_back(std::move(event));
    }
    bool playUntil(const std::function<bool()>& done, Nanos atMost = 20 * kSecond) {
        const Nanos end = steadyNow() + atMost;
        while (!done() && steadyNow() < end) frame();
        return done();
    }
    void play(Nanos time) {
        const Nanos end = steadyNow() + time;
        while (steadyNow() < end) frame();
    }
    bool startsRecording() {
        return playUntil([this] { return recording(); });
    }

    WorkId start() { return cut({}); }
    void stop(const WorkId& id, FileEnd how = FileEnd::keep) { order({.end = FileOrder::End{id, how}}); }
    WorkId cut(std::optional<FileOrder::End> end) {
        number += 1;
        const WorkId id{.started = kClock, .number = number};
        order({.end = end, .start = FileStart{id, "Test"}});
        return id;
    }
    void order(const FileOrder& what) {
        const Nanos begun = steadyNow();
        recorder->order(what, options);
        longestOrder = std::max(longestOrder, steadyNow() - begun);
    }

    bool recording() const { return recorder->state() == RecorderState::recording; }
    int count(Type type) const { return int(std::ranges::count(events, type, &RecorderEvent::type)); }
    RecorderEvent only(Type type) const {
        REQUIRE(count(type) == 1);
        return *std::ranges::find(events, type, &RecorderEvent::type);
    }
    std::string saved(const WorkId& id) const {  // the whole path
        for (const RecorderEvent& event : events) {
            if (event.type == Type::saved && event.id == id) return phone().gallery + "/" + event.fileName;
        }
        return {};
    }
    Video videoOf(const WorkId& id) {
        REQUIRE(playUntil([&] { return !saved(id).empty(); }));
        return watch(saved(id));
    }
    std::vector<std::string> unfinished() const {
        std::vector<std::string> names;
        for (const auto& entry : std::filesystem::directory_iterator(folder + "/unfinished")) names.push_back(entry.path().filename());
        std::ranges::sort(names);
        return names;
    }

    std::string folder;
    std::unique_ptr<Recorder> recorder;
    RecordingOptions options;
    std::vector<RecorderEvent> events;
    std::map<int, Nanos> drawn;  // when each picture was
    int picture = 0;
    int number = 0;
    Nanos longest = 0;           // time in frame()
    Nanos longestOrder = 0;

private:
    // A tone without a pause, so that every hole in the sound shows.
    void mix() {
        constexpr int kBlock = 512;
        std::vector<float> block(kBlock * 2);
        const Nanos begin = steadyNow();
        for (std::int64_t at = 0; mixing_; at += kBlock) {
            for (std::int64_t i = 0; i < kBlock; i += 1) {
                block[std::size_t(i) * 2] = block[std::size_t(i) * 2 + 1] = (at + i) / 32 % 2 == 0 ? 0.5f : -0.5f;
            }
            std::this_thread::sleep_for(std::chrono::nanoseconds(begin + at * kSecond / kRate - steadyNow()));
            tap_->push(block.data(), kBlock, 2, steadyNow());
        }
    }

    const RecorderSetup::Switches switches_;
    const std::unique_ptr<SoundTap> tap_ = std::make_unique<SoundTap>();
    std::atomic<bool> mixing_ = true;
    std::thread mixer_;
    Nanos next_ = 0;
};

// Each picture is shown when the game drew it, never much earlier, and the video begins with a new one.
void checkPictures(const Game& game, const Video& video) {
    REQUIRE_FALSE(video.pictures.empty());
    CHECK(std::ranges::is_sorted(video.pictures));
    const Nanos zero = game.drawn.at(video.pictures.front());
    int early = 0;
    for (std::size_t i = 0; i < video.pictures.size(); i += 1) {
        const Nanos drawn = game.drawn.at(video.pictures[i]) - zero;
        if (drawn > video.times[i] + 40 * kMillisecond) early += 1;
    }
    CHECK(early == 0);
}

}  // namespace

TEST_CASE("a whole recording") {
    Game game;
    game.open();
    CHECK(game.recorder->support() == Problem::none);
    CHECK(game.recorder->supportDetail() == "14");
    for (const int fps : {60, 30}) {
        CAPTURE(fps);
        game.options.video.fps = fps;
        game.events.clear();
        CHECK(game.recorder->state() == RecorderState::idle);
        const WorkId id = game.start();
        CHECK(game.recorder->state() == RecorderState::starting);
        for (int i = 0; i < 1000 && !game.recording(); i += 1) {
            CHECK(game.events.empty());
            game.frame();
        }
        const int first = game.picture;
        CHECK(game.only(Type::started).id == id);  // in the same frame()
        game.play(1500 * kMillisecond);
        const Nanos length = steadyNow() - game.drawn[first];
        game.stop(id);
        CHECK(game.recorder->state() == RecorderState::idle);

        const Video video = game.videoOf(id);
        CHECK(game.events.size() == 2);
        CHECK(game.only(Type::saved).problem == Problem::none);
        CHECK(game.only(Type::saved).folder.empty());
        CHECK(video.pictures.front() == first);
        CHECK(std::abs(video.length - length) < 60 * kMillisecond);
        checkPictures(game, video);
        CHECK(std::abs(video.sounds * 1024 * kSecond / kRate - video.length) < 80 * kMillisecond);
        CHECK(game.unfinished().empty());
    }
}

TEST_CASE("a cut: the new file begins with a picture after the order, and the encoder stays open") {
    Game game;
    game.open();
    std::vector<WorkId> ids{game.start()};
    REQUIRE(game.startsRecording());
    std::vector<int> last;  // picture before each cut
    for (const FileEnd how : {FileEnd::keep, FileEnd::drop, FileEnd::keep}) {
        game.play(600 * kMillisecond);
        last.push_back(game.picture);
        ids.push_back(game.cut(FileOrder::End{ids.back(), how}));
        CHECK(game.recording());
    }
    game.play(600 * kMillisecond);
    game.stop(ids.back());
    const Video first = game.videoOf(ids[0]), third = game.videoOf(ids[2]), fourth = game.videoOf(ids[3]);
    CHECK(game.count(Type::saved) == 3);
    CHECK(game.saved(ids[1]).empty());
    CHECK(game.count(Type::started) == 1);
    CHECK(phone().opened == 1);
    CHECK(third.pictures.front() > last[1]);
    CHECK(third.pictures.front() <= last[1] + 6);  // the key frame was asked for with the first picture
    CHECK(fourth.pictures.front() > last[2]);
    CHECK(fourth.pictures.front() <= last[2] + 6);
    CHECK(third.pictures.back() == fourth.pictures.front() - 1);  // nothing is lost between two files
    for (const Video& video : {first, third, fourth}) checkPictures(game, video);
    CHECK(game.unfinished().empty());
}

TEST_CASE("stop and start at once: both videos have picture and sound from their first moment") {
    Game game;
    game.open();
    const WorkId first = game.start();
    REQUIRE(game.startsRecording());
    game.play(kSecond);
    game.stop(first);
    const WorkId second = game.start();
    CHECK(game.recorder->state() == RecorderState::starting);
    REQUIRE(game.startsRecording());
    game.play(kSecond);
    game.stop(second);
    checkPictures(game, game.videoOf(first));
    checkPictures(game, game.videoOf(second));
    CHECK(game.count(Type::started) == 2);
    CHECK(phone().mostEncoders == 1);
    REQUIRE(game.playUntil([] { return phone().sounds().size() == 2; }));
    for (const Sound& sound : phone().sounds()) {
        CHECK(sound.samples > kRate * 9 / 10);
        CHECK(sound.firstLoud < kRate / 10);
        CHECK(sound.loud > sound.samples * 85 / 100);
    }
}

TEST_CASE("over before the first picture: nothing is left and nobody is told") {
    Game game;
    game.open();
    SUBCASE("without a frame") { game.stop(game.start()); }
    SUBCASE("after a frame or more") {  // each does one piece of the work
        for (int frames = 1; frames < 6; frames += 1) {
            const WorkId id = game.start();
            for (int i = 0; i < frames && !game.recording(); i += 1) game.frame();
            game.stop(id, FileEnd::drop);
            game.listen();
            game.events.clear();
        }
    }
    SUBCASE("while the encoder is being opened") {
        phone().opening.shut();
        const WorkId id = game.start();
        REQUIRE(game.playUntil([] { return phone().opening.waiting() == 1; }));
        game.stop(id);
        phone().opening.open();
    }
    SUBCASE("while the sound encoder is being opened") {
        phone().opening.shut();
        phone().soundOpening.shut();
        const WorkId id = game.start();
        REQUIRE(game.playUntil([] { return phone().soundOpening.waiting() == 1; }));
        game.stop(id);
        phone().soundOpening.open();
        phone().opening.open();
    }
    CHECK(game.recorder->state() == RecorderState::idle);
    game.play(300 * kMillisecond);
    CHECK(game.events.empty());
    CHECK(game.unfinished().empty());
    CHECK(phone().marks() == 0);

    const WorkId next = game.start();  // and the next one works
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(next);
    checkPictures(game, game.videoOf(next));
}

TEST_CASE("a start before the encoders are known waits for them, and the game goes on") {
    Game game;
    phone().list.shut();
    game.open();
    const WorkId given = game.start();
    game.play(300 * kMillisecond);
    game.stop(given);
    const WorkId id = game.start();
    game.play(300 * kMillisecond);
    CHECK(game.recorder->state() == RecorderState::starting);
    CHECK(phone().opened == 0);
    phone().list.open();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(id);
    checkPictures(game, game.videoOf(id));
    CHECK(game.events.size() == 2);
    CHECK(game.unfinished().empty());
}

TEST_CASE("an encoder that never answers while it is opened: one message, and the next recording starts beside it") {
    Game game;
    game.open();
    phone().opening.shut();
    const WorkId id = game.start();
    const Nanos begun = steadyNow();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    CHECK(steadyNow() - begun > 7 * kSecond);
    CHECK(game.only(Type::notStarted).id == id);
    CHECK(game.only(Type::notStarted).problem == Problem::encoderBusy);
    CHECK(game.recorder->state() == RecorderState::idle);
    game.stop(id);  // the answer of the game part

    const WorkId next = game.start();
    REQUIRE(game.playUntil([] { return phone().opening.waiting() == 2; }));  // the first one still hangs there
    phone().opening.open();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(next);
    checkPictures(game, game.videoOf(next));
    CHECK(game.events.size() == 3);
    CHECK(game.unfinished().empty());
}

TEST_CASE("what keeps a recording from starting is told once") {
    Game game;
    Problem expected = Problem::none;
    SUBCASE("no encoder") {
        phone().encoderExists = false;
        expected = Problem::noEncoder;
    }
    SUBCASE("an encoder that takes nothing") {
        phone().encoderOpens = false;
        expected = Problem::encoderBusy;
    }
    SUBCASE("no second OpenGL context") {
        phone().secondContext = false;
        expected = Problem::graphicsFailed;
    }
    SUBCASE("too little space to start") {
        phone().freeBytes = 599'999'999;
        expected = Problem::noSpace;
    }
    SUBCASE("not even the space that always stays free") {
        phone().freeBytes = 1'000'000;
        expected = Problem::noSpace;
    }
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    CHECK(game.recorder->state() == RecorderState::idle);
    game.stop(id);
    game.play(400 * kMillisecond);
    CHECK(game.events.size() == 1);
    CHECK(game.only(Type::notStarted).id == id);
    CHECK(game.only(Type::notStarted).problem == expected);
    CHECK(game.unfinished().empty());
    if (expected == Problem::noSpace) CHECK(phone().opened == 0);
}

// So many lines of the log have this text.
int linesWith(const LogLines& log, const std::string& text) {
    return int(std::ranges::count_if(log.lines(), [&](const std::string& line) { return line.contains(text); }));
}

TEST_CASE("a recording that ends by itself is told once, and what it has is saved") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    Problem expected = Problem::none;
    SUBCASE("the encoder fails") {
        phone().encoderFailsAfter = 0;
        expected = Problem::encoderFailed;
    }
    SUBCASE("the space runs out") {
        phone().freeBytes = 499'999'999;
        expected = Problem::spaceRanOut;
    }
    SUBCASE("the game has a new OpenGL context") {
        phone().newGameContext();
        expected = Problem::graphicsFailed;
    }
    REQUIRE(game.playUntil([&] { return !game.recording(); }));
    CHECK(game.only(Type::ended).id == id);
    CHECK(game.only(Type::ended).problem == expected);
    game.stop(id);
    phone().encoderFailsAfter = -1;
    phone().freeBytes = 10'000'000'000;
    const WorkId next = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(next);
    checkPictures(game, game.videoOf(id));
    checkPictures(game, game.videoOf(next));
    CHECK(game.count(Type::ended) == 1);
    CHECK(game.count(Type::noSound) == 0);
    CHECK(linesWith(log, "recording: it ends by itself: ") == 1);
    CHECK(linesWith(log, "recording: the end of the ") == 0);  // neither for this one nor for the normal one after it
}

TEST_CASE("why a recording ended is told in the frame that finds out, and never of one that has another after it") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId first = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    phone().encoderFailsAfter = 0;
    // The game stands still, so only the recorder's own threads know that it has failed.
    for (int i = 0; i < 200 && linesWith(log, "recording: it ends by itself: ") == 0; i += 1) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(linesWith(log, "recording: it ends by itself: ") == 1);
    game.listen();
    CHECK(game.count(Type::ended) == 0);
    SUBCASE("a cut comes before that frame") {
        const WorkId next = game.cut(FileOrder::End{first, FileEnd::keep});
        CHECK(game.recording());
        game.frame();
        CHECK(!game.recording());
        CHECK(game.only(Type::ended).id == next);
        game.stop(next);
    }
    SUBCASE("a stop and a start come before that frame") {
        game.stop(first);
        phone().encoderFailsAfter = -1;
        const WorkId next = game.start();
        REQUIRE(game.startsRecording());
        game.play(300 * kMillisecond);
        CHECK(game.recording());
        game.stop(next);
        checkPictures(game, game.videoOf(next));
        CHECK(game.count(Type::ended) == 0);
    }
    checkPictures(game, game.videoOf(first));
    CHECK(game.count(Type::notStarted) == 0);
}

TEST_CASE("a best and the retry in one frame: the verdict is with the attempt that earned it") {
    Game game;
    game.open();
    const auto attempt = [](int number) { return WorkId{.started = kClock, .mode = Mode::automatic, .number = number}; };
    game.order({.start = FileStart{attempt(1), "Test"}});
    REQUIRE(game.startsRecording());
    for (int number = 1; number < 6; number += 1) {
        game.play(400 * kMillisecond);
        const bool best = number % 2 == 1;
        if (best) game.order({.mark = FileOrder::Mark{attempt(number), {number * 10}}});
        game.order({.end = FileOrder::End{attempt(number), best ? FileEnd::keep : FileEnd::drop}, .start = FileStart{attempt(number + 1), "Test"}});
    }
    game.play(400 * kMillisecond);
    game.order({.end = FileOrder::End{attempt(6), FileEnd::drop}});
    REQUIRE(game.playUntil([&] { return game.count(Type::saved) == 3 && game.unfinished().empty(); }));
    game.play(300 * kMillisecond);
    CHECK(game.count(Type::saved) == 3);
    for (const RecorderEvent& event : game.events) {
        if (event.type != Type::saved) continue;
        CHECK(event.id.number % 2 == 1);
        CHECK(event.verdict == Verdict{event.id.number * 10});
        checkPictures(game, watch(phone().gallery + "/" + event.fileName));
    }
    CHECK(phone().opened == 1);
}

TEST_CASE("an encoder that breaks around the stop: the log says once why the end of the video is missing") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    std::string why;
    SUBCASE("it gives nothing any more shortly before") {
        phone().encoderStuck = true;
        game.play(400 * kMillisecond);
        game.stop(id);
        why = "the pretend encoder is silent with 12 pictures inside";
    }
    SUBCASE("it fails with the last pictures") {
        phone().drawing.shut();  // so that the encoder's thread cannot find out before the stop
        REQUIRE(game.playUntil([] { return phone().drawing.waiting() == 1; }));
        phone().encoderFailsAfter = 0;
        game.stop(id);
        phone().drawing.open();
        why = "the pretend encoder has failed";
    }
    checkPictures(game, game.videoOf(id));
    CHECK(game.playUntil([] { return phone().encoders == 0; }, 5 * kSecond));
    CHECK(linesWith(log, "warn recording: the end of the pictures: " + why) == 1);
    CHECK(linesWith(log, "the end of the pictures") == 1);
    CHECK(linesWith(log, "it ends by itself") == 0);
    CHECK(game.count(Type::ended) == 0);
}

TEST_CASE("the graphics chip does not finish reading the pictures for a while, and the game goes on drawing") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    phone().chipStuck = true;
    SUBCASE("then the recording goes on") {
        game.play(3300 * kMillisecond);
        CHECK(linesWith(log, "is still being read") == 3);  // all but the one on show
        phone().chipStuck = false;
        const int before = game.picture;
        game.play(5500 * kMillisecond);  // without a new picture the file thread would have ended it by then
        CHECK(game.recording());
        game.stop(id);
        const Video video = game.videoOf(id);
        checkPictures(game, video);
        std::vector<int> different = video.pictures;
        different.erase(std::ranges::unique(different).begin(), different.end());
        CHECK(std::ranges::count_if(different, [&](int picture) { return picture > before + 15; }) > 100);
        CHECK(game.count(Type::ended) == 0);
        CHECK(linesWith(log, "has been read and is used again") == 3);
    }
    SUBCASE("and never again: it ends by itself, and the message does not blame the encoder") {
        REQUIRE(game.playUntil([&] { return !game.recording(); }));
        CHECK(game.only(Type::ended).problem == Problem::graphicsFailed);
        CHECK(game.only(Type::ended).detail == "the graphics chip does not finish reading the pictures");
        game.stop(id);
        checkPictures(game, game.videoOf(id));
        CHECK(linesWith(log, "it ends by itself") == 1);
        CHECK(linesWith(log, "the end of the pictures") == 0);
    }
}

TEST_CASE("after the file thread has failed every start is told to be impossible, once, and opens nothing") {
    const LogLines log;
    Game game;
    game.open();
    phone().notesThrow = true;
    const WorkId first = game.start();
    REQUIRE(game.playUntil([&] { return linesWith(log, "the file thread has failed") == 1; }));
    game.play(300 * kMillisecond);
    game.stop(first);
    phone().notesThrow = false;
    game.play(300 * kMillisecond);
    const int opened = phone().opened;
    for (int i = 0; i < 2; i += 1) {
        game.events.clear();
        const WorkId id = game.start();
        REQUIRE(game.playUntil([&] { return !game.events.empty(); }, 2 * kSecond));
        CHECK(game.recorder->state() == RecorderState::idle);
        game.stop(id);
        game.play(300 * kMillisecond);
        CHECK(game.events.size() == 1);
        CHECK(game.only(Type::notStarted).id == id);
        CHECK(game.only(Type::notStarted).problem == Problem::cannotWrite);
    }
    CHECK(phone().opened == opened);
    CHECK(phone().marks() == 0);
}

TEST_CASE("the file thread fails while something records: that ends it, and the player hears once that nothing could be saved") {
    for (const bool packets : {true, false}) {  // whether some come that could find out as well
        for (const bool frame : {true, false}) {  // before the order to end
            for (const FileEnd how : {FileEnd::keep, FileEnd::drop}) {
                CAPTURE(packets);
                CAPTURE(frame);
                CAPTURE(int(how));
                const LogLines log;
                Game game;
                game.open();
                if (!packets) game.options.sound = nullptr;
                const WorkId id = game.start();
                REQUIRE(game.startsRecording());
                game.play(300 * kMillisecond);
                if (!packets) {
                    phone().encoderStuck = true;
                    game.play(100 * kMillisecond);
                }
                phone().notesThrow = true;
                game.order({.mark = FileOrder::Mark{id, {50}}});
                for (int i = 0; i < 400 && linesWith(log, "the file thread has failed") == 0; i += 1) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                REQUIRE(linesWith(log, "error files: the file thread has failed") == 1);
                if (frame) {
                    game.frame();
                    CHECK_FALSE(game.recording());
                    CHECK(game.only(Type::ended).problem == Problem::cannotWrite);
                }
                game.stop(id, how);
                game.play(300 * kMillisecond);
                CHECK(game.recorder->state() == RecorderState::idle);
                CHECK(game.count(Type::ended) == (frame ? 1 : 0));
                CHECK(game.count(Type::lost) == (how == FileEnd::keep ? 1 : 0));
                CHECK(game.count(Type::saved) == 0);
                CHECK(linesWith(log, "recording: it ends by itself") <= 1);
            }
        }
    }
}

TEST_CASE("a start that fails when the recording is over already: the log does not miss pictures that there never were") {
    const LogLines log;
    Game game;
    game.open();
    phone().secondContext = false;
    phone().opening.shut();
    const WorkId id = game.start();
    REQUIRE(game.playUntil([] { return phone().opening.waiting() == 1; }));
    game.stop(id);
    phone().opening.open();
    CHECK(game.recorder->finish(5 * kSecond));
    CHECK(linesWith(log, "report of " + workVideoFile(id)) == 1);
    CHECK(linesWith(log, "the end of the pictures") == 0);
    CHECK(linesWith(log, "warn recording: ") == 0);
}

TEST_CASE("a new OpenGL context while the encoder is being opened never gets our pictures") {
    Game game;
    game.open();
    phone().opening.shut();
    const WorkId id = game.start();
    REQUIRE(game.playUntil([] { return phone().opening.waiting() == 1; }));
    phone().newGameContext();
    phone().opening.open();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    CHECK(game.only(Type::notStarted).problem == Problem::graphicsFailed);
    game.stop(id);
    game.play(200 * kMillisecond);
    CHECK(game.events.size() == 1);
    CHECK(game.unfinished().empty());
}

TEST_CASE("a new OpenGL context or a new window size in the first frames of a start: the recording starts") {
    for (const bool known : {true, false}) {  // whether the driver has been asked before the start
        // Look, mark, threads. A recording that has the mark ends with its context, that is another test.
        const int making = known ? 2 : 3;
        for (const bool context : {true, false}) {
            for (int frames = 0; frames < (context ? making : 6); frames += 1) {
                CAPTURE(known);
                CAPTURE(context);
                CAPTURE(frames);
                Game game;
                game.open();
                if (known) game.play(50 * kMillisecond);
                const WorkId id = game.start();
                for (int i = 0; i < frames; i += 1) game.frame();
                if (context) phone().otherGameContext();
                else phone().width = 400;
                CHECK(game.startsRecording());
                CHECK(game.count(Type::notStarted) == 0);
                CHECK(phone().marks() == 1);
                game.play(100 * kMillisecond);
                game.stop(id);
                CHECK(phone().marks() == 0);
                checkPictures(game, game.videoOf(id));
            }
        }
    }
}

TEST_CASE("a window without a size: the recording starts when it has one") {
    Game game;
    game.open();
    phone().opening.shut();
    const WorkId id = game.start();
    REQUIRE(game.playUntil([] { return phone().opening.waiting() == 1; }));
    phone().width = 0;
    phone().opening.open();
    game.play(300 * kMillisecond);
    CHECK(game.recorder->state() == RecorderState::starting);
    phone().width = 320;
    REQUIRE(game.startsRecording());
    const int first = game.picture;
    game.play(300 * kMillisecond);
    game.stop(id);
    CHECK(game.videoOf(id).pictures.front() == first);
}

TEST_CASE("a window without a size in the first frames of a start: the recording starts when it has one") {
    for (const bool known : {true, false}) {  // whether the driver has been asked before the start
        for (int frames = 0; frames < 4; frames += 1) {
            CAPTURE(known);
            CAPTURE(frames);
            const LogLines log;
            Game game;
            game.open();
            if (known) game.play(50 * kMillisecond);
            phone().opening.shut();
            const WorkId id = game.start();
            for (int i = 0; i < frames; i += 1) game.frame();
            phone().width = 0;
            phone().opening.open();
            game.play(200 * kMillisecond);
            CHECK(game.recorder->state() == RecorderState::starting);
            CHECK(game.events.empty());
            // Once, and only while something is still to be made that needs the size.
            CHECK(std::ranges::count(log.lines(), "info recording: the start waits, for the game's window has no size (EGL error 0x3000)") ==
                  (frames < (known ? 2 : 3) ? 1 : 0));
            phone().width = 320;
            CHECK(game.startsRecording());
            CHECK(phone().marks() == 1);
            game.play(100 * kMillisecond);
            game.stop(id);
            CHECK(phone().marks() == 0);
            checkPictures(game, game.videoOf(id));
        }
    }
}

TEST_CASE("a window that never gets a size: one message after 8 s, and it does not blame the encoder") {
    Game game;
    game.open();
    game.play(50 * kMillisecond);
    const WorkId id = game.start();
    SUBCASE("from the first frame on") {}
    SUBCASE("when everything else is ready") {
        phone().opening.shut();
        REQUIRE(game.playUntil([] { return phone().opening.waiting() == 1; }));
    }
    phone().width = 0;
    phone().opening.open();
    const Nanos begun = steadyNow();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    CHECK(steadyNow() - begun > 7 * kSecond);
    CHECK(game.only(Type::notStarted).id == id);
    CHECK(game.only(Type::notStarted).problem == Problem::graphicsFailed);
    CHECK(game.only(Type::notStarted).detail.contains("the game's window has no size (EGL error 0x3000)"));
    CHECK(game.recorder->state() == RecorderState::idle);
    game.stop(id);
    CHECK(phone().marks() == 0);
    phone().width = 320;
    const WorkId next = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(next);
    checkPictures(game, game.videoOf(next));
    CHECK(game.count(Type::notStarted) == 1);
    CHECK(game.unfinished().empty());
}

TEST_CASE("without sound the recording goes on, and that is told once") {
    Game game;
    game.open();
    bool some = false;
    SUBCASE("the game's sound cannot be reached") { game.options.sound = nullptr; }
    SUBCASE("there is no sound encoder") { phone().soundOpens = false; }
    SUBCASE("the sound encoder fails after a second") {
        phone().soundFailsAfter = kRate;
        some = true;
    }
    SUBCASE("the sound encoder gives nothing") { phone().soundSilent = true; }
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    REQUIRE(game.playUntil([&] { return game.count(Type::noSound) == 1; }));
    CHECK(game.events.front().type == Type::started);
    CHECK(game.only(Type::noSound).id == id);
    game.play(300 * kMillisecond);
    const WorkId next = game.cut(FileOrder::End{id, FileEnd::keep});
    const Nanos cut = steadyNow();
    const Video video = game.videoOf(id);
    CHECK(steadyNow() - cut < 2 * kSecond);  // the file does not wait for sound that never comes
    checkPictures(game, video);
    CHECK((video.sounds > 0) == some);
    CHECK(game.recording());
    game.stop(next);
    CHECK(game.videoOf(next).sounds == 0);
    CHECK(game.count(Type::noSound) == 1);
    CHECK(game.count(Type::ended) == 0);
}

TEST_CASE("sound that breaks off shortly before the recording ends: one message for one cause") {
    const LogLines log;
    Game game;
    game.open();
    WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    phone().soundFailsAfter = 0;
    const auto broken = [&] {
        return std::ranges::any_of(log.lines(), [](const std::string& line) { return line.contains("it goes on without sound"); });
    };
    SUBCASE("it ends by itself: only that is told") {
        REQUIRE(game.playUntil(broken));
        game.play(300 * kMillisecond);
        CHECK(game.count(Type::noSound) == 0);
        phone().encoderFailsAfter = 0;
        REQUIRE(game.playUntil([&] { return !game.recording(); }));
        CHECK(game.only(Type::ended).problem == Problem::encoderFailed);
        game.stop(id);
        game.play(1200 * kMillisecond);
        CHECK(game.count(Type::noSound) == 0);
    }
    SUBCASE("the player ends it: the video lacks its last sound, and that is told at once") {
        REQUIRE(game.playUntil(broken));
        SUBCASE("a few frames later") { game.play(100 * kMillisecond); }
        SUBCASE("before the next frame") {}
        CHECK(game.count(Type::noSound) == 0);
        game.stop(id);
        game.listen();
        CHECK(game.only(Type::noSound).id == id);
        game.play(1200 * kMillisecond);
        CHECK(game.count(Type::noSound) == 1);
        CHECK(game.count(Type::ended) == 0);
    }
    SUBCASE("it goes on, also in a new file: told within a second or so") {
        REQUIRE(game.playUntil(broken));
        const Nanos since = steadyNow();
        game.play(100 * kMillisecond);
        const WorkId first = std::exchange(id, game.cut(FileOrder::End{id, FileEnd::keep}));
        REQUIRE(game.playUntil([&] { return game.count(Type::noSound) == 1; }, 3 * kSecond));
        CHECK(steadyNow() - since > 900 * kMillisecond);
        CHECK(game.only(Type::noSound).id == id);
        game.stop(id);
        checkPictures(game, game.videoOf(first));
        CHECK(game.count(Type::noSound) == 1);
        CHECK(game.count(Type::ended) == 0);
    }
    checkPictures(game, game.videoOf(id));
}

TEST_CASE("a sound encoder that hangs: that is told once after 3 s, and nothing waits for it") {
    Game game;
    game.open();
    bool some = false, comesBack = false;
    Gate* gate = &phone().soundOpening;
    SUBCASE("while it is opened, for ever") {}
    SUBCASE("while it is opened, until the player has been told") { comesBack = true; }
    SUBCASE("in the middle") {
        gate = &phone().soundEncoding;
        some = true;
    }
    if (!some) gate->shut();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    if (some) {
        game.play(kSecond);
        gate->shut();
    }
    const Nanos begun = steadyNow();
    REQUIRE(game.playUntil([&] { return game.count(Type::noSound) == 1; }, 5 * kSecond));
    CHECK(steadyNow() - begun > 2500 * kMillisecond);
    CHECK(game.only(Type::noSound).id == id);
    const std::string file = game.folder + "/unfinished/" + workVideoFile(id);
    CHECK(game.playUntil([&] { return std::filesystem::exists(file) && std::filesystem::file_size(file) > 1000; }, kSecond));
    if (comesBack) {
        gate->open();
        // All the time that has passed would be a lot of silence at once.
        REQUIRE(game.playUntil([] { return phone().sounds().size() == 1; }, kSecond));
        CHECK(phone().sounds().front().samples == 0);
    }
    game.play(700 * kMillisecond);
    game.stop(id);
    const Nanos stopped = steadyNow();
    const Video video = game.videoOf(id);
    CHECK(steadyNow() - stopped < 2 * kSecond);  // less than FileThread::kEncoderDeadline
    checkPictures(game, video);
    CHECK(video.length > 2 * kSecond);
    CHECK((video.sounds > 0) == some);
    gate->open();
    game.play(200 * kMillisecond);
    CHECK(game.count(Type::noSound) == 1);
    CHECK(game.count(Type::ended) == 0);
}

TEST_CASE("a sound encoder that hangs for ever does not take the sound from the recordings after it") {
    const LogLines log;
    Game game;
    game.open();
    bool middle = false, told = false;
    SUBCASE("while it is opened, stopped before the player has been told") {}
    SUBCASE("while it is opened, stopped after that") { told = true; }
    SUBCASE("in the middle, stopped before the player has been told") { middle = true; }
    SUBCASE("in the middle, stopped after that") { middle = told = true; }
    Gate& gate = middle ? phone().soundEncoding : phone().soundOpening;
    if (!middle) gate.shut(1);  // only the first encoder hangs
    const WorkId first = game.start();
    REQUIRE(game.startsRecording());
    if (middle) {
        game.play(kSecond);
        gate.shut(1);
    }
    REQUIRE(game.playUntil([&] { return gate.waiting() == 1; }));
    if (told) REQUIRE(game.playUntil([&] { return game.count(Type::noSound) == 1; }, 5 * kSecond));
    else game.play(300 * kMillisecond);
    game.stop(first);

    const WorkId second = game.start();
    REQUIRE(game.startsRecording());
    game.play(5 * kSecond);  // it waits for 3 s, unless the first one was given up before
    CHECK(phone().soundEncoders == (middle ? 2 : 1));
    // The first one comes back while a lot is waiting in the tap, and must not take any of it.
    phone().soundEncoding.shut();
    REQUIRE(game.playUntil([&] { return phone().soundEncoding.waiting() == (middle ? 2 : 1); }));
    game.play(400 * kMillisecond);
    phone().soundOpening.open();
    game.play(100 * kMillisecond);
    phone().soundEncoding.open();
    game.play(kSecond);
    game.stop(second);
    const WorkId third = game.start();
    REQUIRE(game.startsRecording());
    game.play(kSecond);
    game.stop(third);

    checkPictures(game, game.videoOf(first));
    const Video video = game.videoOf(second);
    checkPictures(game, video);
    CHECK(video.sounds * 1024 * kSecond / kRate > video.length - 80 * kMillisecond);
    CHECK(game.videoOf(third).sounds > 0);
    REQUIRE(game.playUntil([] { return phone().sounds().size() == 3; }));
    std::vector<Sound> sounds = phone().sounds();
    std::ranges::sort(sounds, std::greater{}, &Sound::samples);
    const Sound& longest = sounds.front();  // that of the second recording
    CHECK(longest.firstLoud >= 0);
    CHECK(longest.firstLoud < (told ? kRate / 10 : kRate * 35 / 10));
    CHECK(longest.lastHole < (told ? kRate / 10 : kRate * 35 / 10));  // what was made while it waited had no room in the tap
    CHECK(game.count(Type::noSound) == (told ? 1 : 0));
    CHECK(game.count(Type::ended) == 0);
    CHECK(linesWith(log, "the next recording has waited for it in vain") == (told ? 0 : 1));
}

TEST_CASE("sound that has to wait for the recording before is late, but not missing") {
    Game game;
    game.open();
    phone().soundOpening.shut();
    const WorkId first = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(first);
    const WorkId second = game.start();
    REQUIRE(game.startsRecording());
    game.play(2300 * kMillisecond);  // more than a sound encoder may be silent, less than one waits for the recording before
    phone().soundOpening.open();
    game.play(kSecond);
    game.stop(second);
    const Video video = game.videoOf(second);
    checkPictures(game, video);
    CHECK(std::abs(video.sounds * 1024 * kSecond / kRate - video.length) < 80 * kMillisecond);
    CHECK(game.count(Type::noSound) == 0);
}

TEST_CASE("a recording that is over before the one before it lets go of the sound: the log says why it has none") {
    const LogLines log;
    Game game;
    game.open();
    phone().soundOpening.shut();
    const WorkId first = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(first);
    const WorkId second = game.start();
    bool begun = true;
    SUBCASE("with pictures") {
        REQUIRE(game.startsRecording());
        game.play(300 * kMillisecond);
    }
    SUBCASE("before its first picture") {  // then there is no video that could lack it
        game.frame();
        begun = false;
    }
    game.stop(second);
    if (begun) {
        const Video video = game.videoOf(second);
        checkPictures(game, video);
        CHECK(video.sounds == 0);
    }
    phone().soundOpening.open();
    CHECK(game.recorder->finish(5 * kSecond));
    CHECK(linesWith(log, "the recording before let go of it") == (begun ? 1 : 0));
    CHECK(linesWith(log, "warn recording: the end of the sound: ") == (begun ? 1 : 0));
    CHECK(linesWith(log, "it goes on without sound") == 0);
    CHECK(game.count(Type::noSound) == 0);
}

TEST_CASE("an error of the sound encoder after the end is told as that, for the video has its sound") {
    const LogLines log;
    Game game;
    game.open();
    phone().soundEndFails = true;
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(id);
    CHECK(game.videoOf(id).sounds > 0);
    CHECK(game.recorder->finish(5 * kSecond));
    const auto has = [&](const std::string& text) {
        return std::ranges::any_of(log.lines(), [&](const std::string& line) { return line.contains(text); });
    };
    CHECK(has("warn recording: the end of the sound: sound encoder: the pretend end was not confirmed"));
    CHECK_FALSE(has("it goes on without sound"));
    CHECK(game.count(Type::noSound) == 0);
}

TEST_CASE("sound that breaks off right before the end: nothing is told when no video is left, or when the pictures ended with it") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    phone().soundFailsAfter = 0;
    const auto comes = [&](const std::string& line) {  // without a frame, so that the game does not hear of it before its order
        for (int i = 0; i < 400 && linesWith(log, line) == 0; i += 1) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(linesWith(log, line) == 1);
    };
    comes("it goes on without sound");
    SUBCASE("the video is dropped") { game.stop(id, FileEnd::drop); }
    SUBCASE("the pictures have ended as well") {
        phone().encoderFailsAfter = 0;
        comes("it ends by itself");
        game.stop(id);
        checkPictures(game, game.videoOf(id));
    }
    game.play(300 * kMillisecond);
    CHECK(game.count(Type::noSound) == 0);
    CHECK(game.count(Type::ended) == 0);
}

TEST_CASE("a silent video that nobody has told of yet says so when it is saved") {
    Game game;
    game.open();
    bool silent = true;
    Nanos length = 1500 * kMillisecond;  // less than a sound encoder is waited for
    SUBCASE("its sound encoder hangs") { phone().soundOpening.shut(); }
    SUBCASE("and it stays outside the gallery") {
        phone().soundOpening.shut();
        phone().galleryOpen = false;
    }
    SUBCASE("but one that short need not have any") {
        phone().soundOpening.shut();
        length = 500 * kMillisecond;
        silent = false;
    }
    SUBCASE("it has sound") { silent = false; }
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(length);
    game.stop(id);
    REQUIRE(game.playUntil([&] { return game.count(Type::saved) == 1; }));
    CHECK(game.only(Type::saved).silent == silent);
    CHECK(game.only(Type::saved).folder.empty() == phone().galleryOpen);
    CHECK(game.count(Type::noSound) == 0);
}

TEST_CASE("the end of a recording needs no further frame") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(id);
    for (int i = 0; i < 2000 && !game.unfinished().empty(); i += 1) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(game.unfinished().empty());
    game.listen();
    checkPictures(game, watch(game.saved(id)));
}

TEST_CASE("an encoder that never confirms the end: the video is saved, and the next recording works") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    phone().ending.shut();
    game.stop(id);
    const Nanos stopped = steadyNow();
    const WorkId next = game.start();
    checkPictures(game, game.videoOf(id));
    CHECK(steadyNow() - stopped > 2 * kSecond);
    REQUIRE(game.startsRecording());  // beside the encoder that hangs
    CHECK(phone().encoders == 2);
    phone().ending.open();
    game.play(300 * kMillisecond);
    game.stop(next);
    checkPictures(game, game.videoOf(next));
    CHECK(game.count(Type::ended) == 0);
}

TEST_CASE("an encoder that never comes to an end: after 10 s the log says so, once") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    phone().ending.shut();
    game.stop(id);
    const std::string line = "error recording: the encoders of " + workVideoFile(id) + " do not come to an end";
    game.play(9 * kSecond);
    CHECK(linesWith(log, line) == 0);
    game.play(4 * kSecond);
    CHECK(linesWith(log, line) == 1);
}

TEST_CASE("an encoder that takes no more pictures: the game goes on, and the recording ends by itself") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    phone().drawing.shut();
    game.longest = 0;
    REQUIRE(game.playUntil([&] { return !game.recording(); }));
    CHECK(game.longest < kNoWait);
    CHECK(game.only(Type::ended).problem == Problem::encoderFailed);
    game.stop(id);
    checkPictures(game, game.videoOf(id));
}

TEST_CASE("an encoder that gives nothing out: it goes away by itself before it is full, and the next recording has the only one") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    phone().encoderStuck = true;
    const Nanos stuck = steadyNow();
    REQUIRE(game.playUntil([&] { return !game.recording(); }));
    CHECK(steadyNow() - stuck > 2900 * kMillisecond);
    CHECK(game.only(Type::ended).problem == Problem::encoderFailed);
    CHECK(game.only(Type::ended).detail == "the pretend encoder is silent with 12 pictures inside");  // and not the file thread's words
    game.stop(id);
    CHECK(game.playUntil([] { return phone().encoders == 0; }, 2 * kSecond));  // although it still is stuck
    checkPictures(game, game.videoOf(id));

    phone().encoderStuck = false;
    const WorkId next = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(next);
    checkPictures(game, game.videoOf(next));
    CHECK(phone().mostEncoders == 1);
    CHECK(game.count(Type::ended) == 1);
    CHECK(game.count(Type::lost) == 0);
}

TEST_CASE("an encoder that never gives anything is tried after the others from then on") {
    const LogLines log;
    const auto count = [&](const std::string& text) {
        return std::ranges::count_if(log.lines(), [&](const std::string& line) { return line.contains(text); });
    };
    using Names = std::vector<std::string>;
    Game game;
    phone().encoderNames = {"broken.avc", "good.avc"};
    const auto next = [&] {
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        game.play(300 * kMillisecond);
        game.stop(id);
        checkPictures(game, game.videoOf(id));
    };
    const auto fails = [&] {  // by itself
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        REQUIRE(game.playUntil([&] { return !game.recording(); }));
        CHECK(game.only(Type::ended).id == id);
        CHECK(game.only(Type::ended).problem == Problem::encoderFailed);
        game.stop(id);
        game.events.clear();
    };
    const std::string noted = "took pictures and never gave anything", skipped = "is skipped while there are others";
    SUBCASE("silent for 3 s") {
        phone().silentEncoders = {"broken.avc"};
        game.open();
        fails();
        next();
        next();
        CHECK(phone().openedNames() == Names{"broken.avc", "good.avc", "good.avc"});
        CHECK(count(noted) == 1);
        CHECK(count("the encoder broken.avc " + noted) == 1);
        CHECK(count("the encoder broken.avc " + skipped) == 2);
    }
    SUBCASE("it does not confirm the end of a short recording") {
        phone().silentEncoders = {"broken.avc"};
        game.open();
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        game.play(200 * kMillisecond);
        game.stop(id);
        REQUIRE(game.playUntil([&] { return count(noted) == 1; }, 5 * kSecond));
        next();
        CHECK(phone().openedNames() == Names{"broken.avc", "good.avc"});
    }
    SUBCASE("its thread hangs, and the file thread gives up") {
        game.open();
        phone().insideEncoder = 1000;
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        game.play(100 * kMillisecond);
        phone().drawing.shut();
        REQUIRE(game.playUntil([&] { return !game.recording(); }));
        CHECK(game.only(Type::ended).detail.contains("the video encoder gave nothing"));
        CHECK(count(noted) == 1);
        game.stop(id);
        phone().insideEncoder = 2;
        phone().drawing.open();
        next();
        CHECK(phone().openedNames() == Names{"broken.avc", "good.avc"});
    }
    // The player stops before the file thread gives up, and then nobody hears from the encoder's thread any more.
    const auto hangsAndIsStopped = [&](Gate& gate, Nanos before, Nanos after) {
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        game.play(before);
        gate.shut();
        game.play(after);
        game.stop(id);
        game.play(4 * kSecond);  // more than FileThread::kEncoderDeadline
        CHECK(game.only(Type::lost).id == id);
        CHECK(game.count(Type::ended) == 0);
        CHECK(gate.waiting() == 1);
        game.events.clear();
    };
    SUBCASE("its thread hangs, and the player stops before the file thread gives up") {
        game.open();
        phone().insideEncoder = 1000;
        hangsAndIsStopped(phone().drawing, 100 * kMillisecond, 2500 * kMillisecond);
        SUBCASE("the next one waits for it") {}
        SUBCASE("the next one is stopped while it waits for it") {
            const WorkId id = game.start();
            game.play(500 * kMillisecond);
            CHECK_FALSE(game.recording());
            game.stop(id);
        }
        const WorkId second = game.start();
        REQUIRE(game.startsRecording());
        CHECK(phone().openedNames() == Names{"broken.avc", "good.avc"});
        CHECK(count("the encoder broken.avc " + noted) == 1);
        phone().insideEncoder = 2;
        phone().drawing.open();
        game.play(300 * kMillisecond);
        game.stop(second);
        checkPictures(game, game.videoOf(second));
        next();
        CHECK(phone().openedNames() == Names{"broken.avc", "good.avc", "good.avc"});
        CHECK(count(noted) == 1);
    }
    SUBCASE("the call that ends a short recording hangs") {
        phone().silentEncoders = {"broken.avc"};
        game.open();
        hangsAndIsStopped(phone().ending, 0, 150 * kMillisecond);
        for (int i = 0; i < 2; i += 1) {  // the end of the good one hangs as well, but it has given something
            const WorkId id = game.start();
            REQUIRE(game.startsRecording());
            game.play(300 * kMillisecond);
            game.stop(id);
            checkPictures(game, game.videoOf(id));
        }
        CHECK(phone().openedNames() == Names{"broken.avc", "good.avc", "good.avc"});
        CHECK(count(noted) == 1);
        CHECK(count("the encoder broken.avc " + noted) == 1);
    }
    SUBCASE("but not after an error that it has told") {
        game.open();
        phone().encoderFailsAfter = 0;
        fails();
        phone().encoderFailsAfter = -1;
        next();
        CHECK(phone().openedNames() == Names{"broken.avc", "broken.avc"});
        CHECK(count(noted) == 0);
        CHECK(count(skipped) == 0);
    }
    SUBCASE("and not when it has given something") {
        game.open();
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        game.play(300 * kMillisecond);
        phone().encoderStuck = true;
        REQUIRE(game.playUntil([&] { return !game.recording(); }));
        game.stop(id);
        phone().encoderStuck = false;
        next();
        CHECK(phone().openedNames() == Names{"broken.avc", "broken.avc"});
        CHECK(count(noted) == 0);
    }
    SUBCASE("and not when it has given something in an earlier recording") {
        game.open();
        next();
        phone().encoderStuck = true;
        fails();
        phone().encoderStuck = false;
        next();
        CHECK(phone().openedNames() == Names{"broken.avc", "broken.avc", "broken.avc"});
        CHECK(count(noted) == 0);
        CHECK(count(skipped) == 0);
    }
    SUBCASE("there is no other: it is tried again") {
        phone().encoderNames = {};
        game.open();
        phone().encoderStuck = true;
        fails();
        phone().encoderStuck = false;
        next();
        CHECK(phone().openedNames() == Names{"", ""});
        CHECK(count(noted) == 1);
    }
    SUBCASE("the others cannot be opened: it is tried again") {
        phone().silentEncoders = {"broken.avc"};
        phone().refusingEncoders = {"good.avc", ""};
        game.open();
        fails();
        fails();
        CHECK(phone().openedNames() == Names{"broken.avc", "broken.avc"});
        CHECK(count(skipped) == 1);
    }
}

TEST_CASE("the start says when only a software encoder could be opened although the phone has a hardware one") {
    using Names = std::vector<std::string>;
    Game game;
    phone().encoderNames = {"hard.avc", "soft.avc"};
    phone().softwareEncoders = {"soft.avc"};
    Names opened{"soft.avc"};
    bool software = false;
    SUBCASE("it refuses") {
        phone().refusingEncoders = {"hard.avc"};
        software = true;
    }
    SUBCASE("it does not") { opened = {"hard.avc"}; }
    SUBCASE("another hardware one takes its place") {
        phone().encoderNames = {"hard.avc", "hard2.avc", "soft.avc"};
        phone().refusingEncoders = {"hard.avc"};
        opened = {"hard2.avc"};
    }
    SUBCASE("there is none") { phone().encoderNames = {"soft.avc"}; }
    SUBCASE("there is none, and the first of two refuses") {
        phone().encoderNames = {"soft2.avc", "soft.avc"};
        phone().softwareEncoders = {"soft.avc", "soft2.avc"};
        phone().refusingEncoders = {"soft2.avc"};
    }
    SUBCASE("nobody knows what kind Android has chosen") {
        phone().refusingEncoders = {"hard.avc", "soft.avc"};
        opened = {""};
    }
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    CHECK(game.only(Type::started).software == software);
    CHECK(phone().openedNames() == opened);
    game.stop(id);
}

TEST_CASE("two recordings that never started: none of them is called lost, however late their files are given up") {
    Game game;
    game.open();
    phone().opening.shut();
    const WorkId first = game.start();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));  // after 8 s
    CHECK(game.only(Type::notStarted).id == first);
    game.stop(first);
    phone().freeBytes = 1'000'000;
    const WorkId second = game.start();
    REQUIRE(game.playUntil([&] { return game.count(Type::notStarted) == 2; }, 2 * kSecond));
    game.stop(second);
    phone().freeBytes = 10'000'000'000;
    game.play(4 * kSecond);  // more than FileThread::kEncoderDeadline
    CHECK(game.count(Type::lost) == 0);
    CHECK(game.events.size() == 2);
    CHECK(game.unfinished().empty());
}

TEST_CASE("an encoder that gives nothing out for a while when the recording ends: its last pictures are waited for") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    const Nanos begun = game.drawn[game.picture];
    game.play(300 * kMillisecond);
    phone().encoderStuck = true;
    game.play(1200 * kMillisecond);
    const Nanos length = steadyNow() - begun;
    game.stop(id);
    game.play(400 * kMillisecond);
    phone().encoderStuck = false;
    const Video video = game.videoOf(id);
    checkPictures(game, video);
    CHECK(std::abs(video.length - length) < 60 * kMillisecond);
    CHECK(video.pictures.size() > 25);  // up to the break, and what was inside at its end
    CHECK(game.count(Type::ended) == 0);
}

TEST_CASE("a slow encoder that is full when the recording ends: all of its pictures are waited for") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    const Nanos begun = game.drawn[game.picture];
    game.play(300 * kMillisecond);
    phone().encoderNeeds = 300;
    game.play(2500 * kMillisecond);
    const Nanos length = steadyNow() - begun;
    const int last = game.picture;
    const auto whole = [&](const Video& video) {
        checkPictures(game, video);
        CHECK(std::abs(video.length - length) < 60 * kMillisecond);
        CHECK(video.pictures.back() >= last - 60);  // it was a second behind when it took the last one
        CHECK(video.sounds > 0);
    };
    const auto lines = [&](const std::string& text) {
        return std::ranges::count_if(log.lines(), [&](const std::string& line) { return line.contains(text); });
    };
    const Nanos stopped = steadyNow();
    SUBCASE("nothing else happens") {
        game.stop(id);
        whole(game.videoOf(id));
        CHECK(steadyNow() - stopped > 3 * kSecond);  // more than FileThread::kEncoderDeadline, or this test shows nothing
        CHECK(steadyNow() - stopped < 8 * kSecond);
        CHECK(game.playUntil([] { return phone().encoders == 0; }, 2 * kSecond));
    }
    const auto alsoWhole = [&](const WorkId& next) {
        REQUIRE(game.startsRecording());
        whole(game.videoOf(id));
        phone().encoderNeeds = 0;
        game.play(300 * kMillisecond);
        game.stop(next);
        const Video second = game.videoOf(next);
        checkPictures(game, second);
        CHECK(second.sounds > 0);
        CHECK(game.count(Type::saved) == 2);
        CHECK(game.count(Type::notStarted) == 0);
        CHECK(lines("never gave anything") == 0);  // slow is not silent
    };
    SUBCASE("so slow that it needs more than 10 s for them") {
        phone().encoderNeeds = 1000;
        game.stop(id);
        whole(game.videoOf(id));
        CHECK(steadyNow() - stopped > 11 * kSecond);  // or this test shows nothing
        CHECK(lines("do not come to an end") == 0);
    }
    SUBCASE("the next recording waits until it is done, for the phone has no second encoder") {
        phone().encodersAtOnce = 1;
        game.stop(id);
        SUBCASE("at once") {}
        SUBCASE("also when one between them was stopped before its turn") {
            const WorkId between = game.start();
            game.play(300 * kMillisecond);
            game.stop(between);
        }
        const Nanos ordered = steadyNow();
        const WorkId next = game.start();
        REQUIRE(game.playUntil([] { return phone().opened == 2; }, 8 * kSecond));
        CHECK(steadyNow() - ordered > 3200 * kMillisecond);  // more than it waits for one that gives nothing, or this test shows nothing
        CHECK(phone().mostEncoders == 1);
        CHECK(lines("a second one is opened beside it") == 0);
        alsoWhole(next);
    }
    SUBCASE("the next recording waits for 6 s and starts beside it, and both are whole") {
        phone().encoderNeeds = 700;
        game.stop(id);
        const WorkId next = game.start();
        REQUIRE(game.playUntil([] { return phone().opened == 2; }, 8 * kSecond));
        CHECK(steadyNow() - stopped > 5900 * kMillisecond);
        CHECK(steadyNow() - stopped < 7 * kSecond);  // a start has 8 s in all
        CHECK(phone().encoders == 2);
        CHECK(game.saved(id).empty());
        CHECK(lines("a second one is opened beside it") == 1);
        alsoWhole(next);
    }
    SUBCASE("the player leaves the app, and Android freezes it while the last pictures are on their way") {
        Nanos after = 0;
        SUBCASE("at once") { after = 50 * kMillisecond; }
        SUBCASE("a little later") { after = kSecond; }
        game.stop(id);
        { const Freeze freeze(after, 4 * kSecond); }
        whole(game.videoOf(id));
    }
    SUBCASE("the process ends: finish() keeps its time, and the next start saves what is there") {
        game.stop(id);
        CHECK_FALSE(game.recorder->finish(300 * kMillisecond));
        CHECK(steadyNow() - stopped < kSecond);
        CHECK(game.unfinished().size() == 2);
        CHECK(game.recorder->finish(20 * kSecond));  // and with enough time it is all there
        game.listen();
        whole(watch(game.saved(id)));
        CHECK(phone().encoders == 0);
    }
    CHECK(game.count(Type::ended) == 0);
    CHECK(game.count(Type::lost) == 0);
    CHECK(game.unfinished().empty());
    CHECK(lines("is closed") == game.count(Type::saved));
    CHECK(lines("the end of the pictures") == 0);
    CHECK(lines("its last packets are missing") == 0);
}

TEST_CASE("a recording that breaks before a file has begun: the player hears that nothing could be saved, once") {
    Game game;
    game.open();
    SUBCASE("before its first picture reaches the encoder") { phone().encoderBroken = true; }
    SUBCASE("and before the first one comes out") { phone().encoderFailsAfter = 0; }
    const WorkId id = game.start();
    REQUIRE(game.playUntil([&] { return game.count(Type::ended) == 1; }));
    CHECK(game.only(Type::ended).problem == Problem::encoderFailed);
    game.stop(id);
    REQUIRE(game.playUntil([&] { return game.count(Type::lost) > 0; }, 5 * kSecond));
    game.play(300 * kMillisecond);
    CHECK(game.only(Type::lost).id == id);
    CHECK(game.count(Type::started) == 1);
    CHECK(game.events.size() == 3);
    CHECK(game.unfinished().empty());
}

TEST_CASE("a recording that cannot start is told as that, also when its file is ended before the game has heard of it") {
    Game game;
    game.open();
    phone().encoderOpens = false;
    phone().opening.shut();
    const WorkId id = game.start();
    game.frame();
    phone().opening.open();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));  // it has failed by now
    const WorkId next = game.cut(FileOrder::End{id, FileEnd::keep});
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    game.stop(next);
    game.play(300 * kMillisecond);
    CHECK(game.only(Type::notStarted).id == next);
    CHECK(game.events.size() == 1);
    CHECK(game.unfinished().empty());
}

TEST_CASE("an end order for an older recording does not end the one that runs") {
    Game game;
    game.open();
    const WorkId held = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(held, FileEnd::hold);
    CHECK(game.recorder->state() == RecorderState::idle);
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.stop(held);
    CHECK(game.recording());
    checkPictures(game, game.videoOf(held));
    game.stop(id);
    checkPictures(game, game.videoOf(id));
}

TEST_CASE("the game stands still: the video keeps real time with the last picture") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(400 * kMillisecond);
    const int before = game.picture;
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    game.play(400 * kMillisecond);
    game.stop(id);
    const Video video = game.videoOf(id);
    checkPictures(game, video);
    CHECK(video.length > 1550 * kMillisecond);
    CHECK(std::ranges::count(video.pictures, before) > 30);
}

TEST_CASE("a window that has no size for seconds: the video keeps real time as when the game stands still") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    const Nanos begun = game.drawn[game.picture];
    game.play(400 * kMillisecond);
    phone().width = 0;
    const int before = game.picture;
    game.play(500 * kMillisecond);
    const WorkId next = game.cut(FileOrder::End{id, FileEnd::keep});  // its number waits for a picture
    game.play(5500 * kMillisecond);
    CHECK(game.recording());
    phone().width = 320;
    const int after = game.picture;
    game.play(400 * kMillisecond);
    const Nanos length = steadyNow() - begun;
    game.stop(next);
    const Video first = game.videoOf(id), second = game.videoOf(next);
    CHECK(game.count(Type::ended) == 0);
    checkPictures(game, first);
    checkPictures(game, second);
    CHECK(std::ranges::count(first.pictures, before) > 300);
    CHECK(second.pictures.front() > after);
    CHECK(second.pictures.front() <= after + 6);  // with the first key frame
    CHECK(std::abs(first.length + second.length - length) < 60 * kMillisecond);

    REQUIRE(game.recorder->finish(5 * kSecond));
    int leftOut = -1;  // is only for an encoder that is behind
    for (const std::string& line : log.lines()) {
        const std::size_t end = line.find(" left out, ");
        if (end != std::string::npos) leftOut = std::stoi(line.substr(line.rfind(' ', end - 1) + 1));
    }
    CHECK(leftOut >= 0);
    CHECK(leftOut < 30);
}

TEST_CASE("an encoder that is too slow gets new pictures and no repeats: the game does not stand still") {
    int nap = 0;
    SUBCASE("always") { nap = 45; }
    SUBCASE("now and then") {}
    Game game({.encoderNapMs = nap});
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    const Nanos begun = game.drawn[game.picture];
    for (int i = 0; i < 5; i += 1) {
        if (nap == 0) phone().drawing.shut();
        game.play(300 * kMillisecond);
        phone().drawing.open();
        if (i < 4) game.play(100 * kMillisecond);  // and stopped right after a break
    }
    const Nanos length = steadyNow() - begun;
    game.stop(id);
    const Nanos stopped = steadyNow();
    const Video video = game.videoOf(id);
    CHECK(steadyNow() - stopped < kSecond);  // it is not given a pile of work at the end
    checkPictures(game, video);
    CHECK(std::abs(video.length - length) < 60 * kMillisecond);
    std::vector<int> different = video.pictures;
    different.erase(std::ranges::unique(different).begin(), different.end());
    CHECK(video.pictures.size() > 25);
    CHECK(different.size() * 10 > video.pictures.size() * 9);
}

TEST_CASE("a game and an encoder that are both very slow: no repeats while the encoder is behind, and nothing is missing at the end") {
    int pause = 0;
    SUBCASE("the encoder can just follow the game") { pause = 160; }  // so there is a gap of ten places before every picture
    SUBCASE("the game is faster") { pause = 70; }
    Game game({.encoderNapMs = 150});
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    const int first = game.picture;
    const Nanos begun = game.drawn[first];
    while (steadyNow() - begun < 4 * kSecond) {
        std::this_thread::sleep_for(std::chrono::milliseconds(pause));
        game.frame();
    }
    const Nanos length = steadyNow() - begun;
    const int last = game.picture;
    game.stop(id);
    const Nanos stopped = steadyNow();
    const Video video = game.videoOf(id);
    CHECK(steadyNow() - stopped < 1500 * kMillisecond);  // long before FileThread::kEncoderDeadline closes the file without the rest
    checkPictures(game, video);
    CHECK(std::abs(video.length - length) < 60 * kMillisecond);
    std::vector<int> different = video.pictures;
    different.erase(std::ranges::unique(different).begin(), different.end());
    CHECK(different.size() * 4 > video.pictures.size() * 3);
    CHECK(different.back() >= last - 4);  // what happened at the end is in it
    CHECK(video.sounds > 0);
}

TEST_CASE("a picture whose place has a repeat already is shown in the next one, also when the encoder is behind by then") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));  // the encoder has the last one now
    phone().drawing.shut();
    phone().questionNap = 50;  // so the copy takes longer than SlotFiller::kQuiet, and a repeat takes the place and hangs
    game.longest = 0;
    game.frame();
    phone().questionNap = 0;
    REQUIRE(game.longest > 120 * kMillisecond);
    const int late = game.picture;
    game.frame();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    phone().drawing.open();
    game.play(300 * kMillisecond);
    game.stop(id);
    const Video video = game.videoOf(id);
    checkPictures(game, video);
    CHECK(std::ranges::contains(video.pictures, late));
}

TEST_CASE("the process ends by itself: finish() keeps its time on any thread, and the next start saves the video") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(500 * kMillisecond);
    std::atomic<bool> over = false;
    std::thread exits([&] {
        for (int i = 0; i < 2; i += 1) {
            const Nanos begun = steadyNow();
            CHECK_FALSE(game.recorder->finish(300 * kMillisecond));  // nobody has said what becomes of the file
            CHECK(steadyNow() - begun < 600 * kMillisecond);
        }
        over = true;
    });
    REQUIRE(game.playUntil([&] { return over.load(); }));
    exits.join();
    CHECK(game.count(Type::ended) == 0);
    CHECK(phone().encoders == 0);  // no codec of ours is at work while the process is taken apart
    CHECK(game.unfinished() == std::vector<std::string>{workVideoFile(id), workNoteFile(id)});

    game.openAgain();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    CHECK(game.only(Type::recovered).count == 1);
    checkPictures(game, watch(phone().gallery + "/" + game.only(Type::recovered).fileName));
    CHECK(game.unfinished().empty());
}

TEST_CASE("finish() on another thread while a recording is being started: it does not go on") {
    int making = 0;  // so often it was the frame that makes the recording
    for (int i = 0; i < 60; i += 1) {
        const int frames = i < 50 ? 1 : i % 5;               // before that frame, and other moments
        const Nanos wait = i < 50 ? i * 4000 : 100'000;  // after its beginning
        CAPTURE(frames);
        CAPTURE(wait);
        Game game;
        game.open();
        for (int idle = 0; idle < 2; idle += 1) game.frame();
        const WorkId id = game.start();
        for (int frame = 0; frame < frames; frame += 1) game.frame();
        if (!game.recording() && phone().encoders == 0) making += 1;
        std::atomic<Nanos> begun = 0;
        std::thread exits([&] {
            while (begun == 0) {
            }
            while (steadyNow() < begun + wait) {
            }
            (void)game.recorder->finish(20 * kMillisecond);
        });
        begun = steadyNow();
        game.recorder->frame(steadyNow());
        exits.join();
        const int started = (game.listen(), game.count(Type::started));
        for (int frame = 0; frame < 6; frame += 1) game.frame();
        CHECK(game.count(Type::started) == started);
        CHECK(game.playUntil([] { return phone().encoders == 0; }, 5 * kSecond));
        game.stop(id, FileEnd::drop);
    }
    CHECK(making >= 50);
}

TEST_CASE("the game's thread never waits for the threads of a recording") {
    Game game;
    game.open();
    game.play(100 * kMillisecond);
    game.longest = 0;
    Gate* gate = nullptr;
    SUBCASE("the encoder does not come to its end") { gate = &phone().ending; }
    SUBCASE("the encoder hangs while it is being opened") { gate = &phone().opening; }
    gate->shut();
    std::atomic<bool> over = false;
    std::thread opens([&] {  // so that a join fails here and does not hang
        for (const Nanos end = steadyNow() + 30 * kSecond; !over && steadyNow() < end;) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        gate->open();
    });
    for (int i = 0; i < 3; i += 1) {
        const WorkId id = game.start();
        if (gate == &phone().ending) CHECK(game.startsRecording());
        game.play(300 * kMillisecond);
        game.stop(id);
        game.play(100 * kMillisecond);
    }
    over = true;
    opens.join();
    game.play(200 * kMillisecond);
    CHECK(game.longest < kNoWait);
    CHECK(game.longestOrder < kNoWait);
}

TEST_CASE("nothing starts after finish()") {
    Game game;
    game.open();
    CHECK(game.recorder->finish(5 * kSecond));
    const WorkId id = game.start();
    game.play(200 * kMillisecond);
    CHECK_FALSE(game.recording());
    CHECK(phone().opened == 0);
    game.stop(id);
}

TEST_CASE("without a recording frames and orders do nothing") {
    Game game;
    game.open();
    game.play(50 * kMillisecond);
    game.stop(WorkId{});
    game.recorder->order({}, game.options);
    game.recorder->order({.mark = FileOrder::Mark{WorkId{}, Verdict{50}}}, game.options);
    game.play(100 * kMillisecond);
    CHECK(game.recorder->state() == RecorderState::idle);
    CHECK(game.events.empty());
    CHECK(phone().opened == 0);
}

TEST_CASE("a gallery that takes nothing: the video is kept, told with its folder, and brought there later") {
    Game game;
    game.open();
    phone().galleryOpen = false;
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(id);
    REQUIRE(game.playUntil([&] { return game.count(Type::saved) == 1; }));
    const RecorderEvent saved = game.only(Type::saved);
    CHECK(saved.problem == Problem::notInGallery);
    CHECK(saved.folder == game.folder + "/videos");
    CHECK(std::filesystem::exists(saved.folder + "/" + saved.fileName));
    CHECK(game.unfinished().empty());

    // Still shut. The player may not have seen the message, for the game can end right after a video is saved.
    for (int start = 0; start < 2; start += 1) {
        game.openAgain();
        game.play(300 * kMillisecond);
        CHECK(game.events.size() == 1);
        const RecorderEvent again = game.only(Type::saved);
        CHECK(again.id == WorkId{});
        CHECK(again.problem == Problem::notInGallery);
        CHECK(again.fileName == saved.fileName);
        CHECK(again.folder == saved.folder);
    }
    phone().galleryOpen = true;
    game.openAgain();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    CHECK(game.only(Type::recovered).count == 1);
    CHECK(game.only(Type::recovered).fileName == saved.fileName);
    CHECK(std::filesystem::is_empty(saved.folder));
}

TEST_CASE("several videos outside the gallery are one message at a start, and one that is new there goes before them") {
    Game game;
    game.open();
    phone().galleryOpen = false;
    std::vector<std::string> kept;
    for (int i = 0; i < 2; i += 1) {
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        game.play(200 * kMillisecond);
        game.stop(id);
        REQUIRE(game.playUntil([&] { return game.count(Type::saved) == i + 1; }));
        kept.push_back(game.events.back().fileName);
    }
    std::ranges::sort(kept);
    game.openAgain();
    game.play(300 * kMillisecond);
    CHECK(game.events.size() == 1);
    CHECK(game.only(Type::saved).fileName == kept.back());

    // Only the newest message of a title is shown, and a leftover may be told only this once.
    const WorkId left = game.start();
    REQUIRE(game.startsRecording());
    game.play(200 * kMillisecond);
    CHECK_FALSE(game.recorder->finish(400 * kMillisecond));  // nobody says what becomes of it
    game.openAgain();
    game.play(300 * kMillisecond);
    CHECK(game.events.size() == 1);
    CHECK(game.only(Type::saved).id == left);
    game.openAgain();  // now it is one of them
    game.play(300 * kMillisecond);
    CHECK(game.events.size() == 1);
    CHECK(game.only(Type::saved).id == WorkId{});
}

TEST_CASE("what a crash has left behind") {
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(200 * kMillisecond);
    CHECK_FALSE(game.recorder->finish(400 * kMillisecond));  // nobody says what becomes of it
    game.recorder.reset();
    const std::string video = game.folder + "/unfinished/" + workVideoFile(id);
    REQUIRE(std::filesystem::exists(video));

    SUBCASE("nothing but the start of a file: gone without a word") {
        std::filesystem::resize_file(video, 40);
        game.openAgain();
        game.play(300 * kMillisecond);
        CHECK(game.events.empty());
        CHECK(game.unfinished().empty());
    }
    SUBCASE("too damaged to read: never in the gallery, and the player hears once where it is") {
        Bytes damaged(5000, 7);
        SUBCASE("nonsense") {}
        SUBCASE("zeros, as a power loss can leave them") { damaged.assign(500'000, 0); }
        std::filesystem::remove(video);
        REQUIRE((*createFile(video))->append(damaged));
        for (int start = 1; start <= 7; start += 1) {
            CAPTURE(start);
            game.openAgain();
            game.play(200 * kMillisecond);
            CHECK(game.events.size() == (start == 3 ? 1 : 0));  // two more tries at finishing it come first
            if (start == 3) {
                CHECK(game.only(Type::saved).id == id);
                CHECK(game.only(Type::saved).problem == Problem::notInGallery);
                CHECK(game.only(Type::saved).folder == game.folder + "/unfinished");
                CHECK(game.only(Type::saved).fileName == workVideoFile(id));
            }
            CHECK(game.unfinished() == std::vector<std::string>{workVideoFile(id), workNoteFile(id)});
            CHECK(std::filesystem::file_size(video) == damaged.size());
            CHECK_FALSE(std::filesystem::exists(phone().gallery));
        }
    }
    SUBCASE("two starts did not get through finishing it: saved as it is") {
        const auto disk = openWorkDisk(game.folder + "/unfinished");
        for (int i = 0; i < 2; i += 1) REQUIRE(disk->append(workNoteFile(id), noteTryLine()));
        const auto size = std::filesystem::file_size(video);
        game.openAgain();
        REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
        CHECK(std::filesystem::file_size(phone().gallery + "/" + game.only(Type::recovered).fileName) == size);
        CHECK(game.unfinished().empty());
    }
    SUBCASE("four starts have failed: the player hears where it is") {
        const auto disk = openWorkDisk(game.folder + "/unfinished");
        for (int i = 0; i < 4; i += 1) REQUIRE(disk->append(workNoteFile(id), noteTryLine()));
        game.openAgain();
        REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
        CHECK(game.only(Type::saved).problem == Problem::notInGallery);
        CHECK(game.only(Type::saved).folder == game.folder + "/unfinished");
        CHECK(game.only(Type::saved).fileName == workVideoFile(id));
        CHECK(game.unfinished().size() == 2);
    }
    SUBCASE("nothing can be written into its note: the player hears whether space would help, and a later start saves it") {
        const LogLines log;
        const auto disk = openWorkDisk(game.folder + "/unfinished");
        std::string why = "the pretend disk is full";
        int tries = 0;
        bool full = true;
        SUBCASE("the disk is full") {}
        SUBCASE("the disk is full, and the note ends in the middle of a line") {
            REQUIRE(disk->append(workNoteFile(id), "verdict 8"));
            why = "it could not be completed";
        }
        SUBCASE("there is space, so it is something else") { full = false; }
        SUBCASE("four starts have failed before: no space would help") { tries = 4; }
        for (int i = 0; i < tries; i += 1) REQUIRE(disk->append(workNoteFile(id), noteTryLine()));
        const std::string note = disk->list()->at(0).text + disk->list()->at(1).text;
        phone().notesFull = true;
        if (full) phone().freeBytes = 1'000'000;
        game.openAgain();
        REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
        CHECK(game.only(Type::saved).problem == (full && tries == 0 ? Problem::noSpace : Problem::notInGallery));
        CHECK(game.only(Type::saved).folder == game.folder + "/unfinished");
        CHECK(game.only(Type::saved).fileName == workVideoFile(id));
        CHECK(linesWith(log, "cannot be written, so it is left alone at this start: " + why) == 1);
        CHECK(linesWith(log, "could not be saved at several starts") == 0);
        CHECK(disk->list()->at(0).text + disk->list()->at(1).text == note);
        phone().notesFull = false;
        phone().freeBytes = 10'000'000'000;
        game.openAgain();
        REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
        CHECK(game.count(Type::recovered) == (tries == 0 ? 1 : 0));
        CHECK(linesWith(log, "could not be saved at several starts") == (tries == 0 ? 0 : 1));
    }
}

namespace {

// As when the process ends: from here on nothing changes on the disk, whatever the threads still do.
void endsGame(Game& game) {
    phone().diskSteps = 0;
    phone().list.open();
    game.recorder.reset();
    phone().diskSteps = -1;
}

int triesOf(const Game& game, const WorkId& id) {
    std::string text;
    for (const DiskFile& file : *openWorkDisk(game.folder + "/unfinished")->list()) {
        if (file.name == workNoteFile(id)) text = file.text;
    }
    const auto note = readNote(id, text);
    return note ? note->tries : 0;
}

// Two videos by hand that nobody has saved.
std::vector<WorkId> leavesTwo(Game& game) {
    std::vector<WorkId> ids;
    for (int i = 0; i < 2; i += 1) {
        game.open();
        ids.push_back(game.start());
        REQUIRE(game.startsRecording());
        game.play(200 * kMillisecond);
        CHECK_FALSE(game.recorder->finish(400 * kMillisecond));
        game.recorder.reset();
        // The next start would save it, so it is put aside until the second one is there.
        if (i == 0) std::filesystem::rename(game.folder + "/unfinished", game.folder + "/aside");
    }
    for (const auto& entry : std::filesystem::directory_iterator(game.folder + "/aside")) {
        std::filesystem::rename(entry.path(), game.folder + "/unfinished/" + entry.path().filename().string());
    }
    CHECK(game.unfinished().size() == 4);
    game.events.clear();
    return ids;
}

}  // namespace

TEST_CASE("starts of the game that end before the turn of a leftover are no tries") {
    Game game;
    const std::vector<WorkId> ids = leavesTwo(game);
    for (int start = 0; start < 8; start += 1) {
        phone().list.shut();  // Java takes its time, and the game ends before it has answered
        game.open();
        game.play(100 * kMillisecond);
        endsGame(game);
        for (const WorkId& id : ids) CHECK(triesOf(game, id) == 0);
    }
    CHECK(game.unfinished().size() == 4);
    game.openAgain();
    REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
    CHECK(game.only(Type::recovered).count == 2);
    CHECK(game.unfinished().empty());
}

TEST_CASE("a leftover at which every start ends does not use up the tries of the next one") {
    Game game;
    const std::vector<WorkId> ids = leavesTwo(game);
    for (int start = 1; start <= 4; start += 1) {
        phone().diskSteps = 1;  // the line in the note of the first one, and then its repair or its way into the gallery ends the game
        game.open();
        game.play(100 * kMillisecond);
        endsGame(game);
        CHECK(triesOf(game, ids[0]) == start);
        CHECK(triesOf(game, ids[1]) == 0);
    }
    game.openAgain();
    REQUIRE(game.playUntil([&] { return game.events.size() == 2; }));
    CHECK(game.only(Type::saved).id == ids[0]);  // where it is
    CHECK(game.only(Type::saved).problem == Problem::notInGallery);
    CHECK(game.only(Type::recovered).count == 1);
    CHECK(game.unfinished() == std::vector<std::string>{workVideoFile(ids[0]), workNoteFile(ids[0])});
    game.openAgain();
    game.play(100 * kMillisecond);
    CHECK(game.events.empty());
}

TEST_CASE("a start of the game that ends at any step on the disk while it saves the leftovers: the next one saves the rest") {
    int steps = 1;
    for (int last = 0; last <= steps; last += 1) {
        CAPTURE(last);
        Game game;
        for (const WorkId& id : leavesTwo(game)) {  // as after a crash, so that both have to be finished first
            const std::string video = game.folder + "/unfinished/" + workVideoFile(id);
            std::filesystem::resize_file(video, std::filesystem::file_size(video) - 10);
        }
        constexpr int kMany = 1000;
        phone().diskSteps = last == 0 ? kMany : last - 1;  // the first round only counts them
        game.open();
        if (last == 0) {
            REQUIRE(game.playUntil([&] { return !game.events.empty(); }));
            steps = kMany - phone().diskSteps;
            CHECK(steps > 6);  // for each of them its line, at least one for the index, the way into the gallery, the end of its note
            continue;
        }
        REQUIRE(game.playUntil([] { return phone().diskSteps == 0; }));
        game.play(20 * kMillisecond);
        endsGame(game);
        game.openAgain();
        game.play(50 * kMillisecond);
        CHECK(game.recorder->finish(5 * kSecond));
        game.listen();
        CHECK(game.unfinished().empty());
        int saved = 0;
        for (const auto& entry : std::filesystem::directory_iterator(phone().gallery)) {
            checkPictures(game, watch(entry.path()));
            saved += 1;
        }
        CHECK(saved == 2);
        CHECK(game.count(Type::saved) == 0);
    }
}

TEST_CASE("many starts, stops and cuts at any moment") {
    Game game;
    game.open();
    std::mt19937 random(7);
    const auto oneOf = [&](int count) { return int(random() % unsigned(count)); };
    std::optional<WorkId> running;
    int wanted = 0;  // at least: what was recorded for some pictures and is to be kept
    int since = 0;   // the picture before its start
    for (int i = 0; i < 80; i += 1) {
        for (int frames = oneOf(3) == 0 ? 0 : oneOf(16); frames > 0; frames -= 1) game.frame();
        const FileEnd how = oneOf(3) == 0 ? FileEnd::drop : FileEnd::keep;
        if (running && game.recording() && how == FileEnd::keep && game.picture > since + 8) wanted += 1;
        if (!running) {
            running = game.start();
        } else if (oneOf(2) == 0) {
            running = game.cut(FileOrder::End{*running, how});
        } else {
            game.stop(*running, how);
            running.reset();
        }
        since = game.picture;
    }
    if (running) game.stop(*running, FileEnd::drop);
    CHECK(game.recorder->finish(30 * kSecond));
    game.listen();
    CHECK(game.unfinished().empty());
    CHECK(game.count(Type::ended) == 0);
    CHECK(game.count(Type::notStarted) == 0);
    CHECK(game.count(Type::noSound) == 0);
    CHECK(phone().mostEncoders == 1);
    CHECK(wanted > 3);
    CHECK(game.count(Type::saved) >= wanted / 2);  // several short attempts can be in one file
    for (const RecorderEvent& event : game.events) {
        if (event.type == Type::saved) checkPictures(game, watch(phone().gallery + "/" + event.fileName));
    }
}

TEST_CASE("no frame of a start asks the driver more than one thing before the first picture") {
    Game game;
    game.open();
    game.play(50 * kMillisecond);
    for (int i = 0; i < 2; i += 1) {
        const WorkId id = game.start();
        int most = 0;
        for (int frames = 0; frames < 1000; frames += 1) {
            const int before = phone().questions;
            game.frame();
            if (game.recording()) break;
            most = std::max(most, phone().questions - before);
        }
        CHECK(game.recording());
        CHECK(most == 1);
        game.play(100 * kMillisecond);
        game.stop(id);
        CHECK(phone().marks() == 0);
    }
}

TEST_CASE("the log describes the game's graphics at every start, and asks the driver beforehand when it can") {
    const LogLines log;
    Game game;
    game.open();
    const auto count = [&](const std::string& text) {
        return std::ranges::count_if(log.lines(), [&](const std::string& line) { return line.contains(text); });
    };
    const auto record = [&] {
        const WorkId id = game.start();
        REQUIRE(game.startsRecording());
        game.play(100 * kMillisecond);
        game.stop(id);
        game.play(100 * kMillisecond);
    };
    game.play(50 * kMillisecond);
    const int asked = phone().questions;
    CHECK(asked > 0);
    CHECK(count("game graphics: ") == 0);
    game.play(50 * kMillisecond);
    CHECK(phone().questions == asked);  // once is enough
    record();
    record();
    CHECK(count("game graphics: ") == 2);
    CHECK(count("it took graphics ") == 0);  // among what the starts had to do
    CHECK(count("picture 320x180") == 2);
    phone().width = 400;  // now what is known is wrong
    record();
    CHECK(count("it took graphics ") == 1);
    CHECK(count("game graphics: ") == 3);
    CHECK(count("picture 400x180") == 1);
}

TEST_CASE("the log holds what a recording on somebody else's phone has to tell") {
    const LogLines log;
    Game game;
    game.open();
    const WorkId id = game.start();
    REQUIRE(game.startsRecording());
    game.play(300 * kMillisecond);
    game.stop(id);
    const std::string file = (game.videoOf(id), game.saved(id));
    CHECK(game.recorder->finish(5 * kSecond));
    const auto has = [&](const std::string& text) {
        return std::ranges::any_of(log.lines(), [&](const std::string& line) { return line.contains(text); });
    };
    CHECK(has("a pretend phone"));
    CHECK(has("game graphics: OpenGL ES 3.2 pretend"));
    CHECK(has("recording: the first picture came "));
    for (const char* part : {"mark ", "threads ", "copy "}) CHECK(has(part));
    CHECK(has("recording: over after "));
    CHECK(has("longest frame() "));
    CHECK(has("longest order() "));
    CHECK(has("report of " + workVideoFile(id) + ": 320x180 at 60 FPS"));
    CHECK(has("pretend.avc"));
    CHECK(has("pretend.aac"));
    CHECK(has("key frames: "));
    CHECK(has("info video way=moved trouble=none "));
    CHECK(has(" file=" + file));
}

TEST_CASE("the log tells the longest calls of a start and of its recording apart, with the call that ended it") {
    const LogLines log;
    Game game;
    game.open();
    game.play(100 * kMillisecond);
    // The two numbers of the last line with this text.
    const auto longest = [&](const std::string& text) {
        std::pair<double, double> numbers{-1, -1};
        for (const std::string& line : log.lines()) {
            if (!line.contains(text)) continue;
            const auto after = [&](const std::string& word) { return std::stod(line.substr(line.find(word) + word.size())); };
            numbers = {after("longest frame() "), after("longest order() ")};
        }
        return numbers;
    };
    constexpr int kNap = 150;
    for (const bool byItself : {false, true}) {
        for (const bool again : {false, true}) {  // the next recording is ordered at once, before any other frame
            CAPTURE(byItself);
            CAPTURE(again);
            const WorkId id = game.start();
            phone().questionNap = kNap;
            REQUIRE(game.startsRecording());
            phone().questionNap = 0;
            game.play(100 * kMillisecond);  // the first pictures ask more questions, but now they are fast
            CHECK(longest("the first picture came ").first >= kNap);
            CHECK(longest("the first picture came ").second < kNap / 2);
            phone().questionNap = kNap;
            if (byItself) {
                phone().newGameContext();
                game.frame();
                CHECK_FALSE(game.recording());
            }
            const bool cut = byItself && again;  // the game part has not heard of the end yet
            if (!cut) game.stop(id);
            phone().questionNap = 0;
            std::optional<WorkId> next;
            if (cut) next = game.cut(FileOrder::End{id, FileEnd::keep});
            else if (again) next = game.start();
            else game.frame();
            const auto [frame, order] = longest("over after ");
            CHECK((byItself ? frame : order) >= kNap);
            CHECK((byItself ? order : frame) < kNap / 2);
            if (next) game.stop(*next);
            game.play(300 * kMillisecond);
        }
    }
}
