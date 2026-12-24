// FileThread with real threads and the real clock. Its rules are tested in file_desk_test.
#include "core/file_thread.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <new>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/segments.hpp"
#include "support/fake_media.hpp"
#include "support/freeze.hpp"
#include "support/log_lines.hpp"
#include "support/memory_folder.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

constexpr LocalTime kClock{2026, 12, 22, 15, 30, 12};
WorkId a(int number) { return {kClock, Mode::automatic, number, 1}; }
WorkId h(int number) { return {kClock, Mode::byHand, number, 1}; }
FileOrder start(WorkId id) { return {.start = FileStart{id, "Test"}}; }
FileOrder end(WorkId id, FileEnd how) { return {.end = FileOrder::End{id, how}}; }

Nanos time(int pictures) { return pictures * kSecond / 60; }
VideoPacket picture(int n, bool key) { return {fakePicture(n, key), time(n), key}; }
std::vector<int> range(int from, int to) {
    std::vector<int> numbers(static_cast<std::size_t>(to - from));
    std::iota(numbers.begin(), numbers.end(), from);
    return numbers;
}
void sleepFor(Nanos time) { std::this_thread::sleep_for(std::chrono::nanoseconds(time)); }
// Gives up after ten seconds, so that a mistake ends in a failed check.
bool waitUntil(auto&& condition) {
    for (const Nanos until = steadyNow() + 10 * kSecond; steadyNow() < until; sleepFor(kMillisecond / 10)) {
        if (condition()) return true;
    }
    return false;
}

// The thread with a folder in memory, which only the file thread touches. A test looks at it when finish() has said that nothing
// more is going on.
struct Rig {
    MemoryFolder disk;
    Gallery gallery;
    std::vector<WorkId> lost;
    int leftovers = 0;
    std::atomic<std::int64_t> free = 5'000'000'000;
    std::atomic<int> stops = 0;
    std::atomic<Problem> problem = Problem::none;
    std::function<void(FileThread::Stream)> atStop;  // to be set before the recording begins
    std::optional<FileThread> files;

    explicit Rig(std::function<Luck(Step, const std::string&)> before = nullptr) {
        disk.before = std::move(before);
        files.emplace(FileThread::Outside{
            .disk = &disk,
            .create = [this](const std::string& name) { return disk.create(name); },
            .freeSpace = [this] { return free.load(); },
            .needsCopyToSave = [] { return false; },
            .leftovers = [this](std::vector<ReadyVideo>) { leftovers += 1; },
            .save = [this](const ReadyVideo& video) { gallery.publish(disk, video, false); },
            .lost = [this](const WorkId& id) { lost.push_back(id); },
            .stop =
                [this](FileThread::Stream stream, Problem why, const std::string&) {
                    problem = why;
                    stops += 1;
                    if (atStop) atStop(stream);
                },
        });
    }

    // A recording without sound that has begun, but no pictures yet.
    FileThread::Stream begin(WorkId id) {
        const FileThread::Stream stream = files->begin();
        const std::uint64_t file = files->order(stream, start(id));
        files->video(stream, VideoHeader{{1280, 720}, 60, {}, parameterSets()});
        files->noSound(stream);
        files->cut(stream, 0, file);
        return stream;
    }
    void pictures(FileThread::Stream stream, int from, int to) {
        for (int n = from; n < to; ++n) CHECK(files->video(stream, picture(n, n % 60 == 0)));
    }
    void over(FileThread::Stream stream) {
        files->end(stream);
        files->videoEnded(stream);
        files->soundEnded(stream);
    }
    // Nothing is left when everything is over.
    void checkClean() {
        CHECK(disk.files.empty());
        CHECK(gallery.wrong == std::vector<std::string>{});
        CHECK(leftovers == 1);
    }
};

// Holds the file thread up at one step on the disk until the test opens it.
struct Gate {
    std::atomic<bool> reached = false, open = false;
    Luck hold() {
        reached = true;
        CHECK(waitUntil([&] { return open.load(); }));
        return Luck::good;
    }
};

// One run of the encoders: a thread for the pictures and one for the sound, much faster than in a game.
class Encoders {
public:
    Encoders(FileThread& files, FileThread::Stream of, std::uint64_t file, int firstPicture)
        : stream(of),
          files_(files),
          first_(firstPicture),
          file_(file),
          pictures_([this] { feedPictures(); }),
          sound_([this] { feedSound(); }) {}
    ~Encoders() { ending_ = true; }  // after a failed check

    const FileThread::Stream stream;

    // The game's thread.
    void next(std::uint64_t file) { file_ = file; }
    bool taken() const { return file_ == 0; }
    int count() const { return count_; }
    void end() { ending_ = true; }
    void join() {
        pictures_.join();
        sound_.join();
    }
    std::vector<std::pair<std::uint64_t, int>> cuts;  // the first picture of every file. To be read after join()

private:
    void feedPictures() {
        files_.video(stream, VideoHeader{{1280, 720}, 60, {}, parameterSets()});
        for (int n = 0; !ending_; ++n) {
            const std::uint64_t file = file_.exchange(0);
            if (file != 0) {
                files_.cut(stream, time(n), file);
                cuts.push_back({file, first_ + n});
            }
            const bool key = file != 0 || n % 60 == 0;
            files_.video(stream, VideoPacket{fakePicture(first_ + n, key), time(n), key});
            count_ = n + 1;
            if (n % 8 == 0) sleepFor(kMillisecond / 5);
            // After five seconds of pictures without sound the files would go on without it.
            while (time(n) > soundUntil_ + kSecond) std::this_thread::yield();
        }
        files_.end(stream);
        files_.videoEnded(stream);
        done_ = true;
    }
    void feedSound() {
        files_.sound(stream, SoundHeader{kAac48, 2048});
        for (int n = 0; !done_ || soundUntil_ < time(count_);) {
            if (soundUntil_ < time(count_)) {
                files_.sound(stream, fakeSound(n));
                n += 1;
                soundUntil_ = aacPacketTime(n, 2048, 48000);
            } else {
                std::this_thread::yield();
            }
        }
        files_.soundEnded(stream);
    }

    FileThread& files_;
    const int first_;
    std::atomic<std::uint64_t> file_;  // begins with the next picture. 0 when that has been taken
    std::atomic<int> count_ = 0;
    std::atomic<Nanos> soundUntil_ = 0;
    std::atomic<bool> ending_ = false, done_ = false;
    std::jthread pictures_, sound_;
};

}  // namespace

TEST_CASE("two threads feed packets while a third one gives orders: every wanted file is saved") {
    Rig rig;
    struct Asked {
        WorkId id{};
        std::uint64_t file = 0;
        bool wanted = false;
    };
    std::vector<Asked> asked;
    std::vector<std::unique_ptr<Encoders>> runs;
    int number = 0;
    for (int run = 0; run < 5; ++run) {  // the next one begins while the last packets of this one are still on their way
        const FileThread::Stream stream = rig.files->begin();
        std::uint64_t file = rig.files->order(stream, start(a(++number)));
        asked.push_back({a(number), file});
        runs.push_back(std::make_unique<Encoders>(*rig.files, stream, file, run * 1'000'000));
        Encoders& encoders = *runs.back();
        for (int attempt = 0; attempt < 20; ++attempt) {
            REQUIRE(waitUntil([&] { return encoders.taken(); }));
            const int until = encoders.count() + 1 + 17 * attempt % 100;
            REQUIRE(waitUntil([&] { return encoders.count() >= until; }));
            asked.back().wanted = attempt % 3 == 0;
            if (asked.back().wanted) rig.files->order(stream, {.mark = FileOrder::Mark{a(number), {number}}});
            FileOrder order = end(a(number), asked.back().wanted ? FileEnd::keep : FileEnd::drop);
            if (attempt < 19) {
                order.start = FileStart{a(++number), "Test"};
                file = rig.files->order(stream, order);
                CHECK(file > asked.back().file);
                asked.push_back({a(number), file});
                encoders.next(file);
            } else {
                CHECK(rig.files->order(stream, order) == 0);
            }
        }
        encoders.end();
    }
    for (const auto& run : runs) run->join();
    REQUIRE(rig.files->finish(20 * kSecond));

    std::vector<std::pair<std::uint64_t, int>> cuts;
    for (const auto& run : runs) cuts.insert(cuts.end(), run->cuts.begin(), run->cuts.end());
    REQUIRE(cuts.size() == asked.size());
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const Gallery::Saved* const video = rig.gallery.find(asked[i].id);
        CHECK((video != nullptr) == asked[i].wanted);
        CHECK(cuts[i].first == asked[i].file);
        if (!video) continue;
        const std::vector<int>& shown = video->seen.pictures;
        CHECK(video->name == "Test " + std::to_string(asked[i].id.number) + "% 20261222-153012.mp4");
        CHECK(video->seen.sounds > 0);
        CHECK(shown.front() == cuts[i].second);
        CHECK(shown == range(shown.front(), shown.back() + 1));
        const bool lastOfRun = i + 1 == cuts.size() || cuts[i + 1].second / 1'000'000 != shown.front() / 1'000'000;
        if (!lastOfRun) CHECK(shown.back() + 1 == cuts[i + 1].second);
    }
    CHECK(rig.lost.empty());
    CHECK(rig.stops == 0);
    rig.checkClean();
}

TEST_CASE("finish() says when it is not in time") {
    Gate gate;
    Rig rig([&](Step step, const std::string&) { return step == Step::create ? gate.hold() : Luck::good; });
    CHECK(rig.files->finish(10 * kSecond));  // nothing has happened yet
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 70);
    rig.files->order(stream, end(h(1), FileEnd::keep));
    rig.over(stream);
    CHECK(!rig.files->finish(0));
    CHECK(!rig.files->finish(50 * kMillisecond));
    gate.open = true;
    CHECK(rig.files->finish(10 * kSecond));
    REQUIRE(rig.gallery.videos.size() == 1);
    CHECK(rig.gallery.videos[0].seen.pictures == range(0, 70));
    rig.checkClean();
}

TEST_CASE("finish() does not call it done while a recording is running") {
    Rig rig;
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 70);
    CHECK(!rig.files->finish(20 * kMillisecond));
    rig.files->order(stream, end(h(1), FileEnd::keep));
    CHECK(!rig.files->finish(20 * kMillisecond));  // its last packets are still missing
    rig.over(stream);
    CHECK(rig.files->finish(10 * kSecond));
    CHECK(rig.gallery.videos.size() == 1);
}

TEST_CASE("finish() waits for the last order as well, when there was nothing else to do") {
    Gate gate;
    Rig rig([&](Step step, const std::string&) { return step == Step::remove ? gate.hold() : Luck::good; });
    const FileThread::Stream stream = rig.begin(a(1));
    rig.pictures(stream, 0, 70);
    rig.files->order(stream, end(a(1), FileEnd::hold));
    rig.over(stream);
    REQUIRE(rig.files->finish(10 * kSecond));
    rig.files->order(0, end(a(1), FileEnd::keep));
    REQUIRE(waitUntil([&] { return gate.reached.load(); }));  // the video is being saved
    CHECK(!rig.files->finish(20 * kMillisecond));
    gate.open = true;
    CHECK(rig.files->finish(10 * kSecond));
    CHECK(rig.gallery.videos.size() == 1);
    rig.checkClean();
}

TEST_CASE("more than 32 MiB that wait end the recording, and what came before is saved") {
    const LogLines log;
    Gate gate;
    Rig rig([&](Step step, const std::string&) { return step == Step::create ? gate.hold() : Luck::good; });
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 1);
    // The file thread has that one and is held up, so everything else has to wait.
    REQUIRE(waitUntil([&] { return gate.reached.load(); }));
    rig.pictures(stream, 1, 10);  // 9 bytes each
    constexpr std::size_t kMiB = 1024 * 1024;
    const FileThread::Stream large = rig.files->begin(), third = rig.files->begin();
    for (int n = 0; n < 31; ++n) CHECK(rig.files->sound(large, Bytes(kMiB, 1)));
    CHECK(rig.files->sound(large, Bytes(kMiB - 10 * 9, 1)));
    CHECK(!rig.files->sound(third, Bytes(10, 1)));
    CHECK(rig.files->video(stream, picture(10, false)));  // now it is exactly 32 MiB
    CHECK(!rig.files->video(stream, picture(11, false)));
    CHECK(!rig.files->sound(stream, fakeSound(0)));
    rig.files->order(stream, end(h(1), FileEnd::keep));
    for (const FileThread::Stream each : {stream, large, third}) rig.over(each);
    gate.open = true;
    REQUIRE(rig.files->finish(10 * kSecond));
    REQUIRE(rig.gallery.videos.size() == 1);
    CHECK(rig.gallery.videos[0].seen.pictures == range(0, 11));
    CHECK(std::ranges::count(log.lines(), "error files: more than 32 MiB wait for the disk, so the recording has to end") == 2);

    // There is room again, but not for this recording: its later packets are of no use without the one that is missing.
    CHECK(!rig.files->video(stream, picture(12, true)));
    const FileThread::Stream next = rig.begin(h(2));
    rig.pictures(next, 0, 10);
    rig.files->order(next, end(h(2), FileEnd::keep));
    rig.over(next);
    REQUIRE(rig.files->finish(10 * kSecond));
    CHECK(rig.gallery.videos.size() == 2);
    rig.checkClean();
}

TEST_CASE("orders overtake the packets that wait") {
    Gate gate;
    std::vector<Step> steps;
    Rig rig([&](Step step, const std::string&) {
        steps.push_back(step);
        return step == Step::create ? gate.hold() : Luck::good;
    });
    const FileThread::Stream stream = rig.begin(a(1));
    rig.pictures(stream, 0, 1);
    REQUIRE(waitUntil([&] { return gate.reached.load(); }));
    rig.pictures(stream, 1, 200);
    rig.files->order(stream, {.mark = FileOrder::Mark{a(1), {87}}});
    rig.files->order(stream, end(a(1), FileEnd::keep));
    rig.over(stream);
    gate.open = true;
    REQUIRE(rig.files->finish(10 * kSecond));
    // The note and the start of the file, then the verdict, and only then the first fragment.
    REQUIRE(steps.size() > 5);
    CHECK(std::vector(steps.begin(), steps.begin() + 6) ==
          std::vector{Step::list, Step::note, Step::create, Step::append, Step::note, Step::append});
    REQUIRE(rig.gallery.videos.size() == 1);
    CHECK(rig.gallery.videos[0].name == "Test 87% 20261222-153012.mp4");
    CHECK(rig.gallery.videos[0].seen.pictures == range(0, 200));
}

TEST_CASE("an encoder that never ends is waited for three seconds, a slow disk does not count") {
    Gate gate;
    Rig slow([&](Step step, const std::string&) { return step == Step::sync && !gate.reached ? gate.hold() : Luck::good; });
    const FileThread::Stream held = slow.begin(h(1));
    slow.pictures(held, 0, 60);
    slow.files->order(held, end(h(1), FileEnd::keep));
    slow.files->end(held);
    slow.pictures(held, 60, 100);  // picture 60 writes the first second to the disk, which then takes too long
    slow.files->videoEnded(held);
    REQUIRE(waitUntil([&] { return gate.reached.load(); }));

    // The time counts from the call, not from when the thread gets to it.
    Gate shortly;
    Rig dead([&](Step step, const std::string&) { return step == Step::sync && !shortly.reached ? shortly.hold() : Luck::good; });
    const FileThread::Stream silent = dead.begin(h(1));
    dead.pictures(silent, 0, 90);
    dead.files->order(silent, end(h(1), FileEnd::keep));
    const Nanos ended = steadyNow();
    dead.files->end(silent);
    sleepFor(1500 * kMillisecond);
    shortly.open = true;
    CHECK(dead.files->finish(20 * kSecond));
    const Nanos waited = steadyNow() - ended;
    CHECK(waited >= FileThread::kEncoderDeadline);
    CHECK(waited < FileThread::kEncoderDeadline + kSecond);
    REQUIRE(dead.gallery.videos.size() == 1);
    CHECK(dead.gallery.videos[0].seen.pictures == range(0, 90));

    sleepFor(300 * kMillisecond);
    gate.open = true;
    CHECK(slow.files->finish(10 * kSecond));
    REQUIRE(slow.gallery.videos.size() == 1);
    CHECK(slow.gallery.videos[0].seen.pictures == range(0, 100));
}

TEST_CASE("time in which the process was frozen is not time without a picture") {
    Rig rig;
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 90);
    int all = 150;
    SUBCASE("after the end") {
        rig.files->order(stream, end(h(1), FileEnd::keep));
        rig.files->end(stream);
        { const Freeze freeze(50 * kMillisecond, 4 * kSecond); }
        sleepFor(300 * kMillisecond);  // the file thread has looked by then
        rig.pictures(stream, 90, 150);
        rig.files->videoEnded(stream);
    }
    SUBCASE("while recording") {
        { const Freeze freeze(50 * kMillisecond, 6 * kSecond); }
        sleepFor(300 * kMillisecond);
        CHECK(rig.stops == 0);
        rig.pictures(stream, 90, 150);
        rig.files->order(stream, end(h(1), FileEnd::keep));
        rig.over(stream);
    }
    SUBCASE("but an encoder that never ends is still given up") {
        rig.files->order(stream, end(h(1), FileEnd::keep));
        rig.files->end(stream);
        { const Freeze freeze(50 * kMillisecond, 4 * kSecond); }
        const Nanos thawed = steadyNow();
        CHECK(rig.files->finish(20 * kSecond));
        CHECK(steadyNow() - thawed < FileThread::kEncoderDeadline + kSecond);
        all = 90;
    }
    CHECK(rig.files->finish(10 * kSecond));
    REQUIRE(rig.gallery.videos.size() == 1);
    CHECK(rig.gallery.videos[0].seen.pictures == range(0, all));
    rig.checkClean();
}

TEST_CASE("free space is looked at while a recording runs") {
    Rig rig;
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 70);
    rig.free = 499'999'999;
    CHECK(waitUntil([&] { return rig.stops > 0; }));
    CHECK(rig.problem == Problem::spaceRanOut);
    sleepFor(600 * kMillisecond);
    CHECK(rig.stops == 1);
    rig.files->order(stream, end(h(1), FileEnd::keep));
    rig.over(stream);
    CHECK(rig.files->finish(10 * kSecond));
    CHECK(rig.gallery.videos.size() == 1);
}

TEST_CASE("the file thread may call it as well") {
    Rig rig;
    rig.atStop = [&](FileThread::Stream stream) {
        rig.files->order(stream, end(h(1), FileEnd::keep));
        rig.over(stream);
    };
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 70);
    rig.free = 0;
    CHECK(waitUntil([&] { return rig.stops > 0; }));
    CHECK(rig.files->finish(10 * kSecond));
    REQUIRE(rig.gallery.videos.size() == 1);
    CHECK(rig.gallery.videos[0].seen.pictures == range(0, 70));
    rig.checkClean();
}

TEST_CASE("the file thread always wakes up, for an order and for a packet") {
    Rig rig;
    bool all = true;
    for (int n = 1; n <= 3000 && all; ++n) {
        const FileThread::Stream stream = rig.begin(h(n));
        rig.files->video(stream, picture(0, true));
        rig.files->order(stream, end(h(n), FileEnd::keep));
        rig.over(stream);
        all = rig.files->finish(10 * kSecond);
    }
    CHECK(all);
    CHECK(rig.gallery.videos.size() == 3000);
    rig.checkClean();

    // An order when everything is asleep, for a part that is on hold.
    const FileThread::Stream stream = rig.begin(a(1));
    rig.pictures(stream, 0, 70);
    rig.files->order(stream, end(a(1), FileEnd::hold));
    rig.over(stream);
    REQUIRE(rig.files->finish(10 * kSecond));
    CHECK(rig.gallery.videos.size() == 3000);
    rig.files->order(0, end(a(1), FileEnd::keep));
    CHECK(rig.files->finish(10 * kSecond));
    CHECK(rig.gallery.videos.size() == 3001);

    // Packets do not wait for the next look at the free space, which would come within 250 ms.
    const Nanos begun = steadyNow();
    for (int n = 3001; n <= 3040; ++n) {
        const FileThread::Stream late = rig.begin(h(n));
        rig.files->video(late, picture(0, true));
        rig.files->order(late, end(h(n), FileEnd::drop));
        rig.files->end(late);
        sleepFor(kMillisecond);
        rig.files->videoEnded(late);
        CHECK(rig.files->finish(10 * kSecond));
    }
    CHECK(steadyNow() - begun < 3 * kSecond);
}

TEST_CASE("calls from several threads after the end change nothing") {
    Rig rig;
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 70);
    rig.files->order(stream, end(h(1), FileEnd::keep));
    rig.over(stream);
    REQUIRE(rig.files->finish(10 * kSecond));
    std::vector<std::thread> late;
    for (int i = 0; i < 4; ++i) {
        late.emplace_back([&, i] {
            for (int n = 0; n < 500; ++n) {
                const FileThread::Stream any = i % 2 == 0 ? stream : 1000;  // over, or never begun
                rig.files->video(any, picture(100 + n, n % 60 == 0));
                rig.files->sound(any, fakeSound(n));
                rig.files->cut(any, time(n), 1);
                rig.files->noSound(any);
                rig.over(any);
                rig.files->order(any, end(h(1), FileEnd::drop));
                rig.files->order(any, {.mark = FileOrder::Mark{h(1), {50}}});
            }
        });
    }
    for (std::thread& thread : late) thread.join();
    REQUIRE(rig.files->finish(10 * kSecond));
    REQUIRE(rig.gallery.videos.size() == 1);
    CHECK(rig.gallery.videos[0].name == "Test 20261222-153012.mp4");
    CHECK(rig.gallery.videos[0].seen.pictures == range(0, 70));
    CHECK(rig.stops == 0);
    CHECK(rig.lost.empty());
    rig.checkClean();
}

TEST_CASE("finish() may be called by several threads at once") {
    Rig rig;
    const FileThread::Stream stream = rig.begin(h(1));
    std::atomic<int> done = 0;
    std::vector<std::thread> waiting;
    for (int i = 0; i < 3; ++i) waiting.emplace_back([&] { done += rig.files->finish(10 * kSecond) ? 1 : 0; });
    rig.pictures(stream, 0, 70);
    rig.files->order(stream, end(h(1), FileEnd::keep));
    rig.over(stream);
    for (std::thread& thread : waiting) thread.join();
    CHECK(done == 3);
}

TEST_CASE("it can be destroyed in the middle of a recording") {
    for (int n = 0; n < 100; ++n) {
        Rig rig;
        const FileThread::Stream stream = rig.begin(h(1));
        rig.pictures(stream, 0, n);
        rig.files.reset();
        CHECK(rig.gallery.videos.empty());
    }
}

TEST_CASE("when the file thread fails, the recording ends and the game goes on") {
    for (const bool known : {true, false}) {
        const LogLines log;
        Rig rig([known](Step step, const std::string&) {
            if (step == Step::create && known) throw std::bad_alloc();
            if (step == Step::create) throw 1;
            return Luck::good;
        });
        CHECK_FALSE(rig.files->failed());
        const FileThread::Stream stream = rig.begin(h(1));
        CHECK(waitUntil([&] { return !rig.files->video(stream, picture(0, true)); }));
        CHECK(rig.files->failed());
        rig.files->order(stream, end(h(1), FileEnd::keep));
        rig.over(stream);
        const Nanos begun = steadyNow();
        CHECK(!rig.files->finish(10 * kSecond));
        CHECK(steadyNow() - begun < 5 * kSecond);  // nobody comes any more, so there is nothing to wait for
        const std::string why = known ? "std::bad_alloc" : "nobody knows why";
        CHECK(std::ranges::contains(log.lines(), "error files: the file thread has failed: " + why));
    }
}

TEST_CASE("a finish() that waits already hears at once that the file thread has failed") {
    Gate gate;
    Rig rig([&](Step step, const std::string&) {
        if (step == Step::create) {
            gate.hold();
            throw std::bad_alloc();
        }
        return Luck::good;
    });
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 1);
    REQUIRE(waitUntil([&] { return gate.reached.load(); }));
    const std::jthread later([&] {
        sleepFor(50 * kMillisecond);
        gate.open = true;
    });
    const Nanos begun = steadyNow();
    CHECK(!rig.files->finish(10 * kSecond));
    CHECK(steadyNow() - begun < 5 * kSecond);
}

TEST_CASE("finish() waits for the last line of the log, because the game takes the log away after it") {
    static std::atomic<bool> writing = false, written = false;
    setLogSink([](LogLevel, std::string_view line) {
        if (!line.starts_with("files: all done")) return;
        writing = true;
        sleepFor(50 * kMillisecond);
        written = true;
    });
    Rig rig;
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 1);
    rig.files->order(stream, end(h(1), FileEnd::keep));
    rig.over(stream);
    CHECK(waitUntil([&] { return writing.load(); }));
    CHECK(rig.files->finish(10 * kSecond));
    CHECK(written);
    setLogSink(nullptr);
}

TEST_CASE("the log says how much had to wait and how long the disk took") {
    const LogLines log;
    Gate gate;
    Rig rig([&](Step step, const std::string&) { return step == Step::sync && !gate.reached ? gate.hold() : Luck::good; });
    REQUIRE(rig.files->finish(10 * kSecond));
    CHECK(log.lines().empty());  // nothing has happened yet
    const FileThread::Stream stream = rig.begin(h(1));
    rig.pictures(stream, 0, 61);
    REQUIRE(waitUntil([&] { return gate.reached.load(); }));
    rig.pictures(stream, 61, 71);  // these wait, 9 bytes each
    sleepFor(520 * kMillisecond);
    gate.open = true;
    sleepFor(50 * kMillisecond);  // enough for all of them, so that nothing waits at the end
    rig.files->order(stream, end(h(1), FileEnd::keep));
    rig.over(stream);
    REQUIRE(rig.files->finish(10 * kSecond));
    sleepFor(300 * kMillisecond);  // when there is nothing to do, it sleeps and says nothing
    struct Done {
        int bytes = 0, step = 0;
    };
    const auto done = [&] {
        std::vector<Done> found;
        for (const std::string& line : log.lines()) {
            constexpr const char* kLine = "info files: all done, at most %d bytes had to wait, the longest step took %d ms";
            if (Done one; std::sscanf(line.c_str(), kLine, &one.bytes, &one.step) == 2) found.push_back(one);
        }
        return found;
    };
    REQUIRE(done().size() == 1);
    CHECK(done()[0].bytes >= 90);
    CHECK(done()[0].step >= 520);
    const auto slow = [](const std::string& line) { return line.starts_with("warn files: a step took "); };
    CHECK(std::ranges::count_if(log.lines(), slow) == 1);

    const FileThread::Stream next = rig.begin(h(2));
    rig.pictures(next, 0, 1);
    rig.files->order(next, end(h(2), FileEnd::keep));
    rig.over(next);
    REQUIRE(rig.files->finish(10 * kSecond));
    rig.files->videoEnded(next);  // a call that comes too late is no news
    REQUIRE(rig.files->finish(10 * kSecond));
    REQUIRE(done().size() == 2);
    CHECK(done()[1].bytes == 9);
    CHECK(done()[1].step < done()[0].step);
}
