// The step storm of the test app with the real recorder and all of its threads, on the pretend phone of recorder/phone.hpp: what the
// storm demands is what the recorder promises. Otherwise a failure in the emulator would say nothing.
#include <doctest/doctest.h>
#include <stdlib.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "beginnings.hpp"
#include "core/log.hpp"
#include "core/recorder.hpp"
#include "core/sound_tap.hpp"
#include "memory.hpp"
#include "messages.hpp"
#include "opening.hpp"
#include "recorder/phone.hpp"
#include "storm.hpp"

using namespace gdrtest;
using namespace gdr;
using gdr::test::newPhone;
using gdr::test::phone;

namespace {

constexpr LocalTime kNow{2026, 12, 23, 1, 2, 3};
constexpr Nanos kOpening = 80 * kMillisecond;  // what an encoder needs at least on a phone, and longer than the shortest recordings

int threads() {
    std::ifstream file("/proc/self/status");
    const auto memory = readMemory(std::string(std::istreambuf_iterator<char>(file), {}));
    REQUIRE(memory);
    return memory->threads;
}

// The recorder's log, as class Results of the test app keeps it.
struct Line {
    std::string text;
    Nanos at = 0;
};
std::mutex g_mutex;
std::vector<Line> g_log;
void hear(LogLevel, std::string_view text) {
    const std::lock_guard lock(g_mutex);
    g_log.push_back({std::string(text), steadyNow()});
}
std::vector<Line> takeLog() {
    const std::lock_guard lock(g_mutex);
    return std::exchange(g_log, {});
}

// What the runner of the test app does, without the app.
class Game {
public:
    Game() {
        newPhone();
        char name[] = "/tmp/gdr-storm-XXXXXX";
        REQUIRE(mkdtemp(name));
        folder_ = name;
        phone().gallery = folder_ + "/gallery";
        phone().makeGameCurrent();
        (void)takeLog();
        setLogSink(hear);
        recorder_ = makeRecorder({.folder = folder_, .javaVm = nullptr, .switches = {}});
    }
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;
    ~Game() {
        phone().opening.open();
        (void)recorder_->finish(30 * kSecond);
        recorder_.reset();
        setLogSink(nullptr);
        for (const std::string& fault : phone().faults()) FAIL_CHECK(fault);
        std::filesystem::remove_all(folder_);
    }

    void play(const std::vector<Step>& steps) {
        for (const Step& step : steps) {
            if (step.name == "wait") {
                play(static_cast<Nanos>(step.number() * kSecond));
                continue;
            }
            const FileOrder order = orderOf(step, judge_, kNow);
            if (order.empty()) continue;
            if (order.start && recorder_->state() == RecorderState::idle) {
                phone().opening.shut();
                openAt_ = steadyNow() + kOpening;
            }
            book.ordered(order, recorder_->state(), steadyNow());
            recorder_->order(order, options_);
        }
    }
    void play(Nanos time) {
        for (const Nanos end = steadyNow() + time; steadyNow() < end;) frame();
    }
    bool playUntilCalm() {
        const Nanos end = steadyNow() + 20 * kSecond;
        do play(kSecond / 2);
        while ((!book.missing().empty() || !unfinished().empty()) && steadyNow() < end);
        play(kSecond / 4);
        return unfinished().empty();
    }

    StormBook book;
    Messages messages;
    std::vector<Opening> openings;
    Beginnings beginnings;

    void frame() {
        std::this_thread::sleep_for(std::chrono::nanoseconds(kSecond / 60));
        const Nanos now = steadyNow();
        if (now >= openAt_) phone().opening.open();
        picture_ += 1;
        phone().draw(picture_);
        recorder_->frame(now);
        for (const RecorderEvent& event : recorder_->takeEvents()) {
            messages.hear(event);
            if (event.type == RecorderEvent::Type::started) book.started(event.id);
            if (event.type == RecorderEvent::Type::saved) book.saved(event.id, event.verdict);
        }
        for (const Line& line : takeLog()) {
            book.heard(line.text, line.at);
            beginnings.heard(line.text);
            if (const auto opening = readOpening(line.text, line.at)) openings.push_back(*opening);
        }
        book.drew(recorder_->state(), now);
    }

private:
    std::string unfinished() const {
        std::string names;
        for (const auto& entry : std::filesystem::directory_iterator(folder_ + "/unfinished")) names += entry.path().filename().string() + " ";
        return names;
    }

    std::string folder_;
    std::unique_ptr<Recorder> recorder_;
    AttemptJudge judge_;
    const std::unique_ptr<SoundTap> tap_ = std::make_unique<SoundTap>();
    const RecordingOptions options_{.video = {}, .sound = tap_.get(), .mixerRate = 44100};
    Nanos openAt_ = 0;
    int picture_ = 0;
};

}  // namespace

TEST_CASE("storm: the real recorder passes, and is as it was before") {
    Game game;
    const auto quiet = parsePlan("start,wait:0.5,stop,wait:0.5");
    REQUIRE(quiet);
    game.play(*quiet);
    REQUIRE(game.playUntilCalm());
    const int before = threads();
    for (const std::uint32_t seed : {1u, 2u}) {
        CAPTURE(seed);
        game.play(makeStorm(seed));
        CHECK(game.playUntilCalm());
        CHECK(game.book.missing() == "");
        CHECK(game.book.fault() == "");
        CHECK(game.book.unproven() == "");
        CHECK(game.messages.unexpected() == "");
        CHECK(threads() == before);
        MESSAGE(game.book.describe());
    }
}

TEST_CASE("storm: the real recorder says so in its log when an attempt is at the end of the video before") {
    const auto steps = parsePlan("level,wait:0.4,reset,best:50,reset,wait:0.4,leave,start,wait:0.4,stop");
    REQUIRE(steps);
    Game game;
    game.play(*steps);
    REQUIRE(game.playUntilCalm());
    CHECK(game.book.missing() == "");
    CHECK(game.book.fault() == "");
    CHECK(game.book.describe().starts_with("4 recordings, 2 of them wanted: 2 videos, 1 at the end of the video before, 0 over before a picture"));
    const std::string late = game.beginnings.later(100'000);
    CHECK_MESSAGE(late.contains("-a0002-p1.mp4.work has no video of its own, it is at the end of "), late);
}

// What the step begun promises, with the lines of the real recorder.
TEST_CASE("begun: an attempt that begins while the encoder stands still is late by all of that time") {
    const auto playing = parsePlan("level,wait:0.4"), reset = parsePlan("reset"), rest = parsePlan("wait:0.7,best:50,reset,leave");
    REQUIRE(playing);
    REQUIRE(reset);
    REQUIRE(rest);
    Game game;
    game.play(*playing);
    phone().drawing.shut();
    const Nanos limit = steadyNow() + 10 * kSecond;
    while (phone().drawing.waiting() == 0 && steadyNow() < limit) game.frame();
    REQUIRE(phone().drawing.waiting() == 1);
    for (int i = 0; i < 12; i += 1) game.frame();  // then there is no texture left for one more picture
    game.play(*reset);
    const Nanos ordered = steadyNow();
    for (int i = 0; i < 24; i += 1) game.frame();
    const int stood = int((steadyNow() - ordered) / kMillisecond);
    phone().drawing.open();
    game.play(*rest);
    REQUIRE(game.playUntilCalm());
    CHECK(game.book.missing() == "");
    CHECK(game.book.fault() == "");
    CHECK(game.book.videos() == 1);
    const std::string late = game.beginnings.later(stood - 1);
    CHECK_MESSAGE(late.contains("-a0002-p1.mp4.work begins "), late);
}

TEST_CASE("begun: attempts that follow one another begin at once, and the level that is left right after a best is no fault") {
    const auto steps = parsePlan("level,wait:0.4,reset,wait:0.6,best:50,reset,wait:0.6,best:60,reset,leave");
    REQUIRE(steps);
    Game game;
    game.play(*steps);
    REQUIRE(game.playUntilCalm());
    CHECK(game.book.missing() == "");
    CHECK(game.book.videos() == 2);
    CHECK(game.beginnings.later(300) == "");  // the promise is 100 ms, but not for a busy PC with the thread checker
}

// The proof of the step stopearly:opening, from what the real recorder writes.
TEST_CASE("stopearly: the log shows whether the encoder was being opened when the stop came") {
    const auto steps = parsePlan("start,stop");
    REQUIRE(steps);
    const std::vector<Step> start{(*steps)[0]}, stop{(*steps)[1]};
    Game game;
    CHECK(!hasThread("gdr-encoder"));
    game.play(start);
    while (phone().opening.waiting() == 0) game.play(kSecond / 100);  // the gate opens kOpening after the order
    CHECK(hasThread("gdr-encoder"));
    const Nanos inside = steadyNow();
    game.play(stop);
    REQUIRE(game.playUntilCalm());
    REQUIRE(game.openings.size() == 1);
    CHECK(game.openings[0].had(inside));
    CHECK(!game.openings[0].had(inside - kSecond));
    CHECK(!game.openings[0].had(steadyNow()));

    // Behind a recording that has not ended yet, the encoder is never opened, and the log does not say that it was.
    game.play(start);
    game.play(kSecond / 2);
    phone().ending.shut();
    game.play(stop);
    game.play(start);
    game.play(kSecond / 10);
    game.play(stop);
    phone().ending.open();
    REQUIRE(game.playUntilCalm());
    CHECK(game.openings.size() == 2);
    CHECK(game.book.missing() == "");
    CHECK(game.book.fault() == "");
}
