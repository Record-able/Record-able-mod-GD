#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/workfiles.hpp"
#include "support/log_lines.hpp"

using namespace gdr;

namespace {
constexpr LocalTime when{2026, 12, 22, 15, 30, 12};
constexpr WorkId a(int number, int part = 1) { return {when, Mode::automatic, number, part}; }
constexpr WorkId h(int number) { return {when, Mode::byHand, number, 1}; }
const std::string kHead = "GD Record-able note 1\nfile 20261222-153012-a0007-p1\nlevel Stereo Madness\n";

DiskFile video(WorkId id, std::uint64_t size = 1000) { return {workVideoFile(id), size, ""}; }
DiskFile note(WorkId id, std::string more = "", std::string level = "Stereo Madness") {
    std::string text = noteHead({id, level}) + more;
    return {workNoteFile(id), text.size(), text};
}
DiskFile broken(WorkId id) { return {workNoteFile(id), 3, "abc"}; }
Leftover save(WorkId id, std::string level, std::optional<Verdict> v, int tries = 0, Care care = Care::finish) {
    return {Note{id, level, v, tries}, care};
}
using Names = std::vector<std::string>;
using Saves = std::vector<Leftover>;

// Keeps the files in memory, writes down every step, and can crash the game.
struct FakeDisk : WorkDisk {
    std::map<std::string, std::string> files;
    Names steps;
    Names gallery;          // the videos that left the folder, by their final names
    bool full = false;      // nothing can be added
    std::size_t room = 0;   // but for this many bytes: a text that is longer is cut off, with an error
    bool stubborn = false;  // no video can be deleted
    int stepsLeft = 1000;   // the game crashes when this reaches 0: nothing reaches the disk any more
    std::size_t torn = 0;   // but this many bytes of the text that is being added at that moment

    bool step() {
        if (stepsLeft > 0) {
            stepsLeft -= 1;
            return true;
        }
        torn = 0;
        return false;
    }
    void restart(int stepsToCrash = 1000, std::size_t tornBytes = 0) {
        stepsLeft = stepsToCrash;
        torn = tornBytes;
    }
    void makeVideo(const WorkId& id) {
        if (step()) files[workVideoFile(id)] = "bytes";
    }
    // What the saving side does with everything the shelf hands out.
    void publish(const std::vector<ReadyVideo>& ready) {
        for (const ReadyVideo& video : ready) {
            if (step() && files.erase(workVideoFile(video.note.id)) > 0) gallery.push_back(video.name);
            (void)remove(workNoteFile(video.note.id));
        }
    }
    // The same with the leftovers. Returns the care that each of them had.
    std::vector<Care> recover(const std::vector<ReadyVideo>& leftovers, bool works = true) {
        std::vector<Care> cares;
        for (const ReadyVideo& video : leftovers) {
            cares.push_back(countTry(*this, video) ? video.care : Care::leave);
            if (works && cares.back() != Care::leave) publish({video});
        }
        return cares;
    }

    Result<std::vector<DiskFile>> list() override {
        std::vector<DiskFile> out;
        for (const auto& [name, text] : files) out.push_back({name, text.size(), name.ends_with(".note") ? text : ""});
        return out;
    }
    Status append(const std::string& name, std::string_view text) override {
        if (full) {
            const bool fits = text.size() <= room;
            text = text.substr(0, room);
            room -= text.size();
            if (!fits) {
                if (stepsLeft > 0) files[name] += text;
                return std::unexpected("no space left");
            }
        }
        const std::string_view arrives = stepsLeft > 0 ? text : text.substr(0, torn);
        if (!step() && arrives.empty()) return {};
        steps.push_back("append " + name);
        files[name] += arrives;
        return {};
    }
    Status remove(const std::string& name) override {
        if (stubborn && name.ends_with(".work")) return std::unexpected("the file is in use");
        if (!files.contains(name) || !step()) return {};
        files.erase(name);
        steps.push_back("remove " + name);
        return {};
    }
};
}  // namespace

TEST_CASE("names in the working folder") {
    CHECK(workVideoFile(a(7)) == "20261222-153012-a0007-p1.mp4.work");
    CHECK(workNoteFile(a(7, 2)) == "20261222-153012-a0007-p2.note");
    CHECK(workVideoFile(h(3)) == "20261222-153012-h0003-p1.mp4.work");
    CHECK(workVideoFile(a(12345, 10)) == "20261222-153012-a12345-p10.mp4.work");
    for (const WorkId id : {a(7), a(7, 2), h(3), a(12345, 10)}) {
        CHECK(readWorkName(workVideoFile(id))->id == id);
        CHECK(!readWorkName(workVideoFile(id))->note);
        CHECK(readWorkName(workNoteFile(id))->id == id);
        CHECK(readWorkName(workNoteFile(id))->note);
    }
    for (const char* other : {"", "note", "x.note", "20261222-153012-a0007-p1", "20261222-153012-a0007-p1.mp4",
                              "20261222-153012-b0007-p1.note", "20261222-153012-a7-p1.note", "20261222-153012-a0007-p0.note",
                              "20261222-153012-a0007.note", "20261322-153012-a0007-p1.note", "20261222-153012-a0007-p1x.note",
                              "20261222-153012-a0007-p01.note", "20261222-153012-a-p1.note"})
        CHECK(!readWorkName(other));
}
TEST_CASE("the note is plain lines") {
    CHECK(noteHead({a(7), "Stereo Madness"}) == kHead);
    CHECK(noteVerdictLine({87}) == "verdict 87\n");
    CHECK(noteVerdictLine(kComplete) == "verdict complete\n");
    CHECK(readNote(a(7), kHead) == Note{a(7), "Stereo Madness", std::nullopt, 0});
    CHECK(readNote(a(7), kHead + "verdict 87\n") == Note{a(7), "Stereo Madness", Verdict{87}, 0});
    CHECK(readNote(a(7), kHead + "verdict complete\ntry\ntry\n") == Note{a(7), "Stereo Madness", kComplete, 2});
    CHECK(readNote(a(7), kHead + "verdict 12\nverdict 87\nverdict 40\n")->verdict == Verdict{87});
    CHECK(readNote(a(7), kHead + "something from a later version\ntry\n")->tries == 1);
}
TEST_CASE("the note holds the cleaned level name, always on one line") {
    CHECK(noteHead({a(7), "two\nlines"}) == "GD Record-able note 1\nfile 20261222-153012-a0007-p1\nlevel two lines\n");
    CHECK(noteHead({h(1), ""}) == "GD Record-able note 1\nfile 20261222-153012-h0001-p1\nlevel \n");
    CHECK(readNote(h(1), noteHead({h(1), ""}))->level == "");
    CHECK(readNote(a(7), noteHead({a(7), "a\nverdict 99\n"})) == Note{a(7), "a verdict 99", std::nullopt, 0});
    CHECK(readNote(a(7), noteHead({a(7), "\xF0\x9F\x98\x80 \xFF?"}))->level == "\xF0\x9F\x98\x80");
    CHECK(noteHead({a(7), std::string(5000, 'x')}).size() == 139);  // a note is always small
}
TEST_CASE("a broken note is not half believed") {
    CHECK(!readNote(a(7), ""));
    CHECK(!readNote(a(7), "abc"));
    CHECK(!readNote(a(8), kHead));                                    // the note of another file
    CHECK(!readNote(a(7), "GD Record-able note 2\n" + kHead.substr(22)));  // another version
    CHECK(!readNote(a(7), std::string(200, '\0')));                   // zeros after a power cut
    CHECK(!readNote(a(7), kHead + "verdict 0\n")->verdict);
    CHECK(!readNote(a(7), kHead + "verdict 101\n")->verdict);
    CHECK(!readNote(a(7), kHead + "verdict 8x\n")->verdict);
}
TEST_CASE("a note cut off anywhere never gives a wrong verdict") {
    const std::string whole = kHead + "verdict 87\n";
    for (std::size_t size = 0; size <= whole.size(); ++size) {
        const auto got = readNote(a(7), std::string_view(whole).substr(0, size));
        CHECK(got.has_value() == (size >= kHead.size()));
        if (got) CHECK(got->level == "Stereo Madness");
        if (got) CHECK(got->verdict.has_value() == (size == whole.size()));
    }
}
TEST_CASE("next start: by hand is always saved") {
    const auto plan = planLeftovers({video(h(1)), note(h(1))});
    CHECK(plan.save == Saves{save(h(1), "Stereo Madness", std::nullopt)});
    CHECK(plan.remove.empty());
    CHECK(planLeftovers({video(h(1))}).save == Saves{save(h(1), "", std::nullopt)});
    CHECK(planLeftovers({video(h(1)), broken(h(1))}).save == Saves{save(h(1), "", std::nullopt)});
}
TEST_CASE("next start: automatic with and without a verdict") {
    CHECK(planLeftovers({video(a(1)), note(a(1), "verdict 87\n")}).save == Saves{save(a(1), "Stereo Madness", Verdict{87})});
    CHECK(planLeftovers({video(a(1)), note(a(1), "verdict complete\n")}).save == Saves{save(a(1), "Stereo Madness", kComplete)});
    const auto plan = planLeftovers({note(a(1)), video(a(1))});
    CHECK(plan.save.empty());
    CHECK(plan.remove == Names{workVideoFile(a(1)), workNoteFile(a(1))});  // the video goes first
}
TEST_CASE("next start: an automatic video without a readable note is saved, not deleted") {
    CHECK(planLeftovers({video(a(1))}).save == Saves{save(a(1), "", std::nullopt)});
    CHECK(planLeftovers({video(a(1)), broken(a(1))}).save == Saves{save(a(1), "", std::nullopt)});
    CHECK(planLeftovers({video(a(1)), broken(a(1))}).remove.empty());
}
TEST_CASE("next start: whatever follows the head of a note shows that the video is wanted") {
    const auto saves = [](const std::string& more) { return planLeftovers({video(a(1)), note(a(1), more)}).save; };
    CHECK(saves("try\n") == Saves{save(a(1), "Stereo Madness", std::nullopt, 1)});  // an earlier start decided to save it
    CHECK(saves("verdict 8") == Saves{save(a(1), "Stereo Madness", std::nullopt)});  // the game crashed while the verdict was written
    CHECK(saves("v") == Saves{save(a(1), "Stereo Madness", std::nullopt)});
    CHECK(saves("").empty());
}
TEST_CASE("next start: notes without a video, and empty videos") {
    CHECK(planLeftovers({note(h(1))}).remove == Names{workNoteFile(h(1))});
    CHECK(planLeftovers({note(a(1), "verdict 87\n")}).remove == Names{workNoteFile(a(1))});
    CHECK(planLeftovers({video(h(1), 0), note(h(1))}).remove == Names{workVideoFile(h(1)), workNoteFile(h(1))});
    CHECK(planLeftovers({video(h(1), 0), note(h(1))}).save.empty());
    CHECK(planLeftovers({video(a(1), 0)}).remove == Names{workVideoFile(a(1))});
}
TEST_CASE("next start: the parts of one attempt share one fate") {
    const auto counted = planLeftovers({video(a(1, 2)), note(a(1, 2), "verdict 87\n"), video(a(1)), note(a(1))});
    CHECK(counted.save == Saves{save(a(1, 1), "Stereo Madness", Verdict{87}), save(a(1, 2), "Stereo Madness", Verdict{87})});
    CHECK(counted.remove.empty());
    const auto failed = planLeftovers({video(a(1)), note(a(1)), video(a(1, 2)), note(a(1, 2))});
    CHECK(failed.save.empty());
    CHECK(failed.remove.size() == 4);
    const auto lost = planLeftovers({video(a(1)), note(a(1)), video(a(1, 2)), broken(a(1, 2))});  // the verdict may have been in there
    CHECK(lost.save == Saves{save(a(1, 1), "Stereo Madness", std::nullopt), save(a(1, 2), "Stereo Madness", std::nullopt)});
    const auto gone = planLeftovers({note(a(1), "verdict 87\n"), video(a(1, 2)), note(a(1, 2), "verdict 87\n")});  // part 1 is in the gallery already
    CHECK(gone.save == Saves{save(a(1, 2), "Stereo Madness", Verdict{87})});
    CHECK(gone.remove == Names{workNoteFile(a(1))});
}
TEST_CASE("next start: a file that failed before is treated with care") {
    const auto plan = [](int tries) {
        std::string more;
        for (int i = 0; i < tries; ++i) more += noteTryLine();
        return planLeftovers({video(h(1)), note(h(1), more)});
    };
    const auto care = [&](int tries) { return plan(tries).save.at(0); };
    CHECK(care(0) == save(h(1), "Stereo Madness", std::nullopt, 0, Care::finish));
    CHECK(care(1) == save(h(1), "Stereo Madness", std::nullopt, 1, Care::finish));
    CHECK(care(2) == save(h(1), "Stereo Madness", std::nullopt, 2, Care::asIs));
    CHECK(care(3) == save(h(1), "Stereo Madness", std::nullopt, 3, Care::asIs));
    CHECK(care(4) == save(h(1), "Stereo Madness", std::nullopt, 4, Care::leave));
    CHECK(plan(5).save.empty());  // told once, then left alone without a word
    CHECK(plan(5).remove.empty());
    const LeftoverPlan told = planLeftovers({video(h(1)), note(h(1), noteLeaveLines()), video(a(2)), note(a(2), noteLeaveLines())});
    CHECK(told.save.empty());
    CHECK(told.remove.empty());
}
TEST_CASE("next start: a video that is passed over after too many tries is in the log") {
    const test::LogLines log;
    const auto passedOver = [&](int tries) {
        std::string more;
        for (int i = 0; i < tries; ++i) more += noteTryLine();
        (void)planLeftovers({video(h(1)), note(h(1), more)});
        return !log.lines().empty();
    };
    CHECK_FALSE(passedOver(4));
    CHECK(passedOver(5));
    CHECK(log.lines() == Names{"info files: " + workVideoFile(h(1)) + " is left alone, 5 lines in its note say that it was tried"});
}
TEST_CASE("next start: strangers are left alone and the oldest comes first") {
    const WorkId old{{2026, 12, 21, 9, 0, 0}, Mode::byHand, 9, 1};
    const auto plan = planLeftovers({video(h(2)), note(h(2)), {"holiday.mp4", 5, ""}, {"readme.note", 2, "x\n"}, video(old), note(old)});
    CHECK(plan.save == Saves{save(old, "Stereo Madness", std::nullopt), save(h(2), "Stereo Madness", std::nullopt)});
    CHECK(plan.remove.empty());
    CHECK(planLeftovers({}).save.empty());
}
TEST_CASE("shelf: the note comes before the video and goes after it") {
    FakeDisk disk;
    WorkShelf shelf(disk);
    CHECK(shelf.open({a(1), "Stereo Madness"}).has_value());
    CHECK(disk.files.at(workNoteFile(a(1))) == noteHead({a(1), "Stereo Madness"}));
    disk.files[workVideoFile(a(1))] = "bytes";
    disk.steps.clear();
    CHECK(shelf.close(a(1), FileEnd::drop, true).empty());
    CHECK(disk.steps == Names{"remove " + workVideoFile(a(1)), "remove " + workNoteFile(a(1))});
    CHECK(disk.files.empty());
}
TEST_CASE("shelf: a counted attempt is ready with its name, its note stays until the video is saved") {
    FakeDisk disk;
    WorkShelf shelf(disk);
    (void)shelf.open({a(1), "Stereo Madness"});
    disk.files[workVideoFile(a(1))] = "bytes";
    CHECK(shelf.mark(a(1), {87}).has_value());
    CHECK(disk.files.at(workNoteFile(a(1))).ends_with("verdict 87\n"));
    const auto ready = shelf.close(a(1), FileEnd::keep, true);
    CHECK(ready.size() == 1);
    CHECK(ready.at(0).name == "Stereo Madness 87% 20261222-153012.mp4");
    CHECK(ready.at(0).care == Care::finish);
    CHECK(disk.files.size() == 2);
}
TEST_CASE("shelf: held parts wait for the last one") {
    FakeDisk disk;
    WorkShelf shelf(disk);
    for (int part = 1; part <= 2; ++part) {
        (void)shelf.open({a(1, part), "Stereo Madness"});
        disk.files[workVideoFile(a(1, part))] = "bytes";
        if (part == 1) CHECK(shelf.close(a(1, 1), FileEnd::hold, true).empty());
    }
    CHECK(disk.files.size() == 4);
    (void)shelf.mark(a(1, 2), {87});
    CHECK(disk.files.at(workNoteFile(a(1, 1))).ends_with("verdict 87\n"));  // every part knows it
    const auto ready = shelf.close(a(1, 2), FileEnd::keep, true);
    CHECK(ready.size() == 2);
    CHECK(ready.at(0).name == "Stereo Madness 87% 20261222-153012.mp4");
    CHECK(ready.at(1).name == "Stereo Madness 87% 20261222-153012 part 2.mp4");
}
TEST_CASE("shelf: a part that is still needed when its recording is not wanted") {
    FakeDisk disk;
    WorkShelf shelf(disk);
    for (const WorkId id : {a(1, 1), a(1, 2), a(1, 3), a(2)}) {
        (void)shelf.open({id, "Stereo Madness"});
        disk.makeVideo(id);
    }
    disk.steps.clear();
    shelf.dropOthers(a(1, 3));
    shelf.dropOthers(a(1, 3));  // there is nothing left to do
    CHECK(disk.steps == Names{"remove " + workVideoFile(a(1, 1)), "remove " + workNoteFile(a(1, 1)),
                              "remove " + workVideoFile(a(1, 2)), "remove " + workNoteFile(a(1, 2))});
    CHECK(shelf.want(a(1, 3)).has_value());
    CHECK(disk.files.at(workNoteFile(a(1, 3))).ends_with("try\n"));
    const auto ready = shelf.close(a(1, 3), FileEnd::keep, true);
    REQUIRE(ready.size() == 1);
    CHECK(ready.at(0).name == "Stereo Madness 20261222-153012 part 3.mp4");
    CHECK(shelf.close(a(2), FileEnd::keep, true).size() == 1);
}
TEST_CASE("shelf: when a note cannot say that its video is wanted, the next start still saves it") {
    for (std::size_t room = 0; room < noteTryLine().size(); ++room) {
        CAPTURE(room);
        FakeDisk disk;
        WorkShelf shelf(disk);
        (void)shelf.open({a(1), "x"});
        disk.makeVideo(a(1));
        disk.full = true;
        disk.room = room;
        CHECK(!shelf.want(a(1)).has_value());
        CHECK(!disk.files.contains(workNoteFile(a(1))));
        disk.full = false;
        WorkShelf next(disk);
        const auto later = next.leftovers();
        REQUIRE(later->size() == 1);
        CHECK(later->at(0).care == Care::finish);
    }
}
TEST_CASE("shelf: a file that never got a picture leaves nothing behind") {
    FakeDisk disk;
    WorkShelf shelf(disk);
    (void)shelf.open({h(1), ""});
    CHECK(shelf.close(h(1), FileEnd::keep, false).empty());
    CHECK(disk.files.empty());
    (void)shelf.open({a(1, 1), "x"});
    disk.files[workVideoFile(a(1, 1))] = "bytes";
    (void)shelf.close(a(1, 1), FileEnd::hold, true);
    (void)shelf.open({a(1, 2), "x"});
    (void)shelf.mark(a(1, 2), {50});
    const auto ready = shelf.close(a(1, 2), FileEnd::keep, false);  // the second part is empty, the first is still saved
    CHECK(ready.size() == 1);
    CHECK(ready.at(0).name == "x 50% 20261222-153012.mp4");
}
TEST_CASE("shelf: no note, no recording") {
    FakeDisk disk;
    disk.full = true;
    WorkShelf shelf(disk);
    CHECK(!shelf.open({h(1), "x"}).has_value());
    disk.full = false;
    CHECK(shelf.close(h(1), FileEnd::keep, false).empty());
    CHECK(disk.files.empty());
}
TEST_CASE("shelf: a leftover has had a try when it is its turn, not when the game starts") {
    FakeDisk disk;
    for (const DiskFile& file : {note(h(1)), note(a(1)), note(a(2), "verdict complete\n")}) disk.files[file.name] = file.text;
    for (const WorkId id : {h(1), a(1), a(2)}) disk.files[workVideoFile(id)] = "bytes";
    WorkShelf shelf(disk);
    const auto ready = shelf.leftovers();
    CHECK(ready.has_value());
    CHECK(ready->size() == 2);
    CHECK(ready->at(0).name == "Stereo Madness 20261222-153012.mp4");
    CHECK(ready->at(1).name == "Stereo Madness complete 20261222-153012.mp4");
    CHECK(!disk.files.contains(workVideoFile(a(1))));
    CHECK(!disk.files.contains(workNoteFile(a(1))));
    CHECK(!disk.files.at(workNoteFile(h(1))).ends_with("try\n"));
    WorkShelf again(disk);
    for (int start = 0; start < 10; ++start) CHECK(again.leftovers()->at(0).care == Care::finish);  // it ends before that
    // Five starts that come so far, and none of them gets the video out.
    for (const Care care : {Care::finish, Care::finish, Care::asIs, Care::asIs, Care::leave}) {
        CHECK(disk.recover({again.leftovers()->at(0)}, false) == std::vector<Care>{care});
        CHECK(disk.files.at(workNoteFile(h(1))).ends_with("try\n"));
    }
    CHECK(again.leftovers()->size() == 1);  // the other one still has all of its tries
    CHECK(again.leftovers()->at(0).care == Care::finish);
    CHECK(disk.files.contains(workVideoFile(h(1))));  // never deleted
}
TEST_CASE("shelf: the highest verdict counts, as in the note") {
    FakeDisk disk;
    WorkShelf shelf(disk);
    (void)shelf.open({a(1), "x"});
    disk.makeVideo(a(1));
    (void)shelf.mark(a(1), {87});
    (void)shelf.mark(a(1), {40});
    const auto ready = shelf.close(a(1), FileEnd::keep, true);
    CHECK(ready.at(0).note == readNote(a(1), disk.files.at(workNoteFile(a(1)))));
    CHECK(ready.at(0).name == "x 87% 20261222-153012.mp4");
}
TEST_CASE("shelf: a verdict that does not fit on the disk loses no video, also when the saving is not done") {
    const std::size_t line = noteVerdictLine({87}).size();
    for (const int parts : {1, 2}) {
        // from no byte of the first verdict to all but the last byte of the last one
        for (std::size_t room = 0; room < line * static_cast<std::size_t>(parts); ++room) {
            CAPTURE(parts);
            CAPTURE(room);
            FakeDisk disk;
            WorkShelf shelf(disk);
            for (int part = 1; part <= parts; ++part) {
                CHECK(shelf.open({a(1, part), "Stereo Madness"}).has_value());
                disk.makeVideo(a(1, part));
                if (part < parts) CHECK(shelf.close(a(1, part), FileEnd::hold, true).empty());
            }
            disk.full = true;
            disk.room = room;
            CHECK(!shelf.mark(a(1, parts), {87}).has_value());
            const auto ready = shelf.close(a(1, parts), FileEnd::keep, true);
            REQUIRE(ready.size() == static_cast<std::size_t>(parts));
            CHECK(ready.at(0).name == "Stereo Madness 87% 20261222-153012.mp4");  // this run still knows it
            // Nothing is published, and the game starts again: first on the full disk, then with space.
            for (const bool full : {true, false}) {
                disk.full = full;
                disk.room = 0;
                WorkShelf next(disk);
                const auto later = next.leftovers();
                REQUIRE(later.has_value());
                REQUIRE(later->size() == static_cast<std::size_t>(parts));
                for (const ReadyVideo& video : *later) CHECK(disk.files.contains(workVideoFile(video.note.id)));
                // The name survives when the note of one part got the whole verdict.
                CHECK(later->at(0).name == (room < line ? "GD Record-able 20261222-153012.mp4" : ready.at(0).name));
                CHECK(disk.recover(*later) == std::vector<Care>(static_cast<std::size_t>(parts), full ? Care::leave : Care::finish));
            }
            CHECK(disk.files.empty());
        }
    }
}
TEST_CASE("shelf: tries are counted without a readable note too") {
    for (const std::string text : {"", "abc", "abc\n", "GD Record-able note 1\nfile 20261222-153012-a0001-p1\nlevel Ste"}) {
        FakeDisk disk;
        disk.makeVideo(a(1));
        if (!text.empty()) disk.files[workNoteFile(a(1))] = text;
        WorkShelf shelf(disk);
        for (const Care care : {Care::finish, Care::finish, Care::asIs, Care::asIs, Care::leave}) {
            const auto ready = shelf.leftovers();
            REQUIRE(ready->size() == 1);
            CHECK(triedTooOften(ready->at(0)) == (care == Care::leave));
            CHECK(disk.recover(*ready, false) == std::vector<Care>{care});
        }
        CHECK(shelf.leftovers()->empty());
        CHECK(disk.files.contains(workVideoFile(a(1))));
    }
}
TEST_CASE("shelf: a video that cannot be deleted keeps its note, or the next start would save it") {
    FakeDisk disk;
    WorkShelf shelf(disk);
    (void)shelf.open({a(1), "x"});
    disk.makeVideo(a(1));
    disk.stubborn = true;
    (void)shelf.close(a(1), FileEnd::drop, true);
    CHECK(disk.files.size() == 2);
    WorkShelf next(disk);
    CHECK(next.leftovers()->empty());
    CHECK(disk.files.size() == 2);
    disk.stubborn = false;
    CHECK(next.leftovers()->empty());
    CHECK(disk.files.empty());
}
TEST_CASE("shelf: a part that is only wanted because of another one says so itself, before that one is gone") {
    const std::string verdictLost = "verdict 8";  // the crash came while it was written
    for (const DiskFile& first : {note(a(1), verdictLost), broken(a(1)), DiskFile{}}) {
        CAPTURE(first.text);
        FakeDisk disk;
        if (!first.name.empty()) disk.files[first.name] = first.text;
        disk.files[workNoteFile(a(1, 2))] = noteHead({a(1, 2), "Stereo Madness"});
        for (const int part : {1, 2}) disk.makeVideo(a(1, part));
        WorkShelf shelf(disk);
        const auto ready = shelf.leftovers();
        REQUIRE(ready->size() == 2);
        CHECK(disk.recover({ready->at(0)}) == std::vector<Care>{Care::finish});  // and then the game ends
        const auto later = shelf.leftovers();
        REQUIRE(later->size() == 1);
        CHECK(later->at(0).note.id == a(1, 2));
        CHECK(later->at(0).care == Care::finish);
        const std::string text = disk.files.at(workNoteFile(a(1, 2)));
        CHECK(shelf.leftovers()->size() == 1);
        CHECK(disk.files.at(workNoteFile(a(1, 2))) == text);  // once is enough
    }
}
TEST_CASE("shelf: when a note cannot be completed, nobody touches the recording") {
    FakeDisk disk;
    // part 1 is in the gallery already, and only its note knows the verdict
    for (const DiskFile& file : {note(a(1), "verdict 87\n"), note(a(1, 2)), note(a(2))}) disk.files[file.name] = file.text;
    for (const WorkId id : {a(1, 2), a(2)}) disk.makeVideo(id);
    disk.full = true;
    WorkShelf shelf(disk);
    const auto ready = shelf.leftovers();
    REQUIRE(ready->size() == 1);
    CHECK(ready->at(0).care == Care::leave);
    CHECK(ready->at(0).name == "Stereo Madness 87% 20261222-153012 part 2.mp4");
    CHECK(disk.files.size() == 3);  // attempt 2 was not wanted and is gone
    disk.full = false;
    const auto before = disk.files;
    // That is no try, and nothing may be added to a note that can end in the middle of a line.
    const Status counted = countTry(disk, ready->at(0));
    REQUIRE_FALSE(counted);
    CHECK(counted.error() == "it could not be completed");
    CHECK_FALSE(triedTooOften(ready->at(0)));
    CHECK(disk.files == before);
    const auto later = shelf.leftovers();
    REQUIRE(later->size() == 1);
    CHECK(later->at(0).care == Care::finish);
    CHECK(later->at(0).name == ready->at(0).name);
    CHECK(disk.files.size() == 2);
}
TEST_CASE("a crash after any step on the disk") {
    // what the next start saves, for a crash after 0, 1, 2 ... steps
    const auto saved = [](auto scenario, int steps) {
        FakeDisk disk;
        disk.restart(steps);
        WorkShelf shelf(disk);
        scenario(disk, shelf);
        disk.restart();
        Names names;
        WorkShelf next(disk);
        const auto ready = next.leftovers();  // kept in a name on purpose: Clang ends a temporary before the loop runs
        CHECK(ready.has_value());
        for (const ReadyVideo& video : *ready) names.push_back(video.name);
        CHECK(disk.files.size() == 2 * names.size());  // a video and a note for each, nothing useless stays behind
        return names;
    };
    const std::string one = "Stereo Madness 87% 20261222-153012.mp4";
    const std::string two = "Stereo Madness 87% 20261222-153012 part 2.mp4";
    const auto counted = [&](FakeDisk& disk, WorkShelf& shelf) {
        (void)shelf.open({a(1), "Stereo Madness"});  // 1
        disk.makeVideo(a(1));                        // 2
        (void)shelf.mark(a(1), {87});                // 3
        disk.publish(shelf.close(a(1), FileEnd::keep, true));  // 4 and 5
    };
    const std::vector<Names> afterCounted = {{}, {}, {}, {one}, {}, {}};
    for (int i = 0; i < 6; ++i) CHECK(saved(counted, i) == afterCounted[static_cast<std::size_t>(i)]);
    const auto failed = [&](FakeDisk& disk, WorkShelf& shelf) {
        (void)shelf.open({a(1), "Stereo Madness"});
        disk.makeVideo(a(1));
        (void)shelf.close(a(1), FileEnd::drop, true);
    };
    for (int i = 0; i < 5; ++i) CHECK(saved(failed, i).empty());
    const auto byHand = [&](FakeDisk& disk, WorkShelf& shelf) {
        (void)shelf.open({h(1), ""});
        disk.makeVideo(h(1));
        disk.publish(shelf.close(h(1), FileEnd::keep, true));
    };
    const std::vector<Names> afterByHand = {{}, {}, {"GD Record-able 20261222-153012.mp4"}, {}, {}};
    for (int i = 0; i < 5; ++i) CHECK(saved(byHand, i) == afterByHand[static_cast<std::size_t>(i)]);
    const auto split = [&](FakeDisk& disk, WorkShelf& shelf) {
        (void)shelf.open({a(1, 1), "Stereo Madness"});             // 1
        disk.makeVideo(a(1, 1));                                   // 2
        (void)shelf.close(a(1, 1), FileEnd::hold, true);
        (void)shelf.open({a(1, 2), "Stereo Madness"});             // 3
        disk.makeVideo(a(1, 2));                                   // 4
        (void)shelf.mark(a(1, 2), {87});                           // 5 and 6
        disk.publish(shelf.close(a(1, 2), FileEnd::keep, true));  // 7 to 10
    };
    const std::vector<Names> afterSplit = {{}, {}, {}, {}, {}, {one, two}, {one, two}, {two}, {two}, {}, {}};
    for (int i = 0; i < 11; ++i) CHECK(saved(split, i) == afterSplit[static_cast<std::size_t>(i)]);
}
TEST_CASE("two crashes in a row, also in the middle of a line, lose no wanted video") {
    // The first start of the game leaves something behind, the second one crashes as well, the third one runs through.
    const auto survives = [](const std::function<void(FakeDisk&)>& firstStart) {
        std::vector<Names> galleries;
        for (int steps = 0; steps <= 8; ++steps) {
            for (std::size_t torn = 0; torn <= 18; ++torn) {
                FakeDisk disk;
                firstStart(disk);
                for (const bool crash : {true, false}) {
                    if (crash) disk.restart(steps, torn);
                    else disk.restart();
                    WorkShelf shelf(disk);
                    const auto ready = shelf.leftovers();
                    REQUIRE(ready.has_value());
                    (void)disk.recover(*ready);
                }
                CHECK(disk.files.empty());
                galleries.push_back(disk.gallery);
            }
        }
        return galleries;
    };
    const std::string stamp = "20261222-153012";
    const Names both = {"Stereo Madness 87% " + stamp + ".mp4", "Stereo Madness 87% " + stamp + " part 2.mp4"};
    const Names unsure = {"Stereo Madness " + stamp + ".mp4", "Stereo Madness " + stamp + " part 2.mp4"};

    // An attempt in two parts that counted. Step 5 puts the verdict into the note of part 1, step 6 into that of part 2.
    for (int steps = 4; steps <= 10; ++steps) {
        for (std::size_t torn = 0; torn <= 11; ++torn) {
            const auto galleries = survives([&](FakeDisk& disk) {
                disk.restart(steps, torn);
                WorkShelf shelf(disk);
                (void)shelf.open({a(1, 1), "Stereo Madness"});
                disk.makeVideo(a(1, 1));
                (void)shelf.close(a(1, 1), FileEnd::hold, true);
                (void)shelf.open({a(1, 2), "Stereo Madness"});
                disk.makeVideo(a(1, 2));
                (void)shelf.mark(a(1, 2), {87});
                disk.publish(shelf.close(a(1, 2), FileEnd::keep, true));
            });
            for (const Names& gallery : galleries) {
                if (steps > 4 || torn == 11) CHECK(gallery == both);
                else if (torn > 0) CHECK(gallery == unsure);  // half a verdict: saved, but never with a wrong percentage
                else CHECK(gallery.empty());
            }
        }
    }
    // Two parts, and the note of the first one is lost. The verdict may have been in there.
    const auto galleries = survives([](FakeDisk& disk) {
        disk.makeVideo(a(1, 1));
        disk.makeVideo(a(1, 2));
        disk.files[workNoteFile(a(1, 2))] = noteHead({a(1, 2), "Stereo Madness"});
    });
    for (const Names& gallery : galleries) CHECK(gallery.size() == 2);
}
