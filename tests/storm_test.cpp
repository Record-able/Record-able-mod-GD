// The step storm of the test app: its steps, and what it demands of the recorder. storm_threads_test.cpp has the real recorder in the
// middle of a storm, and here is a simple one that does everything right, or one thing wrong.
#include "storm.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace gdrtest;
using gdr::FileEnd;
using gdr::FileOrder;
using gdr::kMillisecond;
using gdr::kSecond;
using gdr::Nanos;
using gdr::RecorderState;
using gdr::Verdict;
using gdr::WorkId;

namespace {

constexpr gdr::LocalTime kNow{2026, 12, 23, 1, 2, 3};
constexpr Nanos kFrame = kSecond / 60;

std::string textOf(const std::vector<Step>& steps) {
    std::string all;
    for (const Step& step : steps) all += (all.empty() ? "" : ",") + step.text();
    return all;
}

struct Saved {
    WorkId id;
    std::optional<Verdict> verdict{};
};

// Keeps the promises of core/recorder.hpp in the simplest way: each file has the pictures from its order to the next one, and those of
// a file that is too short for a key frame are in the one before it. It writes the same lines to the log as the real one.
class SimpleRecorder {
public:
    struct File {
        WorkId id;
        int run = 0;
        Nanos drawn = 0;
        bool keyFrame = false;
        std::optional<FileEnd> end{};
        std::optional<Verdict> verdict{};
        bool wanted() const { return end == FileEnd::keep; }
        bool hasPictures() const { return drawn > 0; }
        // Whether its pictures are at the end of the one before, when that is saved.
        bool isGuest() const { return !keyFrame && (verdict || hasPictures()); }
    };

    RecorderState state = RecorderState::idle;
    std::vector<File> files;
    Nanos opening = 120 * kMillisecond;
    Nanos keyFrameAfter = 60 * kMillisecond;

    void order(const FileOrder& order) {
        if (order.mark) last(order.mark->id).verdict = std::max(last(order.mark->id).verdict, std::optional(order.mark->verdict));
        if (order.end) last(order.end->id).end = order.end->how;
        if (order.start) {
            if (state == RecorderState::idle) {
                state = RecorderState::starting;
                opened_ = 0;
                run_ += 1;
            }
            files.push_back({.id = order.start->id, .run = run_});
        } else if (order.end) {
            state = RecorderState::idle;
        }
    }
    // Which file has begun with the first picture of a run
    std::optional<WorkId> frame() {
        if (state == RecorderState::starting) opened_ += kFrame;
        const bool first = state == RecorderState::starting && opened_ > opening;
        if (first) state = RecorderState::recording;
        if (state != RecorderState::recording) return {};
        File& file = files.back();
        file.drawn += kFrame;
        file.keyFrame |= first || file.drawn > keyFrameAfter;
        return first ? std::optional(file.id) : std::nullopt;
    }
    std::vector<Saved> saved() const {
        std::vector<Saved> all;
        for (auto file = files.begin(); file != files.end(); ++file) {
            if (!file->keyFrame) continue;
            bool wanted = file->wanted();
            auto verdict = file->verdict;
            for (auto guest = file + 1; guest != files.end() && guest->run == file->run && !guest->keyFrame; ++guest) {
                wanted |= guest->wanted() && guest->isGuest();
                verdict = std::max(verdict, guest->verdict);
            }
            if (wanted) all.push_back({file->id, verdict});
        }
        return all;
    }
    std::vector<std::string> log() const {
        const std::vector<Saved> videos = saved();
        std::vector<std::string> lines;
        std::string host;
        int run = 0;
        for (const File& file : files) {
            const std::string name = gdr::workVideoFile(file.id);
            if (file.run != std::exchange(run, file.run)) host.clear();
            if (!file.keyFrame) {
                lines.push_back("files: " + name + " never began");
                if (!host.empty() && file.isGuest()) lines.push_back("files: " + name + " is at the end of " + host);
                continue;
            }
            host = std::ranges::contains(videos, file.id, &Saved::id) ? name : "";
            lines.push_back(std::format("files: {} is closed: {} ms, {} pictures, 9 packets of sound, 999 bytes, begun 0 ms after its first picture",
                                        name, file.drawn / kMillisecond, file.drawn / kFrame));
        }
        return lines;
    }

private:
    File& last(const WorkId& id) { return *std::ranges::find(files, id, &File::id); }
    Nanos opened_ = 0;
    int run_ = 0;
};

struct Outcome {
    std::string missing, fault, unproven;
    int videos = 0;
};

// Changes what the recorder has saved.
using Change = std::function<void(std::vector<Saved>& saved, const SimpleRecorder& recorder)>;
// And what it says in its log.
using LogChange = std::function<void(std::vector<std::string>& log, const SimpleRecorder& recorder)>;

Outcome play(const std::vector<Step>& steps, const Change& change = nullptr, SimpleRecorder recorder = {}, const LogChange& changeLog = nullptr) {
    gdr::AttemptJudge judge;
    StormBook book;
    Nanos now = 1000 * kSecond;
    for (const Step& step : steps) {
        if (step.name == "wait") {
            const Nanos end = now + static_cast<Nanos>(step.number() * kSecond);
            for (; now < end; now += kFrame) {
                if (const auto began = recorder.frame()) book.started(*began);
                book.drew(recorder.state, now);
            }
            continue;
        }
        const FileOrder order = orderOf(step, judge, kNow);
        if (order.empty()) continue;
        book.ordered(order, recorder.state, now);
        recorder.order(order);
    }
    std::vector<Saved> saved = recorder.saved();
    if (change) change(saved, recorder);
    std::vector<std::string> log = recorder.log();
    if (changeLog) changeLog(log, recorder);
    for (const std::string& line : log) book.heard(line, now);
    for (const Saved& one : saved) book.saved(one.id, one.verdict);
    return {book.missing(), book.fault(), book.unproven(), book.videos()};
}

Outcome playPlan(const char* plan, const Change& change = nullptr, const LogChange& changeLog = nullptr) {
    const auto steps = parsePlan(plan);
    REQUIRE(steps);
    return play(*steps, change, {}, changeLog);
}

// Which videos a faulty recorder loses, every time.
struct Loss {
    const char* name;
    std::function<bool(const SimpleRecorder::File& file, const SimpleRecorder::File* before)> hits;  // before: in the same run
};
const Loss kLosses[] = {
    {"at a cut", [](const auto&, const auto* before) { return before != nullptr; }},
    {"by hand at a cut", [](const auto& file, const auto* before) { return before && file.id.mode == gdr::Mode::byHand; }},
    {"by hand right after one that is wanted",
     [](const auto& file, const auto* before) { return before && before->wanted() && file.id.mode == gdr::Mode::byHand; }},
    {"attempts at a cut", [](const auto& file, const auto* before) { return before && file.id.mode == gdr::Mode::automatic; }},
    {"attempts right after one that is wanted",
     [](const auto& file, const auto* before) { return before && before->wanted() && file.id.mode == gdr::Mode::automatic; }},
    {"the first of a run", [](const auto&, const auto* before) { return before == nullptr; }},
};
std::vector<WorkId> lostBy(const Loss& loss, const SimpleRecorder& recorder) {
    std::vector<WorkId> lost;
    const SimpleRecorder::File* before = nullptr;
    for (const SimpleRecorder::File& file : recorder.files) {
        if (before && before->run != file.run) before = nullptr;
        if (loss.hits(file, before)) lost.push_back(file.id);
        before = &file;
    }
    return lost;
}

const Change kNothing = [](std::vector<Saved>& saved, const SimpleRecorder&) { saved.clear(); };

}  // namespace

TEST_CASE("storm: its steps follow from the seed alone") {
    for (std::uint32_t seed = 0; seed < 50; seed += 1) CHECK(textOf(makeStorm(seed)) == textOf(makeStorm(seed)));
    CHECK(textOf(makeStorm(1)) != textOf(makeStorm(2)));
    // The same with every library and compiler, or a failure on the phone could not be repeated here.
    CHECK(textOf(makeStorm(1)).substr(0, 60) == "start,wait:0.025,stop,wait:0.038,start,wait:0.042,stop,wait:");
}

TEST_CASE("storm: at least 40 steps of every kind, with short waits, and all of them make sense") {
    for (std::uint32_t seed = 0; seed < 300; seed += 1) {
        CAPTURE(seed);
        const std::vector<Step> steps = makeStorm(seed);
        CHECK(parsePlan(textOf(steps)));
        std::map<std::string, int> count;
        gdr::AttemptJudge judge;
        int waits = 0, atOnce = 0, quickStops = 0;
        for (std::size_t i = 0; i < steps.size(); i += 1) {
            const Step& step = steps[i];
            if (step.name == "wait") {
                CHECK(step.number() <= 0.4);
                CHECK(i > 0);
                CHECK(steps[i - 1].name != "wait");
                waits += 1;
                atOnce += step.number() == 0;
                continue;
            }
            count[step.name] += 1;
            if (step.name == "start") {
                CHECK(!judge.byHand());
                const bool idle = !judge.automatic();
                quickStops += idle && steps[i + 1].number() > 0 && steps[i + 1].number() <= 0.06 && steps[i + 2].name == "stop";
            }
            if (step.name == "stop") CHECK(judge.byHand());
            if (step.name == "level") CHECK(!judge.inLevel());
            if (step.name == "best" || step.name == "complete" || step.name == "reset" || step.name == "leave") CHECK(judge.inLevel());
            (void)orderOf(step, judge, kNow);
        }
        int all = 0;
        for (const char* name : {"start", "stop", "level", "reset", "best", "complete", "leave"}) {
            CAPTURE(name);
            CHECK(count[name] >= 2);
            all += count[name];
        }
        CHECK(all >= 40);
        CHECK(all <= 200);  // or it would take minutes
        CHECK(waits >= all - 1);
        CHECK(atOnce > 0);
        CHECK(quickStops >= 3);
        CHECK(!judge.byHand());
        CHECK(!judge.automatic());
        CHECK(!judge.inLevel());
    }
}

TEST_CASE("deaths: one visit, and every 20th attempt is a new best, higher than the one before") {
    const std::vector<Step> steps = makeDeaths(200);
    REQUIRE(parsePlan(textOf(steps)));
    gdr::AttemptJudge judge;
    int kept = 0, dropped = 0, best = 0;
    double waited = 0;
    for (const Step& step : steps) {
        if (step.name == "wait") waited += step.number();
        if (step.name == "best") {
            CHECK(step.number() > best);
            best = static_cast<int>(step.number());
        }
        const FileOrder order = orderOf(step, judge, kNow);
        if (order.end) (order.end->how == FileEnd::keep ? kept : dropped) += 1;
    }
    CHECK(kept == 10);
    CHECK(dropped == 191);  // and the attempt that has just begun when the level is left
    CHECK(waited == doctest::Approx(120));  // tools/device_tests.sh gives the app this time
    CHECK(!judge.inLevel());
    CHECK(textOf(makeDeaths(1)) == "level,wait:0.6,reset,leave");
    for (const Step& step : makeDeaths(10'000)) CHECK((step.name != "best" || parsePlan(step.text())));
}

TEST_CASE("the step practice ends an attempt that has not counted, and what comes after it is in practice mode as well") {
    const auto stepOf = [](const char* text) { return parsePlan(text)->front(); };
    gdr::AttemptJudge judge;
    CHECK(orderOf(stepOf("level"), judge, kNow).start);
    const gdr::RunFlags practice{.practice = true};
    const FileOrder on = orderOf(stepOf("practice:on"), judge, kNow, practice);
    REQUIRE(on.end);
    CHECK(on.end->how == FileEnd::drop);
    CHECK(!on.start);
    CHECK(orderOf(stepOf("reset"), judge, kNow, practice).empty());
    CHECK(orderOf(stepOf("best:50"), judge, kNow, practice).empty());
    CHECK(orderOf(stepOf("practice:off"), judge, kNow).empty());
    CHECK(orderOf(stepOf("reset"), judge, kNow).start);
}

TEST_CASE("storm: a recorder that does everything right passes, on a fast phone and on a slow one") {
    int videos = 0;
    for (std::uint32_t seed = 0; seed < 300; seed += 1) {
        for (const int opening : {30, 120, 500}) {
            CAPTURE(seed);
            CAPTURE(opening);
            SimpleRecorder recorder;
            recorder.opening = opening * kMillisecond;
            recorder.keyFrameAfter = opening * kMillisecond / 2;
            const Outcome outcome = play(makeStorm(seed), nullptr, recorder);
            CHECK(outcome.missing == "");
            CHECK(outcome.fault == "");
            videos += outcome.videos;
        }
    }
    CHECK(videos > 900);
}

TEST_CASE("storm: every single video that is lost is missed") {
    int looked = 0, found = 0;
    for (std::uint32_t seed = 0; seed < 100; seed += 1) {
        const std::vector<Step> steps = makeStorm(seed);
        for (int which = 0; which < play(steps).videos; which += 1) {
            const Outcome outcome = play(steps, [&](std::vector<Saved>& saved, const SimpleRecorder&) { saved.erase(saved.begin() + which); });
            looked += 1;
            found += !outcome.missing.empty();
        }
    }
    CAPTURE(looked);
    CHECK(looked > 300);
    CHECK(found == looked);
}

// What is wrong with a recorder is wrong every time. So every storm has to fail that meets it, or a seed in our lists may not show it.
TEST_CASE("storm: a recorder that loses one kind of video fails every storm that has one") {
    for (const Loss& loss : kLosses) {
        CAPTURE(std::string(loss.name));
        int storms = 0;
        for (std::uint32_t seed = 0; seed < 300; seed += 1) {
            CAPTURE(seed);
            std::size_t lost = 0;
            const Outcome outcome = play(makeStorm(seed), [&](std::vector<Saved>& saved, const SimpleRecorder& recorder) {
                const std::vector<WorkId> ids = lostBy(loss, recorder);
                lost = std::erase_if(saved, [&](const Saved& one) { return std::ranges::contains(ids, one.id); });
            });
            if (lost == 0) continue;
            storms += 1;
            CHECK(outcome.missing != "");
        }
        CHECK(storms > 100);
    }
}

// The same, but the file thread has thrown the pictures away and knows of nothing. Then only a recording is missed that was drawn for
// so long that one of its pictures was taken for sure.
TEST_CASE("storm: a recorder whose files never begin fails every storm where that takes half a second") {
    for (const Loss& loss : kLosses) {
        CAPTURE(std::string(loss.name));
        int storms = 0;
        for (std::uint32_t seed = 0; seed < 300; seed += 1) {
            CAPTURE(seed);
            bool sure = false;
            std::vector<std::string> gone;
            const auto lose = [&](std::vector<Saved>& saved, const SimpleRecorder& recorder) {
                for (const WorkId& id : lostBy(loss, recorder)) {
                    if (std::erase_if(saved, [&](const Saved& one) { return one.id == id; }) == 0) continue;
                    gone.push_back(gdr::workVideoFile(id));
                    const auto& file = *std::ranges::find(recorder.files, id, &SimpleRecorder::File::id);
                    sure |= file.wanted() && file.drawn > kSecond / 2 + 2 * kFrame;
                }
            };
            const auto sayNothing = [&](std::vector<std::string>& log, const SimpleRecorder&) {
                for (const std::string& name : gone) {
                    std::erase_if(log, [&](const std::string& line) { return line.contains(name); });
                    log.push_back("files: " + name + " never began");
                }
            };
            const Outcome outcome = play(makeStorm(seed), lose, {}, sayNothing);
            if (!sure) continue;
            storms += 1;
            CHECK(outcome.missing != "");
        }
        CHECK(storms > 30);
    }
}

TEST_CASE("storm: every single video that nobody wanted is found") {
    int looked = 0, found = 0;
    for (std::uint32_t seed = 0; seed < 100; seed += 1) {
        const std::vector<Step> steps = makeStorm(seed);
        std::vector<WorkId> unwanted;
        play(steps, [&](std::vector<Saved>& saved, const SimpleRecorder& recorder) {
            for (const auto& file : recorder.files) {
                if (file.keyFrame && std::ranges::find(saved, file.id, &Saved::id) == saved.end()) unwanted.push_back(file.id);
            }
        });
        for (const WorkId& id : unwanted) {
            const Outcome outcome = play(steps, [&](std::vector<Saved>& saved, const SimpleRecorder&) { saved.push_back({id, Verdict{99}}); });
            looked += 1;
            found += !outcome.fault.empty();
        }
    }
    CAPTURE(looked);
    CHECK(looked > 100);
    CHECK(found == looked);
}

TEST_CASE("storm: what has to be saved, one by one") {
    // Once its first picture was taken, a recording by hand is wanted. A stop before that leaves nothing.
    CHECK(playPlan("start,wait:0.4,stop").videos == 1);
    CHECK(playPlan("start,wait:0.4,stop", kNothing).missing == "20261223-010203-h0001-p1.mp4.work had its first picture and is not saved");
    CHECK(playPlan("start,wait:0.05,stop").missing == "");
    CHECK(playPlan("start,wait:0.05,stop").videos == 0);
    // An attempt that counts, and one that does not.
    CHECK(playPlan("level,wait:0.4,best:50,leave", kNothing).missing != "");
    CHECK(playPlan("level,wait:0.4,leave", kNothing).missing == "");
    // A best without a single picture of its own is at the end of the video before.
    CHECK(playPlan("level,wait:0.4,reset,best:50,reset,wait:0.4,leave").videos == 1);
    CHECK(playPlan("level,wait:0.4,reset,best:50,reset,wait:0.4,leave").fault == "");
    CHECK(playPlan("level,wait:0.4,reset,best:50,reset,wait:0.4,leave", kNothing).missing != "");
    // It cannot be there when it had many seconds of its own.
    const auto theOneBefore = [](std::vector<Saved>& saved, const SimpleRecorder& recorder) { saved.assign(1, {recorder.files[0].id, Verdict{50}}); };
    CHECK(playPlan("level,wait:0.4,reset,wait:3,best:50,leave", theOneBefore).missing != "");
    // Nor in a video that is not the one before.
    CHECK(playPlan("level,wait:0.4,reset,wait:0.6,reset,wait:0.1,best:50,leave", theOneBefore).missing != "");
    // Ordered and thrown away before the encoder was open.
    CHECK(playPlan("level,best:50,reset,wait:0.4,leave", kNothing).missing == "");
}

TEST_CASE("storm: other faults") {
    CHECK(playPlan("start,wait:0.4,stop", [](std::vector<Saved>& saved, const SimpleRecorder&) { saved.push_back(saved[0]); }).fault ==
          "20261223-010203-h0001-p1.mp4.work was saved 2 times");
    CHECK(playPlan("start,wait:0.4,stop", [](std::vector<Saved>& saved, const SimpleRecorder&) { saved.push_back({{.number = 77}}); }).fault ==
          "19700101-000000-h0077-p1.mp4.work was saved, and nobody has asked for it");
    CHECK(playPlan("level,wait:0.4,leave", [](std::vector<Saved>& saved, const SimpleRecorder& recorder) {
              saved.push_back({recorder.files[0].id});
          }).fault == "20261223-010203-a0001-p1.mp4.work was saved, and it was not wanted");
    // Which attempt a video shows is in its name.
    const auto noVerdict = [](std::vector<Saved>& saved, const SimpleRecorder&) { saved[0].verdict = {}; };
    CHECK(playPlan("level,wait:0.4,best:50,leave", noVerdict).fault == "20261223-010203-a0001-p1.mp4.work was saved without its verdict");
    CHECK(playPlan("level,wait:0.4,reset,best:50,reset,wait:0.4,leave", noVerdict).missing == "20261223-010203-a0002-p1.mp4.work counted and is not saved");
    CHECK(playPlan("start,wait:0.4").fault == "20261223-010203-h0001-p1.mp4.work was never ended");
}

TEST_CASE("storm: only the log can say that a recording is at the end of another one") {
    // By hand in the middle of an attempt, for three pictures.
    const char* const plan = "level,wait:0.4,best:50,start,wait:0.04,stop,leave";
    const std::string guest = "20261223-010203-h0001-p1.mp4.work", host = "20261223-010203-a0001-p1.mp4.work";
    const std::string never = "files: " + guest + " never began", isThere = "files: " + guest + " is at the end of ";
    const auto say = [&](std::vector<std::string> lines) {
        return [&, lines](std::vector<std::string>& log, const SimpleRecorder&) {
            std::erase_if(log, [&](const std::string& line) { return line.starts_with("files: " + guest); });
            log.insert(log.end(), lines.begin(), lines.end());
        };
    };
    CHECK(playPlan(plan).missing == "");
    CHECK(playPlan(plan).fault == "");
    CHECK(playPlan(plan).videos == 1);
    CHECK(playPlan(plan, nullptr, say({never, isThere + host})).missing == "");
    // It had three pictures for itself, or it is said to be in a video that is not saved, or that nobody knows.
    CHECK(playPlan(plan, nullptr, say({"files: " + guest + " is closed: 50 ms, 3 pictures, 2 packets of sound"})).missing ==
          guest + " had its first picture and is not saved");
    CHECK(playPlan(plan, kNothing, say({never, isThere + host})).missing != "");
    CHECK(playPlan(plan, nullptr, say({never, isThere + "20261223-010203-a0007-p1.mp4.work"})).missing != "");
    // Not a word: then the storm would be blind, for example because the recorder writes other words now.
    CHECK(playPlan(plan, nullptr, say({})).fault == "the log does not say what became of " + guest);
    // What is said of others does not matter.
    CHECK(playPlan(plan, nullptr, say({never, isThere + host, "files: 20261223-010203-a0099-p1.mp4.work never began", "files: ", "files: all done"}))
              .fault == "");
}

TEST_CASE("storm: one that never met the moments it is made for has shown nothing") {
    StormBook nothing;
    CHECK(nothing.unproven() == "not one video was wanted");
    CHECK(playPlan("start,wait:0.4,stop").unproven == "no recording was stopped before its first picture");
    CHECK(playPlan("start,wait:0.4,stop,start,stop").unproven == "no recording was stopped before its first picture");  // not one frame
    CHECK(playPlan("start,wait:0.4,stop,start,wait:0.05,stop").unproven == "");
}
