// The rules between the buttons, the game's events and the recorder, against a pretend recorder.
#include "game/session.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/log.hpp"
#include "support/pretend_recorder.hpp"

using namespace gdr;
using namespace gdr::game;

namespace {

using Type = RecorderEvent::Type;
constexpr FileEnd keep = FileEnd::keep, drop = FileEnd::drop, hold = FileEnd::hold;
const LevelInfo classic{"Stereo Madness", false}, tower{"The Tower", true};

const Wishes keepBest{.video = {}, .keepBestRuns = true};

constexpr LocalTime at(int second) { return {2026, 12, 22, 15, 30, second}; }
WorkId hand(int number, int second) { return {at(second), Mode::byHand, number, 1}; }
WorkId attempt(int number, int second, int part = 1) { return {at(second), Mode::automatic, number, part}; }
FileOrder start(WorkId id, std::string level = {}) { return {.start = FileStart{id, std::move(level)}}; }
FileOrder end(WorkId id, FileEnd how) { return {.end = FileOrder::End{id, how}}; }
FileOrder cut(WorkId from, FileEnd how, WorkId to, std::string level) {
    return {.end = FileOrder::End{from, how}, .start = FileStart{to, std::move(level)}};
}

struct Rig {
    test::PretendRecorder recorder;
    std::vector<Text> told;
    SoundTap* tap = reinterpret_cast<SoundTap*>(64);  // the session only hands it on
    bool heard = true;                                // what the sound hook says at the end
    bool storageAsked = false;                        // what the mod has saved, for ever
    std::vector<Text> questions;
    Session session{recorder,
                    {[this](Text text) { told.push_back(std::move(text)); },
                     [this] {
                         recorder.steps.push_back("sound on");
                         return Session::Sound{tap, 44100};
                     },
                     [this] {
                         recorder.steps.push_back("sound off");
                         return heard;
                     },
                     [this](Text question) {
                         if (std::exchange(storageAsked, true)) return false;
                         questions.push_back(std::move(question));
                         return true;
                     }}};

    void report(std::vector<RecorderEvent> events, Nanos now = 0) {
        recorder.events = std::move(events);
        session.frameDrawn(now);
    }
    void firstPicture(WorkId id, Nanos now) {
        recorder.now = RecorderState::recording;
        report({{.type = Type::started, .id = id}}, now);
    }
    void endsByItself(WorkId id, Problem problem, Nanos now = 0) {
        recorder.now = RecorderState::idle;
        report({{.type = Type::ended, .id = id, .problem = problem}}, now);
    }
    const FileOrder& lastOrder() const { return recorder.orders.back().files; }
    long count(std::string_view step) const { return std::ranges::count(recorder.steps, step); }
    std::vector<std::string> bodies() {  // of what was told since the last call
        std::vector<std::string> all;
        for (const Text& text : std::exchange(told, {})) all.push_back(text.body);
        return all;
    }
};
using Bodies = std::vector<std::string>;
using Steps = std::vector<std::string>;

}  // namespace

TEST_CASE("a recording by hand from start to saved") {
    Rig rig;
    rig.session.setWishes({.video = {Quality::high, 720, 30}, .soundOffset = -40 * kMillisecond}, 0);
    CHECK(rig.recorder.orders.empty());
    CHECK(rig.session.face() == ButtonFace::record);
    CHECK(!rig.session.recording());

    rig.session.recordPressed("Stereo Madness", at(4), kSecond);
    REQUIRE(rig.recorder.orders.size() == 1);
    CHECK(rig.lastOrder() == start(hand(1, 4), "Stereo Madness"));
    const RecordingOptions& options = rig.recorder.orders[0].options;
    CHECK(options.video == VideoSettings{Quality::high, 720, 30});
    CHECK(options.sound == rig.tap);
    CHECK(options.mixerRate == 44100);
    CHECK(options.soundOffset == -40'000'000);
    CHECK(rig.recorder.steps == Steps{"sound on", "order"});
    CHECK(rig.session.face() == ButtonFace::stop);
    CHECK(rig.session.recording());
    CHECK(rig.session.badge(2 * kSecond).kind == BadgeKind::none);  // no picture yet

    rig.firstPicture(hand(1, 4), 3 * kSecond);
    CHECK(rig.told.empty());
    CHECK(rig.session.badge(68 * kSecond).kind == BadgeKind::byHand);
    CHECK(rig.session.badge(68 * kSecond).text == "REC 1:05");
    CHECK(rig.session.badge(68 * kSecond).dotLit);
    CHECK(!rig.session.badge(68'500 * kMillisecond).dotLit);

    rig.session.recordPressed("", at(9), 70 * kSecond);
    CHECK(rig.lastOrder() == end(hand(1, 4), keep));
    CHECK(rig.recorder.steps == Steps{"sound on", "order", "order", "sound off"});
    CHECK(rig.session.face() == ButtonFace::record);
    CHECK(rig.session.badge(70 * kSecond).kind == BadgeKind::none);

    rig.report({{.type = Type::saved, .id = hand(1, 4), .fileName = "Stereo Madness 20261222-153004.mp4"}});
    CHECK(rig.bodies() == Bodies{"Video saved to your gallery.\nStereo Madness 20261222-153004.mp4"});
}
TEST_CASE("every frame reaches the recorder with its time") {
    Rig rig;
    rig.session.frameDrawn(5);
    rig.session.recordPressed("", at(4), 6);
    rig.session.frameDrawn(7);
    CHECK(rig.recorder.frames == std::vector<Nanos>{5, 7});
}
TEST_CASE("the next recording may start while the last one is still being finished, and its reasons are its own") {
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    rig.session.leavingGame(kSecond);
    rig.session.backInGame(2 * kSecond);
    rig.session.recordPressed("", at(10), 3 * kSecond);
    CHECK(rig.lastOrder() == start(hand(2, 10)));
    CHECK(rig.count("sound on") == 2);
    rig.report({{.type = Type::saved, .id = hand(1, 4), .fileName = "a.mp4"}});
    CHECK(rig.bodies() == Bodies{"You left the game, so the recording was stopped and saved.\na.mp4"});

    rig.endsByItself(hand(2, 10), Problem::encoderFailed);
    rig.report({{.type = Type::saved, .id = hand(2, 10), .fileName = "b.mp4"}});
    CHECK(rig.bodies() == Bodies{"The recording stopped early because of a problem. What was recorded is saved.\nb.mp4"});

    rig.session.recordPressed("", at(20), 4 * kSecond);
    rig.session.recordPressed("", at(21), 5 * kSecond);
    rig.report({{.type = Type::saved, .id = hand(3, 20), .fileName = "c.mp4"}});
    CHECK(rig.bodies() == Bodies{"Video saved to your gallery.\nc.mp4"});  // the old problem is forgotten
}
TEST_CASE("what happens after a stop is not blamed on the video that was stopped") {
    const Bodies plain{"Video saved to your gallery.\na.mp4"};
    const RecorderEvent saved{.type = Type::saved, .id = hand(1, 4), .fileName = "a.mp4"};
    SUBCASE("the player leaves the game") {
        Rig rig;
        rig.session.recordPressed("", at(4), 0);
        rig.session.recordPressed("", at(5), 0);
        rig.session.leavingGame(kSecond);
        rig.report({saved});
        CHECK(rig.bodies() == plain);
    }
    SUBCASE("the next recording fails") {
        Rig rig;
        rig.session.recordPressed("", at(4), 0);
        rig.session.recordPressed("", at(5), 0);
        rig.session.recordPressed("", at(6), 0);
        rig.endsByItself(hand(2, 6), Problem::spaceRanOut);
        rig.report({saved});
        CHECK(rig.bodies() == plain);
    }
    SUBCASE("the next attempt of Keep my best runs fails") {
        Rig rig;
        rig.session.recordPressed("", at(4), 0);
        rig.session.setWishes(keepBest, 0);
        rig.session.enter(classic, {}, at(5), 0);
        rig.session.recordPressed("", at(6), 0);
        rig.session.carryOut(rig.session.judge().reset(true, {}, at(7)), 0);
        rig.endsByItself(attempt(1, 7), Problem::encoderFailed);
        rig.told.clear();
        rig.report({saved});
        CHECK(rig.bodies() == plain);
    }
}
TEST_CASE("leaving the game: sound off first, then the order, the message after the return") {
    Rig rig;
    rig.session.leavingGame(0);
    CHECK(rig.recorder.steps.empty());  // nothing was running
    rig.session.backInGame(0);

    rig.session.recordPressed("", at(4), 0);
    rig.session.leavingGame(kSecond);
    CHECK(rig.recorder.steps == Steps{"sound on", "order", "sound off", "order"});
    CHECK(rig.lastOrder() == end(hand(1, 4), keep));
    rig.session.leavingGame(kSecond);  // twice does no harm
    rig.session.backInGame(2 * kSecond);
    CHECK(rig.recorder.steps.size() == 4);
    rig.report({{.type = Type::saved, .id = hand(1, 4), .fileName = "a.mp4"}});
    CHECK(rig.bodies() == Bodies{"You left the game, so the recording was stopped and saved.\na.mp4"});
}
TEST_CASE("the game says that it is back although it was never away: the recording goes on") {
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    rig.firstPicture(hand(1, 4), kSecond);
    rig.session.backInGame(5 * kSecond);
    CHECK(rig.recorder.orders.size() == 1);
    CHECK(rig.count("sound off") == 0);
    CHECK(rig.session.badge(6 * kSecond).text == "REC 0:05");
    CHECK(rig.told.empty());
}
TEST_CASE("a recording that ends by itself is answered with one end order and gives one message") {
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    rig.endsByItself(hand(1, 4), Problem::spaceRanOut);
    CHECK(rig.recorder.orders.size() == 2);
    CHECK(rig.lastOrder() == end(hand(1, 4), keep));
    CHECK(rig.count("sound off") == 1);
    CHECK(rig.told.empty());
    CHECK(rig.session.face() == ButtonFace::record);
    rig.report({{.type = Type::saved, .id = hand(1, 4), .fileName = "b.mp4"}});
    REQUIRE(rig.told.size() == 1);
    CHECK(rig.told[0].look == Text::Look::problem);
    CHECK(rig.bodies() == Bodies{"Your phone is almost full. The recording was stopped and saved.\nb.mp4"});
}
TEST_CASE("a new recording does not make the session forget why the ones before it ended") {
    const std::string almostFull = "Your phone is almost full. The recording was stopped and saved.\n";
    const std::string early = "The recording stopped early because of a problem. What was recorded is saved.\n";
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    rig.endsByItself(hand(1, 4), Problem::spaceRanOut);
    rig.session.recordPressed("", at(5), 0);
    rig.endsByItself(hand(2, 5), Problem::encoderFailed);
    SUBCASE("the next one runs") {
        rig.session.recordPressed("", at(6), 0);
        rig.firstPicture(hand(3, 6), kSecond);
    }
    SUBCASE("the next one cannot start") {
        rig.session.recordPressed("", at(6), 0);
        rig.recorder.now = RecorderState::idle;
        rig.report({{.type = Type::notStarted, .id = hand(3, 6), .problem = Problem::noSpace}});
        rig.told.clear();
    }
    SUBCASE("many that never had a picture, so that nothing more is heard of them") {
        for (int i = 0; i < 20; i += 1) {
            rig.session.recordPressed("", at(6), 0);
            rig.session.recordPressed("", at(6), 0);
        }
    }
    CHECK(rig.told.empty());
    rig.report({{.type = Type::saved, .id = hand(1, 4), .fileName = "a.mp4"}, {.type = Type::saved, .id = hand(2, 5), .fileName = "b.mp4"}});
    CHECK(rig.bodies() == Bodies{almostFull + "a.mp4", early + "b.mp4"});
}
TEST_CASE("a recording that ended early and stayed outside the gallery: the popup tells both") {
    const std::string folder = "/storage/emulated/0/Android/media/com.geode.launcher/save/x/videos";
    const RecorderEvent saved{.type = Type::saved, .id = hand(1, 4), .problem = Problem::noPermission, .fileName = "a.mp4", .folder = folder};
    const std::string plain = texts::outsideGallery(Problem::noPermission, "save > x > videos", "a.mp4").body;
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    std::string why;
    SUBCASE("a problem") {
        rig.endsByItself(hand(1, 4), Problem::encoderFailed);
        why = "The recording stopped early because of a problem.\n";
    }
    SUBCASE("no space") {
        rig.endsByItself(hand(1, 4), Problem::spaceRanOut);
        why = "Your phone is almost full, so the recording was stopped.\n";
    }
    SUBCASE("the player left") {
        rig.session.leavingGame(0);
        rig.session.backInGame(0);
        why = "You left the game, so the recording was stopped.\n";
    }
    SUBCASE("the player stopped it") { rig.session.recordPressed("", at(5), 0); }
    CHECK(rig.told.empty());
    rig.report({saved});
    CHECK(rig.bodies() == Bodies{why + plain});
}
TEST_CASE("Keep my best runs that ends by itself says so at once, and once") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), 0);
    SUBCASE("no space") {
        rig.endsByItself(attempt(1, 1), Problem::spaceRanOut);
        REQUIRE(rig.told.size() == 1);
        CHECK(rig.told[0].way == Text::Way::line);
        CHECK(rig.told[0].look == Text::Look::problem);
        CHECK(rig.bodies() == Bodies{"Your phone is almost full.\nKeep my best runs is off until you open a level again."});
    }
    SUBCASE("another problem") {
        rig.endsByItself(attempt(1, 1), Problem::encoderFailed);
        CHECK(rig.bodies() == Bodies{"The recording stopped because of a problem.\nKeep my best runs is off until you open a level again."});
    }
    SUBCASE("switched off by the player a moment before the report") {
        rig.session.setWishes({}, 0);
        rig.endsByItself(attempt(1, 1), Problem::encoderFailed);
        CHECK(rig.told.empty());
    }
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), kSecond);
    rig.session.frameDrawn(2 * kSecond);
    CHECK(rig.told.empty());
}
TEST_CASE("the sound goes off when the recorder stops, also before its report arrives") {
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    rig.recorder.now = RecorderState::idle;
    rig.session.frameDrawn(kSecond);
    CHECK(rig.count("sound off") == 1);
    rig.endsByItself(hand(1, 4), Problem::graphicsFailed);
    CHECK(rig.count("sound off") == 1);
}
TEST_CASE("a start that fails") {
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    rig.recorder.now = RecorderState::idle;
    rig.report({{.type = Type::notStarted, .id = hand(1, 4), .problem = Problem::noSpace}});
    REQUIRE(rig.told.size() == 1);
    CHECK(rig.told[0].title == "Not enough space");
    CHECK(rig.lastOrder() == end(hand(1, 4), keep));
    CHECK(rig.count("sound off") == 1);
    CHECK(rig.session.face() == ButtonFace::record);
    rig.session.recordPressed("", at(9), kSecond);  // and once more
    CHECK(rig.lastOrder() == start(hand(2, 9)));
}
TEST_CASE("a phone that cannot record says why and never starts") {
    Rig rig;
    rig.recorder.problem = Problem::systemTooOld;
    rig.session.recordPressed("", at(4), 0);
    CHECK(rig.recorder.steps.empty());
    REQUIRE(rig.told.size() == 1);
    CHECK(rig.told[0].title == "Android 8 needed");
    CHECK(rig.told[0].body == "GD Record-able can only record on Android 8 or newer. This phone has Android 7.1.2.");

    rig.session.enter(classic, {}, at(5), 0);
    rig.session.setWishes(keepBest, 0);  // inside the level
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(6)), 0);
    rig.session.enter(classic, {}, at(7), 0);
    CHECK(rig.recorder.steps.empty());
}
TEST_CASE("a phone that cannot record says so when the player switches Keep my best runs on, and not at every start of the game") {
    Rig rig;
    rig.recorder.problem = Problem::systemTooOld;
    rig.recorder.storageMissing = true;
    rig.session.setWishes(keepBest, 0);  // the game starts, and it was on already
    rig.session.frameDrawn(0);
    rig.session.enter(classic, {}, at(1), 0);
    CHECK(rig.told.empty());
    rig.session.changeWishes({.video = {}, .showBadge = false, .keepBestRuns = true}, 0);  // another setting
    CHECK(rig.told.empty());
    rig.session.changeWishes({}, 0);
    CHECK(rig.told.empty());
    rig.session.changeWishes(keepBest, 0);
    CHECK(rig.told == std::vector<Text>{texts::cannotRecord(Problem::systemTooOld, "7.1.2")});
    rig.session.frameDrawn(kSecond);
    rig.session.enter(classic, {}, at(2), 0);
    CHECK(rig.told.size() == 1);
    CHECK(rig.questions.empty());  // nor is it asked for storage
    CHECK(rig.recorder.steps.empty());
}
TEST_CASE("switched on where it works, Keep my best runs begins with the next attempt and says nothing") {
    Rig rig;
    rig.session.setWishes({}, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.session.changeWishes(keepBest, 0);
    CHECK(rig.recorder.orders.empty());
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), 0);
    CHECK(rig.lastOrder() == start(attempt(1, 2), "Stereo Madness"));
    rig.session.changeWishes({}, 0);
    CHECK(rig.lastOrder() == end(attempt(1, 2), drop));
    CHECK(rig.told.empty());
}
TEST_CASE("Android 8 and 9: the question for storage comes before the first recording by hand, once") {
    Rig rig;
    rig.recorder.storageMissing = true;
    rig.session.setWishes({}, 0);
    rig.session.frameDrawn(0);
    CHECK(rig.questions.empty());  // not before it is needed
    rig.session.recordPressed("", at(4), 0);
    CHECK(rig.questions == std::vector<Text>{texts::askForStorage(true)});
    CHECK(rig.recorder.orders.empty());
    rig.session.recordPressed("", at(5), 0);  // whatever the answer was
    CHECK(rig.lastOrder() == start(hand(1, 5)));
    rig.session.recordPressed("", at(6), 0);
    rig.session.changeWishes(keepBest, 0);
    rig.session.frameDrawn(kSecond);
    CHECK(rig.questions.size() == 1);
}
TEST_CASE("Android 8 and 9: Keep my best runs asks for storage by itself, because no button is pressed later") {
    const std::vector<Text> question{texts::askForStorage(false)};
    Rig rig;
    rig.recorder.storageMissing = true;
    SUBCASE("at the start of the game") { rig.session.setWishes(keepBest, 0); }
    SUBCASE("when it is switched on") {
        rig.session.setWishes({}, 0);
        rig.session.frameDrawn(0);
        CHECK(rig.questions.empty());
        rig.session.changeWishes(keepBest, 0);
    }
    SUBCASE("while something records: not before that is over, because the system's question would end it") {
        rig.storageAsked = true;
        rig.session.recordPressed("", at(4), 0);
        rig.storageAsked = false;
        rig.firstPicture(hand(1, 4), 0);
        rig.session.changeWishes(keepBest, 0);
        rig.session.frameDrawn(0);
        CHECK(rig.questions.empty());
        SUBCASE("and switched off again before that") {
            rig.session.changeWishes({}, 0);
            rig.session.recordPressed("", at(5), 0);
            rig.session.frameDrawn(0);
            CHECK(rig.questions.empty());
            rig.session.changeWishes(keepBest, 0);
        }
        SUBCASE("it stops") { rig.session.recordPressed("", at(5), 0); }
    }
    rig.session.frameDrawn(kSecond);
    CHECK(rig.questions == question);
    rig.session.changeWishes({}, 0);
    rig.session.changeWishes(keepBest, 0);
    rig.session.frameDrawn(2 * kSecond);
    rig.session.recordPressed("", at(9), 3 * kSecond);
    CHECK(rig.questions == question);  // once for both ways to record
    CHECK(rig.session.face() == ButtonFace::stop);
}
TEST_CASE("nobody is asked for storage that is there already") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.frameDrawn(0);
    rig.session.recordPressed("", at(4), 0);
    CHECK(rig.questions.empty());
    CHECK(!rig.storageAsked);
    CHECK(rig.session.recording());
}
TEST_CASE("without the game's sound the picture is recorded alone") {
    Rig rig;
    rig.tap = nullptr;
    rig.session.recordPressed("", at(4), 0);
    CHECK(rig.recorder.orders[0].options.sound == nullptr);
    rig.recorder.now = RecorderState::recording;
    rig.report({{.type = Type::started, .id = hand(1, 4)}, {.type = Type::noSound, .id = hand(1, 4)}});
    CHECK(rig.bodies() == Bodies{"Recording without sound. The game's sound could not be reached."});
    CHECK(rig.session.recording());
}
TEST_CASE("a recording into which no sound came says so at its end, once") {
    const std::string missing = texts::soundMissing().body;
    const RecorderEvent saved{.type = Type::saved, .id = hand(1, 4), .fileName = "a.mp4"};
    Rig rig;
    rig.heard = false;
    rig.session.recordPressed("", at(4), 0);
    SUBCASE("stopped with the button") {
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.session.frameDrawn(20 * kSecond);
        CHECK(rig.told.empty());  // not before the end: the sound may still come
        rig.session.recordPressed("", at(9), 20 * kSecond);
        CHECK(rig.bodies() == Bodies{missing});
        rig.session.frameDrawn(21 * kSecond);
        rig.report({saved}, 22 * kSecond);
        CHECK(rig.bodies() == Bodies{"Video saved to your gallery.\na.mp4"});
        SUBCASE("the next one has sound and says nothing of it") {
            rig.heard = true;
            rig.session.recordPressed("", at(30), 30 * kSecond);
            rig.firstPicture(hand(2, 30), 31 * kSecond);
            rig.session.recordPressed("", at(40), 40 * kSecond);
            CHECK(rig.told.empty());
        }
        SUBCASE("the next one has no picture yet") {  // the first picture of the one before does not count for it
            rig.session.recordPressed("", at(30), 30 * kSecond);
            rig.session.recordPressed("", at(40), 40 * kSecond);
            CHECK(rig.told.empty());
        }
        SUBCASE("the next one has none either") {
            rig.session.recordPressed("", at(30), 30 * kSecond);
            rig.firstPicture(hand(2, 30), 31 * kSecond);
            rig.session.recordPressed("", at(40), 40 * kSecond);
            CHECK(rig.bodies() == Bodies{missing});
        }
    }
    SUBCASE("the player leaves the game") {
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.session.leavingGame(20 * kSecond);
        CHECK(rig.recorder.steps == Steps{"sound on", "order", "sound off", "order"});
        rig.session.leavingGame(21 * kSecond);
        rig.session.backInGame(30 * kSecond);
        rig.report({saved}, 31 * kSecond);
        CHECK(rig.bodies() == Bodies{missing, "You left the game, so the recording was stopped and saved.\na.mp4"});
    }
    SUBCASE("it ends by itself") {
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.endsByItself(hand(1, 4), Problem::spaceRanOut, 20 * kSecond);
        rig.report({saved}, 21 * kSecond);
        CHECK(rig.bodies() == Bodies{missing, "Your phone is almost full. The recording was stopped and saved.\na.mp4"});
    }
    SUBCASE("it ends by itself, and the report comes a frame later") {
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.recorder.now = RecorderState::idle;
        rig.session.frameDrawn(20 * kSecond);
        rig.endsByItself(hand(1, 4), Problem::spaceRanOut, 21 * kSecond);
        CHECK(rig.bodies() == Bodies{missing});
    }
    CHECK(rig.count("sound on") == rig.count("sound off"));
}
TEST_CASE("nothing is said of missing sound when there is nothing to say") {
    Rig rig;
    rig.heard = false;
    SUBCASE("the sound came") {
        rig.heard = true;
        rig.session.recordPressed("", at(4), 0);
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        SUBCASE("button") { rig.session.recordPressed("", at(9), 20 * kSecond); }
        SUBCASE("left") { rig.session.leavingGame(20 * kSecond); }
        SUBCASE("ended") { rig.endsByItself(hand(1, 4), Problem::spaceRanOut, 20 * kSecond); }
    }
    SUBCASE("stopped before the first picture") {
        rig.session.recordPressed("", at(4), 0);
        rig.session.recordPressed("", at(9), 20 * kSecond);
    }
    SUBCASE("left before the first picture") {
        rig.session.recordPressed("", at(4), 0);
        rig.session.leavingGame(20 * kSecond);
    }
    SUBCASE("a start that fails") {
        rig.session.recordPressed("", at(4), 0);
        rig.recorder.now = RecorderState::idle;
        rig.report({{.type = Type::notStarted, .id = hand(1, 4), .problem = Problem::encoderBusy}}, 20 * kSecond);
        REQUIRE(rig.told.size() == 1);
        CHECK(rig.told[0].title == "Could not start");
        rig.told.clear();
    }
    SUBCASE("shorter than a second from the first picture") {
        rig.session.recordPressed("", at(4), 0);
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.session.recordPressed("", at(9), 6 * kSecond - 1);
    }
    SUBCASE("the sound encoder failed on the way and was told") {
        rig.session.recordPressed("", at(4), 0);
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.report({{.type = Type::noSound, .id = hand(1, 4)}}, 6 * kSecond);
        CHECK(rig.bodies() == Bodies{texts::noSound().body});
        rig.session.recordPressed("", at(9), 20 * kSecond);
    }
    SUBCASE("there was no tap from the start") {
        rig.tap = nullptr;
        rig.session.recordPressed("", at(4), 0);
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.session.recordPressed("", at(9), 20 * kSecond);
    }
    SUBCASE("the game closes, and nobody would see it") {
        rig.session.recordPressed("", at(4), 0);
        rig.firstPicture(hand(1, 4), 5 * kSecond);
        rig.session.closing(3 * kSecond, 20 * kSecond);
    }
    CHECK(rig.count("sound off") == 1);
    CHECK(rig.told.empty());
}
TEST_CASE("exactly a second without sound is enough to say so") {
    Rig rig;
    rig.heard = false;
    rig.session.recordPressed("", at(4), 0);
    rig.firstPicture(hand(1, 4), 5 * kSecond);
    rig.session.recordPressed("", at(9), 6 * kSecond);
    CHECK(rig.told == std::vector<Text>{texts::soundMissing()});
}
TEST_CASE("Keep my best runs without sound: a word when something of it is kept, once for the whole visit") {
    const Bodies missing{texts::soundMissing().body};
    Rig rig;
    rig.heard = false;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), kSecond);
    SUBCASE("every attempt is dropped") {
        rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), 10 * kSecond);
        rig.session.carryOut(rig.session.judge().leave(), 20 * kSecond);
        CHECK(rig.told.empty());
    }
    SUBCASE("a best, and more attempts after it") {
        rig.session.carryOut(rig.session.judge().died(40, 87, {}), 9 * kSecond);
        rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), 10 * kSecond);
        CHECK(rig.told.empty());
        rig.report({{.type = Type::started, .id = attempt(2, 2)}}, 10 * kSecond);
        rig.session.carryOut(rig.session.judge().leave(), 10'500 * kMillisecond);  // the last file is short, the sound was away for long
        CHECK(rig.bodies() == missing);
    }
    SUBCASE("the player leaves the game: the first part waits, and only its own fate decides") {
        rig.session.leavingGame(10 * kSecond);
        CHECK(rig.lastOrder() == end(attempt(1, 1), hold));
        CHECK(rig.told.empty());
        rig.heard = true;
        rig.session.backInGame(20 * kSecond);
        rig.firstPicture(attempt(1, 1, 2), 21 * kSecond);
        SUBCASE("kept") {
            rig.session.carryOut(rig.session.judge().died(40, 87, {}), 30 * kSecond);
            rig.session.carryOut(rig.session.judge().leave(), 31 * kSecond);
            CHECK(rig.told.empty());
            rig.report({{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{87}, .fileName = "a.mp4"},
                        {.type = Type::saved, .id = attempt(1, 1, 2), .verdict = Verdict{87}, .fileName = "b.mp4"}});
            CHECK(rig.bodies() == missing);
        }
        SUBCASE("dropped") {
            rig.session.carryOut(rig.session.judge().leave(), 31 * kSecond);
            rig.report({});
            CHECK(rig.told.empty());
        }
    }
    SUBCASE("the player leaves the game after a best") {
        rig.session.carryOut(rig.session.judge().died(40, 87, {}), 9 * kSecond);
        rig.session.leavingGame(10 * kSecond);
        CHECK(rig.bodies() == missing);
        rig.report({{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{87}, .fileName = "a.mp4"}});
        CHECK(rig.told.empty());
    }
    SUBCASE("a press takes the attempt's place") {
        rig.session.recordPressed("", at(4), 10 * kSecond);
        CHECK(rig.told.empty());
        rig.session.recordPressed("", at(9), 20 * kSecond);
        CHECK(rig.bodies() == missing);
    }
}
TEST_CASE("a video that the recorder calls silent is told, unless the player knows") {
    const std::string missing = texts::soundMissing().body, noSound = texts::noSound().body, plain = "Video saved to your gallery.\na.mp4";
    const RecorderEvent saved{.type = Type::saved, .id = hand(1, 4), .fileName = "a.mp4", .silent = true};
    const RecorderEvent without{.type = Type::noSound, .id = hand(1, 4)};
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    rig.firstPicture(hand(1, 4), kSecond);
    const auto stop = [&] { rig.session.recordPressed("", at(5), 3 * kSecond); };
    SUBCASE("nobody has said so yet") {
        stop();
        CHECK(rig.told.empty());
        rig.report({saved});
        CHECK(rig.bodies() == Bodies{missing, plain});
    }
    SUBCASE("it is not in the gallery either") {
        stop();
        RecorderEvent kept = saved;
        kept.problem = Problem::notInGallery;
        kept.folder = "/storage/emulated/0/Android/media/com.geode.launcher/save/x/videos";
        rig.report({kept});
        REQUIRE(rig.told.size() == 2);
        CHECK(rig.told[0] == texts::soundMissing());
        CHECK(rig.told[1].title == "Not in the gallery");
    }
    SUBCASE("the recorder said so while it recorded") {
        rig.report({without});
        stop();
        rig.report({saved});
        CHECK(rig.bodies() == Bodies{noSound, plain});
    }
    SUBCASE("the recorder said so at the stop") {
        stop();
        rig.report({without});
        rig.report({saved});
        CHECK(rig.bodies() == Bodies{noSound, plain});
    }
    SUBCASE("the game gave no sound either: that was told at the stop") {
        rig.heard = false;
        stop();
        rig.report({without});
        rig.report({saved});
        CHECK(rig.bodies() == Bodies{missing, plain});
    }
    SUBCASE("the next one records already, and what is said of the first does not count for it") {
        stop();
        rig.session.recordPressed("", at(6), 4 * kSecond);
        rig.firstPicture(hand(2, 6), 5 * kSecond);
        SUBCASE("a silent video") {
            rig.report({saved}, 6 * kSecond);
            CHECK(rig.bodies() == Bodies{missing, plain});
        }
        SUBCASE("a word of the recorder") {
            rig.report({without}, 6 * kSecond);
            CHECK(rig.bodies() == Bodies{noSound});
        }
        rig.heard = false;
        rig.session.recordPressed("", at(9), 9 * kSecond);
        CHECK(rig.bodies() == Bodies{missing});
        rig.report({{.type = Type::saved, .id = hand(2, 6), .fileName = "a.mp4", .silent = true}}, 10 * kSecond);
        CHECK(rig.bodies() == Bodies{plain});
    }
}
TEST_CASE("silent videos of Keep my best runs: one message for as long as the encoder stays open") {
    const RecorderEvent first{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{50}, .fileName = "a.mp4", .silent = true};
    const RecorderEvent second{.type = Type::saved, .id = attempt(2, 2), .verdict = Verdict{60}, .fileName = "b.mp4", .silent = true};
    const Bodies missing{texts::soundMissing().body};
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), 0);
    rig.session.carryOut(rig.session.judge().died(40, 50, {}), 2 * kSecond);
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), 2 * kSecond);
    rig.report({first}, 3 * kSecond);
    CHECK(rig.bodies() == missing);
    rig.report({{.type = Type::noSound, .id = attempt(2, 2)}}, 4 * kSecond);  // the same cause, a second late
    rig.session.carryOut(rig.session.judge().died(50, 60, {}), 5 * kSecond);
    rig.session.carryOut(rig.session.judge().leave(), 6 * kSecond);
    rig.report({second}, 7 * kSecond);
    CHECK(rig.told.empty());

    rig.session.enter(classic, {}, at(8), 8 * kSecond);  // opened again
    rig.firstPicture(attempt(3, 8), 9 * kSecond);
    rig.session.carryOut(rig.session.judge().died(60, 70, {}), 10 * kSecond);
    rig.session.carryOut(rig.session.judge().leave(), 11 * kSecond);
    rig.report({{.type = Type::saved, .id = attempt(3, 8), .verdict = Verdict{70}, .fileName = "c.mp4", .silent = true}}, 12 * kSecond);
    CHECK(rig.bodies() == missing);
}
TEST_CASE("an interrupted attempt of Keep my best runs without sound: one message for its two parts") {
    const Bodies missing{texts::soundMissing().body};
    const auto saved = [](WorkId id, bool silent) {
        return RecorderEvent{.type = Type::saved, .id = id, .verdict = Verdict{87}, .fileName = "a.mp4", .silent = silent};
    };
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), kSecond);
    const auto interrupt = [&] {
        rig.session.leavingGame(10 * kSecond);
        rig.session.backInGame(20 * kSecond);
        rig.firstPicture(attempt(1, 1, 2), 21 * kSecond);
    };
    const auto best = [&] { rig.session.carryOut(rig.session.judge().died(40, 87, {}), 30 * kSecond); };
    const auto reset = [&] { rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), 31 * kSecond); };
    const auto leave = [&] { rig.session.carryOut(rig.session.judge().leave(), 40 * kSecond); };
    SUBCASE("the game gave no sound, and the level is left after the best") {
        rig.heard = false;
        interrupt();
        best();
        leave();
        CHECK(rig.bodies() == missing);
        rig.report({saved(attempt(1, 1), false), saved(attempt(1, 1, 2), false)}, 41 * kSecond);
        CHECK(rig.told.empty());
    }
    SUBCASE("the game gave no sound, and the first part is saved while the next attempt records") {
        rig.heard = false;
        interrupt();
        best();
        reset();
        rig.report({saved(attempt(1, 1), false), saved(attempt(1, 1, 2), false)}, 32 * kSecond);
        CHECK(rig.bodies() == missing);
        SUBCASE("which is dropped") {
            leave();
            CHECK(rig.told.empty());
        }
        SUBCASE("which is a best too: nobody has told of that one") {
            rig.session.carryOut(rig.session.judge().died(87, 90, {}), 39 * kSecond);
            leave();
            CHECK(rig.bodies() == missing);
        }
    }
    SUBCASE("both files are silent") {
        interrupt();
        best();
        SUBCASE("the level is left") {
            leave();
            rig.report({saved(attempt(1, 1), true), saved(attempt(1, 1, 2), true)}, 41 * kSecond);
            CHECK(rig.bodies() == missing);
        }
        SUBCASE("the second one is saved first") {
            leave();
            rig.report({saved(attempt(1, 1, 2), true), saved(attempt(1, 1), true)}, 41 * kSecond);
            CHECK(rig.bodies() == missing);
        }
        SUBCASE("the next attempt is silent too: nobody has told of that one") {
            reset();
            rig.report({saved(attempt(1, 1), true), saved(attempt(1, 1, 2), true)}, 32 * kSecond);
            CHECK(rig.bodies() == missing);
            rig.session.carryOut(rig.session.judge().died(87, 90, {}), 39 * kSecond);
            leave();
            rig.report({saved(attempt(2, 2), true)}, 41 * kSecond);
            CHECK(rig.bodies() == missing);
        }
    }
    SUBCASE("the recorder says so for each part") {
        rig.report({{.type = Type::noSound, .id = attempt(1, 1)}}, 5 * kSecond);
        CHECK(rig.bodies() == Bodies{texts::noSound().body});
        interrupt();
        rig.report({{.type = Type::noSound, .id = attempt(1, 1, 2)}}, 25 * kSecond);
        best();
        leave();
        rig.report({saved(attempt(1, 1), true), saved(attempt(1, 1, 2), true)}, 41 * kSecond);
        CHECK(rig.told.empty());
    }
}
TEST_CASE("a recording by hand in the place of an attempt: what was told of the attempts does not count for it") {
    const std::string missing = texts::soundMissing().body, noSound = texts::noSound().body, plain = "Video saved to your gallery.\na.mp4";
    const RecorderEvent silent{.type = Type::saved, .id = hand(1, 50), .fileName = "a.mp4", .silent = true};
    Rig rig;
    const auto attemptsUntilThePress = [&] {
        rig.session.setWishes(keepBest, 0);
        rig.session.enter(classic, {}, at(1), 0);
        rig.firstPicture(attempt(1, 1), kSecond);
        rig.report({{.type = Type::noSound, .id = attempt(1, 1)}}, 4 * kSecond);
        CHECK(rig.bodies() == Bodies{noSound});
        for (int i = 2; i < 40; i += 1) rig.session.carryOut(rig.session.judge().reset(true, {}, at(i)), i * 60 * kSecond);
        rig.session.recordPressed("", at(50), 3000 * kSecond);
        CHECK(rig.count("sound on") == 1);  // a cut
        CHECK(rig.told.empty());
    };
    SUBCASE("its video is silent") {
        attemptsUntilThePress();
        rig.session.recordPressed("", at(51), 3600 * kSecond);
        CHECK(rig.told.empty());
        rig.report({silent}, 3601 * kSecond);
        CHECK(rig.bodies() == Bodies{missing, plain});
    }
    SUBCASE("the game gave no sound either: once, at the stop") {
        rig.heard = false;
        attemptsUntilThePress();
        rig.session.recordPressed("", at(51), 3600 * kSecond);
        CHECK(rig.bodies() == Bodies{missing});
        rig.report({silent}, 3601 * kSecond);
        CHECK(rig.bodies() == Bodies{plain});
    }
    SUBCASE("there was no tap from the start, so the recorder does not call it silent") {
        rig.tap = nullptr;
        rig.heard = false;
        attemptsUntilThePress();
        rig.session.recordPressed("", at(51), 3600 * kSecond);
        CHECK(rig.bodies() == Bodies{missing});
        RecorderEvent saved = silent;
        saved.silent = false;
        rig.report({saved}, 3601 * kSecond);
        CHECK(rig.bodies() == Bodies{plain});
    }
    SUBCASE("there was no tap from the start, and what the recorder says of it was held back: the player knew it of part 1") {
        rig.tap = nullptr;
        rig.heard = false;
        rig.session.setWishes(keepBest, 0);
        rig.session.enter(classic, {}, at(1), 0);
        rig.firstPicture(attempt(1, 1), kSecond);
        rig.report({{.type = Type::noSound, .id = attempt(1, 1)}}, 2 * kSecond);
        CHECK(rig.bodies() == Bodies{noSound});
        rig.session.leavingGame(10 * kSecond);
        rig.session.backInGame(20 * kSecond);
        rig.firstPicture(attempt(1, 1, 2), 21 * kSecond);
        rig.report({{.type = Type::noSound, .id = attempt(1, 1, 2)}}, 22 * kSecond);
        CHECK(rig.told.empty());
        rig.session.recordPressed("", at(50), 30 * kSecond);
        rig.session.frameDrawn(31 * kSecond);
        CHECK(rig.told.empty());
        rig.session.recordPressed("", at(51), 40 * kSecond);
        CHECK(rig.bodies() == Bodies{missing});
        RecorderEvent saved = silent;
        saved.silent = false;
        rig.report({saved}, 41 * kSecond);
        CHECK(rig.bodies() == Bodies{plain});
    }
    SUBCASE("a silent attempt is saved after the press, and the recorder speaks of the recording by hand") {
        rig.session.setWishes(keepBest, 0);
        rig.session.enter(classic, {}, at(1), 0);
        rig.firstPicture(attempt(1, 1), kSecond);
        rig.session.carryOut(rig.session.judge().died(40, 87, {}), 2 * kSecond);
        rig.session.recordPressed("", at(50), 3 * kSecond);
        const RecorderEvent first{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{87}, .fileName = "b.mp4", .silent = true};
        const RecorderEvent without{.type = Type::noSound, .id = hand(1, 50)};
        const std::string best = "New best, 87%, saved to your gallery.\nb.mp4";
        SUBCASE("the attempt first: that does not count for the recording by hand") {
            rig.report({first}, 4 * kSecond);
            CHECK(rig.bodies() == Bodies{missing, best});
            rig.report({without}, 5 * kSecond);
            CHECK(rig.bodies() == Bodies{noSound});
        }
        SUBCASE("the recording by hand first: the attempt before it has the same cause") {
            rig.report({without}, 4 * kSecond);
            CHECK(rig.bodies() == Bodies{noSound});
            rig.report({first}, 5 * kSecond);
            CHECK(rig.bodies() == Bodies{best});
        }
        rig.session.recordPressed("", at(51), 9 * kSecond);
        rig.report({silent}, 10 * kSecond);
        CHECK(rig.bodies() == Bodies{plain});
    }
}
TEST_CASE("without the badge a line says that it records") {
    Rig rig;
    rig.session.setWishes({.video = {}, .showBadge = false}, 0);
    rig.session.recordPressed("", at(4), 0);
    CHECK(rig.told.empty());
    rig.firstPicture(hand(1, 4), kSecond);
    CHECK(rig.bodies() == Bodies{"Recording"});
    CHECK(rig.session.badge(2 * kSecond).kind == BadgeKind::none);
}
TEST_CASE("without the badge, a press during an attempt says that it records, once") {
    Rig rig;
    rig.session.setWishes({.video = {}, .showBadge = false, .keepBestRuns = true}, 0);
    rig.session.enter(classic, {}, at(1), 0);
    SUBCASE("the attempt has pictures") {
        rig.firstPicture(attempt(1, 1), kSecond);
        CHECK(rig.told.empty());
        rig.session.recordPressed("Stereo Madness", at(4), 2 * kSecond);
    }
    SUBCASE("it has none yet") {
        rig.session.recordPressed("Stereo Madness", at(4), kSecond);
        CHECK(rig.told.empty());
        rig.firstPicture(hand(1, 4), 2 * kSecond);
    }
    CHECK(rig.bodies() == Bodies{"Recording"});
    rig.session.frameDrawn(3 * kSecond);
    CHECK(rig.told.empty());
}
TEST_CASE("with the badge, nothing more is said of a press during an attempt") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), kSecond);
    rig.session.recordPressed("Stereo Madness", at(4), 2 * kSecond);
    CHECK(rig.told.empty());
}
TEST_CASE("a software encoder in place of the phone's own one is told: for each recording by hand, and once for all attempts") {
    const Bodies low{texts::lowQuality().body};
    Rig rig;
    const auto softwarePicture = [&](WorkId id, Nanos now) {
        rig.recorder.now = RecorderState::recording;
        rig.report({{.type = Type::started, .id = id, .software = true}}, now);
    };
    SUBCASE("by hand") {
        for (int i = 1; i <= 2; i += 1) {
            rig.session.recordPressed("", at(i), 0);
            softwarePicture(hand(i, i), kSecond);
            CHECK(rig.bodies() == low);
            rig.session.recordPressed("", at(i), 2 * kSecond);
        }
        rig.session.recordPressed("", at(3), 3 * kSecond);
        rig.firstPicture(hand(3, 3), 4 * kSecond);
        CHECK(rig.told.empty());
    }
    SUBCASE("without the badge, after the word that it records") {
        rig.session.setWishes({.video = {}, .showBadge = false}, 0);
        rig.session.recordPressed("", at(4), 0);
        softwarePicture(hand(1, 4), kSecond);
        CHECK(rig.bodies() == Bodies{"Recording", low[0]});
    }
    SUBCASE("attempts") {
        rig.session.setWishes(keepBest, 0);
        rig.session.enter(classic, {}, at(1), 0);
        softwarePicture(attempt(1, 1), kSecond);
        CHECK(rig.bodies() == low);
        rig.session.carryOut(rig.session.judge().leave(), 2 * kSecond);
        rig.session.enter(tower, {}, at(3), 3 * kSecond);
        softwarePicture(attempt(2, 3), 4 * kSecond);
        CHECK(rig.told.empty());
        SUBCASE("a press takes the place of one, with the same encoder") {
            rig.session.recordPressed("", at(5), 5 * kSecond);
            CHECK(rig.bodies() == low);
        }
        SUBCASE("a recording by hand after them") {
            rig.session.carryOut(rig.session.judge().leave(), 5 * kSecond);
            rig.session.recordPressed("", at(6), 6 * kSecond);
            CHECK(rig.told.empty());  // the encoder is not open yet
            softwarePicture(hand(1, 6), 7 * kSecond);
            CHECK(rig.bodies() == low);
        }
    }
    SUBCASE("a press soon after the message for an attempt: once for the same encoder") {
        rig.session.setWishes(keepBest, 0);
        rig.session.enter(classic, {}, at(1), 0);
        softwarePicture(attempt(1, 1), kSecond);
        rig.session.recordPressed("", at(2), 2 * kSecond);
        CHECK(rig.bodies() == low);
    }
}
TEST_CASE("closing: sound off, the last order, then the wait for the files") {
    Rig rig;
    rig.session.recordPressed("", at(4), 0);
    CHECK(rig.session.closing(3 * kSecond, kSecond));
    CHECK(rig.recorder.steps == Steps{"sound on", "order", "sound off", "order", "finish"});
    CHECK(rig.lastOrder() == end(hand(1, 4), keep));
    CHECK(rig.recorder.waited == 3 * kSecond);
    Rig late;
    late.recorder.finishesInTime = false;
    CHECK(!late.session.closing(3 * kSecond, 0));
    CHECK(late.recorder.steps == Steps{"finish"});
}
TEST_CASE("videos from last time, a lost one, and one that stayed outside the gallery") {
    Rig rig;
    rig.report({{.type = Type::recovered, .count = 0}});
    CHECK(rig.told.empty());
    rig.report({{.type = Type::recovered, .fileName = "d.mp4", .count = 1}});
    CHECK(rig.bodies() == Bodies{"A recording from last time was saved to your gallery.\nd.mp4"});
    rig.report({{.type = Type::recovered, .count = 2}});
    CHECK(rig.bodies() == Bodies{"2 recordings from last time were saved to your gallery."});
    rig.report({{.type = Type::lost, .id = hand(1, 4)}});
    CHECK(rig.bodies() == Bodies{"The recording failed and could not be saved. The Geode log says why."});
    rig.report({{.type = Type::saved,
                 .id = hand(1, 4),
                 .problem = Problem::noPermission,
                 .fileName = "e.mp4",
                 .folder = "/storage/emulated/0/Android/media/com.geode.launcher/save/x/videos"}});
    REQUIRE(rig.told.size() == 1);
    CHECK(rig.told[0] == texts::outsideGallery(Problem::noPermission, "save > x > videos", "e.mp4"));
}
TEST_CASE("Keep my best runs through the session") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), kSecond);
    CHECK(rig.lastOrder() == start(attempt(1, 1), "Stereo Madness"));
    CHECK(rig.session.face() == ButtonFace::record);
    CHECK(rig.count("sound on") == 1);
    rig.firstPicture(attempt(1, 1), 2 * kSecond);
    CHECK(rig.session.badge(44 * kSecond).kind == BadgeKind::automatic);
    CHECK(rig.session.badge(44 * kSecond).text == "AUTO 0:42");

    rig.session.carryOut(rig.session.judge().died(40, 87, {}), 45 * kSecond);
    CHECK(rig.lastOrder() == FileOrder{.mark = FileOrder::Mark{attempt(1, 1), {87}}});
    CHECK(rig.session.badge(45 * kSecond).text == "AUTO 0:43");  // a mark begins nothing
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(9)), 46 * kSecond);
    CHECK(rig.lastOrder() == cut(attempt(1, 1), keep, attempt(2, 9), "Stereo Madness"));
    CHECK(rig.count("sound on") == 1);
    CHECK(rig.count("sound off") == 0);
    CHECK(rig.session.badge(47 * kSecond).text == "AUTO 0:01");

    rig.report({{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{87}, .fileName = "c.mp4"}}, 48 * kSecond);
    CHECK(rig.told.empty());
    CHECK(rig.session.badge(49 * kSecond).text == "87% saved");
    CHECK(rig.session.badge(51 * kSecond).text == "AUTO 0:05");
    rig.report({{.type = Type::saved, .id = attempt(2, 9), .verdict = kComplete, .fileName = "c.mp4"}}, 52 * kSecond);
    CHECK(rig.session.badge(53 * kSecond).text == "complete saved");

    rig.endsByItself(attempt(2, 9), Problem::encoderFailed, 55 * kSecond);
    CHECK(rig.lastOrder() == end(attempt(2, 9), drop));
    CHECK(rig.count("sound off") == 1);
    const std::size_t before = rig.recorder.orders.size();
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(20)), 56 * kSecond);
    rig.session.carryOut(rig.session.judge().leave(), 57 * kSecond);
    CHECK(rig.recorder.orders.size() == before);  // off until the next level
    rig.session.enter(tower, {}, at(30), 58 * kSecond);
    CHECK(rig.lastOrder() == start(attempt(3, 30), "The Tower"));
}
TEST_CASE("Keep my best runs without the badge says what it kept in a line") {
    Rig rig;
    rig.session.setWishes({.video = {}, .showBadge = false, .keepBestRuns = true}, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), kSecond);
    CHECK(rig.told.empty());  // it begins without a word
    rig.report({{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{87}, .fileName = "c.mp4"}}, 2 * kSecond);
    CHECK(rig.bodies() == Bodies{"New best, 87%, saved to your gallery.\nc.mp4"});
    CHECK(rig.session.badge(2 * kSecond).kind == BadgeKind::none);
}
TEST_CASE("whoever records by hand sees REC, also when the attempt before it is saved") {
    const RecorderEvent saved{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{87}, .fileName = "c.mp4"};
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), 0);
    rig.session.carryOut(rig.session.judge().died(40, 87, {}), kSecond);
    SUBCASE("saved after the press: a line tells it") {
        rig.session.recordPressed("Stereo Madness", at(4), 2 * kSecond);
        rig.report({saved}, 3 * kSecond);
        CHECK(rig.bodies() == Bodies{"New best, 87%, saved to your gallery.\nc.mp4"});
        CHECK(rig.session.badge(3 * kSecond).kind == BadgeKind::byHand);
        CHECK(rig.session.badge(3 * kSecond).text == "REC 0:01");
    }
    SUBCASE("saved right before the press") {
        rig.session.carryOut(rig.session.judge().reset(true, {}, at(3)), 1500 * kMillisecond);
        rig.report({saved}, 2 * kSecond);
        CHECK(rig.session.badge(2 * kSecond).text == "87% saved");
        rig.session.recordPressed("Stereo Madness", at(4), 3 * kSecond);
        CHECK(rig.session.badge(3 * kSecond).text == "REC 0:00");
        CHECK(rig.told.empty());
    }
}
TEST_CASE("an attempt that cannot start: a line and no popup, once for each level that is opened") {
    const std::string off = "\nKeep my best runs is off until you open a level again.";
    const auto cannotStart = [](Rig& rig, WorkId id, Problem problem) {
        rig.recorder.now = RecorderState::idle;
        rig.report({{.type = Type::notStarted, .id = id, .problem = problem}});
    };
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    cannotStart(rig, attempt(1, 1), Problem::encoderBusy);
    REQUIRE(rig.told.size() == 1);
    CHECK(rig.told[0].way == Text::Way::line);
    CHECK(rig.told[0].look == Text::Look::problem);
    CHECK(rig.bodies() == Bodies{"Another app may be recording right now." + off});
    CHECK(rig.count("sound off") == 1);
    SUBCASE("the next attempts do not try it again") {
        const std::size_t before = rig.recorder.orders.size();
        rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), 0);
        CHECK(rig.recorder.orders.size() == before);
    }
    SUBCASE("another setting was changed inside the level, and then they do") {
        rig.session.changeWishes({.video = {}, .soundOffset = 1, .keepBestRuns = true}, 0);
        rig.session.carryOut(rig.session.judge().reset(true, {}, at(2)), 0);
        cannotStart(rig, attempt(2, 2), Problem::encoderBusy);
        CHECK(rig.told.empty());
    }
    SUBCASE("the player presses REC: that is answered with the popup") {
        rig.session.recordPressed("Stereo Madness", at(3), 0);
        cannotStart(rig, hand(1, 3), Problem::encoderBusy);
        CHECK(rig.told == std::vector<Text>{texts::cannotRecord(Problem::encoderBusy, "7.1.2")});
    }
    SUBCASE("the next level, with another reason") {
        for (const Problem problem : {Problem::noSpace, Problem::graphicsFailed}) {
            rig.session.carryOut(rig.session.judge().leave(), 0);
            rig.session.enter(classic, {}, at(5), 0);
            CHECK(rig.session.recording());
            const int number = problem == Problem::noSpace ? 2 : 3;
            cannotStart(rig, attempt(number, 5), problem);
            CHECK(rig.bodies() == Bodies{(number == 2 ? "Your phone is almost full." : "The recording did not start because of a problem.") + off});
        }
    }
    SUBCASE("the player has switched it off a moment before the report") {
        rig.session.carryOut(rig.session.judge().leave(), 0);
        rig.session.enter(classic, {}, at(5), 0);
        rig.session.changeWishes({}, 0);
        cannotStart(rig, attempt(2, 5), Problem::encoderBusy);
        CHECK(rig.told.empty());
    }
}
TEST_CASE("an old report about a recording that is over does not end the one that runs") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), 0);
    rig.session.recordPressed("Stereo Madness", at(2), kSecond);
    const auto stillRuns = [&](std::size_t orders) {
        CHECK(rig.recorder.orders.size() == orders);
        CHECK(rig.session.face() == ButtonFace::stop);
        CHECK(rig.count("sound off") == 0);
        CHECK(rig.told.empty());
    };
    SUBCASE("ended") { rig.report({{.type = Type::ended, .id = attempt(1, 1), .problem = Problem::encoderFailed}}, 2 * kSecond); }
    SUBCASE("not started") { rig.report({{.type = Type::notStarted, .id = attempt(1, 1), .problem = Problem::encoderBusy}}, 2 * kSecond); }
    stillRuns(2);
    rig.session.recordPressed("Stereo Madness", at(3), 3 * kSecond);
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(4)), 4 * kSecond);
    CHECK(rig.lastOrder() == start(attempt(2, 4), "Stereo Madness"));  // nor does it switch Keep my best runs off
}
TEST_CASE("after a recording by hand Keep my best runs goes on with the next attempt") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), 0);
    rig.session.recordPressed("Stereo Madness", at(2), kSecond);
    rig.session.carryOut(rig.session.judge().died(40, 50, {}), 2 * kSecond);
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(3)), 2 * kSecond);
    CHECK(rig.recorder.orders.size() == 2);  // the recording by hand goes through all of that
    rig.session.recordPressed("Stereo Madness", at(4), 3 * kSecond);
    CHECK(rig.lastOrder() == end(hand(1, 2), keep));
    CHECK(!rig.session.recording());  // the rest of this attempt has no beginning
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(5)), 4 * kSecond);
    CHECK(rig.lastOrder() == start(attempt(2, 5), "Stereo Madness"));
    rig.firstPicture(attempt(2, 5), 5 * kSecond);
    CHECK(rig.session.badge(6 * kSecond).text == "AUTO 0:01");
}
TEST_CASE("Keep my best runs switched off inside a level") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.session.setWishes({}, kSecond);
    CHECK(rig.lastOrder() == end(attempt(1, 1), drop));
    CHECK(rig.count("sound off") == 1);
}
TEST_CASE("an attempt that is interrupted by another app goes on in a second part") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.session.leavingGame(kSecond);
    CHECK(rig.lastOrder() == end(attempt(1, 1), hold));
    rig.session.backInGame(9 * kSecond);
    CHECK(rig.lastOrder() == start(attempt(1, 1, 2), "Stereo Madness"));
    CHECK(rig.recorder.orders.back().options.sound == rig.tap);
    CHECK(rig.recorder.steps == Steps{"sound on", "order", "sound off", "order", "sound on", "order"});
}
TEST_CASE("a press during an attempt cuts it without closing the encoder") {
    Rig rig;
    rig.session.setWishes(keepBest, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.firstPicture(attempt(1, 1), 0);
    rig.session.recordPressed("Stereo Madness", at(4), kSecond);
    CHECK(rig.lastOrder() == cut(attempt(1, 1), drop, hand(1, 4), "Stereo Madness"));
    CHECK(rig.recorder.steps == Steps{"sound on", "order", "order"});
    CHECK(rig.session.face() == ButtonFace::stop);
    CHECK(rig.session.badge(3 * kSecond).text == "REC 0:02");
}
TEST_CASE("orders and reports are in the log, with the recorder's own words") {
    static std::vector<std::string> lines;  // a sink has no other way to a test
    setLogSink([](LogLevel level, std::string_view line) { lines.push_back(std::string(level == LogLevel::warn ? "warn " : "info ") + std::string(line)); });
    Rig rig;
    rig.session.setWishes({.video = {Quality::high, 720, 30}, .soundOffset = 40 * kMillisecond, .keepBestRuns = true}, 0);
    rig.session.enter(classic, {}, at(1), 0);
    rig.report({{.type = Type::started, .id = attempt(1, 1), .software = true}});
    rig.session.carryOut(rig.session.judge().died(40, 87, {}), 0);
    rig.session.carryOut(rig.session.judge().reset(true, {}, at(9)), 0);
    rig.recorder.now = RecorderState::idle;
    rig.report({{.type = Type::ended, .id = attempt(2, 9), .problem = Problem::encoderFailed, .detail = "error 7"}});
    rig.report({{.type = Type::saved, .id = attempt(1, 1), .verdict = Verdict{87}, .fileName = "c.mp4"}});
    rig.report({{.type = Type::saved, .id = attempt(3, 9), .verdict = Verdict{88}, .fileName = "d.mp4", .silent = true}});
    rig.report({{.type = Type::recovered, .count = 2}});
    setLogSink(nullptr);
    CHECK(lines == std::vector<std::string>{
                       "info opening: 720p, 30 FPS, quality high, sound 44100 Hz, offset 40 ms",
                       "info order: start 20261222-153001-a0001-p1.mp4.work",
                       "warn recorder: started 20261222-153001-a0001-p1.mp4.work, with a software encoder",
                       "info order: mark 20261222-153001-a0001-p1.mp4.work 87%",
                       "info order: end 20261222-153001-a0001-p1.mp4.work keep, start 20261222-153009-a0002-p1.mp4.work",
                       "warn recorder: ended 20261222-153009-a0002-p1.mp4.work, encoder failed, error 7",
                       "info order: end 20261222-153009-a0002-p1.mp4.work drop",
                       "info recorder: saved 20261222-153001-a0001-p1.mp4.work, c.mp4",
                       "warn recorder: saved 20261222-153009-a0003-p1.mp4.work, d.mp4, without sound",
                       "info recorder: recovered 2",
                   });
}
TEST_CASE("the time in the video runs from the first picture of the newest file, and only while pictures are taken") {
    Rig rig;
    CHECK(!rig.session.videoTime(kSecond));
    rig.session.recordPressed("", at(4), kSecond);
    CHECK(!rig.session.videoTime(2 * kSecond));  // no picture yet
    rig.firstPicture(hand(1, 4), 3 * kSecond);
    CHECK(rig.session.videoTime(5 * kSecond) == 2 * kSecond);
    rig.session.setWishes({.video = {}, .showBadge = false}, 0);
    CHECK(rig.session.videoTime(5 * kSecond) == 2 * kSecond);  // with or without the badge
    rig.session.recordPressed("", at(9), 6 * kSecond);
    CHECK(!rig.session.videoTime(7 * kSecond));
}

namespace {

// The events of a level, with the log they write.
struct LevelRig : Rig {
    LevelEvents events;
    LevelRig() {
        lines().clear();
        setLogSink([](LogLevel, std::string_view line) { lines().emplace_back(line); });
    }
    ~LevelRig() { setLogSink(nullptr); }
    static std::vector<std::string>& lines() {  // a sink has no other way to a test
        static std::vector<std::string> all;
        return all;
    }
    static std::vector<std::string> eventLines() {
        std::vector<std::string> all;
        for (const std::string& line : std::exchange(lines(), {})) {
            if (line.starts_with("event")) all.push_back(line);
        }
        return all;
    }
};
using Lines = std::vector<std::string>;

}  // namespace

TEST_CASE("each event of a level is one line with the time in the video") {
    LevelRig rig;
    rig.events.reset(rig.session, 0, {}, {}, at(1), 0);  // the game does that before the level is entered
    const int visit = rig.events.entered(rig.session, classic, {.best = 40}, at(1), kSecond);
    CHECK(visit != 0);
    CHECK(rig.recorder.orders.empty());
    CHECK(LevelRig::eventLines() == Lines{
                                        "event without video: reset, best 0, practice 0, start position 0, ignore damage 0, checkpoints 0",
                                        "event without video: entered, best 40, practice 0, start position 0, ignore damage 0, checkpoints 0",
                                    });

    rig.session.recordPressed("Stereo Madness", at(4), kSecond);
    rig.firstPicture(hand(1, 4), 2 * kSecond);
    rig.events.begin();
    rig.events.died(rig.session, visit, {.best = 40}, {.best = 87, .dead = true}, 14'345 * kMillisecond);
    rig.events.reset(rig.session, visit, {.best = 87, .dead = true}, {.best = 87}, at(8), 16 * kSecond);
    rig.events.begin();
    rig.events.practiceSwitched(rig.session, visit, {.flags = {.practice = true}, .best = 87, .checkpoints = 2}, 17 * kSecond);
    rig.events.begin();
    rig.events.completed(rig.session, visit, {.flags = {.testMode = true, .ignoreDamage = true}, .best = 87}, 20 * kSecond);
    rig.events.left(rig.session, visit, 21 * kSecond);
    rig.events.left(rig.session, visit, 22 * kSecond);  // onQuit and then the end of the PlayLayer
    CHECK(LevelRig::eventLines() == Lines{
                                        "event 12.345 s: died, best 40 to 87, practice 0, start position 0, ignore damage 0, checkpoints 0",
                                        "event 14.000 s: reset, best 87, practice 0, start position 0, ignore damage 0, checkpoints 0",
                                        "event 15.000 s: practice switched, best 87, practice 1, start position 0, ignore damage 0, checkpoints 2",
                                        "event 18.000 s: completed, best 87, practice 0, start position 1, ignore damage 1, checkpoints 0",
                                        "event 19.000 s: left",
                                    });
    CHECK(rig.recorder.orders.size() == 1);  // with Keep my best runs off, the events decide nothing
}
TEST_CASE("the events of a level reach the judge") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const int visit = rig.events.entered(rig.session, classic, {}, at(1), 0);
    CHECK(rig.lastOrder() == start(attempt(1, 1), "Stereo Madness"));
    rig.events.begin();
    rig.events.died(rig.session, visit, {.best = 40}, {.best = 87, .dead = true}, 0);
    CHECK(rig.lastOrder() == FileOrder{.mark = FileOrder::Mark{attempt(1, 1), {87}}});
    rig.events.reset(rig.session, visit, {.best = 87, .dead = true}, {.best = 87}, at(2), 0);
    CHECK(rig.lastOrder() == cut(attempt(1, 1), keep, attempt(2, 2), "Stereo Madness"));
    rig.events.begin();
    rig.events.practiceSwitched(rig.session, visit, {.flags = {.practice = true}}, 0);
    CHECK(rig.lastOrder() == end(attempt(2, 2), drop));
    rig.events.reset(rig.session, visit, {}, {}, at(3), 0);
    rig.events.begin();
    rig.events.completed(rig.session, visit, {}, 0);
    CHECK(rig.lastOrder() == FileOrder{.mark = FileOrder::Mark{attempt(3, 3), kComplete}});
    rig.events.left(rig.session, visit, 0);
    CHECK(rig.lastOrder() == end(attempt(3, 3), keep));
}
TEST_CASE("a reset inside a death is told after it, and the death keeps the flags it had") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const int visit = rig.events.entered(rig.session, classic, {}, at(1), 0);
    LevelRig::eventLines();
    const std::size_t before = rig.recorder.orders.size();
    SUBCASE("a new best") {
        rig.events.begin();
        rig.events.reset(rig.session, visit, {.best = 87, .dead = true}, {.best = 87}, at(2), 0);
        CHECK(rig.recorder.orders.size() == before);  // held back
        rig.events.died(rig.session, visit, {.best = 40}, {.best = 87}, 0);  // the player lives again already
        REQUIRE(rig.recorder.orders.size() == before + 2);
        CHECK(rig.recorder.orders[before].files == FileOrder{.mark = FileOrder::Mark{attempt(1, 1), {87}}});
        CHECK(rig.lastOrder() == cut(attempt(1, 1), keep, attempt(2, 2), "Stereo Madness"));
        const Lines lines = LevelRig::eventLines();
        REQUIRE(lines.size() == 2);
        CHECK(lines[0].find(": died, best 40 to 87,") != std::string::npos);
        CHECK(lines[1].find(": reset,") != std::string::npos);
    }
    SUBCASE("with Ignore Damage on, which the reset switches off") {
        rig.events.begin();
        rig.events.reset(rig.session, visit, {.flags = {.ignoreDamage = true}, .best = 87, .dead = true}, {.best = 87}, at(2), 0);
        rig.events.died(rig.session, visit, {.best = 40}, {.best = 87}, 0);
        CHECK(rig.count("order") == static_cast<long>(before) + 2);
        CHECK(rig.recorder.orders[before].files == end(attempt(1, 1), drop));
        CHECK(rig.lastOrder() == start(attempt(2, 2), "Stereo Madness"));
    }
    SUBCASE("one function inside another") {
        rig.events.begin();
        rig.events.begin();
        rig.events.reset(rig.session, visit, {.best = 87, .dead = true}, {.best = 87}, at(2), 0);
        rig.events.died(rig.session, visit, {.best = 40}, {.best = 87}, 0);
        CHECK(rig.recorder.orders.size() == before + 1);  // the reset still waits for the outer one
        rig.events.practiceSwitched(rig.session, visit, {.best = 87}, 0);
        CHECK(rig.lastOrder() == cut(attempt(1, 1), keep, attempt(2, 2), "Stereo Madness"));
    }
    // And nothing is held back afterwards.
    const std::size_t after = rig.recorder.orders.size();
    rig.events.reset(rig.session, visit, {}, {}, at(9), 0);
    CHECK(rig.recorder.orders.size() == after + 1);
}
TEST_CASE("the retry comes in the frame of the death, right after it: the best is saved, and the next attempt begins without it") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const int visit = rig.events.entered(rig.session, classic, {.best = 40}, at(1), 0);
    rig.firstPicture(attempt(1, 1), 0);
    const std::size_t before = rig.recorder.orders.size();
    const auto bothOrders = [&](Verdict verdict) {
        REQUIRE(rig.recorder.orders.size() == before + 2);
        CHECK(rig.recorder.orders[before].files == FileOrder{.mark = FileOrder::Mark{attempt(1, 1), verdict}});
        CHECK(rig.lastOrder() == cut(attempt(1, 1), keep, attempt(2, 2), "Stereo Madness"));
    };
    SUBCASE("a death") {
        rig.events.begin();
        rig.events.died(rig.session, visit, {.best = 40}, {.best = 87, .dead = true}, kSecond);
        rig.events.reset(rig.session, visit, {.best = 87, .dead = true}, {.best = 87}, at(2), kSecond);
        bothOrders({87});
        SUBCASE("the second player of a dual dies after that") {
            rig.events.begin();
            rig.events.died(rig.session, visit, {.best = 87}, {.best = 87, .dead = true}, kSecond);
        }
        SUBCASE("and nothing more") {}
    }
    SUBCASE("the end of the level, with the reset inside the game's own function") {
        rig.events.begin();
        rig.events.reset(rig.session, visit, {.best = 100}, {.best = 100}, at(2), kSecond);
        rig.events.completed(rig.session, visit, {.best = 100}, kSecond);
        bothOrders(kComplete);
    }
    rig.events.reset(rig.session, visit, {.best = 87}, {.best = 87}, at(3), 2 * kSecond);
    CHECK(rig.lastOrder() == cut(attempt(2, 2), drop, attempt(3, 3), "Stereo Madness"));
}
TEST_CASE("practice mode is switched on or off with a reset inside: a best before it keeps its verdict, and nothing else gets it") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const int visit = rig.events.entered(rig.session, classic, {.best = 40}, at(1), 0);
    const LevelState normal{.best = 87}, practice{.flags = {.practice = true}, .best = 87};
    rig.events.begin();
    rig.events.died(rig.session, visit, {.best = 40}, {.best = 87, .dead = true}, 0);
    rig.events.begin();
    rig.events.reset(rig.session, visit, practice, practice, at(2), 0);
    rig.events.practiceSwitched(rig.session, visit, practice, 0);
    CHECK(rig.lastOrder() == end(attempt(1, 1), keep));
    CHECK(rig.recorder.orders.size() == 3);

    rig.events.begin();
    rig.events.reset(rig.session, visit, normal, normal, at(3), 0);
    rig.events.practiceSwitched(rig.session, visit, normal, 0);
    CHECK(rig.lastOrder() == start(attempt(2, 3), "Stereo Madness"));
    rig.events.left(rig.session, visit, 0);
    CHECK(rig.lastOrder() == end(attempt(2, 3), drop));
}
TEST_CASE("the recorder and the sound hook rest while no attempt can count, and the next one that can opens them again") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const auto rests = [&](long times) {
        rig.session.frameDrawn(kSecond);
        CHECK(!rig.session.recording());
        CHECK(rig.count("sound on") == times);
        CHECK(rig.count("sound off") == times);
    };
    const auto records = [&](long times) {
        CHECK(rig.session.recording());
        CHECK(rig.recorder.orders.back().options.sound == rig.tap);
        CHECK(rig.count("sound on") == times);
        CHECK(rig.count("sound off") == times - 1);
    };
    rests(0);
    const LevelState normal{}, practice{.flags = {.practice = true}}, startPosition{.flags = {.testMode = true}}, noDamage{.flags = {.ignoreDamage = true}};
    int visit = 0;
    const auto toggle = [&](LevelState const& after) {
        rig.events.begin();
        rig.events.practiceSwitched(rig.session, visit, after, 0);
    };
    const auto reset = [&](LevelState const& now, int second) { rig.events.reset(rig.session, visit, now, now, at(second), 0); };
    SUBCASE("menus and the way from level to level") {
        visit = rig.events.entered(rig.session, classic, normal, at(1), 0);
        rig.firstPicture(attempt(1, 1), 0);
        records(1);
        rig.events.left(rig.session, visit, 0);
        rests(1);
        rig.events.reset(rig.session, 0, normal, normal, at(2), 0);  // the next level is being loaded
        rests(1);
        rig.events.entered(rig.session, tower, normal, at(3), 0);
        records(2);
    }
    SUBCASE("practice mode") {
        visit = rig.events.entered(rig.session, classic, normal, at(1), 0);
        rig.firstPicture(attempt(1, 1), 0);
        toggle(practice);
        rests(1);
        reset(practice, 2);
        rests(1);
        toggle(normal);
        rests(1);
        reset(normal, 3);
        records(2);
    }
    SUBCASE("a level that is opened with a start position") {
        visit = rig.events.entered(rig.session, classic, startPosition, at(1), 0);
        reset(startPosition, 2);
        rests(0);
        reset(normal, 3);
        records(1);
    }
    SUBCASE("a start position in the middle") {
        visit = rig.events.entered(rig.session, classic, normal, at(1), 0);
        rig.firstPicture(attempt(1, 1), 0);
        reset(startPosition, 2);
        rests(1);
        reset(normal, 3);
        records(2);
    }
    SUBCASE("Ignore Damage") {
        visit = rig.events.entered(rig.session, classic, normal, at(1), 0);
        rig.firstPicture(attempt(1, 1), 0);
        reset(noDamage, 2);
        rests(1);
        rig.events.begin();
        rig.events.completed(rig.session, visit, noDamage, 0);
        rests(1);
        reset(normal, 3);
        records(2);
    }
}
TEST_CASE("only real deaths are told") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const int visit = rig.events.entered(rig.session, classic, {.best = 40}, at(1), 0);
    LevelRig::eventLines();
    const std::size_t before = rig.recorder.orders.size();
    for (int i = 0; i < 240; i += 1) {  // a mod or the game's own option keeps the player alive in a spike, in every step of the physics
        rig.events.begin();
        rig.events.died(rig.session, visit, {.flags = {.ignoreDamage = true}, .best = 40}, {.flags = {.ignoreDamage = true}, .best = 40}, 0);
    }
    CHECK(LevelRig::eventLines().empty());
    rig.events.begin();
    rig.events.died(rig.session, visit, {.best = 40}, {.best = 40, .dead = true}, 0);
    rig.events.begin();
    rig.events.died(rig.session, visit, {.best = 40, .dead = true}, {.best = 40, .dead = true}, 0);  // the second player of a dual
    CHECK(LevelRig::eventLines().size() == 1);
    CHECK(rig.recorder.orders.size() == before);
    rig.events.begin();
    rig.events.died(rig.session, visit, {.best = 40, .dead = true}, {.best = 41, .dead = true}, 0);  // a best is never missed
    CHECK(LevelRig::eventLines().size() == 1);
    CHECK(rig.lastOrder() == FileOrder{.mark = FileOrder::Mark{attempt(1, 1), {41}}});
}
TEST_CASE("an old level that goes away late does not end the visit of the next one") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const int first = rig.events.entered(rig.session, classic, {}, at(1), 0);
    const int second = rig.events.entered(rig.session, tower, {}, at(2), 0);
    CHECK(first != second);
    const std::size_t before = rig.recorder.orders.size();
    rig.events.left(rig.session, first, 0);
    rig.events.reset(rig.session, first, {}, {}, at(3), 0);
    rig.events.begin();
    rig.events.died(rig.session, first, {}, {.best = 9, .dead = true}, 0);
    rig.events.reset(rig.session, 0, {}, {}, at(3), 0);  // a third one that is being loaded
    CHECK(rig.recorder.orders.size() == before);
    rig.events.left(rig.session, second, 0);
    CHECK(rig.lastOrder() == end(attempt(2, 2), drop));
}
TEST_CASE("the game quits the level inside its own levelComplete") {
    LevelRig rig;
    rig.session.setWishes(keepBest, 0);
    const int visit = rig.events.entered(rig.session, classic, {}, at(1), 0);
    rig.events.begin();
    rig.events.left(rig.session, visit, 0);
    CHECK(rig.lastOrder() == end(attempt(1, 1), drop));
    const std::size_t before = rig.recorder.orders.size();
    rig.events.completed(rig.session, visit, {}, 0);
    CHECK(rig.recorder.orders.size() == before);
}
TEST_CASE("without a visit the judge hears of nothing") {
    for (const Wishes& wishes : {Wishes{}, keepBest}) {
        for (const bool judgeInLevel : {false, true}) {  // it answers only in a level, so the second one shows what gets through
            CAPTURE(wishes.keepBestRuns);
            CAPTURE(judgeInLevel);
            LevelRig rig;
            rig.session.setWishes(wishes, 0);
            if (judgeInLevel) rig.session.enter(classic, {}, at(1), 0);
            const std::size_t before = rig.recorder.orders.size();
            LevelRig::eventLines();
            rig.events.begin();
            rig.events.died(rig.session, 0, {.best = 40}, {.best = 87, .dead = true}, 0);
            CHECK(rig.recorder.orders.size() == before);
            rig.events.begin();
            rig.events.completed(rig.session, 0, {.best = 87}, 0);
            CHECK(rig.recorder.orders.size() == before);
            rig.events.reset(rig.session, 0, {}, {}, at(2), 0);
            CHECK(rig.recorder.orders.size() == before);
            rig.events.begin();
            rig.events.practiceSwitched(rig.session, 0, {.flags = {.practice = true}}, 0);
            CHECK(rig.recorder.orders.size() == before);
            CHECK(LevelRig::eventLines().size() == 4);
            rig.events.left(rig.session, 0, 0);
            CHECK(rig.recorder.orders.size() == before);
            CHECK(LevelRig::eventLines().empty());
        }
    }
}
