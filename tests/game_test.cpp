// The rules, texts, message line and frame times of the game part. The session has a file of its own.
#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "game/frame_log.hpp"
#include "game/message_line.hpp"
#include "game/rules.hpp"
#include "game/texts.hpp"

using namespace gdr;
using namespace gdr::game;

namespace {

bool near(float a, float b) { return std::fabs(a - b) < 0.01f; }
constexpr Area kPhone{0, 0, 712, 320};    // 2400 by 1080 pixels: 320 high, the width is rounded up
constexpr Area kCutOut{30, 0, 652, 320};  // the same with a camera hole on the short side

constexpr std::string_view kFile = "Stereo Madness 20261222-153012.mp4";
constexpr std::string_view kFolder = "save > geode-persistent > capablecreations.gd-record-able > videos";

constexpr Problem kProblems[]{Problem::none, Problem::systemTooOld, Problem::notHere, Problem::noEncoder, Problem::encoderBusy,
                              Problem::encoderFailed, Problem::graphicsFailed, Problem::noSpace, Problem::spaceRanOut, Problem::cannotWrite,
                              Problem::noPermission, Problem::notInGallery};

Text infoLine(std::string body) { return {Text::Way::line, Text::Look::info, "", std::move(body)}; }
Text problemLine(std::string body) { return {Text::Way::line, Text::Look::problem, "", std::move(body)}; }

std::vector<Text> allTexts() {
    std::vector<Text> all{texts::firstHint(), texts::started(), texts::noSound(), texts::soundMissing(), texts::lowQuality(), texts::lost(), texts::askForStorage(true),
                          texts::askForStorage(false),
                          texts::recovered(1, kFile), texts::recovered(3, ""), texts::attemptSaved({87}, kFile), texts::attemptSaved(kComplete, kFile),
                          texts::saved(true, Problem::none, kFile)};
    for (const Problem problem : kProblems) {
        all.push_back(texts::cannotRecord(problem, "7.1.2"));
        all.push_back(texts::saved(false, problem, kFile));
        all.push_back(texts::outsideGallery(problem, kFolder, kFile));
        all.push_back(texts::outsideGallery(Problem::noPermission, kFolder, kFile, true, problem));
        all.push_back(texts::attemptsStopped(problem));
        all.push_back(texts::attemptsNotStarted(problem));
    }
    return all;
}

std::vector<std::string> linesOf(std::string_view text) {
    std::vector<std::string> lines(1);
    for (const char c : text) {
        if (c == '\n') lines.emplace_back();
        else lines.back() += c;
    }
    return lines;
}

}  // namespace

TEST_CASE("taps are jumps only while an attempt is being played") {
    CHECK(!tapsAreJumps({}));
    CHECK(tapsAreJumps({.inLevel = true}));
    CHECK(!tapsAreJumps({.inLevel = true, .levelPaused = true}));
    CHECK(!tapsAreJumps({.inLevel = true, .levelOver = true}));
    CHECK(tapsAreJumps({.editorPlaying = true}));
}
TEST_CASE("popups wait for recordings, play and scene changes") {
    CHECK(popupsAllowed({}, false));
    CHECK(!popupsAllowed({}, true));
    CHECK(!popupsAllowed({.changing = true}, false));
    CHECK(!popupsAllowed({.inLevel = true}, false));
    CHECK(popupsAllowed({.inLevel = true, .levelPaused = true}, false));
    CHECK(popupsAllowed({.inLevel = true, .levelOver = true}, false));
}
TEST_CASE("short messages wait for play and for the textures, not for a fade between two scenes") {
    CHECK(!messagesHeld({}));
    CHECK(messagesHeld({.inLevel = true}));
    CHECK(messagesHeld({.editorPlaying = true}));
    CHECK(!messagesHeld({.inLevel = true, .levelPaused = true}));
    CHECK(!messagesHeld({.changing = true}));
    CHECK(messagesHeld({.changing = true, .noTextures = true}));
    CHECK(messagesHeld({.inLevel = true, .levelPaused = true, .changing = true, .noTextures = true}));
}
TEST_CASE("no recording starts while one of our popups is open") {
    const Scene menu, paused{.inLevel = true, .levelPaused = true}, over{.inLevel = true, .levelOver = true};
    for (const Scene& scene : {menu, paused, over}) {
        CHECK(floatingButtonShown(scene, false, {.on = true}, ButtonFace::record));
        CHECK(!floatingButtonShown(scene, true, {.on = true}, ButtonFace::record));
    }

    CHECK(pressAllowed(false, false));
    CHECK(!pressAllowed(false, true));
    CHECK(pressAllowed(true, false));
    CHECK(pressAllowed(true, true));  // stopping always works
}
TEST_CASE("the floating button comes up without its setting while a recording by hand runs") {
    const Scene menu, editor, fade{.changing = true}, over{.inLevel = true, .levelOver = true};  // nothing tells the editor from a menu
    const Scene paused{.inLevel = true, .levelPaused = true};
    const Scene playing{.inLevel = true}, editorPlaying{.editorPlaying = true};
    for (const Scene& scene : {menu, editor, fade, over}) {
        CHECK(floatingButtonShown(scene, false, {.on = false}, ButtonFace::stop));
        CHECK(!floatingButtonShown(scene, false, {.on = false}, ButtonFace::record));  // nothing runs, or an automatic attempt does
    }
    CHECK(!floatingButtonShown(paused, false, {.on = false}, ButtonFace::stop));  // the pause menu has a button of its own
    CHECK(!floatingButtonShown(paused, false, {.on = false}, ButtonFace::record));
    for (const ButtonFace face : {ButtonFace::record, ButtonFace::stop}) {
        for (const Scene& scene : {menu, editor, fade, over, paused}) {
            CHECK(floatingButtonShown(scene, false, {.on = true}, face));
            for (const bool on : {false, true}) CHECK(!floatingButtonShown(scene, true, {.on = on, .whilePlaying = true}, face));  // a popup of ours is open
        }
        for (const Scene& scene : {playing, editorPlaying}) {
            for (const bool on : {false, true}) CHECK(!floatingButtonShown(scene, false, {.on = on, .whilePlaying = false}, face));
        }
    }
}
TEST_CASE("the floating button stays during play when the player wants it, in levels only") {
    const Scene playing{.inLevel = true}, editorPlaying{.editorPlaying = true};
    for (const ButtonFace face : {ButtonFace::record, ButtonFace::stop}) {
        CHECK(floatingButtonShown(playing, false, {.on = true, .whilePlaying = true}, face));
        CHECK(!floatingButtonShown(playing, true, {.on = true, .whilePlaying = true}, face));    // a popup of ours is open
        CHECK(!floatingButtonShown(playing, false, {.on = false, .whilePlaying = true}, face));  // no button, so none during play
        CHECK(!floatingButtonShown(editorPlaying, false, {.on = true, .whilePlaying = true}, face));
    }
}
TEST_CASE("badge text and dot") {
    CHECK(badgeText(BadgeKind::none, 5 * kSecond).empty());
    CHECK(badgeText(BadgeKind::byHand, 0) == "REC 0:00");
    CHECK(badgeText(BadgeKind::byHand, 65'999 * kMillisecond) == "REC 1:05");
    CHECK(badgeText(BadgeKind::byHand, 3599 * kSecond) == "REC 59:59");
    CHECK(badgeText(BadgeKind::byHand, 3725 * kSecond) == "REC 1:02:05");
    CHECK(badgeText(BadgeKind::automatic, 42 * kSecond) == "AUTO 0:42");
    CHECK(badgeText(BadgeKind::byHand, -5) == "REC 0:00");
    CHECK(badgeDotLit(0));
    CHECK(badgeDotLit(499 * kMillisecond));
    CHECK(!badgeDotLit(500 * kMillisecond));
    CHECK(badgeDotLit(1000 * kMillisecond));
}
TEST_CASE("the floating button keeps its place on every screen") {
    const Area range = buttonRange(kPhone);
    CHECK(near(range.x, 19));
    CHECK(near(range.y, 19));
    CHECK(near(range.width, 674));
    CHECK(near(range.height, 282));
    const Point usual = pointOf(Place{}, range);
    CHECK(near(usual.x, 693));
    CHECK(near(usual.y, 103.6f));
    const Point besideHole = pointOf(Place{}, buttonRange(kCutOut));
    CHECK(near(besideHole.x, 663));
    CHECK(near(besideHole.y, 103.6f));
    const Place back = placeOf(pointOf({0.25f, 0.5f}, range), range);
    CHECK(near(back.x, 0.25f));
    CHECK(near(back.y, 0.5f));
    const Place outside = placeOf({-100, 900}, range);
    CHECK(outside.x == 0);
    CHECK(outside.y == 1);
    const Point damaged = pointOf({std::numeric_limits<float>::quiet_NaN(), 7}, range);  // from a damaged save file
    CHECK(near(damaged.x, 19));
    CHECK(near(damaged.y, 301));
}
TEST_CASE("the floating button on a screen without room for it") {
    const Area range = buttonRange({0, 0, 10, 10});
    const Point middle = pointOf({0.5f, 0.5f}, range);
    CHECK(near(middle.x, 19));
    CHECK(near(middle.y, 19));
    const Place place = placeOf(middle, range);
    CHECK(place.x == 0);
    CHECK(place.y == 0);
}
TEST_CASE("tap, drag, second finger, cancel") {
    const Area range = buttonRange(kPhone);
    const Point middle{693, 103.6f};
    ButtonGesture gesture;
    CHECK(!gesture.begin({670, 103.6f}, middle));  // 23 away
    CHECK(gesture.begin({672, 103.6f}, middle));   // 21 away
    CHECK(gesture.active());
    CHECK(!gesture.begin(middle, middle));                      // a second finger
    CHECK(near(gesture.move({678, 103.6f}, range).x, 693));     // 6 is still a tap
    CHECK(gesture.end() == ButtonGesture::End::tap);
    CHECK(gesture.end() == ButtonGesture::End::none);

    CHECK(gesture.begin({700, 110}, middle));
    CHECK(near(gesture.move({600, 110}, range).x, 593));  // follows without a jump
    CHECK(near(gesture.move({700, 110}, range).x, 693));  // back home is still a drag
    const Point corner = gesture.move({-50, 500}, range);
    CHECK(near(corner.x, 19));
    CHECK(near(corner.y, 301));
    CHECK(gesture.end() == ButtonGesture::End::dropped);

    CHECK(gesture.begin(middle, middle));
    gesture.cancel();
    CHECK(!gesture.active());
    CHECK(near(gesture.move({100, 100}, range).x, 693));  // a late move does nothing
    CHECK(gesture.end() == ButtonGesture::End::none);
    CHECK(gesture.begin(middle, middle));
    CHECK(gesture.end() == ButtonGesture::End::tap);  // the drag before is forgotten
}
TEST_CASE("pause menu: first free place without Node IDs") {
    std::vector<Area> taken;
    const auto put = [&](float x, float y) { taken.push_back({x - 15, y - 15, 30, 30}); };
    for (const float y : {284.f, 250.f}) put(676, y);  // the game's own buttons
    for (const float y : {284.f, 250.f, 216.f, 182.f}) put(36, y);
    const Point first = freePausePlace(kPhone, kPhone, taken);
    CHECK(near(first.x, 676));
    CHECK(near(first.y, 36));
    put(676, 36);
    CHECK(near(freePausePlace(kPhone, kPhone, taken).y, 70));
    for (float y = 36; y < 300; y += 34) put(676, y);
    const Point left = freePausePlace(kPhone, kPhone, taken);
    CHECK(near(left.x, 36));
    CHECK(near(left.y, 36));
    for (float y = 36; y < 300; y += 34) put(36, y);
    const Point nothingFree = freePausePlace(kPhone, kPhone, taken);
    CHECK(near(nothingFree.x, 676));
    CHECK(near(nothingFree.y, 36));
    CHECK(near(freePausePlace(kPhone, kCutOut, {}).x, 662));
}
TEST_CASE("settings fall back to their defaults") {
    CHECK(qualityFrom("High") == Quality::high);
    CHECK(qualityFrom("Performance") == Quality::performance);
    for (const auto* choice : {"Balanced", "", "high"}) CHECK(qualityFrom(choice) == Quality::balanced);
    CHECK(shortSideFrom("720p") == 720);
    for (const auto* choice : {"1080p", "", "x"}) CHECK(shortSideFrom(choice) == 1080);
    CHECK(framesPerSecondFrom("30 FPS") == 30);
    for (const auto* choice : {"60 FPS", "", "x"}) CHECK(framesPerSecondFrom(choice) == 60);
}
TEST_CASE("the folder as the launcher shows it") {
    CHECK(launcherFolder("/storage/emulated/0/Android/media/com.geode.launcher/save/geode-persistent/capablecreations.gd-record-able/videos") == kFolder);
    CHECK(launcherFolder("/storage/emulated/0/Android/media/com.geode.launcher/profiles/two/save/x") == "profiles > two > save > x");
    CHECK(launcherFolder("/storage/emulated/0/Android/data/com.geode.launcher/save/x") == "save > x");
    CHECK(launcherFolder("/storage/emulated/0/Android/media/app/x/Android/data/y/z") == "x > Android > data > y > z");
    CHECK(launcherFolder("/x/y") == " > x > y");
    CHECK(launcherFolder("/storage/Android/media/app") == " > storage > Android > media > app");  // nothing after the app
    CHECK(launcherFolder("").empty());
}
TEST_CASE("messages wait while an attempt is being played") {
    MessageLine line;
    line.add(infoLine("A"));
    line.add(problemLine("B"));
    CHECK(line.at(0, false)->opacity == 0);
    CHECK(line.at(150 * kMillisecond, false)->opacity == 1);
    CHECK(!line.at(999 * kMillisecond, true));  // a new attempt begins before anybody could read it
    const auto again = line.at(20 * kSecond, false);
    REQUIRE(again);
    CHECK(again->text.body == "A");
    CHECK(again->opacity == 0);  // from the start again
    CHECK(near(line.at(22'850 * kMillisecond, false)->opacity, 0.5f));
    CHECK(line.at(23 * kSecond, false)->text.body == "B");
    CHECK(line.at(28'900 * kMillisecond, false)->text.body == "B");
    CHECK(!line.at(29 * kSecond, false));
}
TEST_CASE("a message that was read before play cut it off does not come back, a problem does") {
    MessageLine line;
    line.add(infoLine("first saved"));
    CHECK(line.at(0, false)->text.body == "first saved");
    CHECK(!line.at(kSecond, true));
    line.add(infoLine("second saved"));
    const auto next = line.at(60 * kSecond, false);
    REQUIRE(next);
    CHECK(next->text.body == "second saved");
    CHECK(next->opacity == 0);
    CHECK(!line.at(61 * kSecond, true));
    CHECK(!line.at(90 * kSecond, false));

    line.add(problemLine("lost"));
    CHECK(line.at(100 * kSecond, false)->text.body == "lost");
    CHECK(!line.at(105'900 * kMillisecond, true));
    const auto again = line.at(120 * kSecond, false);
    REQUIRE(again);
    CHECK(again->text.body == "lost");
    CHECK(again->opacity == 0);
    CHECK(line.at(125'900 * kMillisecond, false));  // in full
    CHECK(!line.at(126 * kSecond, false));
}
TEST_CASE("a message that is not true any more goes at once") {
    MessageLine line;
    line.add(texts::started());
    line.add(infoLine("saved"));
    line.add(texts::started());
    CHECK(line.at(0, false)->text == texts::started());
    line.drop(texts::started());
    const auto next = line.at(500 * kMillisecond, false);
    REQUIRE(next);
    CHECK(next->text.body == "saved");
    CHECK(next->opacity == 0);
    line.drop(texts::started());  // the others do not notice
    CHECK(line.at(2 * kSecond, false)->text.body == "saved");
    CHECK(!line.at(3500 * kMillisecond, false));

    line.add(texts::started());
    CHECK(line.at(10 * kSecond, false));
    CHECK(!line.at(10'100 * kMillisecond, true));  // it waits for the pause now
    line.drop(texts::started());                   // the recording ended before that
    CHECK(!line.at(20 * kSecond, false));
}
TEST_CASE("only three messages wait, problems stay longest") {
    const auto shown = [](MessageLine& line) {
        std::string all;
        for (int i = 0; i < 5; i += 1) {
            if (const auto text = line.at(i * 10 * kSecond, false)) all += text->text.body;
        }
        return all;
    };
    MessageLine mixed;
    mixed.add(infoLine("a"));
    mixed.add(problemLine("b"));
    for (const auto* body : {"c", "d", "e"}) mixed.add(infoLine(body));
    CHECK(shown(mixed) == "bde");
    MessageLine onlyProblems;
    for (const auto* body : {"a", "b", "c", "d"}) onlyProblems.add(problemLine(body));
    CHECK(shown(onlyProblems) == "bcd");
}
TEST_CASE("frame times") {
    FrameTimes times;
    CHECK(times.empty());
    for (int i = 0; i < 990; i += 1) times.add(8'333'333, 200'000);
    for (int i = 0; i < 10; i += 1) times.add(20'100'000, 1'000'000);
    times.add(3 * kSecond, 0);
    times.add(0, 0);
    CHECK(times.line("playing") ==
          "frames, playing: 1000 in 8.5 s, 118.3 a second, 99 of 100 within 8.50 ms, longest 20.1 ms, our part 0.21 ms, at most 1.00 ms, breaks 1");
    times.clear();
    CHECK(times.empty());
}
TEST_CASE("frame times: a game that hangs is not made to look better than it is") {
    FrameTimes times;
    for (int i = 0; i < 9; i += 1) times.add(10 * kMillisecond, 0);
    times.add(700 * kMillisecond, 0);
    CHECK(times.line("menus").contains("99 of 100 within 700.00 ms, longest 700.0 ms"));
}
TEST_CASE("frame log: one line for each kind of frame, every minute or when asked") {
    FrameLog log;
    const Nanos begin = 5000 * kSecond;  // the phone has been on for a while
    for (int i = 0; i <= 120; i += 1) log.add(begin + i * 8'333'333, 0, true, false);
    for (int i = 1; i <= 60; i += 1) log.add(begin + kSecond + i * 16'666'667, 0, true, true);
    CHECK(log.lines(begin + 2 * kSecond, false).empty());
    const auto lines = log.lines(begin + 2 * kSecond, true);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].starts_with("frames, playing: 120 in 1.0 s, 120.0 a second"));
    CHECK(lines[1].starts_with("frames, playing while recording: 59 in 1.0 s, 60.0 a second"));
    CHECK(log.lines(begin + 3 * kSecond, true).empty());

    log.add(begin + 3 * kSecond, 0, false, false);
    log.add(begin + 3 * kSecond + 10 * kMillisecond, 0, false, false);
    CHECK(log.lines(begin + 62 * kSecond, false).empty());
    const auto minute = log.lines(begin + 63 * kSecond, false);
    REQUIRE(minute.size() == 1);
    CHECK(minute[0].starts_with("frames, menus: 1 in 0.0 s, 100.0 a second"));
}

TEST_CASE("every text is plain and short") {
    for (const Text& text : allTexts()) {
        CAPTURE(text.title);
        CAPTURE(text.body);
        const std::string whole = text.title + "\n" + text.body;
        CHECK(std::ranges::all_of(whole, [](char c) { return c == '\n' || (c >= 32 && c < 127); }));
        CHECK(!whole.contains(std::string(2, '-')));
        CHECK(!whole.contains(" - "));
        CHECK(!text.body.empty());
        CHECK((text.way == Text::Way::popup) == !text.title.empty());
        CHECK(text.title.size() <= 24);
        const std::size_t most = text.way == Text::Way::line ? 80 : 90;  // a line of the overlay shrinks to fit the screen
        for (const std::string& line : linesOf(text.body)) {
            CAPTURE(line);
            CHECK(!line.empty());
            CHECK(line.size() <= most);
        }
        std::string small = whole;
        std::ranges::transform(small, small.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const auto* jargon : {"codec", "encoder", "fragment", "buffer"}) CHECK(!small.contains(jargon));
    }
}
TEST_CASE("texts of a saved video") {
    CHECK(texts::saved(false, Problem::none, "x.mp4") == infoLine("Video saved to your gallery.\nx.mp4"));
    CHECK(texts::saved(true, Problem::none, "x.mp4") == infoLine("You left the game, so the recording was stopped and saved.\nx.mp4"));
    CHECK(texts::saved(false, Problem::spaceRanOut, "x.mp4") ==
          problemLine("Your phone is almost full. The recording was stopped and saved.\nx.mp4"));
    for (const Problem problem : {Problem::encoderFailed, Problem::graphicsFailed, Problem::cannotWrite}) {
        CHECK(texts::saved(false, problem, "x.mp4") ==
              problemLine("The recording stopped early because of a problem. What was recorded is saved.\nx.mp4"));
    }
    CHECK(texts::attemptSaved({87}, "x.mp4") == infoLine("New best, 87%, saved to your gallery.\nx.mp4"));
    CHECK(texts::attemptSaved(kComplete, "x.mp4") == infoLine("Completion saved to your gallery.\nx.mp4"));
    CHECK(texts::recovered(1, "x.mp4") == infoLine("A recording from last time was saved to your gallery.\nx.mp4"));
    CHECK(texts::recovered(2, "x.mp4") == infoLine("2 recordings from last time were saved to your gallery."));
}
TEST_CASE("texts of the other lines") {
    CHECK(texts::firstHint() == infoLine("Tap the red dot to record. Drag it to move it."));
    CHECK(texts::started() == infoLine("Recording"));
    CHECK(texts::noSound() == problemLine("Recording without sound. The game's sound could not be reached."));
    CHECK(texts::soundMissing() == problemLine("Sound is missing in the video. The game's sound could not be reached."));
    CHECK(texts::lowQuality() == problemLine("Recording in low quality because the phone's video hardware did not start.\n"
                                             "Close other screen recorders and try again."));
    CHECK(texts::lost() == problemLine("The recording failed and could not be saved. The Geode log says why."));
}
TEST_CASE("texts for a video outside the gallery say why and where it is") {
    const std::string way = "\nIn the Geode launcher tap the gear, then Open file manager, and go to\n<cy>save > videos</c>\nx.mp4";
    const auto bodyFor = [](Problem why) {
        const Text text = texts::outsideGallery(why, "save > videos", "x.mp4");
        CHECK(text.way == Text::Way::popup);
        CHECK(text.title == "Not in the gallery");
        return text.body;
    };
    CHECK(bodyFor(Problem::notInGallery) == "Your phone did not let the video into the gallery, but it is safe." + way);
    CHECK(bodyFor(Problem::noPermission) == "Geode has no access to your gallery, but the video is safe.\n"
                                            "Allow storage for Geode in your phone's settings and start the game again." + way);
    CHECK(bodyFor(Problem::noSpace) == "There is no room for the video in your gallery, but it is safe.\n"
                                       "Free some space and start the game again." + way);
}
TEST_CASE("texts for a video outside the gallery that also ended early") {
    const std::string plain = texts::outsideGallery(Problem::notInGallery, "save > videos", "x.mp4").body;
    const auto bodyFor = [](bool leftGame, Problem problem) {
        return texts::outsideGallery(Problem::notInGallery, "save > videos", "x.mp4", leftGame, problem).body;
    };
    CHECK(bodyFor(false, Problem::none) == plain);
    CHECK(bodyFor(true, Problem::none) == "You left the game, so the recording was stopped.\n" + plain);
    CHECK(bodyFor(false, Problem::spaceRanOut) == "Your phone is almost full, so the recording was stopped.\n" + plain);
    for (const Problem problem : {Problem::encoderFailed, Problem::graphicsFailed, Problem::cannotWrite}) {
        CHECK(bodyFor(false, problem) == "The recording stopped early because of a problem.\n" + plain);
        CHECK(bodyFor(true, problem) == bodyFor(false, problem));  // the problem matters more
    }
}
TEST_CASE("texts when Keep my best runs ends by itself") {
    const std::string off = "\nKeep my best runs is off until you open a level again.";
    for (const auto text : {texts::attemptsStopped, texts::attemptsNotStarted}) {
        CHECK(text(Problem::spaceRanOut) == problemLine("Your phone is almost full." + off));
        CHECK(text(Problem::noSpace) == problemLine("Your phone is almost full." + off));
        CHECK(text(Problem::encoderBusy) == problemLine("Another app may be recording right now." + off));
    }
    for (const Problem problem : {Problem::encoderFailed, Problem::graphicsFailed, Problem::cannotWrite, Problem::noEncoder}) {
        CHECK(texts::attemptsStopped(problem) == problemLine("The recording stopped because of a problem." + off));
        CHECK(texts::attemptsNotStarted(problem) == problemLine("The recording did not start because of a problem." + off));
    }
}
TEST_CASE("texts for a recording that cannot start") {
    const auto says = [](Problem problem, std::string_view title, std::string_view body) {
        const Text text = texts::cannotRecord(problem, "7.1.2");
        CHECK(text.way == Text::Way::popup);
        CHECK(text.title == title);
        CHECK(text.body == body);
    };
    says(Problem::systemTooOld, "Android 8 needed", "GD Record-able can only record on Android 8 or newer. This phone has Android 7.1.2.");
    says(Problem::notHere, "Cannot record here", "Recording does not work under Wine or Proton.");
    says(Problem::noEncoder, "Cannot record here", "This phone cannot make the kind of video this mod needs, so it cannot record.");
    says(Problem::encoderBusy, "Could not start", "Another app may be recording right now. Close other screen recorders and try again.");
    says(Problem::noSpace, "Not enough space", "Recording needs at least 600 MB of free space on your phone.\nDelete something and try again.");
    says(Problem::cannotWrite, "Could not start", "The mod could not create a file for the video.\nRestart the game and try again. The Geode log says why.");
    says(Problem::graphicsFailed, "Could not start", "Something went wrong when the recording started.\nTry again, or restart the game. The Geode log says why.");
}
TEST_CASE("texts of the question for storage: before a recording by hand, and for Keep my best runs, where nothing has to be started again") {
    const std::string why = "Android asks for storage access before a video can go into your gallery.\n";
    const Text byHand = texts::askForStorage(true), bestRuns = texts::askForStorage(false);
    for (const Text& question : {byHand, bestRuns}) {
        CHECK(question.way == Text::Way::popup);
        CHECK(question.title == "Allow storage?");
    }
    CHECK(byHand.body == why + "Tap Allow, then start the recording again.");
    CHECK(bestRuns.body == why + "Tap Allow, so that your best runs get there.");
}
TEST_CASE("the sound offset stays within half a second, also when the saved value is damaged") {
    CHECK(soundOffsetFrom(0) == 0);
    CHECK(soundOffsetFrom(-40) == -40 * kMillisecond);
    CHECK(soundOffsetFrom(500) == 500 * kMillisecond);
    CHECK(soundOffsetFrom(501) == 500 * kMillisecond);
    CHECK(soundOffsetFrom(std::numeric_limits<std::int64_t>::max()) == 500 * kMillisecond);
    CHECK(soundOffsetFrom(std::numeric_limits<std::int64_t>::min()) == -500 * kMillisecond);
}
TEST_CASE("popups wait in order, but only one of each kind") {
    PopupLine line;
    CHECK(!line.next());
    int answers = 0;
    line.add({texts::askForStorage(true), [&](bool allowed) { answers += allowed ? 1 : 10; }});
    for (const char* file : {"a.mp4", "b.mp4", "c.mp4"}) line.add({texts::outsideGallery(Problem::noPermission, kFolder, file), {}});
    line.add({texts::cannotRecord(Problem::noSpace, ""), {}});

    auto popup = line.next();
    REQUIRE(popup);
    CHECK(popup->text == texts::askForStorage(true));
    popup->answered(true);
    CHECK(answers == 1);
    popup = line.next();
    REQUIRE(popup);
    CHECK(popup->text == texts::outsideGallery(Problem::noPermission, kFolder, "c.mp4"));  // the newest, in the place of the first
    CHECK(!popup->answered);
    popup = line.next();
    REQUIRE(popup);
    CHECK(popup->text.title == "Not enough space");
    CHECK(!line.next());

    line.add({texts::outsideGallery(Problem::noPermission, kFolder, "d.mp4"), {}});  // after it was shown, the next one is news again
    CHECK(line.next());
}
TEST_CASE("a popup that a scene change took away is the next one again") {
    PopupLine line;
    int answers = 0;
    line.add({texts::askForStorage(true), [&](bool) { answers += 1; }});
    line.add({texts::cannotRecord(Problem::noSpace, ""), {}});
    line.add({texts::outsideGallery(Problem::noPermission, kFolder, "a.mp4"), {}});
    auto shown = line.next();
    REQUIRE(shown);
    line.putBack(*shown);
    CHECK(answers == 0);
    shown = line.next();
    REQUIRE(shown);
    CHECK(shown->text == texts::askForStorage(true));
    shown->answered(true);
    CHECK(answers == 1);

    shown = line.next();
    REQUIRE(shown);
    CHECK(shown->text.title == "Not enough space");
    const auto old = line.next();
    REQUIRE(old);
    line.add({texts::outsideGallery(Problem::noPermission, kFolder, "b.mp4"), {}});  // a newer one with the same title
    line.putBack(*old);
    shown = line.next();
    REQUIRE(shown);
    CHECK(shown->text == texts::outsideGallery(Problem::noPermission, kFolder, "b.mp4"));
    CHECK(!line.next());
}
