#include "core/segments.hpp"

#include <doctest/doctest.h>
#include <malloc.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "support/fake_media.hpp"
#include "support/log_lines.hpp"
#include "support/memory_file.hpp"
#include "support/mp4_reader.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

constexpr Nanos kMs = kMillisecond, kSec = kSecond;
Nanos frame(std::int64_t n, int fps = 60) { return n * kSec / fps; }

struct Files : SegmentStore {
    std::vector<SegmentResult> results;
    std::vector<std::shared_ptr<Bytes>> files;
    std::vector<std::shared_ptr<int>> syncs;  // how often each file was synced
    std::vector<std::uint64_t> asked;         // the tags that wanted() was asked about
    std::set<std::uint64_t> unwanted;
    std::int64_t room = std::numeric_limits<std::int64_t>::max();  // for each file
    std::size_t most = std::numeric_limits<std::size_t>::max();    // so many files can be made

    Result<std::unique_ptr<File>> begin(std::uint64_t) override {
        CHECK(results.size() == files.size());  // one at a time
        if (files.size() == most) return std::unexpected("no such folder");
        auto file = std::make_unique<MemoryFile>();
        auto count = std::make_shared<int>(0);
        file->room = room;
        file->before = [count](Op op, std::int64_t, ByteView) { *count += op == Op::sync; };
        files.push_back(file->data);
        syncs.push_back(count);
        return file;
    }
    bool wanted(std::uint64_t tag) override {
        asked.push_back(tag);
        return !unwanted.contains(tag);
    }
    void ended(const SegmentResult& result) override {
        CHECK(files.back().use_count() == 1);  // the file is closed
        results.push_back(result);
    }
};

// What a finished file holds.
struct Content {
    std::vector<int> pictures, sounds;  // their numbers
    std::vector<std::uint32_t> ticks;
    bool operator==(const Content&) const = default;
};
Content content(const Bytes& data) {
    MemoryFile file;
    *file.data = data;
    const auto movie = readFinished(file);
    REQUIRE(movie);
    REQUIRE(movie->video);
    Content c;
    for (const ReadSample& sample : movie->video->samples) {
        c.pictures.push_back(fakeNumber(file, sample.at, true));
        c.ticks.push_back(sample.ticks);
    }
    if (movie->sound) {
        for (const ReadSample& sample : movie->sound->samples) c.sounds.push_back(fakeNumber(file, sample.at, false));
    }
    return c;
}
Bytes repaired(const Bytes& data) {
    MemoryFile file;
    *file.data = data;
    REQUIRE(repairMp4(file));
    return *file.data;
}
Mp4Scan scanned(const Bytes& data) {
    MemoryFile file;
    *file.data = data;
    const auto scan = scanMp4(file);
    REQUIRE(scan);
    return *scan;
}

std::vector<int> range(int from, int to) {
    std::vector<int> numbers(static_cast<std::size_t>(to - from));
    std::iota(numbers.begin(), numbers.end(), from);
    return numbers;
}
std::vector<std::uint32_t> ticks(std::uint32_t first, std::size_t n) {
    std::vector<std::uint32_t> all(n, 1000);
    all[0] = first;
    return all;
}
std::set<int> everySecond(int pictures) {
    std::set<int> keys;
    for (int n = 0; n < pictures; n += 60) keys.insert(n);
    return keys;
}

// Hands pictures and packets over in the order in which they would come out of the encoders.
struct Rig {
    Files store;
    SegmentWriter w;
    std::set<int> keys;
    int delay, rate;
    Nanos firstPicture;  // its time. Other than 0 when picture and sound do not begin together
    int fps;
    Nanos late = 50 * kMs;  // how far the sound comes out behind the pictures
    bool sound = true;
    int nextSound = 0;
    Nanos newest = 0;

    explicit Rig(std::set<int> keyFrames, int soundDelay = 2048, int soundRate = 48000, Nanos first = 0, int pictureRate = 60)
        : w(store), keys(std::move(keyFrames)), delay(soundDelay), rate(soundRate), firstPicture(first), fps(pictureRate) {
        REQUIRE(w.startVideo({{1280, 720}, fps, {}, parameterSets()}));
        REQUIRE(w.startSound({rate == 48000 ? kAac48 : kAac44, delay}));
        w.split(-kSec, 7);
    }
    Status sounds(Nanos until) {
        Status status;
        for (; sound && status && aacPacketTime(nextSound, delay, rate) + late < until; ++nextSound) {
            status = w.addSound(fakeSound(nextSound));
        }
        return status;
    }
    Status picture(int n, Nanos time) {
        newest = time;
        if (Status status = sounds(time); !status) return status;
        return w.addPicture({fakePicture(n, keys.contains(n)), time, false});
    }
    Status run(int from, int to) {
        Status status;
        for (int n = from; n < to && status; ++n) status = picture(n, firstPicture + frame(n, fps));
        return status;
    }
    // Like the recorder: first the rest of the sound, then the end.
    Status stop() {
        late = 0;
        const Status status = sounds(newest + 100 * kMs);
        const Status finished = w.finish();
        CHECK((status || !finished));  // an error does not get lost
        return finished;
    }
    Content file(std::size_t n) { return content(*store.files.at(n)); }
};

}  // namespace

TEST_CASE("when AAC packets play") {
    CHECK(aacPacketTime(0, 2048, 48000) == -42'666'666);
    CHECK(aacPacketTime(1, 2048, 48000) == -21'333'333);
    CHECK(aacPacketTime(2, 2048, 48000) == 0);
    CHECK(aacPacketTime(1, 0, 44100) == 23'219'954);
    CHECK(aacPacketTime(0, 1600, 48000) == -33'333'333);
    CHECK(aacPacketTime(337'502, 2048, 48000) == 7'200 * kSec);
}

TEST_CASE("Android: the first two packets are left out and every picture has the same length") {
    Rig r({0});
    REQUIRE(r.run(0, 60));
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 1);
    CHECK(r.file(0).pictures == range(0, 60));
    CHECK(r.file(0).ticks == ticks(1000, 60));
    CHECK(r.file(0).sounds == range(2, 49));  // the last one starts at 981 ms
    const SegmentResult& result = r.store.results[0];
    CHECK(result.status);
    CHECK(result.tag == 7);
    CHECK(result.start == 0);
    CHECK(result.length == kSec);
    CHECK(result.pictures == 60);
    CHECK(result.sounds == 47);
    CHECK(result.bytes == scanned(*r.store.files[0]).end);
    CHECK(r.w.droppedPictures() == 0);
}

TEST_CASE("other delays") {
    Rig a({0}, 1600);
    REQUIRE(a.run(0, 60));
    REQUIRE(a.stop());
    CHECK(a.file(0).sounds == range(1, 49));
    CHECK(a.file(0).ticks == ticks(1720, 60));  // 576 samples are 12 ms
    Rig b({0}, 0);
    REQUIRE(b.run(0, 60));
    REQUIRE(b.stop());
    CHECK(b.file(0).sounds == range(0, 47));
    CHECK(b.file(0).ticks == ticks(1000, 60));
    Rig c({0}, 2048, 44100, 5 * kMs, 30);
    REQUIRE(c.run(0, 30));
    REQUIRE(c.stop());
    CHECK(c.file(0).sounds.front() == 2);
    CHECK(c.file(0).ticks == ticks(1150, 30));  // 5 ms at 30000 ticks a second
}

TEST_CASE("picture times come back in whole microseconds") {
    // The encoder's clock is 999 ns past a whole microsecond when the recording begins, and it rounds down.
    Rig r({0});
    for (int n = 0; n < 60; ++n) REQUIRE(r.picture(n, (999 + frame(n)) / 1000 * 1000 - 999));
    REQUIRE(r.stop());
    CHECK(r.file(0).sounds.front() == 2);  // and not 1 with a first picture that is 21 ms too long
    CHECK(r.file(0).ticks == ticks(1000, 60));
    Rig more({0}, 2048, 48000, -400'000);  // much more than that is still taken for rounding
    REQUIRE(more.run(0, 60));
    REQUIRE(more.stop());
    CHECK(more.file(0).sounds.front() == 2);
    CHECK(more.file(0).ticks == ticks(1000, 60));
}

TEST_CASE("the encoder's colours and the day are in the file") {
    Files store;
    SegmentWriter w(store);
    const Colour colour{6, 6, 5, true};
    REQUIRE(w.startVideo({{640, 360}, 30, colour, parameterSets()}));
    w.endSound();
    w.split(0, 1);
    REQUIRE(w.addPicture({fakePicture(0, true), 0, false}));
    REQUIRE(w.finish());
    MemoryFile file;
    *file.data = *store.files.at(0);
    const auto movie = readFinished(file);
    REQUIRE(movie);
    CHECK(movie->video->colour == colour);
    CHECK(movie->video->scale == 30'000);
    CHECK(movie->created > 3'880'742'400);  // 2026-12-22, in seconds since 1904
}

TEST_CASE("a cut in the middle") {
    Rig r({0, 60, 95});
    REQUIRE(r.run(0, 90));
    r.w.split(frame(90), 8);
    REQUIRE(r.run(90, 150));
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 2);
    CHECK(r.store.results[0].tag == 7);
    CHECK(r.store.results[1].tag == 8);
    CHECK(r.store.results[1].start == frame(95));
    CHECK(r.store.asked == std::vector<std::uint64_t>{7, 8});
    CHECK(r.file(0).pictures == range(0, 95));
    CHECK(r.file(0).ticks == ticks(1000, 95));
    CHECK(r.file(0).sounds == range(2, 77));
    // Packet 76 starts at 1578.67 ms, 4.67 ms before picture 95. It is in both files.
    CHECK(r.file(1).pictures == range(95, 150));
    CHECK(r.file(1).ticks == ticks(1280, 55));
    CHECK(r.file(1).sounds == range(76, 120));
}

TEST_CASE("a packet that starts exactly at the cut is only in the new file") {
    Rig r({0, 32});  // 32 pictures last as long as 25 packets
    r.w.split(frame(32), 8);
    REQUIRE(r.run(0, 64));
    REQUIRE(r.stop());
    CHECK(r.file(0).sounds == range(2, 27));
    CHECK(r.file(1).sounds == range(27, 52));
    CHECK(r.file(1).ticks == ticks(1000, 32));
}

TEST_CASE("the sound's delay behind the pictures does not change the files") {
    std::vector<Content> first;
    for (Nanos late : {-300 * kMs, 0 * kMs, 200 * kMs, 700 * kMs}) {
        Rig r({0, 60, 95});
        r.late = late;
        REQUIRE(r.run(0, 90));
        r.w.split(frame(90), 8);
        REQUIRE(r.run(90, 150));
        REQUIRE(r.stop());
        const std::vector<Content> now{r.file(0), r.file(1)};
        if (first.empty()) first = now;
        CHECK(now == first);
    }
}

TEST_CASE("the key frame does not come") {
    Rig r({0});
    REQUIRE(r.run(0, 60));
    r.w.split(frame(60), 8);
    REQUIRE(r.run(60, 300));
    // The file goes on, and a second and a half is the most that a fragment takes.
    CHECK(scanned(*r.store.files[0]).fragments == 3);
    CHECK(scanned(*r.store.files[0]).pictures == 270);
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 1);
    CHECK(r.store.results[0].tag == 7);
    CHECK(r.file(0).pictures == range(0, 300));
}

TEST_CASE("a second is on the disk when the next one starts") {
    Rig r({0, 60, 120, 180});
    REQUIRE(r.run(0, 121));
    CHECK(scanned(*r.store.files[0]).fragments == 2);
    CHECK(scanned(*r.store.files[0]).length == 2 * kSec);
    REQUIRE(r.run(121, 180));
    CHECK(scanned(*r.store.files[0]).fragments == 2);  // the third second is still in memory
}

TEST_CASE("the running file's size counts what is still in memory") {
    Rig r({0, 60, 120});
    CHECK(r.w.bytes() == 0);
    REQUIRE(r.run(0, 121));
    const auto onDisk = static_cast<std::int64_t>(r.store.files[0]->size());
    CHECK(r.w.bytes() == onDisk + 9);  // one picture
    REQUIRE(r.run(121, 130));
    CHECK(r.w.bytes() == onDisk + 90);
    REQUIRE(r.stop());
    CHECK(r.w.bytes() == 0);
}

TEST_CASE("key frames close together do not make tiny fragments") {
    Rig r({0, 18, 60, 61, 62, 120});
    REQUIRE(r.run(0, 130));
    CHECK(scanned(*r.store.files[0]).fragments == 2);
    CHECK(scanned(*r.store.files[0]).pictures == 120);
}

TEST_CASE("a second split while the first still waits for sound") {
    Rig r({0, 60, 95, 107});
    r.late = 900 * kMs;
    REQUIRE(r.run(0, 90));
    r.w.split(frame(90), 8);
    REQUIRE(r.run(90, 100));
    CHECK(r.store.results.empty());
    r.w.split(frame(100), 9);
    REQUIRE(r.run(100, 200));
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 3);
    CHECK(r.file(0).pictures == range(0, 95));
    CHECK(r.file(1).pictures == range(95, 107));
    CHECK(r.file(2).pictures == range(107, 200));
    CHECK(r.store.results[1].tag == 8);
    CHECK(r.store.results[2].tag == 9);
}

TEST_CASE("two splits and one key frame: the newest tag wins") {
    Rig r({0, 60, 120});
    REQUIRE(r.run(0, 70));
    r.w.split(frame(70), 8);
    REQUIRE(r.run(70, 100));
    r.w.split(frame(100), 9);
    REQUIRE(r.run(100, 130));
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 2);
    CHECK(r.store.results[0].tag == 7);
    CHECK(r.store.results[0].pictures == 120);
    CHECK(r.store.results[1].tag == 9);
}

TEST_CASE("only half a picture before the cut still belongs to it") {
    for (auto [at, cut] : {std::pair{frame(95), 95}, std::pair{frame(95) + kSec / 120 - 1, 95}, std::pair{frame(95) + kSec / 120 + 1, 120}}) {
        Rig r({0, 60, 95, 120});
        REQUIRE(r.run(0, 90));
        r.w.split(at, 8);
        REQUIRE(r.run(90, 150));
        REQUIRE(r.stop());
        REQUIRE(r.store.results.size() == 2);
        CHECK(r.store.results[0].pictures == cut);
    }
}

TEST_CASE("a file nobody wants is closed without an index and without more syncs") {
    Rig r({0, 60, 120});
    r.store.unwanted = {7};                        // the tag of the first file
    REQUIRE(r.run(0, 110));
    r.w.split(frame(120), 8);
    REQUIRE(r.run(110, 150));
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 2);
    CHECK(r.store.results[0].status.has_value());
    CHECK(scanned(*r.store.files[0]).state == Mp4State::unfinished);
    CHECK(scanned(*r.store.files[1]).state == Mp4State::finished);
}

TEST_CASE("a file nobody wants changes nothing in the next one") {
    std::vector<Content> next;
    for (const std::set<std::uint64_t>& unwanted : {std::set<std::uint64_t>{}, {7}}) {
        Rig r({0, 60, 95});
        r.store.unwanted = unwanted;
        REQUIRE(r.run(0, 90));
        r.w.split(frame(90), 8);
        const int before = *r.store.syncs[0];
        CHECK(before == 1);  // the first second
        REQUIRE(r.run(90, 150));
        REQUIRE(r.stop());
        CHECK(*r.store.syncs[0] == (unwanted.empty() ? before + 3 : before));  // the last fragment, the index, the header
        next.push_back(r.file(1));
    }
    CHECK(next[0] == next[1]);
    CHECK(next[0].sounds == range(76, 120));
}

TEST_CASE("sound that no file needs any more does not pile up in memory") {
    struct NoFile : MemoryFile {
        Status append(ByteView) override { return {}; }
    };
    struct Nowhere : SegmentStore {
        Result<std::unique_ptr<File>> begin(std::uint64_t) override { return std::make_unique<NoFile>(); }
        bool wanted(std::uint64_t) override { return false; }
        void ended(const SegmentResult&) override {}
    };
    // Half an hour of attempts that all end before their first fragment does, and one long attempt.
    for (int length : {40, 2'000'000}) {
        Nowhere store;
        SegmentWriter w(store);
        REQUIRE(w.startVideo({{1280, 720}, 60, {}, parameterSets()}));
        REQUIRE(w.startSound({kAac48, 2048}));
        std::size_t before = 0;
        std::uint64_t tag = 0;
        int sounds = 0;
        for (int n = 0; n < 30 * 60 * 60; ++n) {
            if (n % length == 0) w.split(frame(n), ++tag);
            for (; aacPacketTime(sounds, 2048, 48000) < frame(n); ++sounds) REQUIRE(w.addSound(Bytes(2000, 1)));
            if (n == 600) before = mallinfo2().uordblks;
            REQUIRE(w.addPicture({fakePicture(n, n % length == 0), frame(n), false}));
        }
        // The sound has 169 MB. The address checker has a memory of its own, for which these numbers are 0.
        CHECK(mallinfo2().uordblks < before + 10'000'000);
    }
}

TEST_CASE("the last file is not wanted") {
    Rig r({0, 60});
    r.store.unwanted = {7};
    REQUIRE(r.run(0, 90));
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 1);
    CHECK(r.store.results[0].status);
    CHECK(r.store.results[0].pictures == 60);  // what is in the file, not what was thrown away with it
    CHECK(*r.store.syncs[0] == 1);
}

TEST_CASE("stopping right after a split") {
    Rig a({0, 60, 95});
    REQUIRE(a.run(0, 90));
    a.w.split(frame(90), 8);
    REQUIRE(a.run(90, 94));
    REQUIRE(a.stop());
    REQUIRE(a.store.results.size() == 1);
    CHECK(a.store.results[0].tag == 7);
    CHECK(a.file(0).pictures == range(0, 94));
    Rig b({0, 60, 95});
    REQUIRE(b.run(0, 90));
    b.w.split(frame(90), 8);
    REQUIRE(b.run(90, 96));
    REQUIRE(b.stop());
    REQUIRE(b.store.results.size() == 2);
    CHECK(b.file(1).pictures == range(95, 96));
    CHECK(b.file(1).ticks == ticks(1280, 1));
    CHECK(b.file(1).sounds == range(76, 77));  // the next packet starts when the picture ends
}

TEST_CASE("stopping while a cut waits for sound that does not come") {
    Rig r({0, 60, 95});
    r.late = 900 * kMs;
    REQUIRE(r.run(0, 90));
    r.w.split(frame(90), 8);
    REQUIRE(r.run(90, 100));
    CHECK(r.store.results.empty());
    REQUIRE(r.w.finish());
    REQUIRE(r.store.results.size() == 2);
    CHECK(r.file(0).pictures == range(0, 95));
    CHECK(r.file(1).pictures == range(95, 100));
}

TEST_CASE("one picture") {
    Rig r({0});
    REQUIRE(r.run(0, 1));
    REQUIRE(r.stop());
    CHECK(r.file(0).pictures == range(0, 1));
    CHECK(r.file(0).sounds == range(2, 3));
    CHECK(r.store.results[0].length == 16'666'666);
}

TEST_CASE("no sound") {
    Files store;
    SegmentWriter w(store);
    w.endSound();
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, parameterSets()}));
    w.split(0, 1);
    for (int n = 0; n < 30; ++n) REQUIRE(w.addPicture({fakePicture(n, n == 0), frame(n), false}));
    CHECK(store.files.size() == 1);  // no waiting
    REQUIRE(w.finish());
    CHECK(content(*store.files[0]).sounds.empty());
    CHECK(content(*store.files[0]).pictures == range(0, 30));
}

TEST_CASE("sound of a kind that does not go into the file") {
    Files store;
    SegmentWriter w(store);
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, parameterSets()}));
    const Bytes mono{0x11, 0x88};
    CHECK(!w.startSound({mono, 2048}));
    w.split(0, 1);
    REQUIRE(w.addSound(fakeSound(0)));
    REQUIRE(w.addPicture({fakePicture(0, true), 0, false}));
    CHECK(store.files.size() == 1);  // no waiting
    REQUIRE(w.finish());
    CHECK(content(*store.files[0]).sounds.empty());
}

TEST_CASE("the first file waits five seconds to hear about the sound") {
    Files store;
    SegmentWriter w(store);
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, parameterSets()}));
    w.split(0, 1);
    for (int n = 0; n < 300; ++n) REQUIRE(w.addPicture({fakePicture(n, n % 60 == 0), frame(n), false}));
    CHECK(store.files.empty());
    REQUIRE(w.addPicture({fakePicture(300, true), frame(300), false}));
    CHECK(store.files.size() == 1);
    REQUIRE(w.finish());
    CHECK(content(*store.files[0]).pictures == range(0, 301));
}

TEST_CASE("stopping before anybody knows whether there is sound") {
    Files store;
    SegmentWriter w(store);
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, parameterSets()}));
    w.split(0, 1);
    for (int n = 0; n < 30; ++n) REQUIRE(w.addPicture({fakePicture(n, n == 0), frame(n), false}));
    REQUIRE(w.finish());
    REQUIRE(store.files.size() == 1);
    CHECK(content(*store.files[0]).pictures == range(0, 30));
}

TEST_CASE("sound that is only announced after the first file has begun is in the next one") {
    Files store;
    SegmentWriter w(store);
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, parameterSets()}));
    w.split(0, 1);
    for (int n = 0; n < 330; ++n) REQUIRE(w.addPicture({fakePicture(n, n % 60 == 0), frame(n), false}));
    REQUIRE(store.files.size() == 1);
    REQUIRE(w.startSound({kAac48, 2048}));
    for (int n = 0; n < 200; ++n) REQUIRE(w.addSound(fakeSound(n)));
    w.split(frame(360), 2);
    for (int n = 330; n < 361; ++n) REQUIRE(w.addPicture({fakePicture(n, n % 60 == 0), frame(n), false}));
    CHECK(store.results.size() == 1);  // the old file has no sound to wait for
    for (int n = 200; n < 400; ++n) REQUIRE(w.addSound(fakeSound(n)));
    for (int n = 361; n < 390; ++n) REQUIRE(w.addPicture({fakePicture(n, false), frame(n), false}));
    REQUIRE(w.finish());
    REQUIRE(store.files.size() == 2);
    CHECK(store.results[0].sounds == 0);
    CHECK(content(*store.files[0]).sounds.empty());
    CHECK(content(*store.files[0]).pictures == range(0, 360));
    CHECK(content(*store.files[1]).sounds == range(283, 307));  // 283 starts at 5995 ms, 306 at 6485 ms
}

TEST_CASE("the sound encoder fails in the middle") {
    Rig r({0, 60, 120});
    REQUIRE(r.run(0, 70));
    r.w.endSound();
    r.sound = false;
    r.w.split(frame(100), 8);
    REQUIRE(r.run(70, 121));
    CHECK(r.store.results.size() == 1);  // no waiting
    REQUIRE(r.run(121, 150));
    REQUIRE(r.stop());
    CHECK(r.file(0).sounds.size() > 45);
    CHECK(r.file(1).sounds.empty());
    CHECK(r.file(1).pictures == range(120, 150));
    CHECK(r.file(1).ticks == ticks(1000, 30));
}

TEST_CASE("the sound encoder fails, but what it gave before reaches into the next file") {
    Rig r({0, 60});
    r.late = -500 * kMs;
    REQUIRE(r.run(0, 50));
    r.w.endSound();
    r.sound = false;
    r.w.split(frame(60), 8);
    REQUIRE(r.run(50, 120));
    REQUIRE(r.stop());
    CHECK(r.file(0).sounds == range(2, 49));
    CHECK(r.file(1).sounds == range(48, r.nextSound));
    CHECK(r.nextSound > 60);
    CHECK(r.file(1).ticks == ticks(2120, 60));  // packet 48 starts 18.67 ms before the cut
}

TEST_CASE("sound that is seconds late at the start is not lost") {
    Rig r({0, 60, 120, 180, 240});
    r.late = 3 * kSec;
    REQUIRE(r.run(0, 270));
    CHECK(r.store.files.size() == 1);  // and nothing waits for it
    REQUIRE(r.stop());
    CHECK(r.file(0).sounds == range(2, 213));
    CHECK(r.file(0).pictures == range(0, 270));
}

TEST_CASE("sound that stops without a word holds a cut up for five seconds") {
    Rig r(everySecond(600));
    REQUIRE(r.run(0, 100));
    r.sound = false;
    r.w.split(frame(110), 8);
    REQUIRE(r.run(100, 420));
    CHECK(r.store.results.empty());
    REQUIRE(r.run(420, 421));
    CHECK(r.store.results.size() == 1);
    REQUIRE(r.run(421, 500));
    REQUIRE(r.stop());
    CHECK(r.file(0).pictures == range(0, 120));
    CHECK(r.file(1).pictures == range(120, 500));
    CHECK(r.file(1).sounds.empty());
}

TEST_CASE("sound that starts after the first picture") {
    Rig r({0, 60}, 2048, 48000, -60 * kMs);
    REQUIRE(r.run(0, 90));
    REQUIRE(r.stop());
    CHECK(r.w.droppedPictures() == 60);
    CHECK(r.file(0).pictures == range(60, 90));
}

TEST_CASE("missing pictures and uneven times") {
    Rig a({0});
    for (int n = 0; n < 60; ++n) {
        if (n < 10 || n > 14) REQUIRE(a.picture(n, frame(n) - (n == 15 ? 4 * kMs : 0)));
    }
    REQUIRE(a.stop());
    CHECK(a.file(0).ticks[9] == 6000);
    CHECK(a.store.results[0].length == kSec);
    Rig b({0});
    for (int n = 0; n < 60; ++n) REQUIRE(b.picture(n, frame(n) + (n % 3 == 1 ? 4 * kMs : n % 3 == 2 ? -4 * kMs : 0)));
    REQUIRE(b.stop());
    CHECK(b.file(0).ticks == ticks(1000, 60));
}

TEST_CASE("pictures closer together than the frame rate allows, right before a cut") {
    Rig r({0, 32});
    REQUIRE(r.run(0, 31));
    REQUIRE(r.picture(31, frame(30) + 1 * kMs));
    r.w.split(frame(31), 8);
    REQUIRE(r.picture(32, frame(31)));
    REQUIRE(r.stop());
    CHECK(r.file(0).pictures == range(0, 32));
    CHECK(r.file(0).ticks == ticks(1000, 32));  // every picture is shown
    CHECK(r.file(1).pictures == range(32, 33));
}

TEST_CASE("parameter sets inside the key frame") {
    Files store;
    SegmentWriter w(store);
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, {}}));
    w.endSound();
    w.split(0, 1);
    REQUIRE(w.addPicture({withStartCodes({{0x09, 0xf0}, kSps, kPps, fakeUnit(0, true)}), 0, false}));
    REQUIRE(w.addPicture({fakePicture(1, false), frame(1), false}));
    REQUIRE(w.finish());
    CHECK(content(*store.files[0]).pictures == range(0, 2));
    Files none;
    SegmentWriter v(none);
    REQUIRE(v.startVideo({{1280, 720}, 60, {}, {}}));
    v.endSound();
    v.split(0, 1);
    CHECK(!v.addPicture({fakePicture(0, true), 0, false}));
    CHECK(none.files.empty());
}

TEST_CASE("parameter sets in a packet of their own") {
    Files store;
    SegmentWriter w(store);
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, {}}));
    w.endSound();
    w.split(0, 1);
    REQUIRE(w.addPicture({parameterSets(), 0, false}));
    REQUIRE(w.addPicture({fakePicture(0, true), 0, false}));
    REQUIRE(w.finish());
    CHECK(content(*store.files[0]).pictures == range(0, 1));
}

TEST_CASE("a full disk ends the recording and keeps what is there") {
    Rig r(everySecond(600));
    r.store.room = 12'000;
    Status status;
    int n = 0;
    for (; n < 600 && status; ++n) status = r.picture(n, frame(n));
    REQUIRE(!status);
    CHECK(status.error() == "no space left on the device");
    CHECK(n == 361);  // the sixth second did not fit
    CHECK(r.w.addPicture({fakePicture(n, false), frame(n), false}).error() == status.error());
    CHECK(r.w.addSound(fakeSound(0)).error() == status.error());
    r.sound = false;
    CHECK(r.w.finish().error() == status.error());
    REQUIRE(r.store.results.size() == 1);
    // There is no room for the index either. The file waits for a moment when there is.
    CHECK(!r.store.results[0].status);
    CHECK(r.store.results[0].pictures == 300);
    CHECK(scanned(*r.store.files[0]).state == Mp4State::unfinished);
    CHECK(content(repaired(*r.store.files[0])).pictures == range(0, 300));
}

TEST_CASE("the disk gets full with the last fragment or with the index") {
    Rig whole({0, 60});
    REQUIRE(whole.run(0, 90));
    REQUIRE(whole.stop());
    const std::int64_t end = whole.store.results[0].bytes;
    for (auto [room, pictures] : {std::pair{end - 1, 60}, std::pair{end, 90}}) {
        Rig r({0, 60});
        r.store.room = room;
        REQUIRE(r.run(0, 90));
        const Status status = r.stop();
        REQUIRE(!status);
        CHECK(status.error() == "no space left on the device");
        REQUIRE(r.store.results.size() == 1);
        CHECK(r.store.results[0].pictures == pictures);
        CHECK(content(repaired(*r.store.files[0])).pictures == range(0, pictures));
    }
}

TEST_CASE("the last fragment does not fit, but the index does") {
    Rig r({0});
    r.store.room = 60'000;
    REQUIRE(r.run(0, 60));
    REQUIRE(r.w.addPicture({withStartCodes({Bytes(50'000, 0x65)}), frame(60), true}));
    for (int n = 61; n < 80; ++n) REQUIRE(r.w.addPicture({withStartCodes({Bytes(5'000, 0x41)}), frame(n), false}));
    const Status status = r.w.finish();
    REQUIRE(!status);
    CHECK(status.error() == "no space left on the device");
    REQUIRE(r.store.results.size() == 1);
    CHECK(r.store.results[0].status);
    CHECK(r.file(0).pictures == range(0, 60));
}

TEST_CASE("the next file cannot be made") {
    Rig r({0, 60, 120});
    r.store.most = 1;
    REQUIRE(r.run(0, 100));
    r.w.split(frame(100), 8);
    const Status status = r.run(100, 150);
    REQUIRE(!status);
    CHECK(status.error() == "no such folder");
    r.store.most = 2;  // too late
    CHECK(r.w.finish().error() == "no such folder");
    CHECK(r.store.files.size() == 1);
    REQUIRE(r.store.results.size() == 1);
    CHECK(r.file(0).pictures == range(0, 120));
}

TEST_CASE("a file whose start cannot be written is given back with the error") {
    Rig first({0});
    first.store.room = 100;  // the start of a file needs more
    REQUIRE(!first.run(0, 10));
    REQUIRE(first.store.results.size() == 1);
    CHECK(first.store.results[0].tag == 7);
    CHECK(first.store.results[0].status.error() == "no space left on the device");
    CHECK(first.store.results[0].pictures == 0);
    CHECK(first.w.finish().error() == "no space left on the device");
    CHECK(first.store.results.size() == 1);

    Rig second({0, 60});
    REQUIRE(second.run(0, 50));
    second.w.split(frame(60), 8);
    second.store.room = 100;
    REQUIRE(!second.run(50, 100));
    REQUIRE(second.store.results.size() == 2);
    CHECK(second.file(0).pictures == range(0, 60));
    CHECK(second.store.results[1].tag == 8);
    CHECK(!second.store.results[1].status);
    CHECK(second.store.results[1].start == frame(60));
}

TEST_CASE("a file's start and length say which pictures are in it") {
    Rig r({0, 60, 95});
    REQUIRE(r.run(0, 90));
    r.w.split(frame(90), 8);
    REQUIRE(r.run(90, 150));
    REQUIRE(r.stop());
    REQUIRE(r.store.results.size() == 2);
    CHECK(r.store.results[0].length == frame(95));
    // Its first picture is shown 4.67 ms longer, which is no time of the recording. A tick is 17 us.
    CHECK(r.file(1).ticks[0] == 1280);
    CHECK(std::abs(r.store.results[1].length - (frame(150) - frame(95))) < 20'000);

    Rig nothing({0, 60, 95});
    nothing.store.unwanted = {8};
    REQUIRE(nothing.run(0, 90));
    nothing.w.split(frame(90), 8);
    REQUIRE(nothing.run(90, 100));
    REQUIRE(nothing.stop());
    REQUIRE(nothing.store.results.size() == 2);
    CHECK(nothing.store.results[1].pictures == 0);
    CHECK(nothing.store.results[1].length == 0);
}

TEST_CASE("packets without a picture are counted and said once") {
    const test::LogLines log;
    Rig r({0});
    REQUIRE(r.run(0, 10));
    REQUIRE(r.w.addPicture({parameterSets(), frame(10), false}));  // some encoders do this
    const Bytes otherFormat{0, 0, 0, 5, 0x41, 0x80, 0x80, 0x80, 0x8a, 1, 2, 3};  // a length instead of a start code
    REQUIRE(r.w.addPicture({otherFormat, frame(10), false}));
    REQUIRE(r.w.addPicture({{}, frame(11), false}));
    REQUIRE(r.stop());
    CHECK(r.file(0).pictures == range(0, 10));
    REQUIRE(r.w.finish());
    REQUIRE(log.lines().size() == 1);
    CHECK(log.lines()[0] == "warn 2 packets of the video encoder held no picture, the first one had 12 bytes: 00 00 00 05 41 80 80 80");
    Rig tiny({0});
    REQUIRE(tiny.w.addPicture({{1, 2, 0xab}, 0, false}));
    REQUIRE(tiny.stop());
    CHECK(log.lines().back() == "warn 1 packets of the video encoder held no picture, the first one had 3 bytes: 01 02 ab");
}

TEST_CASE("a picture before the first split is an error") {
    Files store;
    SegmentWriter w(store);
    REQUIRE(w.startVideo({{1280, 720}, 60, {}, parameterSets()}));
    w.endSound();
    CHECK(!w.addPicture({fakePicture(0, true), 0, false}));
    CHECK(store.files.empty());
}

TEST_CASE("nothing came") {
    Files store;
    SegmentWriter w(store);
    CHECK(w.finish());
    CHECK(store.files.empty());
    CHECK(store.results.empty());
}
