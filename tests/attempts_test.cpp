#include <doctest/doctest.h>

#include <cstdint>
#include <optional>
#include <string>

#include "core/attempts.hpp"

using namespace gdr;

namespace {
constexpr RunFlags normal{}, practice{.practice = true}, startPos{.testMode = true}, noDamage{.ignoreDamage = true};
const LevelInfo classic{"Stereo Madness", false}, tower{"The Tower", true};
constexpr LocalTime at(int second) { return {2026, 12, 22, 15, 30, second}; }
constexpr FileEnd keep = FileEnd::keep, drop = FileEnd::drop, hold = FileEnd::hold;
const FileOrder nothing{};
WorkId a(int number, int part, int second) { return {at(second), Mode::automatic, number, part}; }
WorkId h(int number, int second) { return {at(second), Mode::byHand, number, 1}; }
FileOrder mark(WorkId id, Verdict v) { return {.mark = FileOrder::Mark{id, v}}; }
FileOrder end(WorkId id, FileEnd how) { return {.end = FileOrder::End{id, how}}; }
FileOrder start(WorkId id, std::string level = "Stereo Madness") { return {.start = FileStart{id, level}}; }
FileOrder cut(WorkId from, FileEnd how, WorkId to, std::string level = "Stereo Madness") {
    return {.end = FileOrder::End{from, how}, .start = FileStart{to, level}};
}
AttemptJudge on() {
    AttemptJudge j;
    j.setEnabled(true);
    return j;
}
}  // namespace

TEST_CASE("nothing happens before the level is on the screen") {
    AttemptJudge j = on();
    CHECK(j.reset(true, normal, at(0)) == nothing);   // from setupHasCompleted
    CHECK(j.reset(false, normal, at(0)) == nothing);  // from loadPersistentCheckpoint
    CHECK(j.died(0, 50, normal) == nothing);
    CHECK(j.completed(normal) == nothing);
    CHECK(j.leave() == nothing);
    CHECK(j.enter(classic, normal, at(1)) == start(a(1, 1, 1)));
    CHECK(j.automatic());
}
TEST_CASE("a death without a new best is deleted at the next attempt") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.died(40, 40, normal) == nothing);
    CHECK(j.reset(true, normal, at(9)) == cut(a(1, 1, 0), drop, a(2, 1, 9)));
}
TEST_CASE("a death with a new best is marked at once and kept at the next attempt") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.died(40, 87, normal) == mark(a(1, 1, 0), {87}));
    CHECK(j.died(87, 87, normal) == nothing);  // destroyPlayer again for the same death
    CHECK(j.reset(true, normal, at(9)) == cut(a(1, 1, 0), keep, a(2, 1, 9)));
}
TEST_CASE("a death at 0 percent never counts, 1 percent on a new level does") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.died(0, 0, normal) == nothing);
    CHECK(j.reset(true, normal, at(1)) == cut(a(1, 1, 0), drop, a(2, 1, 1)));
    CHECK(j.died(0, 1, normal) == mark(a(2, 1, 1), {1}));
}
TEST_CASE("restart from the pause menu") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.reset(true, normal, at(5)) == cut(a(1, 1, 0), drop, a(2, 1, 5)));  // in the middle of the run
    CHECK(j.died(10, 30, normal) == mark(a(2, 1, 5), {30}));
    CHECK(j.reset(true, normal, at(7)) == cut(a(2, 1, 5), keep, a(3, 1, 7)));  // while waiting after the death
}
TEST_CASE("completing, then replay, then leaving from the end screen") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.completed(normal) == mark(a(1, 1, 0), kComplete));
    CHECK(j.reset(true, normal, at(30)) == cut(a(1, 1, 0), keep, a(2, 1, 30)));
    CHECK(j.completed(normal) == mark(a(2, 1, 30), kComplete));
    CHECK(j.leave() == end(a(2, 1, 30), keep));
    CHECK(j.leave() == nothing);
    CHECK(j.reset(true, normal, at(40)) == nothing);  // the level is no longer on the screen
}
TEST_CASE("the game leaves a rated level from inside levelComplete") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.leave() == end(a(1, 1, 0), drop));  // onQuit runs inside levelComplete
    CHECK(j.completed(normal) == nothing);
}
TEST_CASE("practice mode on and off in the middle") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.flagsChanged(practice) == end(a(1, 1, 0), drop));  // nothing is written during practice
    CHECK(!j.automatic());
    CHECK(j.died(40, 40, practice) == nothing);
    CHECK(j.reset(false, practice, at(3)) == nothing);  // from a practice checkpoint
    CHECK(j.completed(practice) == nothing);
    CHECK(j.reset(false, practice, at(4)) == nothing);         // restart from checkpoint on the end screen
    CHECK(j.reset(true, normal, at(8)) == start(a(2, 1, 8)));  // practice off starts over
    CHECK(j.flagsChanged(normal) == nothing);
}
TEST_CASE("practice mode after a new best keeps the video") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.died(40, 87, normal);
    CHECK(j.flagsChanged(practice) == nothing);
    CHECK(j.reset(true, practice, at(5)) == end(a(1, 1, 0), keep));
    CHECK(j.leave() == nothing);
}
TEST_CASE("start positions never count") {
    AttemptJudge j = on();
    CHECK(j.enter(classic, startPos, at(0)) == nothing);
    CHECK(j.died(10, 60, startPos) == nothing);
    CHECK(j.completed(startPos) == nothing);
    CHECK(j.reset(true, normal, at(5)) == start(a(1, 1, 5)));
    CHECK(j.reset(true, startPos, at(9)) == end(a(1, 1, 5), drop));
}
TEST_CASE("Ignore Damage never counts, also when it is switched on in the middle") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.died(10, 60, noDamage) == end(a(1, 1, 0), drop));  // the game does save this percentage
    CHECK(j.reset(true, normal, at(5)) == start(a(2, 1, 5)));
    CHECK(j.completed(noDamage) == end(a(2, 1, 5), drop));
    CHECK(j.reset(true, noDamage, at(9)) == nothing);
}
TEST_CASE("platformer: checkpoints belong to the run, only finishing keeps it") {
    AttemptJudge j = on();
    CHECK(j.enter(tower, normal, at(0)) == start(a(1, 1, 0), "The Tower"));
    CHECK(j.died(0, 0, normal) == nothing);
    CHECK(j.reset(false, normal, at(5)) == nothing);
    CHECK(j.died(0, 55, normal) == nothing);          // a platformer level that has a percentage
    CHECK(j.reset(false, normal, at(9)) == nothing);  // the restart button with a checkpoint
    CHECK(j.completed(normal) == mark(a(1, 1, 0), kComplete));
    CHECK(j.reset(true, normal, at(20)) == cut(a(1, 1, 0), keep, a(2, 1, 20), "The Tower"));
}
TEST_CASE("platformer: a reset without a checkpoint is a new run") {
    AttemptJudge j = on();
    j.enter(tower, normal, at(0));
    j.died(0, 0, normal);
    CHECK(j.reset(true, normal, at(5)) == cut(a(1, 1, 0), drop, a(2, 1, 5), "The Tower"));
    CHECK(j.leave() == end(a(2, 1, 5), drop));
}
TEST_CASE("platformer: practice, and a reset after the end that is not from the start") {
    AttemptJudge j = on();
    j.enter(tower, normal, at(0));
    CHECK(j.reset(false, practice, at(3)) == end(a(1, 1, 0), drop));
    CHECK(j.reset(false, practice, at(4)) == nothing);
    CHECK(j.reset(true, normal, at(5)) == start(a(2, 1, 5), "The Tower"));
    j.completed(normal);
    CHECK(j.reset(false, normal, at(9)) == end(a(2, 1, 5), keep));
    CHECK(j.completed(normal) == nothing);
}
TEST_CASE("a classic level that respawns at a checkpoint in normal mode does not count") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.reset(false, normal, at(5)) == end(a(1, 1, 0), drop));
    CHECK(j.completed(normal) == nothing);
}
TEST_CASE("the background splits an attempt and the parts share one fate") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.background() == end(a(1, 1, 0), hold));
    CHECK(j.background() == nothing);
    CHECK(j.foreground() == start(a(1, 2, 0)));
    CHECK(j.foreground() == nothing);
    CHECK(j.background() == end(a(1, 2, 0), hold));
    CHECK(j.foreground() == start(a(1, 3, 0)));
    CHECK(j.died(40, 87, normal) == mark(a(1, 3, 0), {87}));
    CHECK(j.reset(true, normal, at(9)) == cut(a(1, 3, 0), keep, a(2, 1, 9)));
}
TEST_CASE("leaving with waiting parts deletes them") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.background();
    j.foreground();
    CHECK(j.leave() == end(a(1, 2, 0), drop));
}
TEST_CASE("the background after the attempt counted saves it at once") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.completed(normal);
    CHECK(j.background() == end(a(1, 1, 0), keep));
    CHECK(j.foreground() == nothing);  // no second video that shows only the end screen
    CHECK(j.reset(true, normal, at(9)) == start(a(2, 1, 9)));
}
TEST_CASE("a recording by hand in the middle of an attempt") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.startByHand(at(4), "Stereo Madness") == cut(a(1, 1, 0), drop, h(1, 4)));
    CHECK(j.byHand());
    CHECK(!j.automatic());
    CHECK(j.startByHand(at(5), "Stereo Madness") == nothing);
    CHECK(j.died(40, 87, normal) == nothing);
    CHECK(j.reset(true, normal, at(6)) == nothing);
    CHECK(j.stopByHand() == end(h(1, 4), keep));
    CHECK(j.died(87, 90, normal) == nothing);  // that attempt has no file
    CHECK(j.reset(true, normal, at(9)) == start(a(2, 1, 9)));
}
TEST_CASE("a recording by hand after the attempt counted") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.died(40, 87, normal);
    CHECK(j.startByHand(at(4), "Stereo Madness") == cut(a(1, 1, 0), keep, h(1, 4)));
}
TEST_CASE("a recording by hand through levels and menus") {
    AttemptJudge j = on();
    CHECK(j.startByHand(at(0), "") == start(h(1, 0), ""));
    CHECK(j.enter(classic, normal, at(1)) == nothing);
    CHECK(j.completed(normal) == nothing);
    CHECK(j.leave() == nothing);
    CHECK(j.enter(tower, normal, at(5)) == nothing);
    CHECK(j.leave() == nothing);
    CHECK(j.stopByHand() == end(h(1, 0), keep));
    CHECK(j.stopByHand() == nothing);
    CHECK(j.enter(classic, normal, at(9)) == start(a(1, 1, 9)));
}
TEST_CASE("a recording by hand is named after the level it starts in") {
    AttemptJudge j;
    j.enter(tower, normal, at(0));
    CHECK(j.startByHand(at(1), "The Tower") == start(h(1, 1), "The Tower"));
    j.stopByHand();
    j.leave();
    CHECK(j.startByHand(at(2), "") == start(h(2, 2), ""));
}
TEST_CASE("a recording by hand with the setting off") {
    AttemptJudge j;
    CHECK(j.enter(classic, normal, at(0)) == nothing);
    CHECK(j.startByHand(at(1), "Stereo Madness") == start(h(1, 1)));
    CHECK(j.reset(true, normal, at(2)) == nothing);
    CHECK(j.stopByHand() == end(h(1, 1), keep));
}
TEST_CASE("the background ends a recording by hand") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.startByHand(at(1), "Stereo Madness");
    CHECK(j.background() == end(h(1, 1), keep));
    CHECK(j.foreground() == nothing);
    CHECK(!j.byHand());
    CHECK(j.reset(true, normal, at(9)) == start(a(2, 1, 9)));
}
TEST_CASE("the setting changes inside a level") {
    AttemptJudge j;
    j.enter(classic, normal, at(0));
    CHECK(j.setEnabled(true) == nothing);
    CHECK(j.setEnabled(true) == nothing);
    CHECK(j.died(10, 20, normal) == nothing);
    CHECK(j.reset(true, normal, at(5)) == start(a(1, 1, 5)));
    CHECK(j.setEnabled(true) == nothing);  // the running attempt goes on
    CHECK(j.automatic());
    CHECK(j.setEnabled(false) == end(a(1, 1, 5), drop));
    CHECK(j.reset(true, normal, at(6)) == nothing);
    j.setEnabled(true);
    j.reset(true, normal, at(7));
    j.completed(normal);
    CHECK(j.setEnabled(false) == end(a(2, 1, 7), keep));
}
TEST_CASE("the recorder stops by itself") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.died(40, 87, normal);
    CHECK(j.stopAll() == end(a(1, 1, 0), keep));
    CHECK(j.reset(true, normal, at(5)) == nothing);
    CHECK(j.startByHand(at(6), "Stereo Madness") == start(h(1, 6)));
    CHECK(j.stopAll() == end(h(1, 6), keep));
    CHECK(j.stopAll() == nothing);
    CHECK(j.setEnabled(true) == nothing);
    CHECK(j.reset(true, normal, at(9)) == start(a(2, 1, 9)));
}
TEST_CASE("a second level without leaving the first") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.enter(tower, normal, at(5)) == cut(a(1, 1, 0), drop, a(2, 1, 5), "The Tower"));
}
TEST_CASE("a missed foreground call loses nothing that counted and does not switch the mode off") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.background();
    CHECK(j.died(40, 87, normal) == mark(a(1, 1, 0), {87}));
    CHECK(j.reset(true, normal, at(5)) == cut(a(1, 1, 0), keep, a(2, 1, 5)));
}
TEST_CASE("an attempt that was split is completed while only its closed parts wait") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.background();
    j.foreground();
    j.background();
    CHECK(!j.automatic());
    CHECK(j.completed(normal) == mark(a(1, 2, 0), kComplete));
    SUBCASE("replay") { CHECK(j.reset(true, normal, at(5)) == cut(a(1, 2, 0), keep, a(2, 1, 5))); }
    SUBCASE("leave") { CHECK(j.leave() == end(a(1, 2, 0), keep)); }
    SUBCASE("the app leaves once more: it is saved now") { CHECK(j.background() == end(a(1, 2, 0), keep)); }
}
TEST_CASE("back in the game without having left it changes nothing") {
    AttemptJudge j;
    CHECK(j.foreground() == nothing);
    j.startByHand(at(4), "");
    CHECK(j.foreground() == nothing);
    CHECK(j.byHand());
    j.stopByHand();
    j.setEnabled(true);
    j.enter(classic, normal, at(5));
    CHECK(j.foreground() == nothing);
    CHECK(j.automatic());
}
TEST_CASE("the background is noticed again after a missed foreground call") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    j.background();
    j.died(40, 87, normal);
    CHECK(j.background() == end(a(1, 1, 0), keep));
    j.startByHand(at(4), "Stereo Madness");
    CHECK(j.background() == end(h(1, 4), keep));
    CHECK(!j.byHand());
}
TEST_CASE("platformer: a respawn before the foreground call does not cost the rest of the run") {
    AttemptJudge j = on();
    j.enter(tower, normal, at(0));
    j.background();
    CHECK(j.reset(false, normal, at(5)) == nothing);
    CHECK(j.foreground() == start(a(1, 2, 0), "The Tower"));
}
TEST_CASE("a death after the end does not replace the completion, and no death says 100 percent") {
    AttemptJudge j = on();
    j.enter(classic, normal, at(0));
    CHECK(j.died(40, 100, normal) == mark(a(1, 1, 0), {99}));
    CHECK(j.completed(normal) == mark(a(1, 1, 0), kComplete));
    CHECK(j.completed(normal) == nothing);
    CHECK(j.died(40, 87, normal) == nothing);
}
TEST_CASE("every file gets exactly one fate, and an attempt is kept only when it was marked") {
    constexpr RunFlags flags[] = {normal, normal, normal, practice, startPos, noDamage};
    std::uint32_t seed = 1;
    const auto roll = [&](std::uint32_t n) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 16) % n;
    };
    int kept = 0, dropped = 0, held = 0;
    for (int game = 0; game < 2000; ++game) {
        AttemptJudge j;
        std::optional<WorkId> open;     // the file being written
        std::optional<WorkId> waiting;  // an attempt with closed parts
        std::optional<WorkId> marked;
        bool good = true;
        const auto apply = [&](const FileOrder& o) {
            if (o.mark) {
                good &= o.mark->id.mode == Mode::automatic && (open ? *open == o.mark->id : waiting && *waiting == o.mark->id);
                marked = o.mark->id;
            }
            if (o.end) {
                if (open) good &= *open == o.end->id;
                else good &= waiting && *waiting == o.end->id;
                const bool wasMarked = marked && sameRecording(*marked, o.end->id);
                if (o.end->how == FileEnd::hold) {
                    good &= !wasMarked && o.end->id.mode == Mode::automatic;
                    waiting = o.end->id;
                    ++held;
                } else {
                    if (o.end->id.mode == Mode::automatic) good &= wasMarked == (o.end->how == FileEnd::keep);
                    else good &= o.end->how == FileEnd::keep;
                    ++(o.end->how == FileEnd::keep ? kept : dropped);
                    waiting.reset();
                }
                open.reset();
            }
            if (o.start) {
                good &= !open;
                if (waiting) good &= sameRecording(*waiting, o.start->id) && o.start->id.part == waiting->part + 1;
                open = o.start->id;
            }
        };
        for (int step = 0; step < 60 && good; ++step) {
            const RunFlags f = flags[roll(6)];
            const LocalTime now = at(static_cast<int>(roll(60)));
            const int before = static_cast<int>(roll(100));
            switch (roll(14)) {
                case 0: apply(j.setEnabled(roll(4) != 0)); break;
                case 1: apply(j.startByHand(now, "")); break;
                case 2: apply(j.stopByHand()); break;
                case 3: apply(roll(8) == 0 ? j.stopAll() : FileOrder{}); break;
                case 4:
                case 5: apply(j.enter(roll(2) ? classic : tower, f, now)); break;
                case 6:
                case 7:
                case 8: apply(j.reset(roll(3) != 0, f, now)); break;
                case 9: apply(j.died(before, before + static_cast<int>(roll(3)), f)); break;
                case 10: apply(j.completed(f)); break;
                case 11: apply(j.flagsChanged(f)); break;
                case 12: apply(roll(3) == 0 ? j.leave() : FileOrder{}); break;
                case 13:
                    apply(j.background());
                    good &= !open;  // nothing is written while the app is away
                    apply(roll(5) ? j.foreground() : FileOrder{});
                    break;
            }
        }
        apply(j.stopAll());
        CAPTURE(game);
        CHECK(good);
        CHECK(!open);
        CHECK(!waiting);
    }
    CHECK(kept > 1000);
    CHECK(dropped > 1000);
    CHECK(held > 100);
}
