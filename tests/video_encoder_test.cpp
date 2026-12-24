#include "android/video_encoder.hpp"

#include <doctest/doctest.h>

#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "codecs/listen.hpp"
#include "codecs/stand_in.hpp"
#include "core/pacer.hpp"
#include "core/segments.hpp"
#include "support/fake_media.hpp"
#include "support/freeze.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

constexpr Nanos kZero = 86'400 * kSecond + 123'456'789;  // a phone that has been on for a day

VideoEncoder::Options options() {
    return {.name = "c2.test.avc", .size = {1920, 1080}, .fps = 60, .bitrate = 13'685'760, .high = true, .vbr = true};
}

// What the encoder says before its first packet.
Answer format(Settings more = {}) {
    Settings settings{{"width", 1920}, {"height", 1080}, {"csd-0", withStartCodes({kSps})}, {"csd-1", withStartCodes({kPps})}};
    for (const auto& [name, value] : more) settings[name] = value;
    return {.number = -2, .format = settings};
}
Answer formatWithOnlySps() { return {.number = -2, .format = {{"width", 1920}, {"height", 1080}, {"csd-0", withStartCodes({kSps})}}}; }
Answer formatWithoutSets() { return {.number = -2, .format = {{"width", 1920}, {"height", 1080}}}; }

std::int64_t microsOf(std::int64_t slot, int fps = 60) { return (kZero + slotTime(slot, fps)) / 1000; }

Answer picture(std::int64_t slot, bool key = false) {
    return {.data = fakePicture(int(slot), key), .micros = microsOf(slot), .flags = key ? kKey : 0};
}

// Settings in a buffer of their own, which is no picture.
Answer settingsBuffer(std::initializer_list<Bytes> sets) { return {.data = withStartCodes(sets), .flags = kConfig}; }

// A key frame with parameter sets before the picture.
Answer keyWith(std::int64_t slot, std::initializer_list<Bytes> sets) {
    Answer answer = picture(slot, true);
    const Bytes before = withStartCodes(sets);
    answer.data.insert(answer.data.begin(), before.begin(), before.end());
    return answer;
}

// An open encoder and everything that has come out of it.
struct Fixture {
    Listener listener;
    std::unique_ptr<VideoEncoder> encoder;
    std::vector<VideoPacket> packets;
    std::vector<VideoHeader> headers;  // as they were at each packet

    explicit Fixture(int android = 34, const VideoEncoder::Options& asked = options()) {
        codecs() = {};
        codecs().android = android;
        codecs().names = {"c2.test.avc"};
        Result<std::unique_ptr<VideoEncoder>> opened = VideoEncoder::open(asked);
        REQUIRE(opened);
        encoder = std::move(*opened);
        encoder->setZero(kZero);
    }
    VideoEncoder::Sink sink() {
        return [this](VideoPacket&& packet) {
            REQUIRE(encoder->header());
            headers.push_back(*encoder->header());
            packets.push_back(std::move(packet));
        };
    }
    Status drain(Nanos wait = 0) { return encoder->drain(wait, sink()); }
    Status give(const std::vector<Answer>& answers) {
        codecs().output.assign(answers.begin(), answers.end());
        return drain();
    }
    void handIn(std::int64_t first, std::int64_t last) {
        for (std::int64_t slot = first; slot <= last; slot += 1) encoder->handedIn(slot);
    }
};

// What the file writer says to this header.
Status fileCanBeginWith(const VideoHeader& header) {
    struct NoFiles : SegmentStore {
        Result<std::unique_ptr<File>> begin(std::uint64_t) override { return std::unexpected("no files here"); }
        bool wanted(std::uint64_t) override { return false; }
        void ended(const SegmentResult&) override {}
    } none;
    return SegmentWriter(none).startVideo(header);
}

bool nothingLeft() { return codecs().alive == 0 && codecs().windows == 0; }

Colour colourOf(int android, const Settings& settings) {
    Fixture f(android);
    f.handIn(0, 0);
    REQUIRE(f.give({format(settings), picture(0, true)}));
    return f.encoder->header()->colour;
}

}  // namespace

TEST_CASE("video encoder: only from Android 8 on") {
    codecs() = {};
    codecs().names = {"c2.test.avc"};
    CHECK(videoEncoderPossible());
    codecs().android = 26;
    CHECK(videoEncoderPossible());
    codecs().android = 25;
    CHECK_FALSE(videoEncoderPossible());
    CHECK_FALSE(VideoEncoder::open(options()));
    CHECK(codecs().steps.empty());
}

TEST_CASE("video encoder: asks for everything at first") {
    {
        const Fixture f;
        const Settings all{{"mime", "video/avc"}, {"width", 1920}, {"height", 1080}, {"color-format", 0x7F000789}, {"bitrate", 13'685'760},
                           {"frame-rate", 60}, {"i-frame-interval", 1}, {"bitrate-mode", 1}, {"profile", 8}, {"level", 0x2000},
                           {"color-standard", 1}, {"color-range", 2}, {"color-transfer", 3}, {"priority", 0}, {"max-bframes", 0}};
        REQUIRE(codecs().configured.size() == 1);
        CHECK(codecs().configured[0] == all);
        CHECK(f.encoder->window() != nullptr);
        CHECK(f.encoder->description().contains("c2.test.avc"));
        CHECK(f.encoder->description().contains("1920x1080"));
        CHECK(f.encoder->description().contains("all keys"));
    }
    CHECK(codecs().steps == std::vector<std::string>{"made c2.test.avc", "stop", "delete", "release window"});
    CHECK(nothingLeft());

    VideoEncoder::Options plain = options();
    plain.high = false;
    plain.vbr = false;
    const Fixture f(34, plain);
    CHECK_FALSE(codecs().configured[0].contains("bitrate-mode"));
    CHECK_FALSE(codecs().configured[0].contains("profile"));
    CHECK_FALSE(codecs().configured[0].contains("level"));
    CHECK(codecs().configured[0].contains("color-standard"));
}

TEST_CASE("video encoder: the level in Android's numbers") {
    for (const auto& [size, level] : {std::pair{Size{640, 360}, 0x200}, std::pair{Size{1280, 720}, 0x400}, std::pair{Size{2400, 1080}, 0x8000}}) {
        VideoEncoder::Options asked = options();
        asked.size = size;
        asked.bitrate = 2'000'000;
        const Fixture f(34, asked);
        CHECK(std::get<int>(codecs().configured[0].at("level")) == level);
    }
}

TEST_CASE("video encoder: refused settings are left out step by step") {
    const Settings bare{{"mime", "video/avc"}, {"width", 1920}, {"height", 1080}, {"color-format", 0x7F000789}, {"bitrate", 13'685'760},
                        {"frame-rate", 60}, {"i-frame-interval", 1}};
    const auto refuse = [](const char* key) {
        return [key](const Settings& settings) { return settings.contains(key) ? AMEDIA_ERROR_UNSUPPORTED : AMEDIA_OK; };
    };
    codecs() = {};
    codecs().names = {"c2.test.avc"};
    const Listener listener;
    SUBCASE("the profile") {
        codecs().configure = refuse("profile");
        const auto opened = VideoEncoder::open(options());
        REQUIRE(opened);
        REQUIRE(codecs().configured.size() == 2);
        CHECK_FALSE(codecs().configured[1].contains("level"));
        CHECK(codecs().configured[1].contains("color-standard"));
        CHECK((*opened)->description().contains("without profile"));
        CHECK((*opened)->description().contains("all keys"));  // and what became of them
        CHECK(Listener::count(std::to_string(AMEDIA_ERROR_UNSUPPORTED)) == 1);
        // The refused one is gone before the next is made: some phones have only one.
        CHECK(codecs().steps == std::vector<std::string>{"made c2.test.avc", "stop", "delete", "made c2.test.avc"});
    }
    SUBCASE("everything that is not needed") {
        codecs().configure = refuse("priority");
        const auto opened = VideoEncoder::open(options());
        REQUIRE(opened);
        REQUIRE(codecs().configured.size() == 3);
        CHECK(codecs().configured[2] == bare);
        CHECK((*opened)->description().contains("bare minimum"));
    }
    SUBCASE("the same settings are not tried twice") {
        codecs().configure = refuse("priority");
        VideoEncoder::Options plain = options();
        plain.high = false;
        CHECK(VideoEncoder::open(plain));
        CHECK(codecs().configured.size() == 2);
    }
    SUBCASE("nothing helps") {
        int asked = 0;
        codecs().configure = [&](const Settings&) { return media_status_t(-20'000 - (asked += 1)); };
        const auto opened = VideoEncoder::open(options());
        REQUIRE_FALSE(opened);
        for (const char* answer : {"c2.test.avc", "-20001", "-20002", "-20003"}) CHECK(opened.error().contains(answer));
    }
    SUBCASE("no input surface") {
        codecs().surface = AMEDIA_ERROR_INVALID_OPERATION;
        CHECK_FALSE(VideoEncoder::open(options()));
        CHECK(codecs().configured.size() == 3);
    }
    SUBCASE("it does not start") {
        codecs().start = AMEDIA_ERROR_UNKNOWN;
        CHECK_FALSE(VideoEncoder::open(options()));
        CHECK(codecs().configured.size() == 3);
    }
    CHECK(nothingLeft());
}

TEST_CASE("video encoder: by its name, or the one that Android chooses") {
    codecs() = {};
    codecs().names = {"c2.test.avc"};
    VideoEncoder::Options asked = options();
    asked.name = "c2.gone.avc";
    const auto gone = VideoEncoder::open(asked);
    REQUIRE_FALSE(gone);
    CHECK(gone.error().contains("c2.gone.avc"));

    asked.name = "";
    CHECK_FALSE(VideoEncoder::open(asked));
    codecs().typeName = "OMX.any.avc";
    const auto any = VideoEncoder::open(asked);
    REQUIRE(any);
    CHECK((*any)->description().contains("OMX.any.avc"));
}

TEST_CASE("video encoder: packets come out in their slots, after the header") {
    Fixture f;
    f.handIn(0, 2);
    CHECK(f.encoder->inFlight() == 3);
    CHECK_FALSE(f.encoder->header());
    // The settings may also come as a buffer of their own, which is no picture.
    const Answer config{.data = parameterSets(), .flags = kConfig};
    REQUIRE(f.give({format({{"color-standard", 1}}), config, {.number = -3}, picture(0, true), picture(1), picture(2)}));
    REQUIRE(f.packets.size() == 3);
    for (int i = 0; i < 3; i += 1) {
        CHECK(f.packets[std::size_t(i)].data == fakePicture(i, i == 0));
        CHECK(f.packets[std::size_t(i)].time == slotTime(i, 60));
        CHECK(f.packets[std::size_t(i)].key == (i == 0));
    }
    CHECK(f.headers[0] == VideoHeader{.size = {1920, 1080}, .fps = 60, .colour = {}, .parameterSets = parameterSets()});
    CHECK(f.encoder->inFlight() == 0);
    CHECK(codecs().buffersOut == 0);
    CHECK(f.encoder->description().contains("color-standard: 1"));
}

TEST_CASE("video encoder: whole microseconds do not move a picture") {
    for (const int fps : {30, 60}) {
        VideoEncoder::Options asked = options();
        asked.fps = fps;
        Fixture f(34, asked);
        codecs().output = {format()};
        for (std::int64_t slot = 0; slot < 432'000; slot += 997) {  // two hours at 60
            f.encoder->handedIn(slot);
            codecs().output.push_back({.data = {1}, .micros = microsOf(slot, fps)});
        }
        REQUIRE(f.drain());
        std::int64_t slot = 0;
        for (const VideoPacket& packet : f.packets) {
            REQUIRE(packet.time == slotTime(slot, fps));
            slot += 997;
        }
        CHECK(slot >= 432'000);
    }
}

TEST_CASE("video encoder: parameter sets that do not come with the format") {
    Fixture f;
    f.handIn(0, 0);
    SUBCASE("but in a buffer") {
        REQUIRE(f.give({formatWithoutSets(), {.data = parameterSets(), .flags = kConfig}, picture(0, true)}));
        CHECK(f.headers[0].parameterSets == parameterSets());
    }
    SUBCASE("but in a second format") {
        REQUIRE(f.give({formatWithoutSets(), format(), picture(0, true)}));
        CHECK(f.headers[0].parameterSets == parameterSets());
    }
    SUBCASE("but in the first picture") {
        REQUIRE(f.give({formatWithoutSets(), keyWith(0, {kSps, kPps})}));
        CHECK(f.headers[0].parameterSets == parameterSets());
        CHECK(f.packets[0].data == keyWith(0, {kSps, kPps}).data);
    }
    SUBCASE("and no word about a format at all") {
        REQUIRE(f.give({picture(0, true)}));
        CHECK(f.headers[0].size == Size{1920, 1080});
    }
}

TEST_CASE("video encoder: parameter sets in several pieces") {
    const Bytes otherSps{0x67, 0x64, 0x00, 0x33, 0xbb};
    Fixture f;
    f.handIn(0, 0);
    Bytes expected = parameterSets();
    SUBCASE("two buffers") {
        REQUIRE(f.give({formatWithoutSets(), settingsBuffer({kSps}), settingsBuffer({kPps}), picture(0, true)}));
    }
    SUBCASE("two buffers, the PPS first") {
        REQUIRE(f.give({formatWithoutSets(), settingsBuffer({kPps}), settingsBuffer({kSps}), picture(0, true)}));
    }
    SUBCASE("the format has the SPS, and two buffers follow") {
        REQUIRE(f.give({formatWithOnlySps(), settingsBuffer({kSps}), settingsBuffer({kPps}), picture(0, true)}));
    }
    SUBCASE("the format has an older SPS than the buffer with both") {
        REQUIRE(f.give({formatWithOnlySps(), settingsBuffer({otherSps, kPps}), picture(0, true)}));
        expected = withStartCodes({otherSps, kPps});  // this PPS belongs to that SPS
    }
    SUBCASE("the format has an older SPS than the first of two buffers") {
        REQUIRE(f.give({formatWithOnlySps(), settingsBuffer({otherSps}), settingsBuffer({kPps}), picture(0, true)}));
        expected = withStartCodes({otherSps, kPps});
    }
    REQUIRE(f.packets.size() == 1);
    CHECK(f.headers[0].parameterSets == expected);
    CHECK(fileCanBeginWith(f.headers[0]));
    CHECK(Listener::count("parameter sets") == 0);
}

TEST_CASE("video encoder: other parameter sets in a buffer between two pictures are told once") {
    const Bytes otherSps{0x67, 0x64, 0x00, 0x33, 0xbb};
    Fixture f;
    f.handIn(0, 3);
    REQUIRE(f.give({format(), settingsBuffer({kSps, kPps}), picture(0, true), settingsBuffer({kSps, kPps}), picture(1)}));
    CHECK(Listener::count("parameter sets") == 0);
    REQUIRE(f.give({settingsBuffer({otherSps, kPps}), picture(2, true), settingsBuffer({otherSps, kPps}), picture(3, true)}));
    CHECK(Listener::count("parameter sets") == 1);
    CHECK(Listener::count("67640020aa") == 1);
    CHECK(Listener::count("67640033bb") == 1);
    CHECK(f.packets.size() == 4);
    CHECK(f.packets[2].data == fakePicture(2, true));
    CHECK(f.encoder->header() == f.headers[0]);  // the files have begun with it
}

TEST_CASE("video encoder: colours as the output format tells them") {
    CHECK(colourOf(34, {{"color-standard", 1}, {"color-range", 2}}) == Colour{});
    CHECK(colourOf(34, {{"color-standard", 2}, {"color-range", 2}}) == Colour{5, 6, 5, false});
    CHECK(colourOf(34, {{"color-standard", 4}, {"color-range", 1}}) == Colour{6, 6, 6, true});
    CHECK(colourOf(34, {}) == Colour{});
    CHECK(colourOf(27, {{"color-standard", 4}}) == Colour{6, 6, 6, false});
    CHECK(colourOf(26, {{"color-standard", 4}, {"color-range", 1}}) == Colour{});  // Android 8.0 only repeats what it was asked for
}

TEST_CASE("video encoder: the format may come again") {
    Fixture f;
    f.handIn(0, 9);
    REQUIRE(f.give({format(), picture(0, true), format(), picture(1), {.number = -2, .format = {}}, picture(2)}));
    CHECK(Listener::count("parameter sets") == 0);
    const Answer changed = format({{"csd-1", withStartCodes({{0x68, 0xee, 0x01}})}, {"color-standard", 4}});
    REQUIRE(f.give({changed, picture(3), changed, picture(4)}));
    CHECK(f.packets.size() == 5);
    CHECK(f.encoder->header() == f.headers[0]);  // the files have begun with it
    CHECK(Listener::count("68ee3c80") == 1);
    CHECK(Listener::count("68ee01") == 1);

    const Status small = f.give({format({{"width", 1280}}), picture(5)});
    REQUIRE_FALSE(small);
    CHECK(small.error().contains("1280x1080"));
    CHECK(f.packets.size() == 5);
}

TEST_CASE("video encoder: a key frame with other parameter sets is told once and passed on") {
    const Bytes otherSps{0x67, 0x64, 0x00, 0x33, 0xbb};
    const Bytes otherPps{0x68, 0xee, 0x01};
    Fixture f;
    f.handIn(0, 5);
    SUBCASE("than the format") {
        REQUIRE(f.give({format(), keyWith(0, {kSps, kPps}), keyWith(1, {kPps}), keyWith(2, {})}));
        CHECK(Listener::count("parameter sets") == 0);
        REQUIRE(f.give({keyWith(3, {otherSps, kPps}), keyWith(4, {otherPps})}));
        CHECK(Listener::count("67640020aa") == 1);
        CHECK(Listener::count("67640033bb") == 1);
        CHECK(Listener::count("68ee01") == 0);
        CHECK(f.packets.size() == 5);
        CHECK(f.packets[3].data == keyWith(3, {otherSps, kPps}).data);
    }
    SUBCASE("than the format, only the PPS") {
        REQUIRE(f.give({format(), keyWith(0, {otherPps})}));
        CHECK(Listener::count("68ee01") == 1);
    }
    SUBCASE("than the first picture, when the format had none") {
        REQUIRE(f.give({formatWithoutSets(), keyWith(0, {kSps, kPps}), keyWith(1, {kSps, otherPps})}));
        CHECK(Listener::count("68ee3c80") == 1);
        CHECK(Listener::count("68ee01") == 1);
    }
    CHECK(Listener::count("parameter sets") == 1);
}

TEST_CASE("video encoder: an error is final") {
    for (const ssize_t number : {ssize_t(-10'000), ssize_t(-4), ssize_t(1000), ssize_t(1100), ssize_t(1101)}) {
        CAPTURE(number);
        Fixture f;
        f.handIn(0, 5);
        const Status stopped = f.give({format(), picture(0, true), {.number = number}, picture(1)});
        REQUIRE_FALSE(stopped);
        CHECK(stopped.error().contains(std::to_string(number)));
        CHECK(f.packets.size() == 1);
        // Nothing more comes out, nobody waits for it, and the reason stays the same.
        const Nanos before = steadyNow();
        CHECK(f.drain(10 * kSecond) == stopped);
        CHECK(f.encoder->finish(10 * kSecond, f.sink()) == stopped);
        CHECK(steadyNow() - before < 5 * kSecond);
        CHECK(codecs().ends == 0);
        CHECK(f.packets.size() == 1);
        f.encoder.reset();
        CHECK(nothingLeft());
    }
}

TEST_CASE("video encoder: times that do not rise are an error") {
    for (const std::int64_t slot : {4, 3, 0, -1}) {
        CAPTURE(slot);
        Fixture f;
        f.handIn(0, 5);
        Answer wrong = picture(4);
        wrong.micros = microsOf(slot);
        CHECK_FALSE(f.give({format(), picture(0, true), picture(2), picture(4), wrong, picture(5)}));
        CHECK(f.packets.size() == 3);
        CHECK_FALSE(f.drain());
        CHECK(f.packets.size() == 3);
        CHECK(codecs().buffersOut == 0);
    }
    Fixture f;
    f.handIn(0, 0);
    CHECK_FALSE(f.give({format(), {.data = {1}, .micros = INT64_MIN}}));
}

TEST_CASE("video encoder: pictures that it dropped are forgotten when a later one comes out") {
    Fixture f;
    f.handIn(0, 7);
    CHECK(f.encoder->inFlight() == VideoEncoder::kMostInFlight);
    REQUIRE(f.give({format(), picture(0, true)}));
    CHECK(f.encoder->inFlight() == 7);
    REQUIRE(f.give({picture(5)}));
    CHECK(f.encoder->inFlight() == 2);
}

TEST_CASE("video encoder: waits for the first piece only, and not longer than told") {
    Fixture f;
    f.handIn(0, 0);
    Nanos before = steadyNow();
    REQUIRE(f.drain(50 * kMillisecond));
    CHECK(steadyNow() - before >= 50 * kMillisecond);
    CHECK(steadyNow() - before < kSecond);
    codecs().output = {format(), picture(0, true)};
    before = steadyNow();
    REQUIRE(f.drain(10 * kSecond));
    CHECK(steadyNow() - before < 5 * kSecond);
}

TEST_CASE("video encoder: silent for more than three seconds with pictures inside") {
    Fixture f;
    REQUIRE(f.give({format()}));
    const Nanos begun = steadyNow();
    f.handIn(0, 7);
    // Slow is not silent: it gives a picture every 900 ms, and the last ones wait for longer than three seconds.
    for (const std::int64_t slot : {0, 1, 2, 3}) {
        while (steadyNow() < begun + (slot + 1) * 900 * kMillisecond) REQUIRE(f.drain(10 * kMillisecond));
        REQUIRE(f.give({picture(slot, slot == 0)}));
    }
    const Nanos last = steadyNow();
    Status silent;
    while (silent && steadyNow() < last + 10 * kSecond) silent = f.drain(10 * kMillisecond);
    REQUIRE_FALSE(silent);
    CHECK(steadyNow() - last >= 3 * kSecond);
    CHECK(silent.error().contains("4 pictures"));
    CHECK(f.encoder->gaveUp());
}

TEST_CASE("video encoder: time in which the process was frozen is no silence") {
    Fixture f;
    f.handIn(0, 2);
    REQUIRE(f.give({format(), picture(0, true)}));
    // After the thaw it still needs a moment before it gives what is ready.
    Answer late = picture(1);
    late.notBefore = steadyNow() + 4200 * kMillisecond;
    codecs().output = {late};
    {
        const Freeze freeze(50 * kMillisecond, 4 * kSecond);
        while (f.packets.size() < 2) REQUIRE(f.drain(10 * kMillisecond));
    }
    const Nanos last = steadyNow();
    Status silent;
    while (silent && steadyNow() < last + 10 * kSecond) silent = f.drain(10 * kMillisecond);
    CHECK_FALSE(silent);
    CHECK(steadyNow() - last >= 3 * kSecond);
}

TEST_CASE("video encoder: it may be silent when nothing is inside") {
    Fixture f;
    f.handIn(0, 0);
    REQUIRE(f.give({format(), picture(0, true)}));
    const Nanos begun = steadyNow();
    while (steadyNow() < begun + 3200 * kMillisecond) REQUIRE(f.drain(50 * kMillisecond));
}

TEST_CASE("video encoder: key frames are asked for until one comes in the right slot") {
    Fixture f;
    f.handIn(0, 9);
    REQUIRE(f.give({format(), picture(0, true)}));
    CHECK(codecs().wishes == 0);
    f.encoder->wantKeyFrame(10);
    const Nanos asked = steadyNow();
    CHECK(codecs().wishes == 1);
    f.handIn(10, 14);
    REQUIRE(f.give({picture(8, true), picture(9)}));  // it landed on an older picture
    CHECK(codecs().wishes == 1);
    while (steadyNow() < asked + KeyFrameWish::kAskAgain) REQUIRE(f.drain(5 * kMillisecond));
    REQUIRE(f.give({picture(10)}));
    CHECK(codecs().wishes == 2);
    REQUIRE(f.give({picture(11), picture(12, true)}));
    CHECK(codecs().wishes == 2);

    // The regular one, when so many pictures were left out that the encoder does not make it in time.
    f.encoder->handedIn(86);
    CHECK(codecs().wishes == 2);
    f.encoder->handedIn(87);
    CHECK(codecs().wishes == 3);
    f.encoder->handedIn(88);
    CHECK(codecs().wishes == 3);
}

TEST_CASE("video encoder: a refused wish for a key frame is told once and is no error") {
    Fixture f;
    codecs().wish = AMEDIA_ERROR_UNSUPPORTED;
    f.encoder->wantKeyFrame(0);
    f.encoder->wantKeyFrame(1);
    CHECK(codecs().wishes == 2);
    CHECK(Listener::count("key frame") == 1);
}

TEST_CASE("video encoder: finishing passes on everything up to the end") {
    Fixture f;
    f.handIn(0, 3);
    REQUIRE(f.give({format(), picture(0, true)}));
    SUBCASE("the end comes with the last picture") {
        codecs().onEnd = [] {
            Answer last = picture(3);
            last.flags = kEnd;
            codecs().output = {picture(1), picture(2), last};
        };
    }
    SUBCASE("the end comes in an empty buffer") {
        codecs().onEnd = [] { codecs().output = {picture(1), picture(2), picture(3), {.flags = kEnd}}; };
    }
    const Nanos before = steadyNow();
    CHECK(f.encoder->finish(10 * kSecond, f.sink()));
    CHECK(steadyNow() - before < 5 * kSecond);
    CHECK(f.packets.size() == 4);
    CHECK(f.encoder->inFlight() == 0);
    CHECK(f.encoder->finish(kSecond, f.sink()));  // a second time is harmless
    CHECK(f.drain());
    CHECK(codecs().ends == 1);
    CHECK(codecs().buffersOut == 0);
    CHECK(Listener::count("ended") == 0);
    f.encoder->handedIn(4);
    CHECK_FALSE(f.drain());  // nobody would get this picture
}

TEST_CASE("video encoder: an end that nobody asked for is an error at the moment it is seen") {
    Fixture f;
    f.handIn(0, 3);
    Status stopped;
    std::string inside = "2 pictures";
    SUBCASE("in an empty buffer") { stopped = f.give({format(), picture(0, true), picture(1), {.flags = kEnd}, picture(2)}); }
    SUBCASE("with a picture, which is passed on") {
        Answer last = picture(1);
        last.flags = kEnd;
        stopped = f.give({format(), picture(0, true), last, picture(2)});
    }
    SUBCASE("with nothing inside") {
        stopped = f.give({format(), picture(0, true), picture(3), {.flags = kEnd}});
        inside = "0 pictures";
    }
    SUBCASE("just before finishing") {
        codecs().output = {format(), picture(0, true), picture(1), {.flags = kEnd}};
        stopped = f.encoder->finish(10 * kSecond, f.sink());
    }
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().contains("ended by itself"));
    CHECK(stopped.error().contains(inside));
    CHECK(f.packets.size() == 2);
    CHECK(f.drain() == stopped);
    CHECK(f.encoder->finish(10 * kSecond, f.sink()) == stopped);
    CHECK(f.packets.size() == 2);
    CHECK(codecs().ends == 0);
    CHECK(Listener::count("ended by itself") == 1);
    CHECK(Listener::count(inside) == 1);
}

TEST_CASE("video encoder: a picture that was never handed in is an error") {
    for (const std::int64_t slot : {3, 4, 5000}) {
        CAPTURE(slot);
        Fixture f;
        f.handIn(0, 2);
        const Status stopped = f.give({format(), picture(0, true), picture(slot), picture(slot + 1)});
        REQUIRE_FALSE(stopped);
        CHECK(stopped.error().contains("slot " + std::to_string(slot)));
        CHECK(f.packets.size() == 1);
        f.handIn(3, 3);
        CHECK(f.drain() == stopped);
        CHECK(f.encoder->finish(10 * kSecond, f.sink()) == stopped);
        CHECK(codecs().buffersOut == 0);
    }
    Fixture f;
    CHECK_FALSE(f.give({format(), picture(0, true)}));  // not a single one was
    CHECK(f.packets.empty());
}

TEST_CASE("video encoder: the newest picture that was handed in is no error, also when it comes alone") {
    Fixture f;
    f.handIn(0, 7);
    CHECK(f.give({format(), picture(7, true)}));
    CHECK(f.packets.size() == 1);
}

TEST_CASE("video encoder: the end without a single packet") {
    Fixture f;
    f.handIn(0, 2);
    codecs().onEnd = [] { codecs().output = {{.flags = kEnd}}; };
    CHECK(f.encoder->finish(10 * kSecond, f.sink()));
    CHECK(f.packets.empty());
    CHECK_FALSE(f.encoder->header());
}

TEST_CASE("video encoder: an end that is never confirmed") {
    Fixture f;
    f.handIn(0, 3);
    REQUIRE(f.give({format(), picture(0, true)}));
    SUBCASE("silence") {
        codecs().onEnd = [] { codecs().output = {picture(1), picture(2)}; };
        const Nanos before = steadyNow();
        CHECK_FALSE(f.encoder->finish(200 * kMillisecond, f.sink()));
        CHECK(steadyNow() - before >= 200 * kMillisecond);
        CHECK(steadyNow() - before < 2 * kSecond);
        CHECK(f.packets.size() == 3);
        CHECK(f.encoder->gaveUp());
    }
    SUBCASE("the signal is refused") {
        codecs().end = AMEDIA_ERROR_INVALID_OPERATION;
        codecs().output = {picture(1)};
        CHECK_FALSE(f.encoder->finish(200 * kMillisecond, f.sink()));
        CHECK(f.packets.size() == 2);
        CHECK_FALSE(f.encoder->gaveUp());
    }
    SUBCASE("taken away") {
        codecs().onEnd = [] { codecs().output = {picture(1), {.number = 1101}}; };
        const Status finished = f.encoder->finish(10 * kSecond, f.sink());
        REQUIRE_FALSE(finished);
        CHECK(finished.error().contains("1101"));
        CHECK(f.packets.size() == 2);
        CHECK_FALSE(f.encoder->gaveUp());
    }
    f.encoder.reset();
    CHECK(nothingLeft());
}

TEST_CASE("video encoder: at the end a slow one is waited for as long as it goes on giving pictures") {
    constexpr Nanos kAtMost = 300 * kMillisecond;
    constexpr Nanos kEach = kAtMost * 9 / 10;
    Fixture f;
    f.handIn(0, 6);
    REQUIRE(f.give({format(), picture(0, true)}));
    // One answer after each `kEach`, counted from the question.
    static std::vector<Answer> answers;
    const auto after = [](std::vector<Answer> all) {
        answers = std::move(all);
        codecs().onEnd = [] {
            Nanos time = steadyNow();
            for (Answer& answer : answers) {
                answer.notBefore = time += kEach;
                codecs().output.push_back(answer);
            }
        };
    };
    const Nanos asked = steadyNow();
    SUBCASE("all of them come") {
        after({picture(1), picture(2), picture(3), picture(4), picture(5), picture(6), {.flags = kEnd}});
        CHECK(f.encoder->finish(kAtMost, f.sink()));
        CHECK(steadyNow() - asked >= 7 * kEach);
        CHECK(f.packets.size() == 7);
        CHECK(f.encoder->inFlight() == 0);
        CHECK_FALSE(f.encoder->gaveUp());
    }
    SUBCASE("until nothing comes any more") {
        after({picture(1), picture(2), picture(3), picture(4)});
        const Status finished = f.encoder->finish(kAtMost, f.sink());
        const Nanos took = steadyNow() - asked;
        REQUIRE_FALSE(finished);
        CHECK(took >= 4 * kEach + kAtMost);
        CHECK(took < 4 * kEach + kAtMost + kSecond);
        CHECK(finished.error().contains("nothing came for 300 ms"));
        CHECK(finished.error().contains("2 pictures are lost"));
        CHECK(f.packets.size() == 5);
        CHECK(f.encoder->gaveUp());
    }
    SUBCASE("a new format is no picture") {
        after(std::vector<Answer>(20, format()));
        CHECK_FALSE(f.encoder->finish(kAtMost, f.sink()));
        CHECK(steadyNow() - asked >= kAtMost);
        CHECK(steadyNow() - asked < kAtMost + kSecond);
        CHECK(f.packets.size() == 1);
        CHECK(f.encoder->gaveUp());
    }
}

TEST_CASE("video encoder: a freeze of the process while it is waited for at the end") {
    constexpr Nanos kAtMost = 2 * kSecond;
    constexpr Nanos kFrozen = 3 * kSecond;
    static Nanos ready;
    Fixture f;
    f.handIn(0, 2);
    REQUIRE(f.give({format(), picture(0, true)}));
    const Nanos asked = steadyNow();
    // Nearly all of the time is over when the freeze begins. What is ready then takes a moment to come after it.
    const Freeze freeze(1900 * kMillisecond, kFrozen);
    ready = asked + 1900 * kMillisecond + kFrozen + 200 * kMillisecond;
    SUBCASE("the rest comes after it") {
        codecs().onEnd = [] {
            codecs().output = {picture(1), picture(2), {.flags = kEnd}};
            codecs().output.front().notBefore = ready;
        };
        CHECK(f.encoder->finish(kAtMost, f.sink()));
        CHECK(f.packets.size() == 3);
        CHECK_FALSE(f.encoder->gaveUp());
    }
    SUBCASE("nothing comes any more") {
        CHECK_FALSE(f.encoder->finish(kAtMost, f.sink()));
        CHECK(steadyNow() - ready < kSecond);
        CHECK(f.encoder->gaveUp());
    }
}

TEST_CASE("video encoder: nothing to finish when it never got a picture") {
    Fixture f;
    const Nanos before = steadyNow();
    CHECK(f.encoder->finish(10 * kSecond, f.sink()));
    CHECK(steadyNow() - before < 5 * kSecond);
    CHECK(codecs().ends == 0);
}
