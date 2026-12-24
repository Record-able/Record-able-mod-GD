#include "core/mp4.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "support/fake_media.hpp"
#include "support/memory_file.hpp"
#include "support/mp4_reader.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

constexpr std::int64_t kCreated = 1'797'897'600;  // 2026-12-22 00:00:00 UTC

Mp4Format format(bool sound = true) {
    Mp4Format f{{1280, 720}, 60, {}, {kSps, kPps}, std::nullopt, kCreated};
    if (sound) f.sound = AacConfig{kAac48, 48000};
    return f;
}

// Pictures are 9 bytes in the file, packets 7. The first picture of every fragment is a key frame.
Mp4Fragment fragment(int firstPicture, int pictures, int firstSound, int sounds, std::uint32_t firstTicks = 1000) {
    Mp4Fragment f;
    for (int i = 0; i < pictures; ++i) {
        const auto picture = parseAvcPicture(fakePicture(firstPicture + i, i == 0));
        REQUIRE(picture);
        f.pictures.push_back({static_cast<std::uint32_t>(picture->data.size()), i == 0 ? firstTicks : 1000, picture->key});
        f.pictureData.insert(f.pictureData.end(), picture->data.begin(), picture->data.end());
    }
    for (int i = 0; i < sounds; ++i) {
        const Bytes packet = fakeSound(firstSound + i);
        f.sounds.push_back(static_cast<std::uint32_t>(packet.size()));
        f.soundData.insert(f.soundData.end(), packet.begin(), packet.end());
    }
    return f;
}

// Three fragments: 2, 3 and 1 pictures with 2, 0 and 3 packets.
Status record(std::unique_ptr<File> file, bool finish) {
    auto writer = Mp4Writer::create(std::move(file), format());
    if (!writer) return std::unexpected(writer.error());
    Status added = writer->add(fragment(0, 2, 0, 2, 1720));
    if (added) added = writer->add(fragment(2, 3, 2, 0));
    if (added) added = writer->add(fragment(5, 1, 2, 3));
    if (!finish) return added;
    const Status finished = writer->finish();
    return added ? finished : added;
}
// Where the three fragments end, and how many pictures the file has up to there.
constexpr std::int64_t kStart = 1134, kEnds[] = {1362, 1521, 1739};
constexpr std::size_t kPicturesUpTo[] = {0, 2, 5, 6};
std::size_t wholeFragments(std::int64_t size) {
    return static_cast<std::size_t>(std::ranges::count_if(kEnds, [&](std::int64_t end) { return end <= size; }));
}

Bytes recorded(bool finish) {
    auto file = std::make_unique<MemoryFile>();
    auto data = file->data;
    REQUIRE(record(std::move(file), finish));
    return *data;
}
Bytes slice(const Bytes& bytes, std::int64_t at, std::int64_t n) { return Bytes(bytes.begin() + at, bytes.begin() + at + n); }
// The finished file as it is between the two finishing steps: with the index, and still with the free box.
Bytes withoutNewHeader() {
    Bytes bytes = recorded(true);
    const Bytes gap = slice(recorded(false), 40, 16);
    std::ranges::copy(gap, bytes.begin() + 40);
    return bytes;
}

bool contains(const Bytes& bytes, const Bytes& part) { return !std::ranges::search(bytes, part).empty(); }
int count(const Bytes& bytes, std::string_view type) {
    int n = 0;
    for (auto from = bytes.begin();;) {
        const auto found = std::search(from, bytes.end(), type.begin(), type.end());
        if (found == bytes.end()) return n;
        n += 1;
        from = found + 1;
    }
}
MemoryFile holding(const Bytes& bytes) {
    MemoryFile file;
    *file.data = bytes;
    return file;
}
// The numbers of all pictures in a finished file, or {-1} when it cannot be read.
std::vector<int> pictureNumbers(File& file) {
    const auto movie = readFinished(file);
    if (!movie || !movie->video) return {-1};
    std::vector<int> numbers;
    for (const ReadSample& sample : movie->video->samples) numbers.push_back(fakeNumber(file, sample.at, true));
    return numbers;
}
std::vector<int> firstNumbers(std::size_t n) {
    std::vector<int> numbers;
    for (std::size_t i = 0; i < n; ++i) numbers.push_back(static_cast<int>(i));
    return numbers;
}

Bytes joined(std::initializer_list<Bytes> parts) {
    Bytes all;
    for (const Bytes& part : parts) all.insert(all.end(), part.begin(), part.end());
    return all;
}
Bytes box(std::string_view type, const Bytes& body) {
    const std::size_t size = body.size() + 8;
    Bytes head{0, 0, static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
    head.insert(head.end(), type.begin(), type.end());
    return joined({head, body});
}

// Bytes as an encoder makes them: two zeros in a row are common in pictures, three never happen, and the last one is not zero.
Bytes encoded(int n) {
    Bytes bytes;
    for (int i = 0; i < n; ++i) bytes.push_back(i % 9 < 2 && i + 1 < n ? 0 : static_cast<std::uint8_t>(i % 251 + 1));
    return bytes;
}
// 4 pictures of two units each and 3 packets of sound, as large as real ones. AAC can fill a packet up with zeros, but not
// with more than about 270 in a row.
Mp4Fragment largeFragment() {
    Mp4Fragment f;
    for (int i = 0; i < 4; ++i) {
        const auto picture = parseAvcPicture(withStartCodes({joined({fakeUnit(i, i == 0), encoded(700 + i)}), encoded(300)}));
        REQUIRE(picture);
        f.pictures.push_back({static_cast<std::uint32_t>(picture->data.size()), 1000, picture->key});
        f.pictureData.insert(f.pictureData.end(), picture->data.begin(), picture->data.end());
    }
    for (int i = 0; i < 3; ++i) {
        const Bytes packet = joined({fakeSound(i), encoded(200), Bytes(270, 0), encoded(100 + i)});
        f.sounds.push_back(static_cast<std::uint32_t>(packet.size()));
        f.soundData.insert(f.soundData.end(), packet.begin(), packet.end());
    }
    return f;
}

// Takes every byte, and says only at a sync that some of it did not fit, like Android's shared storage with its write cache.
class CachedFile : public MemoryFile {
public:
    int goodSyncs = 0;
    Status sync() override {
        if (goodSyncs == 0) return std::unexpected("no space left on the device");
        goodSyncs -= 1;
        onDisk = data->size();
        return {};
    }
    std::size_t onDisk = 0;
};

class FixedHeaderFile : public MemoryFile {
public:
    Status overwrite(std::int64_t, ByteView) override { return std::unexpected("input/output error"); }
};

// One read fails, all others are fine.
class UnreadableFile : public MemoryFile {
public:
    int goodReads = 0;  // before it
    Status read(std::int64_t at, std::span<std::uint8_t> into) override {
        goodReads -= 1;
        if (goodReads == -1) return std::unexpected("input/output error");
        return MemoryFile::read(at, into);
    }
};

}  // namespace

TEST_CASE("start codes become lengths and header units are left out") {
    const Bytes in{0, 0, 0, 1, 0x09, 0xf0,                          // delimiter
                   0, 0, 0, 1, 0x67, 0x64, 0, 0x20, 0xaa,           // SPS
                   0, 0, 0, 1, 0x68, 0xee, 0x3c, 0x80,              // PPS
                   0, 0, 1, 0x06, 0x05,                             // SEI
                   0, 0, 1, 0x65, 0x88, 0x84, 0, 0,                 // key frame and zeros behind it
                   0, 0, 1, 0x0c, 0xff, 0x80};                      // filler
    const auto picture = parseAvcPicture(in);
    REQUIRE(picture);
    CHECK(picture->key);
    CHECK(picture->data == Bytes{0, 0, 0, 2, 0x06, 0x05, 0, 0, 0, 3, 0x65, 0x88, 0x84});
}

TEST_CASE("a picture of two slices") {
    const auto picture = parseAvcPicture(Bytes{0, 0, 1, 0x41, 0x9a, 1, 0, 0, 1, 0x41, 0x9a, 2});
    REQUIRE(picture);
    CHECK_FALSE(picture->key);
    CHECK(picture->data == Bytes{0, 0, 0, 3, 0x41, 0x9a, 1, 0, 0, 0, 3, 0x41, 0x9a, 2});
}

TEST_CASE("packets without a picture are refused") {
    CHECK_FALSE(parseAvcPicture(Bytes{}));
    CHECK_FALSE(parseAvcPicture(Bytes{0x65, 0x88, 0x84}));
    CHECK_FALSE(parseAvcPicture(parameterSets()));
}

TEST_CASE("SPS and PPS are found and lose their start codes") {
    const auto alone = parseAvcConfig(parameterSets());
    REQUIRE(alone);
    CHECK(alone->sps == kSps);
    CHECK(alone->pps == kPps);
    const auto inKeyFrame = parseAvcConfig(withStartCodes({{0x09, 0xf0}, kSps, kPps, fakeUnit(0, true)}));
    REQUIRE(inKeyFrame);
    CHECK(inKeyFrame->sps == kSps);
    CHECK(inKeyFrame->pps == kPps);
    CHECK_FALSE(parseAvcConfig(withStartCodes({kSps})));
    CHECK_FALSE(parseAvcConfig(fakePicture(0, true)));
}

TEST_CASE("only stereo AAC LC is taken") {
    REQUIRE(parseAacConfig(kAac48));
    CHECK(parseAacConfig(kAac48)->rate == 48000);
    CHECK(parseAacConfig(kAac48)->data == kAac48);
    REQUIRE(parseAacConfig(kAac44));
    CHECK(parseAacConfig(kAac44)->rate == 44100);
    CHECK_FALSE(parseAacConfig(Bytes{0x11, 0x88}));  // mono
    CHECK_FALSE(parseAacConfig(Bytes{0x29, 0x90}));  // HE-AAC
    CHECK_FALSE(parseAacConfig(Bytes{0x16, 0x90}));  // a rate that does not exist
    CHECK_FALSE(parseAacConfig(Bytes{0x11}));
}

TEST_CASE("the start of a file") {
    auto file = std::make_unique<MemoryFile>();
    auto data = file->data;
    REQUIRE(Mp4Writer::create(std::move(file), format()));
    CHECK(slice(*data, 0, 16) == Bytes{0, 0, 0, 40, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0});
    CHECK(slice(*data, 40, 16) == Bytes{0, 0, 0, 16, 'f', 'r', 'e', 'e', 0, 0, 0, 0, 0, 0, 0, 0});
    CHECK(slice(*data, 60, 4) == Bytes{'m', 'o', 'o', 'v'});
    CHECK(data->size() == static_cast<std::size_t>(kStart));
    CHECK(count(*data, "mvex") == 1);
    CHECK(count(*data, "trex") == 2);
    CHECK(count(*data, "edts") == 0);
    // Version, three bytes of the SPS, 4 byte lengths, one SPS, one PPS, and 4:2:0 with 8 bits because the profile is High.
    CHECK(contains(*data, {0, 0, 0, 32, 'a', 'v', 'c', 'C', 1, 0x64, 0, 0x20, 0xff, 0xe1, 0, 5, 0x67, 0x64, 0, 0x20, 0xaa,
                           1, 0, 4, 0x68, 0xee, 0x3c, 0x80, 0xfd, 0xf8, 0xf8, 0}));
    CHECK(contains(*data, {0, 0, 0, 19, 'c', 'o', 'l', 'r', 'n', 'c', 'l', 'x', 0, 1, 0, 1, 0, 1, 0}));
    CHECK(contains(*data, {0, 0, 0, 39, 'e', 's', 'd', 's', 0, 0, 0, 0, 3, 25, 0, 0, 0, 4, 17, 0x40, 0x15, 0, 0, 0,
                           0, 2, 0xee, 0, 0, 2, 0xee, 0, 5, 2, 0x11, 0x90, 6, 1, 2}));
}

TEST_CASE("the colours are written as the encoder says, also into a repaired file") {
    struct Case {
        Colour colour;
        Bytes box;
    };
    const Case cases[] = {
        {{6, 6, 6, true}, {'c', 'o', 'l', 'r', 'n', 'c', 'l', 'x', 0, 6, 0, 6, 0, 6, 0x80}},
        {{5, 1, 6, false}, {'c', 'o', 'l', 'r', 'n', 'c', 'l', 'x', 0, 5, 0, 1, 0, 6, 0}},  // which number is which
    };
    for (const Case& c : cases) {
        Mp4Format f = format();
        f.colour = c.colour;
        auto file = std::make_unique<MemoryFile>();
        MemoryFile finished = *file;
        auto writer = Mp4Writer::create(std::move(file), f);
        REQUIRE(writer);
        REQUIRE(writer->add(fragment(0, 2, 0, 2)));
        MemoryFile repaired = holding(*finished.data);
        REQUIRE(writer->finish());
        REQUIRE(repairMp4(repaired));
        for (MemoryFile* made : {&finished, &repaired}) {
            CHECK(contains(*made->data, c.box));
            const auto movie = readFinished(*made);
            REQUIRE((movie && movie->video));
            CHECK(movie->video->colour == c.colour);
        }
    }
}

TEST_CASE("a fragment, byte for byte") {
    const Bytes b = recorded(false);
    CHECK(b.size() == static_cast<std::size_t>(kEnds[2]));
    const Bytes first{0, 0, 0, 188, 'm', 'o', 'o', 'f',                         //
                      0, 0, 0, 16,  'm', 'f', 'h', 'd', 0, 0, 0, 0, 0, 0, 0, 1,  //
                      0, 0, 0, 88,  't', 'r', 'a', 'f',                         //
                      0, 0, 0, 16,  't', 'f', 'h', 'd', 0, 2, 0, 0, 0, 0, 0, 1,  //
                      0, 0, 0, 20,  't', 'f', 'd', 't', 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(slice(b, kStart, static_cast<std::int64_t>(first.size())) == first);
    // trun of the pictures: data 196 bytes after the start of moof, then length, size and kind of every picture.
    CHECK(slice(b, 1202, 44) == Bytes{0, 0, 0, 44, 't', 'r', 'u', 'n', 0, 0, 7, 1, 0, 0, 0, 2, 0, 0, 0, 196,
                                      0, 0, 6, 0xb8, 0, 0, 0, 9, 2, 0, 0, 0,  //
                                      0, 0, 3, 0xe8, 0, 0, 0, 9, 1, 1, 0, 0});
    // trun of the sound: right behind the pictures.
    CHECK(slice(b, 1294, 28) == Bytes{0, 0, 0, 28, 't', 'r', 'u', 'n', 0, 0, 2, 1, 0, 0, 0, 2, 0, 0, 0, 214, 0, 0, 0, 7, 0, 0, 0, 7});
    CHECK(slice(b, 1322, 8) == Bytes{0, 0, 0, 40, 'm', 'd', 'a', 't'});
    CHECK(slice(b, 1330, 9) == Bytes{0, 0, 0, 5, 0x65, 0x80, 0x80, 0x80, 0x80});
}

TEST_CASE("finishing changes 16 bytes and adds the index") {
    const Bytes before = recorded(false), after = recorded(true);
    CHECK(slice(after, 40, 16) == Bytes{0, 0, 0, 1, 'm', 'd', 'a', 't', 0, 0, 0, 0, 0, 0, 0x06, 0xa3});  // 1739 - 40
    CHECK(slice(after, 0, 40) == slice(before, 0, 40));
    CHECK(slice(after, 56, 1739 - 56) == slice(before, 56, 1739 - 56));
    CHECK(slice(after, 1743, 4) == Bytes{'m', 'o', 'o', 'v'});
    CHECK(count(Bytes(after.begin() + 1739, after.end()), "mvex") == 0);
    MemoryFile file = holding(after);
    const auto movie = readFinished(file);
    REQUIRE((movie && movie->video && movie->sound));
    CHECK(movie->created == 3'880'742'400);
    CHECK(movie->scale == 1000);
    CHECK(movie->length == 112);  // the pictures last 6720 / 60000 s = 112 ms, the sound 5 * 1024 / 48000 s = 106.7 ms
    CHECK(movie->video->scale == 60000);
    CHECK(movie->video->length == 6720);
    CHECK(movie->video->version == 0);
    CHECK(movie->sound->scale == 48000);
    CHECK(movie->sound->length == 5120);
    CHECK(movie->video->samples == std::vector<ReadSample>{{1330, 9, 1720, 0, true},
                                                           {1339, 9, 1000, 1720, false},
                                                           {1494, 9, 1000, 2720, true},
                                                           {1503, 9, 1000, 3720, false},
                                                           {1512, 9, 1000, 4720, false},
                                                           {1709, 9, 1000, 5720, true}});
    CHECK(movie->sound->samples == std::vector<ReadSample>{{1348, 7, 1024, 0, true},
                                                           {1355, 7, 1024, 1024, true},
                                                           {1718, 7, 1024, 2048, true},
                                                           {1725, 7, 1024, 3072, true},
                                                           {1732, 7, 1024, 4096, true}});
    CHECK(pictureNumbers(file) == firstNumbers(6));
}

TEST_CASE("the writer knows what is in the file") {
    auto writer = Mp4Writer::create(std::make_unique<MemoryFile>(), format());
    REQUIRE(writer);
    CHECK(writer->bytes() == kStart);
    CHECK(writer->length() == 0);
    REQUIRE(writer->add(fragment(0, 2, 0, 2, 1720)));
    REQUIRE(writer->add(fragment(2, 3, 2, 0)));
    CHECK(writer->bytes() == kEnds[1]);
    CHECK(writer->length() == 95'333'333);  // 5720 / 60000 s
    CHECK(writer->fragments() == 2);
    CHECK(writer->pictures() == 5);
    CHECK(writer->sounds() == 2);
    REQUIRE(writer->finish());
    CHECK(writer->bytes() == kEnds[1]);
}

TEST_CASE("no sound track without sound") {
    for (bool promised : {false, true}) {
        auto file = std::make_unique<MemoryFile>();
        MemoryFile made = *file;
        auto writer = Mp4Writer::create(std::move(file), format(promised));
        REQUIRE(writer);
        REQUIRE(writer->add(fragment(0, 1, 0, 0)));
        REQUIRE(writer->finish());
        const auto movie = readFinished(made);
        REQUIRE((movie && movie->video));
        CHECK_FALSE(movie->sound);
        CHECK(movie->video->samples.size() == 1);
        CHECK(movie->length == 17);  // 16.67 ms, rounded up
    }
}

TEST_CASE("the movie is as long as its longer track") {
    auto file = std::make_unique<MemoryFile>();
    MemoryFile made = *file;
    auto writer = Mp4Writer::create(std::move(file), format());
    REQUIRE(writer);
    REQUIRE(writer->add(fragment(0, 1, 0, 5)));
    REQUIRE(writer->finish());
    const auto movie = readFinished(made);
    REQUIRE(movie);
    CHECK(movie->length == 107);  // 5 * 1024 / 48000 s, rounded up
}

TEST_CASE("nothing to finish") {
    auto writer = Mp4Writer::create(std::make_unique<MemoryFile>(), format());
    REQUIRE(writer);
    CHECK_FALSE(writer->finish());
}

TEST_CASE("the three states are told apart, and looking changes nothing") {
    struct Case {
        Bytes bytes;
        Mp4State state;
    };
    const Case cases[] = {
        {recorded(false), Mp4State::unfinished}, {withoutNewHeader(), Mp4State::indexAdded}, {recorded(true), Mp4State::finished}};
    for (const Case& c : cases) {
        MemoryFile file = holding(c.bytes);
        const auto scan = scanMp4(file);
        REQUIRE(scan);
        CHECK(scan->state == c.state);
        CHECK(scan->end == 1739);
        CHECK(*file.data == c.bytes);
        if (c.state == Mp4State::finished) continue;
        CHECK(scan->fragments == 3);
        CHECK(scan->pictures == 6);
        CHECK(scan->sounds == 5);
        CHECK(scan->length == 112'000'000);
    }
}

TEST_CASE("a repaired file is the same as a finished one, byte for byte") {
    const Bytes finished = recorded(true);
    for (const Bytes& bytes : {recorded(false), withoutNewHeader(), finished}) {
        MemoryFile file = holding(bytes);
        CHECK(repairMp4(file));
        CHECK(*file.data == finished);
        const auto again = repairMp4(file);  // a second time changes nothing
        REQUIRE(again);
        CHECK(again->state == Mp4State::finished);
        CHECK(*file.data == finished);
    }
}

TEST_CASE("an index that has lost a block is made again") {
    const Bytes finished = recorded(true);
    for (std::int64_t at = kEnds[2]; at < std::ssize(finished); ++at) {
        CAPTURE(at);
        MemoryFile file = holding(finished);
        std::fill_n(file.data->begin() + at, std::min<std::int64_t>(512, std::ssize(finished) - at), 0);
        REQUIRE(repairMp4(file));
        CHECK(*file.data == finished);
    }
}

TEST_CASE("a long index that has lost a block is made again") {
    // Uneven lengths and numbers of samples, so that every table is longer than a block.
    for (bool sound : {true, false}) {
        CAPTURE(sound);
        auto file = std::make_unique<MemoryFile>();
        auto data = file->data;
        auto writer = Mp4Writer::create(std::move(file), format());
        REQUIRE(writer);
        for (int i = 0, picture = 0, packet = 0; i < 200; ++i) {
            const int pictures = 1 + i % 3, packets = sound ? (i + 1) % 3 : 0;
            REQUIRE(writer->add(fragment(picture, pictures, packet, packets, 1500)));
            picture += pictures;
            packet += packets;
        }
        const Bytes unfinished = *data;
        REQUIRE(writer->finish());
        const Bytes finished = *data;
        const std::int64_t index = std::ssize(unfinished);
        CHECK(std::ssize(finished) - index > 5000);
        for (std::int64_t at = index / 512 * 512; at < std::ssize(finished); at += 512) {
            CAPTURE(at - index);
            MemoryFile left = holding(finished);
            const std::int64_t from = std::max(at, index), to = std::min(at + 512, std::ssize(finished));
            std::fill(left.data->begin() + from, left.data->begin() + to, 0);
            REQUIRE(repairMp4(left));
            CHECK(*left.data == finished);
        }
        MemoryFile left = holding(finished);  // everything but its first box header, as if only the first page had arrived
        std::fill(left.data->begin() + index + 200, left.data->end(), 0);
        REQUIRE(repairMp4(left));
        CHECK(*left.data == finished);
    }
}

TEST_CASE("an index whose boxes or numbers do not fit together is made again") {
    struct Case {
        std::string box;
        std::int64_t at;  // from the type of the box
        std::uint8_t value;
    };
    std::vector<Case> cases{
        {"stts", 15, 2},   // lengths for more pictures than there are
        {"stss", 23, 7},   // a key frame that does not exist
        {"stss", 19, 1},   // the same one twice
        {"stsc", 31, 2},   // the second chunk with fewer pictures, and with more than there are
        {"stsc", 31, 99},
        {"stsz", 19, 8},   // the size of the first picture
        {"co64", 19, 0},   // the place of the first chunk
    };
    for (const char* type : {"trak", "mdia", "hdlr", "minf", "stbl", "stsd", "stts", "stss", "stsc", "stsz", "co64"}) {
        cases.push_back({type, 0, 'x'});
    }
    const Bytes finished = recorded(true);
    for (const Case& c : cases) {
        CAPTURE(c.box);
        CAPTURE(c.at);
        for (bool last : {false, true}) {  // the box of the pictures, the one of the sound
            CAPTURE(last);
            if (last && (c.at > 0 || c.box == "stss")) continue;
            MemoryFile file = holding(finished);
            const auto from = file.data->begin() + kEnds[2];
            const auto first = std::search(from, file.data->end(), c.box.begin(), c.box.end());
            const auto found = last ? std::search(first + 1, file.data->end(), c.box.begin(), c.box.end()) : first;
            REQUIRE(found != file.data->end());
            REQUIRE(found[c.at] != c.value);
            found[c.at] = c.value;
            REQUIRE(repairMp4(file));
            CHECK(*file.data == finished);
        }
    }
    MemoryFile file = holding(finished);  // the first packet of the sound begins a byte early
    file.data->at(file.data->size() - 9) -= 1;
    REQUIRE(repairMp4(file));
    CHECK(*file.data == finished);
}

TEST_CASE("a damaged sound track in the index, when the last fragment has no sound") {
    auto file = std::make_unique<MemoryFile>();
    auto data = file->data;
    auto writer = Mp4Writer::create(std::move(file), format());
    REQUIRE(writer);
    REQUIRE(writer->add(fragment(0, 2, 0, 2)));
    REQUIRE(writer->add(fragment(2, 2, 2, 0)));
    const std::int64_t index = writer->bytes();
    REQUIRE(writer->finish());
    const std::string_view trak = "trak", stsz = "stsz";
    for (std::string_view type : {trak, stsz}) {
        MemoryFile left = holding(*data);
        const auto first = std::search(left.data->begin() + index, left.data->end(), type.begin(), type.end());
        const auto second = std::search(first + 1, left.data->end(), type.begin(), type.end());
        REQUIRE(second != left.data->end());
        second[-1] ^= 1;  // the size of the box
        REQUIRE(repairMp4(left));
        CHECK(*left.data == *data);
    }
}

TEST_CASE("an index larger than any other box is fine, and is made again when it is not") {
    auto file = std::make_unique<MemoryFile>();
    auto data = file->data;
    auto writer = Mp4Writer::create(std::move(file), format());
    REQUIRE(writer);
    for (int i = 0; i < 3; ++i) {
        Mp4Fragment f = fragment(i, 1, 0, 0);
        f.sounds.assign(1'500'000, 1);
        f.soundData.assign(1'500'000, 0x7f);
        REQUIRE(writer->add(f));
    }
    const std::int64_t index = writer->bytes();
    REQUIRE(writer->finish());
    CHECK(std::ssize(*data) - index > 17'000'000);
    MemoryFile left = holding(*data);
    CHECK(scanMp4(left)->state == Mp4State::finished);
    std::fill_n(left.data->begin() + index + 9'000'000, 512, 0);
    REQUIRE(repairMp4(left));
    CHECK((*left.data == *data));
}

TEST_CASE("a finished file with a good index is left alone, whatever happened to the rest") {
    const Bytes finished = recorded(true);
    for (std::int64_t at = 56; at < kEnds[2]; ++at) {
        CAPTURE(at);
        MemoryFile file = holding(finished);
        (*file.data)[static_cast<std::size_t>(at)] ^= 1;
        const Bytes before = *file.data;
        const auto scan = repairMp4(file);
        REQUIRE(scan);
        CHECK(scan->state == Mp4State::finished);
        CHECK(scan->end == kEnds[2]);
        CHECK(*file.data == before);
    }
}

TEST_CASE("cut at every byte") {
    const Bytes bytes = withoutNewHeader();
    for (std::int64_t size = 0; size <= std::ssize(bytes); ++size) {
        MemoryFile file = holding(slice(bytes, 0, size));
        const auto scan = repairMp4(file);
        REQUIRE(scan);
        const std::size_t whole = wholeFragments(size);
        CHECK(scan->fragments == static_cast<int>(whole));
        if (whole == 0) CHECK(scan->state == Mp4State::empty);
        else CHECK(pictureNumbers(file) == firstNumbers(kPicturesUpTo[whole]));
    }
}

TEST_CASE("a finished file that was cut afterwards") {
    const Bytes bytes = recorded(true);
    for (std::int64_t size = kEnds[0]; size < std::ssize(bytes); ++size) {
        MemoryFile file = holding(slice(bytes, 0, size));
        REQUIRE(repairMp4(file));
        CHECK(pictureNumbers(file) == firstNumbers(kPicturesUpTo[wholeFragments(size)]));
    }
}

TEST_CASE("a fragment that does not go on where the last one ended is not taken") {
    Bytes hole = recorded(false);
    hole.erase(hole.begin() + kEnds[0], hole.begin() + kEnds[1]);
    MemoryFile file = holding(hole);
    const auto scan = repairMp4(file);
    REQUIRE(scan);
    CHECK(scan->fragments == 1);
    CHECK(pictureNumbers(file) == firstNumbers(2));
}

TEST_CASE("a fragment whose numbers do not fit together is not taken") {
    struct Case {
        const char* what;
        std::size_t at;  // the last byte of a number in the second fragment
    };
    // Each box begins with 4 bytes of size and 4 of type.
    constexpr std::size_t traf = static_cast<std::size_t>(kEnds[0]) + 8 + 16, tfdt = traf + 8 + 16, trun = tfdt + 20;
    constexpr std::size_t mdat = trun + 20 + 3 * 12;
    const Case cases[] = {{"start time", tfdt + 19}, {"place of the pictures", trun + 19}, {"size of the data", mdat + 3}};
    for (const Case& c : cases) {
        CAPTURE(c.what);
        MemoryFile file = holding(recorded(false));
        (*file.data)[c.at] ^= 1;
        CHECK(scanMp4(file)->fragments == 1);
    }
    MemoryFile file = holding(recorded(false));
    (*file.data)[1313] ^= 1;  // the place of the sound, in the first fragment
    CHECK(scanMp4(file)->fragments == 0);
}

TEST_CASE("only the last fragment is suspicious when it ends in a zero") {
    Bytes bytes = recorded(false);
    for (std::int64_t end : kEnds) bytes[static_cast<std::size_t>(end) - 1] = 0;
    MemoryFile file = holding(bytes);
    CHECK(scanMp4(file)->fragments == 2);
}

TEST_CASE("full size, but the end never reached the disk") {
    const Bytes bytes = recorded(false);
    for (std::int64_t from = 40; from <= std::ssize(bytes); ++from) {
        MemoryFile file = holding(bytes);
        std::fill(file.data->begin() + from, file.data->end(), 0);
        const auto scan = repairMp4(file);
        REQUIRE(scan);
        const std::size_t whole = wholeFragments(from);
        CHECK(scan->fragments == static_cast<int>(whole));
        if (whole == 0) CHECK(scan->state == Mp4State::empty);
        else CHECK(pictureNumbers(file) == firstNumbers(kPicturesUpTo[whole]));
    }
}

TEST_CASE("the last fragment has lost a block in its middle") {
    // After a power cut any page of the last fragment can be missing, also when later ones are there.
    auto file = std::make_unique<MemoryFile>();
    auto data = file->data;
    auto writer = Mp4Writer::create(std::move(file), format());
    REQUIRE(writer);
    REQUIRE(writer->add(largeFragment()));
    const std::int64_t first = writer->bytes();
    REQUIRE(writer->add(largeFragment()));
    MemoryFile whole = holding(*data);
    CHECK(scanMp4(whole)->fragments == 2);
    CHECK(writer->bytes() - first > 5000);
    for (std::int64_t at = first; at + 512 < writer->bytes(); ++at) {
        CAPTURE(at - first);
        MemoryFile left = holding(*data);
        std::fill_n(left.data->begin() + at, 512, 0);
        const auto scan = scanMp4(left);
        REQUIRE(scan);
        CHECK(scan->state == Mp4State::unfinished);
        CHECK(scan->fragments == 1);
        CHECK(scan->end == first);
    }
}

TEST_CASE("the lengths of the units in the last fragment have to add up") {
    // The last fragment has one picture with one unit of 5 bytes, at 1709.
    for (int length : {0, 1, 4, 6, 255}) {
        CAPTURE(length);
        MemoryFile file = holding(recorded(false));
        (*file.data)[1712] = static_cast<std::uint8_t>(length);
        CHECK(scanMp4(file)->fragments == 2);
    }
}

TEST_CASE("stopped before, in and after every operation, and again during the repair") {
    struct Moment {
        Bytes bytes;
        std::size_t safe;  // fragments that were synced by then
    };
    std::vector<Moment> moments;
    std::size_t safe = 0;
    auto file = std::make_unique<MemoryFile>();
    auto data = file->data;
    file->before = [&, data](Op op, std::int64_t at, ByteView bytes) {
        moments.push_back({*data, safe});
        if (op == Op::append) {
            for (std::size_t n = 1; n < bytes.size(); n += 1 + bytes.size() / 7) {
                Bytes half = *data;
                half.insert(half.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
                moments.push_back({half, safe});
            }
        }
        if (op == Op::overwrite) {
            for (std::size_t n = 1; n < bytes.size(); ++n) {
                Bytes half = *data;
                std::copy_n(bytes.begin(), n, half.begin() + at);
                moments.push_back({half, safe});
            }
        }
        if (op == Op::sync) safe = wholeFragments(at);
    };
    REQUIRE(record(std::move(file), true));
    moments.push_back({*data, 3});
    CHECK(moments.size() > 75);
    for (const Moment& moment : moments) {
        MemoryFile repaired = holding(moment.bytes);
        std::vector<Bytes> stops;
        repaired.before = [&, now = repaired.data](Op, std::int64_t, ByteView) { stops.push_back(*now); };
        REQUIRE(repairMp4(repaired));
        if (moment.safe > 0) CHECK(pictureNumbers(repaired).size() >= kPicturesUpTo[moment.safe]);
        for (const Bytes& stop : stops) {
            MemoryFile again = holding(stop);
            REQUIRE(repairMp4(again));
            CHECK(*again.data == *repaired.data);
        }
    }
}

TEST_CASE("a disk too full for the index leaves the file whole") {
    auto file = std::make_unique<MemoryFile>();
    auto data = file->data;
    file->room = kEnds[2] + 10;                    // all three fragments fit, the index does not
    CHECK_FALSE(record(std::move(file), true).has_value());
    MemoryFile left = holding(*data);
    CHECK(scanMp4(left)->state == Mp4State::unfinished);
    CHECK(scanMp4(left)->fragments == 3);
    REQUIRE(repairMp4(left).has_value());          // there is room again
    CHECK(pictureNumbers(left) == firstNumbers(kPicturesUpTo[3]));
}

TEST_CASE("no fragment is given up to make room for the index") {
    const auto full = std::ssize(recorded(true));
    for (std::int64_t room = kEnds[2]; room < full; ++room) {
        auto file = std::make_unique<MemoryFile>();
        auto data = file->data;
        file->room = room;
        CHECK_FALSE(record(std::move(file), true));
        CHECK(*data == recorded(false));
    }
}

TEST_CASE("a repair without room for the index leaves the file as it was") {
    const Bytes unfinished = recorded(false);
    MemoryFile file = holding(unfinished);
    file.room = kEnds[2] + 10;
    CHECK_FALSE(repairMp4(file));
    CHECK(*file.data == unfinished);
}

TEST_CASE("a file that cannot be read is an error, and nothing is cut off") {
    Bytes brokenIndex = recorded(true);
    std::fill(brokenIndex.end() - 512, brokenIndex.end(), 0);
    const Bytes halfFragment = slice(recorded(false), 0, kEnds[0] - 1);
    for (const Bytes& bytes : {recorded(false), withoutNewHeader(), recorded(true), brokenIndex, halfFragment}) {
        int reads = 0;
        for (bool failed = true; failed; ++reads) {
            CAPTURE(reads);
            UnreadableFile file;
            *file.data = bytes;
            file.goodReads = reads;
            const auto scan = repairMp4(file);
            failed = file.goodReads < 0;
            if (!failed) continue;
            REQUIRE_FALSE(scan);
            CHECK(scan.error() == "input/output error");
            CHECK(*file.data == bytes);
        }
        CHECK(reads > 4);
    }
}

TEST_CASE("half a fragment is cut off, also when there is space again") {
    auto file = std::make_unique<MemoryFile>();
    MemoryFile* disk = file.get();
    disk->room = kEnds[0] + 50;
    auto writer = Mp4Writer::create(std::move(file), format());
    REQUIRE(writer);
    REQUIRE(writer->add(fragment(0, 2, 0, 2)));
    CHECK_FALSE(writer->add(fragment(2, 3, 2, 0)));
    CHECK(disk->size() == kEnds[0] + 50);
    disk->room = INT64_MAX;
    REQUIRE(writer->finish());
    CHECK(pictureNumbers(*disk) == firstNumbers(2));
    CHECK(scanMp4(*disk)->end == kEnds[0]);
}

TEST_CASE("after a sync that fails, only what was synced before counts") {
    for (int good = 0; good < 6; ++good) {
        CAPTURE(good);
        auto file = std::make_unique<CachedFile>();
        CachedFile* disk = file.get();
        disk->goodSyncs = good;
        auto writer = Mp4Writer::create(std::move(file), format());
        REQUIRE(writer);
        Status last;
        int added = 0;
        while (added < 3 && last) {
            last = writer->add(fragment(added * 3, 3, added * 2, 2));
            if (last) added += 1;
        }
        CHECK(added == std::min(good, 3));
        CHECK(writer->fragments() == added);
        if (!last) CHECK(last.error() == "no space left on the device");
        const std::int64_t end = writer->bytes();

        // Three fragments, the index, the header. Of those syncs only the last one may fail.
        CHECK(writer->finish().has_value() == (good >= 4));
        MemoryFile left = holding(*disk->data);
        if (good < 4) {
            CHECK(scanMp4(left)->state == (added > 0 ? Mp4State::unfinished : Mp4State::empty));
            if (added > 0) CHECK(left.size() == end);  // no index that is only half there
            left.data->resize(std::min(left.data->size(), disk->onDisk));
        }
        REQUIRE(repairMp4(left));
        if (added > 0) CHECK(pictureNumbers(left) == firstNumbers(static_cast<std::size_t>(added) * 3));
    }
}

TEST_CASE("a header that cannot be changed is an error, and the repair can finish the file") {
    auto file = std::make_unique<FixedHeaderFile>();
    auto data = file->data;
    CHECK_FALSE(record(std::move(file), true));
    MemoryFile left = holding(*data);
    CHECK(scanMp4(left)->state == Mp4State::indexAdded);
    REQUIRE(repairMp4(left));
    CHECK(*left.data == recorded(true));
}

TEST_CASE("more than 4 GB") {
    auto file = std::make_unique<SparseFile>();
    SparseFile* finished = file.get();
    auto writer = Mp4Writer::create(std::move(file), format());
    REQUIRE(writer);
    Mp4Fragment big;
    big.pictureData.assign(100'000'000, 0x7f);
    std::ranges::copy(Bytes{0x05, 0xf5, 0xe0, 0xfc}, big.pictureData.begin());  // one unit of 99,999,996 bytes
    big.pictures = {{100'000'000, 1000, true}};
    for (int i = 0; i < 45; ++i) {
        big.sounds = {7};
        big.soundData = fakeSound(i);
        REQUIRE(writer->add(big));
    }
    const std::int64_t lastPacket = kStart + std::int64_t{45} * (180 + 100'000'000 + 7) - 7;
    CHECK(lastPacket == 4'500'009'542);
    SparseFile crashed = *finished;
    REQUIRE(writer->finish());
    REQUIRE(repairMp4(crashed));
    for (SparseFile* made : {finished, &crashed}) {
        CHECK(scanMp4(*made)->state == Mp4State::finished);
        const auto movie = readFinished(*made);
        REQUIRE((movie && movie->video && movie->sound));
        CHECK(movie->video->samples.size() == 45);
        CHECK(movie->sound->samples.size() == 45);
        CHECK(movie->sound->samples.back().at == lastPacket);
        CHECK(fakeNumber(*made, movie->sound->samples.back().at, false) == 44);
    }
}

TEST_CASE("lengths beyond 32 bits") {
    auto file = std::make_unique<MemoryFile>();
    MemoryFile made = *file;
    auto writer = Mp4Writer::create(std::move(file), format(false));
    REQUIRE(writer);
    Mp4Fragment slow = fragment(0, 5, 0, 0);
    for (Mp4Picture& picture : slow.pictures) picture.ticks = 4'000'000'000;
    REQUIRE(writer->add(slow));
    REQUIRE(writer->finish());
    const auto movie = readFinished(made);
    REQUIRE((movie && movie->video));
    CHECK(movie->video->version == 1);
    CHECK(movie->video->length == 20'000'000'000);
    CHECK(movie->length == 333'333'334);
    CHECK(writer->length() == 333'333'333'333'333);  // in between this needs more than 64 bits
}

TEST_CASE("damaged bytes never break the reader") {
    // The sanitizers look for reads outside the file. Whatever is damaged, the result is a file that can be read, or none.
    for (const Bytes& bytes : {recorded(false), recorded(true)}) {
        for (std::size_t at = 0; at < bytes.size(); ++at) {
            for (int value : {0, 1, 0x7f, 0xff, bytes[at] ^ 0x80}) {
                CAPTURE(at);
                CAPTURE(value);
                MemoryFile file = holding(bytes);
                (*file.data)[at] = static_cast<std::uint8_t>(value);
                const auto scan = repairMp4(file);
                REQUIRE(scan);
                CHECK(scan->state != Mp4State::empty);  // that would delete three fragments
                if (scan->fragments > 0) CHECK(scanMp4(file)->state == Mp4State::finished);
            }
        }
    }
}

TEST_CASE("a damaged start is no reason to delete the only fragment") {
    const Bytes bytes = slice(recorded(false), 0, kEnds[0]);
    for (std::int64_t at = 0; at < kStart; ++at) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            CAPTURE(at);
            CAPTURE(bit);
            MemoryFile file = holding(bytes);
            (*file.data)[static_cast<std::size_t>(at)] ^= static_cast<std::uint8_t>(1 << bit);
            const auto scan = scanMp4(file);
            REQUIRE(scan);
            CHECK(scan->state != Mp4State::empty);
        }
    }
}

TEST_CASE("other files are left alone") {
    const Bytes text{'h', 'e', 'l', 'l', 'o', ' ', 't', 'h', 'e', 'r', 'e'};
    const Bytes otherMp4{0, 0, 0, 16, 'f', 't', 'y', 'p', 'm', 'p', '4', '2', 0, 0, 0, 0, 0, 0, 0, 8, 'w', 'i', 'd', 'e', 0, 0, 0, 0};
    for (const Bytes& bytes : {text, otherMp4}) {
        MemoryFile file = holding(bytes);
        const auto scan = repairMp4(file);
        REQUIRE(scan);
        CHECK(scan->state == Mp4State::notOurs);
        CHECK(*file.data == bytes);
    }
}

TEST_CASE("a start that has lost its sound track is not repaired into a silent video") {
    const Bytes soundTrack{'s', 'o', 'u', 'n'};
    MemoryFile file = holding(recorded(false));
    const auto found = std::ranges::search(*file.data, soundTrack);
    REQUIRE_FALSE(found.empty());
    found.front() ^= 1;
    const Bytes before = *file.data;
    const auto scan = repairMp4(file);
    REQUIRE(scan);
    CHECK(scan->state == Mp4State::notOurs);
    CHECK(*file.data == before);
}

TEST_CASE("files of others that begin like ours are left alone") {
    const Bytes ours = recorded(true);
    const Bytes ftyp = slice(ours, 0, 40), gap = box("free", Bytes(8, 0)), payload(300, 0x55);
    const Bytes index = slice(ours, kEnds[2], std::ssize(ours) - kEnds[2]);  // a moov box that can be read
    const Bytes otherMoov = box("moov", box("mvhd", Bytes(100, 1)));
    const Bytes unknownSize{0, 0, 0, 1, 'm', 'd', 'a', 't', 0, 0, 0, 0, 0, 0, 0, 0};
    const Bytes wide{0, 0, 0, 1, 'm', 'd', 'a', 't', 0, 0, 0, 0, 0, 0, 0x01, 0x3c};  // 16 + 300
    const Bytes toTheEnd{0, 0, 0, 0, 'm', 'd', 'a', 't'};
    const Bytes otherFragment = joined({box("moof", box("mfhd", Bytes(8, 1))), box("mdat", payload)});
    struct Case {
        std::string what;
        Bytes bytes;
    };
    const Case cases[] = {
        {"finished, with a box behind the index", joined({ftyp, wide, payload, index, gap})},
        {"finished, with an index of another kind", joined({ftyp, wide, payload, otherMoov})},
        {"interrupted, the size was never filled in", joined({ftyp, unknownSize, payload})},
        {"data up to the end of the file", joined({ftyp, toTheEnd, payload})},
        {"the index first", joined({ftyp, gap, index, box("mdat", payload)})},
        {"the index first, of another kind", joined({ftyp, gap, otherMoov, box("mdat", payload)})},
        {"an index of another kind and nothing else", joined({ftyp, gap, box("moov", box("mvhd", Bytes{1, 1, 1, 1, 0, 0}))})},
        {"no index behind the free box", joined({ftyp, gap, box("mdat", payload)})},
        {"no index behind the free box, interrupted", slice(joined({ftyp, gap, box("mdat", payload)}), 0, 300)},
        {"fragments of another kind", joined({ftyp, gap, index, otherFragment, otherFragment})},
    };
    for (const Case& c : cases) {
        CAPTURE(c.what);
        MemoryFile file = holding(c.bytes);
        const auto scan = repairMp4(file);
        REQUIRE(scan);
        CHECK(scan->state == Mp4State::notOurs);
        CHECK(*file.data == c.bytes);
    }
}
