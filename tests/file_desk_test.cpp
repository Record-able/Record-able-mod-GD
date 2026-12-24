// The rules of the file thread, with times that are passed in.
#include "core/file_desk.hpp"

#include <doctest/doctest.h>
#include <malloc.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/attempts.hpp"
#include "support/fake_media.hpp"
#include "support/log_lines.hpp"
#include "support/memory_folder.hpp"
#include "support/numbered_desk.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

constexpr LocalTime at(int second) { return {2026, 12, 22, 15, 30 + second / 60, second % 60}; }
WorkId a(int number, int part = 1) { return {at(number), Mode::automatic, number, part}; }
WorkId h(int number) { return {at(number), Mode::byHand, number, 1}; }

FileOrder start(WorkId id) { return {.start = FileStart{id, "Test"}}; }
FileOrder end(WorkId id, FileEnd how) { return {.end = FileOrder::End{id, how}}; }
FileOrder cut(WorkId from, FileEnd how, WorkId to) { return {.end = FileOrder::End{from, how}, .start = FileStart{to, "Test"}}; }
FileOrder best(WorkId id, int percent) { return {.mark = FileOrder::Mark{id, {percent}}}; }

std::vector<int> range(int from, int to) {
    std::vector<int> numbers(static_cast<std::size_t>(to - from));
    std::iota(numbers.begin(), numbers.end(), from);
    return numbers;
}

// The desk with a folder in memory, and an encoder that gives out every picture at once.
struct Rig {
    std::unique_ptr<MemoryFolder> folder;
    MemoryFolder& disk = *folder;
    Gallery* gallery;  // when there is one, every video is published at once
    std::int64_t free = 5'000'000'000;
    bool needsCopy = false;

    std::vector<std::vector<ReadyVideo>> leftovers;  // one list for each call
    std::vector<ReadyVideo> saved;
    std::vector<WorkId> lost;
    std::vector<std::pair<Problem, std::string>> stops;
    std::vector<std::string> removed;

    NumberedDesk d;
    FileThread::Stream s = 0;
    int first = 0;           // the number of the stream's first picture
    std::set<int> keys;      // the numbers of the key frames
    std::uint64_t mark = 0;  // the file that begins with the next picture

    explicit Rig(std::unique_ptr<MemoryFolder> left = std::make_unique<MemoryFolder>(), Gallery* videos = nullptr)
        : folder(std::move(left)), gallery(videos), d(outside()) {}

    FileThread::Outside outside() {
        return {
            .disk = &disk,
            .create = [this](const std::string& name) { return disk.create(name); },
            .freeSpace = [this] { return free; },
            .needsCopyToSave = [this] { return needsCopy; },
            .leftovers =
                [this](std::vector<ReadyVideo> videos) {
                    for (const ReadyVideo& video : videos) publish(video, true);
                    leftovers.push_back(std::move(videos));
                },
            .save =
                [this](ReadyVideo video) {
                    publish(video, false);
                    saved.push_back(std::move(video));
                },
            .lost = [this](const WorkId& id) { lost.push_back(id); },
            .stop = [this](FileThread::Stream, Problem problem, std::string why) { stops.push_back({problem, std::move(why)}); },
        };
    }
    void publish(const ReadyVideo& video, bool leftover) {
        if (gallery) gallery->publish(disk, video, leftover);
    }

    static Nanos time(int pictures) { return pictures * kSecond / 60; }
    void begin() {
        s = d.nextStream();
        d.video(s, VideoHeader{{1280, 720}, 60, {}, parameterSets()});
    }
    void open() {  // without sound, so that nothing waits for it
        begin();
        d.soundEnded(s);
    }
    void picture(int n) {
        const Nanos when = time(n - first);
        if (mark) d.cut(s, when, std::exchange(mark, 0), when);
        d.video(s, VideoPacket{fakePicture(n, keys.contains(n)), when, keys.contains(n)}, when);
    }
    void run(int from, int to) {
        for (int n = from; n < to; ++n) picture(n);
    }
    void over(Nanos now, bool failed = false) {
        d.end(s, now, failed);
        d.videoEnded(s);
        d.soundEnded(s);
    }
    // Another run of the encoders, whose first picture has this number and is a key frame.
    void next(int number) {
        first = number;
        keys.insert(number);
        open();
    }

    bool has(const std::string& name) const { return disk.files.contains(name); }
    std::vector<int> pictures(const WorkId& id) {  // of a finished video
        const auto seen = watch(*disk.open(workVideoFile(id)));
        REQUIRE(seen);
        return seen->pictures;
    }
    std::string names() const {  // of what was handed on, in this order
        std::string all;
        for (const ReadyVideo& video : saved) all += (all.empty() ? "" : ", ") + video.name;
        return all;
    }
};
using Names = std::vector<std::string>;

}  // namespace

TEST_CASE("orders and pictures: the old file goes on until the key frame") {
    Rig r;
    r.disk.before = [&](Step step, const std::string& name) {
        if (step == Step::remove) r.removed.push_back(name);
        return Luck::good;
    };
    r.keys = {0, 60, 74};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    r.run(70, 74);
    CHECK(r.has(workNoteFile(a(1))));
    CHECK(r.has(workNoteFile(a(2))));  // the note is there before the video
    CHECK(!r.has(workVideoFile(a(2))));
    r.run(74, 100);
    CHECK(!r.has(workVideoFile(a(1))));
    CHECK(r.removed == Names{workVideoFile(a(1)), workNoteFile(a(1))});
    r.d.order(r.s, best(a(2), 87));
    CHECK(r.disk.text(workNoteFile(a(2))).ends_with("verdict 87\n"));
    r.run(100, 120);
    r.d.order(r.s, end(a(2), FileEnd::keep));
    CHECK(r.saved.empty());
    r.over(2 * kSecond);
    CHECK(r.names() == "Test 87% 20261222-153002.mp4");
    CHECK(r.pictures(a(2)) == range(74, 120));
    CHECK(r.lost.empty());
    CHECK(r.d.idle());
}

TEST_CASE("an attempt without a key frame of its own never gets a file") {
    Rig r;
    r.keys = {0, 60, 90};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.d.order(r.s, best(a(1), 5));
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::keep, a(2)));
    r.run(70, 80);
    r.d.order(r.s, best(a(2), 6));
    r.mark = r.d.order(r.s, cut(a(2), FileEnd::keep, a(3)));
    r.run(80, 100);
    CHECK(r.pictures(a(1)) == range(0, 90));
    CHECK(!r.has(workNoteFile(a(2))));
    CHECK(r.lost.empty());
    CHECK(r.names() == "Test 6% 20261222-153001.mp4");  // once, with the higher verdict of the two
    r.d.order(r.s, end(a(3), FileEnd::drop));
    r.over(2 * kSecond);
    CHECK(r.saved.size() == 1);
    CHECK(r.d.idle());
    CHECK(r.disk.files.size() == 2);  // only file 1 waits for the saving side
}

TEST_CASE("parts are handed on in order, also when the first encoder never answers") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 30);
    r.d.order(r.s, end(a(1), FileEnd::hold));
    r.d.end(r.s, kSecond);  // and no videoEnded()
    r.next(500);
    r.mark = r.d.order(r.s, start(a(1, 2)));
    r.run(500, 501);
    r.d.order(r.s, best(a(1, 2), 100));
    r.d.order(r.s, end(a(1, 2), FileEnd::keep));
    r.over(2 * kSecond);
    CHECK(r.saved.empty());
    r.d.tick(3999 * kMillisecond);
    CHECK(r.saved.empty());
    r.d.tick(4000 * kMillisecond);
    CHECK(r.names() == "Test complete 20261222-153001.mp4, Test complete 20261222-153001 part 2.mp4");
    CHECK(r.pictures(a(1)) == range(0, 30));
    CHECK(r.d.idle());
}

TEST_CASE("an error comes first and the fate later") {
    Rig r;
    r.disk.before = [](Step step, const std::string& name) {
        return step == Step::create && name == workVideoFile(a(2)) ? Luck::fails : Luck::good;
    };
    r.keys = {0, 60, 120};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 100);
    r.d.order(r.s, best(a(1), 9));
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::keep, a(2)));
    r.run(100, 150);
    REQUIRE(r.stops.size() == 1);
    CHECK(r.stops[0].first == Problem::cannotWrite);
    CHECK(r.stops[0].second == "the file cannot be made");
    CHECK(r.saved.size() == 1);
    CHECK(r.pictures(a(1)) == range(0, 120));
    r.over(3 * kSecond);
    CHECK(!r.d.idle());
    r.d.order(0, end(a(2), FileEnd::drop));
    CHECK(r.d.idle());
    CHECK(!r.has(workNoteFile(a(2))));
}

TEST_CASE("started and ended before the first picture: nothing is left and nobody is told") {
    Rig r;
    r.open();
    r.d.order(r.s, start(a(1)));
    r.d.order(r.s, end(a(1), FileEnd::keep));
    r.over(kSecond);
    CHECK(r.disk.files.empty());
    CHECK(r.lost.empty());
    CHECK(r.saved.empty());
    CHECK(r.d.idle());
}

// Attempts without a file of their own.

TEST_CASE("a best without a file of its own keeps the running file") {
    Rig r; r.keys = {0, 90}; r.open();
    r.mark = r.d.order(r.s, start(a(1))); r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2))); r.run(70, 75);
    r.d.order(r.s, {.mark = FileOrder::Mark{a(2), {87}}}); r.run(75, 80);     // no key frame since picture 70
    r.mark = r.d.order(r.s, cut(a(2), FileEnd::keep, a(3))); r.run(80, 120);  // key frame 90 begins attempt 3
    r.d.order(r.s, end(a(3), FileEnd::drop)); r.over(2 * kSecond);
    REQUIRE(r.saved.size() == 1);
    CHECK(r.saved[0].note.id == a(1));
    CHECK(r.saved[0].name == "Test 87% 20261222-153001.mp4");
    CHECK(r.pictures(a(1)).back() == 89);
    CHECK(!r.disk.files.contains(workNoteFile(a(2))));
    CHECK(r.lost.empty());
    CHECK(r.d.idle());
}

TEST_CASE("a verdict waits until its file has begun") {
    Rig r; r.keys = {0, 74}; r.open();
    r.mark = r.d.order(r.s, start(a(1))); r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2))); r.run(70, 72);
    r.d.order(r.s, {.mark = FileOrder::Mark{a(2), {87}}}); r.run(72, 120);
    r.d.order(r.s, end(a(2), FileEnd::keep)); r.over(2 * kSecond);
    REQUIRE(r.saved.size() == 1);
    CHECK(r.saved[0].name == "Test 87% 20261222-153002.mp4");
    CHECK(r.pictures(a(2)).front() == 74);
    CHECK(!r.disk.files.contains(workVideoFile(a(1))));
}

TEST_CASE("a verdict is on the disk at once, whenever it comes") {
    for (const int pictures : {70, 72, 74, 75, 110}) {  // before the first picture of the attempt, before and after its key frame
        CAPTURE(pictures);
        Rig r;
        r.keys = {0, 74};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 70);
        r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
        r.run(70, pictures);
        r.d.order(r.s, best(a(2), 87));
        CHECK(r.disk.text(workNoteFile(a(2))).ends_with("verdict 87\n"));
        r.run(pictures, 120);
        r.d.order(r.s, end(a(2), FileEnd::keep));
        r.over(2 * kSecond);
        CHECK(r.names() == "Test 87% 20261222-153002.mp4");
        CHECK(r.pictures(a(2)) == range(74, 120));
        CHECK(r.disk.files.size() == 2);
        CHECK(r.d.idle());
    }
}

TEST_CASE("orders can come long before the pictures, when the disk has held those up") {
    Rig r;
    r.keys = {0, 70, 130};
    r.open();
    const std::uint64_t file1 = r.d.order(r.s, start(a(1)));
    const std::uint64_t file2 = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    r.d.order(r.s, best(a(2), 87));
    const std::uint64_t file3 = r.d.order(r.s, cut(a(2), FileEnd::keep, a(3)));
    r.d.order(r.s, end(a(3), FileEnd::drop));
    r.mark = file1;
    r.run(0, 70);
    r.mark = file2;
    r.run(70, 130);
    r.mark = file3;
    r.run(130, 150);
    r.over(3 * kSecond);
    CHECK(r.names() == "Test 87% 20261222-153002.mp4");
    CHECK(r.pictures(a(2)) == range(70, 130));
    CHECK(r.disk.files.size() == 2);
    CHECK(r.d.idle());
}

TEST_CASE("attempts in a row without a key frame share the running file") {
    Rig r;
    r.keys = {0, 100};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    r.run(70, 75);
    r.d.order(r.s, best(a(2), 12));
    r.mark = r.d.order(r.s, cut(a(2), FileEnd::keep, a(3)));
    r.run(75, 80);
    r.mark = r.d.order(r.s, cut(a(3), FileEnd::drop, a(4)));
    r.run(80, 85);
    r.d.order(r.s, best(a(4), 9));
    r.mark = r.d.order(r.s, cut(a(4), FileEnd::keep, a(5)));
    r.run(85, 110);
    CHECK(r.names() == "Test 12% 20261222-153001.mp4");
    CHECK(r.pictures(a(1)) == range(0, 100));
    r.d.order(r.s, end(a(5), FileEnd::drop));
    r.over(2 * kSecond);
    CHECK(r.saved.size() == 1);
    CHECK(r.lost.empty());
    CHECK(r.disk.files.size() == 2);
    CHECK(r.d.idle());
}

TEST_CASE("of several verdicts the highest counts, also for the running file") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    r.run(70, 75);
    r.d.order(r.s, best(a(2), 87));
    r.d.order(r.s, best(a(2), 40));
    r.d.order(r.s, end(a(2), FileEnd::keep));
    r.over(2 * kSecond);
    CHECK(r.names() == "Test 87% 20261222-153001.mp4");
}

TEST_CASE("a late key frame is no reason to keep the file before it") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(h(1)));
    r.run(0, 10);
    r.d.order(r.s, end(h(1), FileEnd::keep));
    r.d.end(r.s, kSecond);  // its encoder never answers, so everything after it has to wait
    r.next(100);
    r.keys.insert(200);
    r.mark = r.d.order(r.s, start(a(2)));
    r.run(100, 170);
    r.mark = r.d.order(r.s, cut(a(2), FileEnd::drop, a(3)));
    r.run(170, 180);
    r.d.order(r.s, best(a(3), 87));
    r.run(180, 260);
    r.d.order(r.s, end(a(3), FileEnd::keep));
    r.over(3 * kSecond);
    CHECK(r.saved.empty());
    r.d.tick(4 * kSecond);
    CHECK(r.names() == "Test 20261222-153001.mp4, Test 87% 20261222-153003.mp4");
    CHECK(r.pictures(a(3)) == range(200, 260));
    CHECK(!r.has(workVideoFile(a(2))));
    CHECK(r.d.idle());
}

TEST_CASE("the recording ends before the key frame of an attempt") {
    for (const bool counted : {true, false}) {
        // The fate comes first when the player leaves the level, and last after an error.
        for (const bool fateFirst : {true, false}) {
            CAPTURE(counted);
            CAPTURE(fateFirst);
            Rig r;
            r.keys = {0};
            r.open();
            r.mark = r.d.order(r.s, start(a(1)));
            r.run(0, 70);
            r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
            r.run(70, 75);
            if (!fateFirst) r.over(2 * kSecond);
            CHECK(r.has(workVideoFile(a(1))));  // it waits for the word about attempt 2
            if (counted) r.d.order(r.s, best(a(2), 87));
            r.d.order(r.s, end(a(2), counted ? FileEnd::keep : FileEnd::drop));
            if (fateFirst) r.over(2 * kSecond);
            CHECK(r.names() == (counted ? "Test 87% 20261222-153001.mp4" : ""));
            CHECK(r.disk.files.size() == (counted ? 2 : 0));
            if (counted) CHECK(r.pictures(a(1)) == range(0, 75));
            CHECK(r.lost.empty());
            CHECK(r.d.idle());
        }
    }
}

TEST_CASE("the app switch before the key frame: the running file waits for the fate of the attempt") {
    enum class Then { counted, failed, leftWhileAway };
    for (const Then then : {Then::counted, Then::failed, Then::leftWhileAway}) {
        CAPTURE(static_cast<int>(then));
        Rig r;
        r.keys = {0};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 70);
        r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
        r.run(70, 75);
        r.d.order(r.s, end(a(2), FileEnd::hold));
        r.over(2 * kSecond);
        CHECK(r.saved.empty());
        CHECK(r.has(workVideoFile(a(1))));
        if (then == Then::leftWhileAway) {
            r.d.order(r.s, end(a(2), FileEnd::drop));
        } else {
            r.next(500);
            r.mark = r.d.order(r.s, start(a(2, 2)));
            r.run(500, 560);
            if (then == Then::counted) {
                r.d.order(r.s, best(a(2, 2), 87));
                // On the disk at once, for every file that has pictures of this attempt.
                CHECK(r.disk.text(workNoteFile(a(1))).ends_with("verdict 87\n"));
                CHECK(r.disk.text(workNoteFile(a(2, 2))).ends_with("verdict 87\n"));
            }
            r.d.order(r.s, end(a(2, 2), then == Then::counted ? FileEnd::keep : FileEnd::drop));
            r.over(4 * kSecond);
        }
        if (then == Then::counted) {
            CHECK(r.names() == "Test 87% 20261222-153001.mp4, Test 87% 20261222-153002 part 2.mp4");
            CHECK(r.pictures(a(1)) == range(0, 75));
            CHECK(!r.has(workNoteFile(a(2))));
        } else {
            CHECK(r.saved.empty());
            CHECK(r.disk.files.empty());
        }
        CHECK(r.lost.empty());
        CHECK(r.d.idle());
    }
}

TEST_CASE("a recording by hand without a file of its own keeps the running file") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, h(2)));
    r.run(70, 75);
    r.d.order(r.s, end(h(2), FileEnd::keep));
    r.over(2 * kSecond);
    CHECK(r.names() == "Test 20261222-153001.mp4");
    CHECK(r.pictures(a(1)) == range(0, 75));
    CHECK(r.lost.empty());
    CHECK(r.d.idle());
}

TEST_CASE("the game ends before a file that was kept for another attempt is saved") {
    for (const WorkId guest : {a(2), h(2)}) {
        Rig r;
        r.keys = {0};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 70);
        r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, guest));
        r.run(70, 75);
        if (guest == a(2)) r.d.order(r.s, best(guest, 87));
        r.d.order(r.s, end(guest, FileEnd::keep));
        r.over(2 * kSecond);
        REQUIRE(r.saved.size() == 1);
        const Rig next(r.disk.copy());
        REQUIRE(next.leftovers.size() == 1);
        REQUIRE(next.leftovers[0].size() == 1);
        CHECK(next.leftovers[0][0].name == r.saved[0].name);
        CHECK(next.leftovers[0][0].care == Care::finish);
    }
}

TEST_CASE("a note that cannot say that its video is kept for another attempt is removed, and the next start saves the video") {
    for (const Luck luck : {Luck::fails, Luck::refuses}) {
        for (const WorkId guest : {a(2), h(2)}) {
            CAPTURE(static_cast<int>(luck));
            CAPTURE(workVideoFile(guest));
            const LogLines log;
            Rig r;
            r.keys = {0};
            r.open();
            r.mark = r.d.order(r.s, start(a(1)));
            r.run(0, 70);
            r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, guest));
            r.run(70, 75);
            r.disk.before = [&](Step step, const std::string& name) {
                return step == Step::note && name == workNoteFile(a(1)) ? luck : Luck::good;
            };
            if (guest == a(2)) r.d.order(r.s, best(guest, 87));
            r.d.order(r.s, end(guest, FileEnd::keep));
            r.over(2 * kSecond);
            CHECK(r.names() == (guest == a(2) ? "Test 87% 20261222-153001.mp4" : "Test 20261222-153001.mp4"));
            CHECK(r.lost.empty());
            const std::string what = guest == a(2) ? "error files: the verdict of " + workVideoFile(a(1)) + " is not in its note"
                                                   : "error files: the note of " + workVideoFile(a(1)) + " does not say that it is wanted";
            CHECK(std::ranges::contains(log.lines(), what + ": no space left on the device"));
            // The game ends before it is saved.
            const Rig next(r.disk.copy());
            REQUIRE(next.leftovers.size() == 1);
            REQUIRE(next.leftovers[0].size() == 1);
            CHECK(next.leftovers[0][0].name == "GD Record-able 20261222-153001.mp4");
            CHECK(next.has(workVideoFile(a(1))));
        }
    }
}

TEST_CASE("a part that is kept for another attempt does not keep the other parts of its own") {
    for (const WorkId guest : {a(2), h(2)}) {
        CAPTURE(workVideoFile(guest));
        Rig r;
        r.keys = {0};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 300);
        r.d.order(r.s, end(a(1), FileEnd::hold));
        r.over(5 * kSecond);
        r.next(500);
        r.mark = r.d.order(r.s, start(a(1, 2)));
        r.run(500, 560);
        CHECK(r.has(workVideoFile(a(1))));
        r.mark = r.d.order(r.s, cut(a(1, 2), FileEnd::drop, guest));
        // Before a verdict can come, so that part 1 is not saved either when the game ends right after that.
        CHECK(!r.has(workVideoFile(a(1))));
        CHECK(!r.has(workNoteFile(a(1))));
        r.run(560, 565);
        if (guest == a(2)) r.d.order(r.s, best(guest, 3));
        r.d.order(r.s, end(guest, FileEnd::keep));
        r.over(8 * kSecond);
        CHECK(r.names() == (guest == a(2) ? "Test 3% 20261222-153001 part 2.mp4" : "Test 20261222-153001 part 2.mp4"));
        CHECK(r.pictures(a(1, 2)) == range(500, 565));
        CHECK(r.disk.files.size() == 2);
        CHECK(r.lost.empty());
        CHECK(r.d.idle());
        const Rig next(r.disk.copy());
        REQUIRE(next.leftovers.size() == 1);
        REQUIRE(next.leftovers[0].size() == 1);
        CHECK(next.leftovers[0][0].name == r.saved[0].name);
    }
}

TEST_CASE("a best in two parts keeps both of them, also when it has the pictures of the next best") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.d.order(r.s, end(a(1), FileEnd::hold));
    r.over(2 * kSecond);
    r.next(500);
    r.mark = r.d.order(r.s, start(a(1, 2)));
    r.run(500, 560);
    r.d.order(r.s, best(a(1, 2), 5));
    r.mark = r.d.order(r.s, cut(a(1, 2), FileEnd::keep, a(2)));
    r.run(560, 565);
    r.d.order(r.s, best(a(2), 6));
    r.d.order(r.s, end(a(2), FileEnd::keep));
    r.over(4 * kSecond);
    CHECK(r.names() == "Test 6% 20261222-153001.mp4, Test 6% 20261222-153001 part 2.mp4");
    CHECK(r.lost.empty());
    CHECK(r.d.idle());
}

TEST_CASE("the verdict of a guest does not make the attempt wanted whose file it is in") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    r.run(70, 75);  // part 1 of attempt 2 is a guest in file 1
    r.d.order(r.s, end(a(2), FileEnd::hold));
    r.d.end(r.s, 2 * kSecond);  // the encoder never answers, so everything after it has to wait
    r.next(500);
    r.mark = r.d.order(r.s, start(a(2, 2)));
    r.run(500, 560);
    r.mark = r.d.order(r.s, cut(a(2, 2), FileEnd::drop, a(3)));
    r.run(560, 565);  // and attempt 3 is one in part 2 of attempt 2
    r.d.order(r.s, best(a(3), 87));
    r.d.order(r.s, end(a(3), FileEnd::keep));
    r.over(3 * kSecond);
    CHECK(r.saved.empty());
    r.d.tick(5 * kSecond);
    CHECK(r.names() == "Test 87% 20261222-153002 part 2.mp4");
    CHECK(r.disk.files.size() == 2);
    CHECK(r.lost.empty());
    CHECK(r.d.idle());
}

TEST_CASE("without a single picture only a best keeps the running file") {
    for (const bool byHand : {false, true}) {
        CAPTURE(byHand);
        const WorkId empty = byHand ? h(2) : a(2);
        Rig r;
        r.keys = {0, 80};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 70);
        r.d.order(r.s, cut(a(1), FileEnd::drop, empty));  // the encoder was too late for every picture of it
        if (!byHand) r.d.order(r.s, best(empty, 87));
        r.mark = r.d.order(r.s, cut(empty, FileEnd::keep, a(3)));
        r.run(70, 100);
        r.d.order(r.s, end(a(3), FileEnd::drop));
        r.over(2 * kSecond);
        CHECK(r.names() == (byHand ? "" : "Test 87% 20261222-153001.mp4"));
        CHECK(r.disk.files.size() == (byHand ? 0 : 2));
        CHECK(r.lost.empty());
        CHECK(r.d.idle());
    }
}

TEST_CASE("the pictures of an attempt are never in a file of another recording") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(h(1)));
    r.run(0, 10);
    r.d.order(r.s, end(h(1), FileEnd::keep));
    r.d.end(r.s, kSecond);  // its encoder never answers, so everything after it has to wait
    r.next(100);
    r.mark = r.d.order(r.s, start(a(2)));
    r.run(100, 170);
    r.d.order(r.s, end(a(2), FileEnd::drop));
    r.over(2 * kSecond);
    r.next(200);
    r.d.cut(r.s, 0, r.d.order(r.s, start(a(3))), 2 * kSecond);  // its encoder takes the first picture and gives out nothing
    r.d.order(r.s, best(a(3), 87));
    r.d.order(r.s, end(a(3), FileEnd::keep));
    r.over(3 * kSecond);
    r.d.tick(4 * kSecond);
    CHECK(r.names() == "Test 20261222-153001.mp4");
    CHECK(r.lost == std::vector{a(3)});
    CHECK(r.disk.files.size() == 2);
    CHECK(r.d.idle());
}

// Files that cannot be made or written.

namespace {
// Lets every step of this kind on this file fail.
auto failing(Step step, std::string name) {
    return [step, name = std::move(name)](Step now, const std::string& file) {
        return now == step && file == name ? Luck::fails : Luck::good;
    };
}
}  // namespace

TEST_CASE("the file of a best cannot be made: the running file is kept") {
    Rig r;
    r.disk.before = failing(Step::create, workVideoFile(a(2)));
    r.keys = {0, 90};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    r.run(70, 75);
    r.d.order(r.s, best(a(2), 87));
    r.run(75, 100);
    CHECK(r.stops.size() == 1);
    CHECK(r.names() == "Test 87% 20261222-153001.mp4");
    CHECK(r.pictures(a(1)) == range(0, 90));
    r.over(2 * kSecond);
    r.d.order(r.s, end(a(2), FileEnd::keep));
    CHECK(r.saved.size() == 1);
    CHECK(r.lost.empty());
    CHECK(r.disk.files.size() == 2);
    CHECK(r.d.idle());
}

TEST_CASE("a wanted recording is lost when an error leaves nothing of it") {
    for (const Step step : {Step::create, Step::append}) {  // the file cannot be made, or its start cannot be written
        for (const FileEnd before : {FileEnd::keep, FileEnd::drop}) {
            CAPTURE(static_cast<int>(step));
            CAPTURE(static_cast<int>(before));
            Rig r;
            r.disk.before = failing(step, workVideoFile(h(2)));
            r.keys = {0, 60, 70};
            r.open();
            r.mark = r.d.order(r.s, start(a(1)));
            r.run(0, 70);
            if (before == FileEnd::keep) r.d.order(r.s, best(a(1), 5));
            r.mark = r.d.order(r.s, cut(a(1), before, h(2)));
            r.run(70, 80);
            CHECK(r.stops.size() == 1);
            r.over(2 * kSecond);
            CHECK(r.lost.empty());  // nobody has said yet that it is wanted
            r.d.order(r.s, end(h(2), FileEnd::keep));
            CHECK(r.lost == std::vector{h(2)});
            // The file before it has none of its pictures, so that is saved for itself or not at all.
            CHECK(r.names() == (before == FileEnd::keep ? "Test 5% 20261222-153001.mp4" : ""));
            CHECK(r.disk.files.size() == (before == FileEnd::keep ? 2 : 0));
            CHECK(r.d.idle());
        }
    }
}

TEST_CASE("a verdict that comes after the error does not keep a file without a picture of that attempt") {
    Rig r;
    r.disk.before = failing(Step::create, workVideoFile(a(2)));
    r.keys = {0, 60, 100};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    r.run(70, 110);  // nobody wants file 1, so its pictures from 60 on were not written any more
    CHECK(!r.has(workVideoFile(a(1))));
    r.d.order(r.s, best(a(2), 87));
    r.over(2 * kSecond);
    r.d.order(r.s, end(a(2), FileEnd::keep));
    CHECK(r.lost == std::vector{a(2)});
    CHECK(r.saved.empty());
    CHECK(r.disk.files.empty());
    CHECK(r.d.idle());
}

TEST_CASE("an error that comes before the first picture of a wanted recording") {
    enum class Error { beforeTheOrder, afterTheOrder, noSpace };
    for (const Error error : {Error::beforeTheOrder, Error::afterTheOrder, Error::noSpace}) {
        CAPTURE(static_cast<int>(error));
        Rig r;
        r.keys = {0, 60};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 50);
        const auto failInFile1 = [&] {
            r.disk.before = failing(Step::append, workVideoFile(a(1)));
            r.run(50, 70);
            r.disk.before = nullptr;
        };
        if (error == Error::beforeTheOrder) failInFile1();  // the game does not know it yet
        r.d.order(r.s, cut(a(1), FileEnd::drop, h(2)));
        if (error == Error::afterTheOrder) failInFile1();
        if (error == Error::noSpace) {
            r.free = 0;
            r.d.tick(kSecond);
        }
        CHECK(r.stops.size() == 1);
        r.d.order(r.s, end(h(2), FileEnd::keep));
        r.over(2 * kSecond);
        CHECK(r.lost == std::vector{h(2)});
        CHECK(r.saved.empty());
        CHECK(r.disk.files.empty());
        CHECK(r.d.idle());
    }
}

TEST_CASE("an error that only the recorder knows of: lost is what was wanted and has not begun") {
    enum class Begun { no, marked, written };  // whether the encoder's thread has said cut(), and a picture came out
    for (const Begun begun : {Begun::no, Begun::marked, Begun::written}) {
        for (const bool failed : {true, false}) {
            for (const FileEnd how : {FileEnd::keep, FileEnd::drop}) {
                CAPTURE(static_cast<int>(begun));
                CAPTURE(failed);
                CAPTURE(static_cast<int>(how));
                Rig r;
                r.keys = {0};
                r.open();
                const std::uint64_t file = r.d.order(r.s, start(h(1)));
                if (begun == Begun::marked) r.d.cut(r.s, 0, file, 0);
                if (begun == Begun::written) {
                    r.mark = file;
                    r.run(0, 5);
                }
                r.over(kSecond, failed);
                CHECK(r.lost.empty());  // nobody has said yet that it is wanted
                r.d.order(r.s, end(h(1), how));
                const bool lost = how == FileEnd::keep && (begun == Begun::marked || (begun == Begun::no && failed));
                CHECK(r.lost == (lost ? std::vector{h(1)} : std::vector<WorkId>{}));
                CHECK(r.saved.size() == (begun == Begun::written && how == FileEnd::keep ? 1 : 0));
                CHECK(r.stops.empty());  // it knows that already
                CHECK(r.disk.files.size() == 2 * r.saved.size());
                CHECK(r.d.idle());
            }
        }
    }
}

TEST_CASE("an encoder hangs, and the next recording is over before anybody notices") {
    for (const WorkId next : {h(2), a(2)}) {
        const LogLines log;
        Rig r;
        r.keys = {0};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 50);
        r.d.order(r.s, cut(a(1), FileEnd::drop, next));  // its first picture never gets as far as cut()
        if (next == a(2)) r.d.order(r.s, best(a(2), 87));
        r.d.order(r.s, end(next, FileEnd::keep));
        r.d.end(r.s, 2 * kSecond);
        r.d.tick(5 * kSecond);
        CHECK(std::ranges::contains(log.lines(), "warn files: the video encoder did not say that it is done, so its last packets are missing"));
        CHECK(r.lost == std::vector{next});
        CHECK(r.saved.empty());  // file 1 ends before the first picture of the lost one
        CHECK(r.disk.files.empty());
        CHECK(r.d.idle());
    }
}

TEST_CASE("only the sound encoder hangs: a best without a picture of its own keeps the running file") {
    const LogLines log;
    Rig r;
    r.keys = {0};
    r.begin();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));  // the encoder was too late for every picture of it
    r.d.order(r.s, best(a(2), 87));
    r.d.order(r.s, end(a(2), FileEnd::keep));
    r.d.end(r.s, 2 * kSecond);
    r.d.videoEnded(r.s);
    r.d.tick(5 * kSecond - 1);
    CHECK(!r.d.idle());
    r.d.tick(5 * kSecond);
    CHECK(std::ranges::contains(log.lines(), "warn files: the sound encoder did not say that it is done, so its last packets are missing"));
    CHECK(r.lost.empty());
    CHECK(r.names() == "Test 87% 20261222-153001.mp4");
    CHECK(r.disk.files.size() == 2);
    CHECK(r.d.idle());
}

TEST_CASE("an encoder that hangs while it is being opened: the recorder has told that already") {
    Rig r;
    r.s = r.d.nextStream();
    r.d.order(r.s, start(h(1)));
    r.d.end(r.s, 8 * kSecond);
    r.d.order(r.s, end(h(1), FileEnd::keep));
    r.d.tick(11 * kSecond);
    CHECK(r.lost.empty());
    CHECK(r.stops.empty());
    CHECK(r.disk.files.empty());
    CHECK(r.d.idle());
}

TEST_CASE("a part that is lost is no reason for a message when another part is saved") {
    for (const bool ownFile : {true, false}) {  // or part 1 is at the end of the file before it
        CAPTURE(ownFile);
        Rig r;
        r.keys = {0};
        if (ownFile) r.keys.insert(70);
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 70);
        r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
        r.run(70, 75);
        r.d.order(r.s, end(a(2), FileEnd::hold));
        r.over(2 * kSecond);
        r.disk.before = failing(Step::append, workVideoFile(a(2, 2)));
        r.next(500);
        r.mark = r.d.order(r.s, start(a(2, 2)));
        r.d.order(r.s, best(a(2, 2), 87));
        r.run(500, 510);
        CHECK(r.stops.size() == 1);
        r.d.order(r.s, end(a(2, 2), FileEnd::keep));
        CHECK(r.names() == (ownFile ? "Test 87% 20261222-153002.mp4" : "Test 87% 20261222-153001.mp4"));
        CHECK(r.lost.empty());
        CHECK(r.disk.files.size() == 2);
        CHECK(r.d.idle());
    }
}

TEST_CASE("part 1 is lost, and part 2 is over before its first picture") {
    for (const bool counted : {true, false}) {
        CAPTURE(counted);
        Rig r;
        r.keys = {0};
        r.disk.before = failing(Step::append, workVideoFile(a(1)));
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 10);
        r.d.order(r.s, end(a(1), FileEnd::hold));
        r.over(kSecond);
        CHECK(r.lost.empty());
        r.next(500);
        r.d.order(r.s, start(a(1, 2)));
        if (counted) r.d.order(r.s, best(a(1, 2), 87));
        r.d.order(r.s, end(a(1, 2), counted ? FileEnd::keep : FileEnd::drop));
        r.over(3 * kSecond);
        CHECK(r.lost == (counted ? std::vector{a(1, 2)} : std::vector<WorkId>{}));
        // That has nothing to do with the next one, which is over before its first picture.
        r.lost.clear();
        r.next(600);
        r.d.order(r.s, start(h(9)));
        r.d.order(r.s, end(h(9), FileEnd::keep));
        r.over(4 * kSecond);
        CHECK(r.lost.empty());
        CHECK(r.disk.files.empty());
        CHECK(r.d.idle());
    }
}

TEST_CASE("the disk is full in the middle of a file") {
    for (const std::int64_t free : {std::int64_t{499'999'999}, std::int64_t{500'000'000}, std::int64_t{-1}}) {
        CAPTURE(free);
        Rig r;
        int appends = 0;
        r.disk.before = [&](Step step, const std::string&) {
            if (step != Step::append) return Luck::good;
            appends += 1;
            return appends > 5 ? Luck::fails : Luck::good;  // the start and two fragments without sound fit
        };
        r.free = free;
        for (int n = 0; n < 600; n += 60) r.keys.insert(n);
        r.open();
        r.mark = r.d.order(r.s, start(h(1)));
        r.run(0, 300);  // everything after the error is thrown away
        REQUIRE(r.stops.size() == 1);
        CHECK(r.stops[0].first == (free == 499'999'999 ? Problem::spaceRanOut : Problem::cannotWrite));
        CHECK(r.stops[0].second == "no space left on the device");
        r.over(5 * kSecond);
        r.d.order(r.s, end(h(1), FileEnd::keep));
        CHECK(r.names() == "Test 20261222-153001.mp4");
        CHECK(r.lost.empty());
        CHECK(r.d.idle());
        // There was no room for the index either. The saving side adds it later.
        r.disk.before = nullptr;
        Gallery gallery;
        gallery.publish(r.disk, r.saved[0], false);
        REQUIRE(gallery.videos.size() == 1);
        CHECK(gallery.videos[0].seen.pictures == range(0, 120));
        CHECK(r.disk.files.empty());
    }
}

TEST_CASE("a note that cannot be written: no video is made without one") {
    const LogLines log;
    Rig r;
    std::vector<std::string> made;
    r.disk.before = [&](Step step, const std::string& name) {
        if (step == Step::create) made.push_back(name);
        return step == Step::note && name == workNoteFile(a(2)) ? Luck::fails : Luck::good;
    };
    r.keys = {0, 74};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::drop, a(2)));
    CHECK(!r.has(workNoteFile(a(2))));
    r.run(70, 80);
    CHECK(made == Names{workVideoFile(a(1))});
    REQUIRE(r.stops.size() == 1);
    CHECK(r.stops[0].first == Problem::cannotWrite);
    CHECK(std::ranges::contains(log.lines(), "error files: no note for " + workVideoFile(a(2)) + ": no space left on the device"));
    r.over(2 * kSecond);
    r.d.order(r.s, end(a(2), FileEnd::drop));
    CHECK(r.disk.files.empty());
    CHECK(r.d.idle());
}

TEST_CASE("a verdict that cannot be written is in the log, and the video is saved") {
    const LogLines log;
    Rig r;
    int notes = 0;
    r.disk.before = [&](Step step, const std::string&) {
        if (step == Step::note) notes += 1;
        return step == Step::note && notes == 2 ? Luck::fails : Luck::good;
    };
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.d.order(r.s, best(a(1), 87));
    CHECK(std::ranges::contains(log.lines(), "error files: the verdict of " + workVideoFile(a(1)) +
                                                 " is not in its note: no space left on the device"));
    r.d.order(r.s, end(a(1), FileEnd::keep));
    r.over(2 * kSecond);
    CHECK(r.names() == "Test 87% 20261222-153001.mp4");
    // The game ends before it is saved. The next start only knows that it is wanted.
    const Rig next(r.disk.copy());
    REQUIRE(next.leftovers.size() == 1);
    REQUIRE(next.leftovers[0].size() == 1);
    CHECK(next.leftovers[0][0].name == "GD Record-able 20261222-153001.mp4");
}

// When a recording has to end.

TEST_CASE("limits: free space") {
    Rig r;
    r.keys = {0, 60, 120};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 130);
    r.free = 500'000'000;
    r.d.tick(2 * kSecond);
    r.free = -1;  // not known
    r.d.tick(2 * kSecond);
    CHECK(r.stops.empty());

    // Two fragments are on the disk, ten pictures of 9 bytes are still in memory.
    const auto copy = std::ssize(r.disk.files.at(workVideoFile(a(1)))->bytes) + 90;
    r.free = 500'000'000 + copy - 1;
    r.d.tick(2 * kSecond);
    CHECK(r.stops.empty());
    r.needsCopy = true;
    r.free += 1;
    r.d.tick(2 * kSecond);
    CHECK(r.stops.empty());
    r.free -= 1;
    r.d.tick(2 * kSecond);
    r.d.tick(2 * kSecond);
    REQUIRE(r.stops.size() == 1);
    CHECK(r.stops[0].first == Problem::spaceRanOut);

    // The recording goes on until its end comes, and is saved.
    r.run(130, 140);
    r.d.order(r.s, end(a(1), FileEnd::keep));
    r.over(2 * kSecond);
    CHECK(r.pictures(a(1)) == range(0, 140));
    CHECK(r.stops.size() == 1);
}

TEST_CASE("limits: silence") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.d.tick(20 * kSecond);  // the encoder is still being opened, and that has a limit of its own
    CHECK(r.stops.empty());
    r.run(0, 60);
    r.d.tick(r.time(59) + 5 * kSecond);
    CHECK(r.stops.empty());
    r.d.tick(r.time(59) + 5 * kSecond + 1);
    r.d.tick(r.time(59) + 6 * kSecond);
    REQUIRE(r.stops.size() == 1);
    CHECK(r.stops[0].first == Problem::encoderFailed);
}

TEST_CASE("limits: an encoder that never gives a picture") {
    Rig r;
    r.open();
    r.d.cut(r.s, 0, r.d.order(r.s, start(h(1))), 7 * kSecond);
    r.d.tick(12 * kSecond);
    CHECK(r.stops.empty());
    // The encoder's thread still says where the next recording begins. That is no sign of life from the encoder.
    r.d.cut(r.s, 4 * kSecond, r.d.order(r.s, cut(h(1), FileEnd::keep, h(2))), 11 * kSecond);
    r.d.tick(12 * kSecond + 1);
    REQUIRE(r.stops.size() == 1);
    CHECK(r.stops[0].first == Problem::encoderFailed);
    r.d.end(r.s, 13 * kSecond);
    r.d.order(r.s, end(h(2), FileEnd::keep));
    CHECK(!r.d.idle());
    r.d.tick(16 * kSecond);
    CHECK(r.lost == std::vector{h(1), h(2)});
    CHECK(r.disk.files.empty());
    CHECK(r.d.idle());
}

TEST_CASE("limits: no silence and no lack of space once the recording ends") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(h(1)));
    r.run(0, 60);
    r.d.order(r.s, end(h(1), FileEnd::keep));
    r.d.end(r.s, 10 * kSecond);
    r.d.end(r.s, 12 * kSecond);  // the first one counts
    r.free = 0;
    r.d.tick(13 * kSecond - 1);
    CHECK(r.saved.empty());
    r.d.tick(13 * kSecond);
    CHECK(r.names() == "Test 20261222-153001.mp4");
    CHECK(r.stops.empty());
    CHECK(r.d.idle());
}

TEST_CASE("limits: a slow encoder is waited for after the end, for as long as pictures still come") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(h(1)));
    r.run(0, 60);
    r.d.order(r.s, end(h(1), FileEnd::keep));
    r.d.end(r.s, kSecond);
    Nanos now = kSecond;
    for (int n = 60; n < 63; ++n) {
        now += 2 * kSecond;
        r.d.tick(now - 1);
        r.d.video(r.s, VideoPacket{fakePicture(n, false), r.time(n), false}, now);
    }
    r.d.sound(r.s, Bytes(100));  // the one of the sound does not count
    r.d.tick(now + 3 * kSecond - 1);
    CHECK(r.saved.empty());
    r.d.tick(now + 3 * kSecond);
    CHECK(r.names() == "Test 20261222-153001.mp4");
    CHECK(r.pictures(h(1)) == range(0, 63));
    CHECK(r.stops.empty());
}

// Several recordings at once, and calls that come late.

TEST_CASE("the first encoder is done while the next recording waits for its first picture") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 30);
    r.d.order(r.s, end(a(1), FileEnd::hold));
    const FileThread::Stream before = r.s;
    r.d.end(before, kSecond);
    r.next(100);
    r.mark = r.d.order(r.s, start(a(1, 2)));
    r.d.videoEnded(before);
    r.run(100, 130);
    r.d.order(r.s, best(a(1, 2), 87));
    r.d.order(r.s, end(a(1, 2), FileEnd::keep));
    r.over(2 * kSecond);
    CHECK(r.names() == "Test 87% 20261222-153001.mp4, Test 87% 20261222-153001 part 2.mp4");
    CHECK(r.pictures(a(1, 2)) == range(100, 130));
    CHECK(r.d.idle());
}

TEST_CASE("a second app switch while the first part still waits for its encoder") {
    Rig r;
    r.keys = {0};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 30);
    r.d.order(r.s, end(a(1), FileEnd::hold));
    r.d.end(r.s, kSecond);
    r.next(100);
    r.mark = r.d.order(r.s, start(a(1, 2)));
    r.run(100, 130);
    r.d.order(r.s, end(a(1, 2), FileEnd::hold));
    r.over(2 * kSecond);
    r.next(200);
    r.mark = r.d.order(r.s, start(a(1, 3)));
    r.run(200, 230);
    r.d.order(r.s, best(a(1, 3), 33));
    for (int part = 1; part <= 3; ++part) CHECK(r.disk.text(workNoteFile(a(1, part))).ends_with("verdict 33\n"));
    r.d.order(r.s, end(a(1, 3), FileEnd::keep));
    r.over(3 * kSecond);
    CHECK(r.saved.empty());
    r.d.tick(4 * kSecond);
    CHECK(r.names() == "Test 33% 20261222-153001.mp4, Test 33% 20261222-153001 part 2.mp4, Test 33% 20261222-153001 part 3.mp4");
    CHECK(r.pictures(a(1, 2)) == range(100, 130));
    CHECK(r.d.idle());
}

TEST_CASE("a part on hold gets its fate much later") {
    for (const FileEnd how : {FileEnd::keep, FileEnd::drop}) {
        Rig r;
        r.keys = {0};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 70);
        r.d.order(r.s, end(a(1), FileEnd::hold));
        r.over(2 * kSecond);
        CHECK(r.d.idle());  // nothing more to do until then
        CHECK(r.disk.files.size() == 2);
        if (how == FileEnd::keep) r.d.order(0, best(a(1), 87));
        r.d.order(0, end(a(1), how));
        CHECK(r.names() == (how == FileEnd::keep ? "Test 87% 20261222-153001.mp4" : ""));
        CHECK(r.disk.files.size() == (how == FileEnd::keep ? 2 : 0));
    }
}

TEST_CASE("a part on hold of which nothing is left gets its fate much later") {
    for (const FileEnd how : {FileEnd::keep, FileEnd::drop}) {
        CAPTURE(static_cast<int>(how));
        Rig r;
        r.disk.before = failing(Step::create, workVideoFile(a(1)));
        r.keys = {0};
        r.open();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 10);
        CHECK(r.stops.size() == 1);
        r.d.order(r.s, end(a(1), FileEnd::hold));
        r.over(kSecond);
        CHECK(r.d.idle());
        CHECK(r.lost.empty());  // nobody has said yet that it is wanted
        r.d.order(0, end(a(1), how));
        r.d.order(0, end(a(1), how));  // the player is told once
        CHECK(r.lost == (how == FileEnd::keep ? std::vector{a(1)} : std::vector<WorkId>{}));
        CHECK(r.saved.empty());
        CHECK(r.disk.files.empty());
    }
}

TEST_CASE("whatever comes after the end of a recording changes nothing") {
    Rig r;
    r.keys = {0, 60};
    r.open();
    const std::uint64_t file = r.d.order(r.s, start(h(1)));
    r.mark = file;
    r.run(0, 30);
    r.d.order(r.s, end(h(1), FileEnd::keep));
    r.over(kSecond);
    REQUIRE(r.saved.size() == 1);
    const Bytes video = r.disk.files.at(workVideoFile(h(1)))->bytes;
    r.d.video(r.s, VideoHeader{{1280, 720}, 60, {}, parameterSets()});
    r.run(30, 100);
    r.d.cut(r.s, 2 * kSecond, file, 2 * kSecond);
    r.d.cut(r.s, 2 * kSecond, 99, 2 * kSecond);
    r.d.sound(r.s, SoundHeader{kAac48, 2048});
    r.d.sound(r.s, fakeSound(0));
    r.over(2 * kSecond);
    r.d.order(r.s, best(h(1), 50));
    r.d.order(r.s, end(h(1), FileEnd::drop));
    r.d.order(r.s, end(a(7), FileEnd::keep));
    r.d.tick(100 * kSecond);
    CHECK(r.disk.files.size() == 2);
    CHECK(r.disk.files.at(workVideoFile(h(1)))->bytes == video);
    CHECK(r.disk.text(workNoteFile(h(1))) == noteHead({h(1), "Test"}));
    CHECK(r.saved.size() == 1);
    CHECK(r.lost.empty());
    CHECK(r.stops.empty());
    CHECK(r.d.idle());
}

TEST_CASE("cuts that make no sense are ignored") {
    Rig r;
    r.keys = {0, 60, 70, 120, 180};
    r.open();
    const std::uint64_t file1 = r.d.order(r.s, start(h(1)));
    r.mark = file1;
    r.run(0, 30);
    r.d.cut(r.s, r.time(40), file1, r.time(30));  // it has begun
    r.run(30, 65);
    const std::uint64_t file2 = r.d.order(r.s, start(h(2)));
    const std::uint64_t file3 = r.d.order(r.s, cut(h(1), FileEnd::keep, h(3)));
    r.mark = file3;
    r.run(65, 68);
    r.d.cut(r.s, r.time(75), file3, r.time(68));  // it waits for its key frame already
    r.run(68, 100);
    r.d.cut(r.s, r.time(110), file2, r.time(100));  // file 3 has begun, so this one never will
    const FileThread::Stream other = r.d.nextStream();
    const std::uint64_t file4 = r.d.order(other, start(h(4)));
    r.d.cut(r.s, r.time(170), file4, r.time(100));  // of another recording
    r.run(100, 200);
    for (const WorkId id : {h(2), h(3), h(4)}) r.d.order(r.s, end(id, FileEnd::keep));
    r.over(4 * kSecond);
    r.s = other;
    r.over(4 * kSecond);
    CHECK(r.stops.empty());
    CHECK(r.names() == "Test 20261222-153001.mp4, Test 20261222-153003.mp4");
    CHECK(r.pictures(h(1)) == range(0, 70));
    CHECK(r.pictures(h(3)) == range(70, 200));
    CHECK(r.d.idle());
}

TEST_CASE("a recording is over when both encoders are done and its end has come") {
    enum class Last { sound, video, end };
    for (const Last last : {Last::sound, Last::video, Last::end}) {
        CAPTURE(static_cast<int>(last));
        Rig r;
        r.keys = {0};
        r.begin();
        r.d.sound(r.s, SoundHeader{kAac48, 2048});
        for (int n = 0; n < 20; ++n) r.d.sound(r.s, fakeSound(n));
        r.mark = r.d.order(r.s, start(h(1)));
        r.run(0, 50);
        r.d.order(r.s, end(h(1), FileEnd::keep));
        if (last != Last::end) r.d.end(r.s, kSecond);
        if (last != Last::video) r.d.videoEnded(r.s);
        if (last != Last::sound) r.d.soundEnded(r.s);
        CHECK(r.saved.empty());
        if (last == Last::video) r.run(50, 60);
        if (last == Last::sound) {
            for (int n = 20; n < 30; ++n) r.d.sound(r.s, fakeSound(n));
        }
        r.over(2 * kSecond);
        REQUIRE(r.saved.size() == 1);
        const auto seen = watch(*r.disk.open(workVideoFile(h(1))));
        REQUIRE(seen);
        CHECK(seen->pictures == range(0, last == Last::video ? 60 : 50));
        CHECK(seen->sounds == (last == Last::sound ? 28 : 18));  // without the first two, which lie before the first picture
    }
}

TEST_CASE("a file nobody wants is not finished for a recording that has another stream") {
    Rig r;
    int syncs = 0;
    r.disk.before = [&](Step step, const std::string&) {
        syncs += step == Step::sync ? 1 : 0;
        return Luck::good;
    };
    r.keys = {0, 60};
    r.open();
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 70);
    r.d.order(r.s, end(a(1), FileEnd::drop));
    r.d.order(r.d.nextStream(), start(h(2)));
    r.over(2 * kSecond);
    CHECK(syncs == 1);  // the first second
    CHECK(!r.has(workVideoFile(a(1))));
}

TEST_CASE("when the sound has ended, a cut does not wait for it") {
    Rig r;
    r.keys = {0, 95};
    r.begin();
    r.d.sound(r.s, SoundHeader{kAac48, 2048});
    for (int n = 0; n < 60; ++n) r.d.sound(r.s, fakeSound(n));  // up to 1.24 s
    r.mark = r.d.order(r.s, start(a(1)));
    r.run(0, 90);
    r.mark = r.d.order(r.s, cut(a(1), FileEnd::keep, a(2)));
    r.run(90, 100);
    CHECK(r.saved.empty());  // the old file still needs its sound until picture 95
    r.d.soundEnded(r.s);
    r.run(100, 101);
    CHECK(r.saved.size() == 1);
    CHECK(r.has(workVideoFile(a(2))));
}

TEST_CASE("a video that should have sound and has none is marked, when it is long enough") {
    Rig r;
    r.keys = {0, 60, 120};
    const auto marks = [&] {
        std::string all;
        for (const ReadyVideo& video : r.saved) all += video.silent ? "silent " : "good ";
        return all;
    };
    const auto one = [&](int pictures) {
        r.mark = r.d.order(r.s, start(h(1)));
        r.run(0, pictures);
        r.d.order(r.s, end(h(1), FileEnd::keep));
        r.over(2 * kSecond);
    };
    SUBCASE("a second") {
        r.begin();
        one(60);
        CHECK(marks() == "silent ");
    }
    SUBCASE("shorter than that") {
        r.begin();
        one(59);
        CHECK(marks() == "good ");
    }
    SUBCASE("its sound encoder never says that it is done") {
        r.begin();
        r.mark = r.d.order(r.s, start(h(1)));
        r.run(0, 90);
        r.d.order(r.s, end(h(1), FileEnd::keep));
        r.d.end(r.s, 2 * kSecond);
        r.d.videoEnded(r.s);
        r.d.tick(2 * kSecond + FileThread::kEncoderDeadline);
        CHECK(marks() == "silent ");
    }
    SUBCASE("ordered without sound") {
        r.s = r.d.nextStream(false);
        r.d.video(r.s, VideoHeader{{1280, 720}, 60, {}, parameterSets()});
        one(90);
        CHECK(marks() == "good ");
    }
    SUBCASE("a single packet is some sound, and the file after it has none") {
        r.begin();
        r.d.sound(r.s, SoundHeader{kAac48, 0});
        r.d.sound(r.s, fakeSound(0));
        r.d.soundEnded(r.s);
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 60);
        r.mark = r.d.order(r.s, cut(a(1), FileEnd::keep, a(2)));
        r.run(60, 120);
        r.d.order(r.s, end(a(2), FileEnd::keep));
        r.over(3 * kSecond);
        CHECK(marks() == "good silent ");
    }
    SUBCASE("a part on hold keeps its mark until its fate is known") {
        r.begin();
        r.mark = r.d.order(r.s, start(a(1)));
        r.run(0, 60);
        r.d.order(r.s, end(a(1), FileEnd::hold));
        r.over(2 * kSecond);
        CHECK(r.d.idle());
        SUBCASE("dropped") {
            r.d.order(r.s, end(a(1), FileEnd::drop));
            CHECK(marks() == "");
        }
        SUBCASE("kept alone") {
            r.d.order(r.s, end(a(1), FileEnd::keep));
            CHECK(marks() == "silent ");
        }
        SUBCASE("kept with a part that has its sound") {
            r.next(500);
            r.d.sound(r.s, SoundHeader{kAac48, 0});
            r.mark = r.d.order(r.s, start(a(1, 2)));
            r.run(500, 530);
            r.d.order(r.s, end(a(1, 2), FileEnd::keep));
            r.over(4 * kSecond);
            CHECK(marks() == "silent good ");
        }
    }
}

// What earlier runs have left behind.

TEST_CASE("leftovers are handed on once, also when there are none") {
    const Rig none;
    REQUIRE(none.leftovers.size() == 1);
    CHECK(none.leftovers[0].empty());

    Rig before;
    before.keys = {0};
    before.open();
    before.mark = before.d.order(before.s, start(h(1)));
    before.run(0, 100);  // a second and a half is on the disk when the game ends
    const Rig after(before.disk.copy());
    REQUIRE(after.leftovers.size() == 1);
    REQUIRE(after.leftovers[0].size() == 1);
    CHECK(after.leftovers[0][0].name == "Test 20261222-153001.mp4");
    CHECK(after.saved.empty());
    CHECK(after.d.idle());
}

TEST_CASE("a folder that cannot be read is in the log") {
    const LogLines log;
    auto folder = std::make_unique<MemoryFolder>();
    folder->before = failing(Step::list, "");
    const Rig r(std::move(folder));
    REQUIRE(r.leftovers.size() == 1);
    CHECK(r.leftovers[0].empty());
    CHECK(std::ranges::contains(log.lines(), "error files: the working folder cannot be read: the folder cannot be read"));
}

// A short game with everything in it, with an error or the end of the game at every single step on the disk.

namespace {

// Hands the judge's orders to the desk and follows the rules of the recorder: when the desk says stop, the recording ends.
struct Story {
    struct Asked {
        WorkId id{};
        bool wanted = false;          // recorded by hand, or the game has counted it
        bool sure = false;            // and that is on the disk, for the file that has its pictures
        std::vector<int> pictures{};  // that the encoder got before the game ended
    };
    Rig& r;
    AttemptJudge judge;
    std::vector<Asked> asked;
    bool running = false;
    int next = 0;  // the number of the next picture
    int streams = 0;
    std::size_t stopped = 0;  // so many stops were answered

    explicit Story(Rig& rig) : r(rig) {}

    void carryOut(const FileOrder& order) {
        if (order.empty()) return;
        if (order.start && !running) {
            r.next(next);
            running = true;
            streams += 1;
        }
        const std::uint64_t file = r.d.order(r.s, order);
        if (order.mark) asked.back().wanted = true;
        if (order.start) {
            asked.push_back({.id = order.start->id, .wanted = order.start->id.mode == Mode::byHand});
            r.mark = file;
        } else if (order.end) {
            stop();
        }
    }
    void frames(int count) {
        for (; running && count > 0; count -= 1) {
            if (!r.disk.dead) asked.back().pictures.push_back(next);
            r.picture(next);
            next += 1;
            if (r.stops.size() == stopped) continue;
            stopped = r.stops.size();
            stop();
            carryOut(judge.stopAll());
        }
    }
    void stop() {
        if (running) r.over(Rig::time(next - r.first));
        running = false;
        r.mark = 0;
    }
    // By now it is on the disk which attempts are wanted, unless the game has ended.
    void sure() {
        for (Asked& attempt : asked) attempt.sure |= attempt.wanted && !r.disk.dead;
    }
};

void play(Story& s) {
    const RunFlags normal;
    s.r.keys = {60, 74, 131, 201, 300};  // and the first one of every run of the encoders
    s.carryOut(s.judge.setEnabled(true));
    s.carryOut(s.judge.enter({"Test", false}, normal, at(1)));  // attempt 1 is dropped
    s.frames(70);
    s.carryOut(s.judge.reset(true, normal, at(2)));  // 2 has a key frame and counts
    s.frames(40);
    s.carryOut(s.judge.died(0, 40, normal));
    s.sure();
    s.frames(10);
    s.carryOut(s.judge.reset(true, normal, at(3)));  // 3 counts without a key frame. It is in the file of 2
    s.frames(5);
    s.carryOut(s.judge.died(40, 50, normal));
    s.frames(5);
    s.carryOut(s.judge.reset(true, normal, at(4)));  // 4 is dropped
    s.frames(2);
    s.sure();
    s.frames(58);
    s.carryOut(s.judge.reset(true, normal, at(5)));  // 5 counts without a key frame. It is in the file of 4
    s.frames(5);
    s.carryOut(s.judge.died(50, 55, normal));
    s.frames(5);
    s.carryOut(s.judge.reset(true, normal, at(6)));  // 6 is split by the app switch
    s.frames(2);
    s.sure();
    s.frames(38);
    s.carryOut(s.judge.background());
    s.carryOut(s.judge.foreground());
    s.frames(50);
    s.carryOut(s.judge.died(55, 60, normal));
    s.sure();
    s.frames(10);
    s.carryOut(s.judge.startByHand(at(30), "Test"));
    s.sure();
    s.frames(100);
    s.carryOut(s.judge.stopByHand());
    s.carryOut(s.judge.enter({"Test", false}, normal, at(7)));  // 7 is dropped
    s.frames(30);
    s.carryOut(s.judge.leave());
}

// Whether one of the videos shows a picture that belongs to this attempt.
bool shows(const Gallery::Saved& video, const Story::Asked& attempt) {
    return std::ranges::any_of(attempt.pictures, [&](int n) { return std::ranges::contains(video.seen.pictures, n); });
}

// What always holds when everything is over, whatever happened.
void checkGallery(const Gallery& gallery, const Story& story) {
    CHECK(gallery.wrong == std::vector<std::string>{});
    std::set<std::string> names;
    for (const Gallery::Saved& video : gallery.videos) {
        CAPTURE(video.name);
        CHECK(names.insert(video.name).second);
        CHECK(video.seen.startsWithKey);
        CHECK(video.seen.pictures == range(video.seen.pictures.front(), video.seen.pictures.back() + 1));
        // It is wanted, or it has the pictures of one that is wanted and has no video of its own.
        const auto wantsIt = [&](const Story::Asked& attempt) {
            if (!attempt.wanted) return false;
            return sameRecording(attempt.id, video.id) || (!gallery.find(attempt.id) && shows(video, attempt));
        };
        CHECK(std::ranges::any_of(story.asked, wantsIt));
    }
}

}  // namespace

TEST_CASE("a short game with everything in it") {
    Gallery gallery;
    Rig r(std::make_unique<MemoryFolder>(), &gallery);
    Story story{r};
    play(story);
    checkGallery(gallery, story);
    CHECK(r.names() ==
          "Test 50% 20261222-153002.mp4, Test 55% 20261222-153004.mp4, Test 60% 20261222-153006.mp4, "
          "Test 60% 20261222-153006 part 2.mp4, Test 20261222-153030.mp4");
    REQUIRE(gallery.videos.size() == 5);
    CHECK(gallery.videos[0].seen.pictures == range(74, 131));
    CHECK(gallery.videos[1].seen.pictures == range(131, 201));
    CHECK(gallery.videos[2].seen.pictures == range(201, 240));
    CHECK(gallery.videos[3].seen.pictures == range(240, 300));
    CHECK(gallery.videos[4].seen.pictures == range(300, 400));
    CHECK(r.lost.empty());
    CHECK(r.stops.empty());
    CHECK(r.disk.files.empty());
    CHECK(r.d.idle());
}

TEST_CASE("an error at any step on the disk loses nothing without a word") {
    enum class Errors { one, fromHereOn };
    for (const Errors errors : {Errors::one, Errors::fromHereOn}) {
        for (int bad = 1, steps = bad; bad <= steps; ++bad) {
            CAPTURE(static_cast<int>(errors));
            CAPTURE(bad);
            Gallery gallery;
            auto folder = std::make_unique<MemoryFolder>();
            steps = 0;
            folder->before = [&](Step step, const std::string&) {
                steps += 1;
                if (errors == Errors::one) return steps == bad ? Luck::fails : Luck::good;
                // As on a full disk: files can still be cut off and removed.
                const bool needsRoom = step != Step::list && step != Step::remove && step != Step::truncate;
                return steps >= bad && needsRoom ? Luck::fails : Luck::good;
            };
            Rig r(std::move(folder), &gallery);
            Story story{r};
            play(story);
            CHECK(r.d.idle());
            CHECK(std::ssize(r.stops) <= story.streams);

            const Rig later(r.disk.copy(), &gallery);  // the next start, with free space
            CHECK(later.disk.files.empty());
            checkGallery(gallery, story);
            for (const Story::Asked& attempt : story.asked) {
                CAPTURE(workVideoFile(attempt.id));
                const bool lost = std::ranges::contains(r.lost, attempt.id);
                const bool saved = std::ranges::any_of(gallery.videos, [&](const Gallery::Saved& video) {
                    return sameRecording(video.id, attempt.id) || shows(video, attempt);
                });
                if (attempt.wanted) CHECK(saved != lost);
                else CHECK(!lost);
            }
        }
    }
}

TEST_CASE("the game ends at any step on the disk: the next start saves what counted, and nothing else") {
    for (int last = 0, all = 1; last <= all; ++last) {  // 0: it does not end. That counts the steps
        CAPTURE(last);
        Gallery gallery;
        auto folder = std::make_unique<MemoryFolder>();
        int steps = 0;
        folder->before = [&](Step, const std::string&) {
            steps += 1;
            return steps == last ? Luck::dies : Luck::good;
        };
        Rig r(std::move(folder), &gallery);
        Story story{r};
        play(story);
        if (last == 0) all = steps;
        CHECK(r.disk.dead == (last != 0));

        auto left = r.disk.copy();
        // How many pictures of each video have safely reached the disk.
        std::map<std::string, int> onDisk;
        for (const auto& [name, content] : left->files) {
            if (const auto file = readWorkName(name); !file->note) onDisk[name] = scanMp4(*left->open(name))->pictures;
        }
        const Rig later(std::move(left), &gallery);
        CHECK(later.disk.files.empty());
        CHECK(later.d.idle());
        checkGallery(gallery, story);
        for (const Story::Asked& attempt : story.asked) {
            CAPTURE(workVideoFile(attempt.id));
            if (!attempt.sure || attempt.pictures.empty()) continue;
            if (attempt.id.started == at(3) || attempt.id.started == at(5)) {  // they never get a file
                CHECK(std::ranges::any_of(gallery.videos, [&](const Gallery::Saved& video) { return shows(video, attempt); }));
                continue;
            }
            const Gallery::Saved* video = gallery.find(attempt.id);
            const auto file = onDisk.find(workVideoFile(attempt.id));
            if (file != onDisk.end() && file->second > 0) {
                REQUIRE(video);
                CHECK(std::ssize(video->seen.pictures) == file->second);
            }
            // Only the last fragment can be missing. It has at most a second and a half, and is written when the next picture comes.
            CHECK(attempt.pictures.back() - (video ? video->seen.pictures.back() : attempt.pictures.front() - 1) <= 91);
        }
    }
}

TEST_CASE("200 attempts of half a second leave nothing behind, and one that is not wanted costs little") {
    constexpr int kPictures = 30;
    Gallery gallery;
    Rig r(std::make_unique<MemoryFolder>(), &gallery);
    std::map<Step, int> steps;
    std::size_t mostFiles = 0;
    r.disk.before = [&](Step step, const std::string&) {
        steps[step] += 1;
        mostFiles = std::max(mostFiles, r.disk.files.size());
        return Luck::good;
    };
    for (int n = 0; n < 200; ++n) r.keys.insert(n * kPictures);
    r.begin();
    r.d.sound(r.s, SoundHeader{kAac48, 2048});

    int sounds = 0;
    std::size_t memory = 0;
    r.mark = r.d.order(r.s, start(a(1)));
    for (int number = 1; number <= 200; ++number) {
        for (int n = (number - 1) * kPictures; n < number * kPictures; ++n) {
            for (; aacPacketTime(sounds, 2048, 48000) < r.time(n); ++sounds) r.d.sound(r.s, fakeSound(sounds));
            r.picture(n);
        }
        const bool counted = number % 20 == 0;
        if (counted) r.d.order(r.s, best(a(number), number / 20));
        r.mark = r.d.order(r.s, cut(a(number), counted ? FileEnd::keep : FileEnd::drop, a(number + 1)));
        if (number == 20) memory = mallinfo2().uordblks;
    }
    // The address checker has a memory of its own, for which these numbers are 0.
    CHECK(mallinfo2().uordblks < memory + 100'000);
    r.d.order(r.s, end(a(201), FileEnd::drop));
    r.over(100 * kSecond);

    CHECK(gallery.videos.size() == 10);
    CHECK(gallery.wrong.empty());
    CHECK(r.disk.files.empty());
    CHECK(r.d.idle());
    CHECK(mostFiles <= 4);  // two videos and their notes
    // A video that is not wanted is made, gets its start, and is removed. Only its note is waited for.
    CHECK(steps[Step::create] == 200);
    CHECK(steps[Step::sync] == 10 * 3);
    CHECK(steps[Step::append] == 200 + 10 * 4);
    CHECK(steps[Step::note] == 201 + 10);
}
