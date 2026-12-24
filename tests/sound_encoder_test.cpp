#include "android/sound_encoder.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "codecs/listen.hpp"
#include "codecs/stand_in.hpp"
#include "support/fake_media.hpp"
#include "support/freeze.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

constexpr const char* kNew = "c2.android.aac.encoder";
constexpr const char* kOld = "OMX.google.aac.encoder";

// Makes a packet of every 1024 samples, as an encoder does: number n is fakeSound(n).
struct PretendAac {
    int packets = 0;
    bool told = false;

    void work() {
        if (!told) codecs().output.push_back({.number = -2, .format = {{"csd-0", kAac48}}});
        told = true;
        while (std::size_t(packets + 1) * 1024 * 2 <= codecs().samples.size()) more();
    }
    void more(std::uint32_t flags = 0) {
        codecs().output.push_back({.data = fakeSound(packets), .flags = flags});
        packets += 1;
    }
};

// An open encoder and everything that has come out of it.
struct Fixture {
    Listener listener;
    PretendAac aac;
    std::unique_ptr<SoundEncoder> encoder;
    std::vector<Bytes> packets;

    explicit Fixture(int rate = 48'000) {
        codecs() = {};
        codecs().names = {kNew};
        codecs().onInput = [this] { aac.work(); };
        codecs().onEnd = [this] { aac.more(kEnd); };  // Android 8 only fills up its last frame, the 2048 samples inside stay there
        Result<std::unique_ptr<SoundEncoder>> opened = SoundEncoder::open(rate);
        REQUIRE(opened);
        encoder = std::move(*opened);
    }
    SoundEncoder::Sink sink() {
        return [this](Bytes&& packet) {
            CHECK(encoder->header());
            packets.push_back(std::move(packet));
        };
    }
    Status encode(std::span<const std::int16_t> samples) { return encoder->encode(samples, sink()); }
    bool inOrder() const {
        for (std::size_t i = 0; i < packets.size(); i += 1) {
            if (packets[i] != fakeSound(int(i))) return false;
        }
        return true;
    }
};

// Stereo samples that differ from their neighbours.
std::vector<std::int16_t> noise(std::size_t samples) {
    std::vector<std::int16_t> all(samples * 2);
    for (std::size_t i = 0; i < all.size(); i += 1) all[i] = std::int16_t(i * 7919);
    return all;
}

}  // namespace

TEST_CASE("sound encoder: Google's by its names, then any other") {
    const auto open = [](std::set<std::string> names, std::string typeName) {
        codecs() = {};
        codecs().names = std::move(names);
        codecs().typeName = std::move(typeName);
        return SoundEncoder::open(48'000);
    };
    const Listener listener;
    {
        const auto opened = open({kNew, kOld}, "OMX.other.aac");
        REQUIRE(opened);
        CHECK((*opened)->description().contains(kNew));
        const Settings all{{"mime", "audio/mp4a-latm"}, {"sample-rate", 48'000}, {"channel-count", 2}, {"bitrate", 192'000}, {"aac-profile", 2}};
        CHECK(codecs().configured == std::vector<Settings>{all});
    }
    {
        const auto opened = open({kOld}, "OMX.other.aac");
        REQUIRE(opened);
        CHECK((*opened)->description().contains(kOld));
        CHECK(Listener::count("delay") == 0);
    }
    {
        const auto opened = open({}, "OMX.other.aac");
        REQUIRE(opened);
        CHECK((*opened)->description().contains("OMX.other.aac"));
        CHECK(Listener::count("OMX.other.aac") == 1);  // its delay is only assumed
    }
    const auto opened = open({}, "");
    REQUIRE_FALSE(opened);
    CHECK(opened.error().contains(kNew));
    CHECK(opened.error().contains(kOld));
}

TEST_CASE("sound encoder: a refusal leaves nothing behind") {
    codecs() = {};
    codecs().names = {kNew, kOld};
    codecs().typeName = "OMX.other.aac";
    SUBCASE("configure") {
        codecs().configure = [](const Settings&) { return AMEDIA_ERROR_UNSUPPORTED; };
    }
    SUBCASE("start") { codecs().start = AMEDIA_ERROR_UNKNOWN; }
    CHECK_FALSE(SoundEncoder::open(44'100));
    CHECK(codecs().configured.size() == 3);
    CHECK(codecs().alive == 0);
}

TEST_CASE("sound encoder: every sample goes in once, with its time") {
    Fixture f(44'100);
    const std::vector<std::int16_t> all = noise(10'000);
    std::span<const std::int16_t> rest = all;
    for (const std::size_t part : {1, 3, 1024, 0, 5000, 3972}) {  // the largest ones need several buffers
        REQUIRE(f.encode(rest.first(part * 2)));
        rest = rest.subspan(part * 2);
    }
    CHECK(rest.empty());
    CHECK(codecs().samples == all);
    REQUIRE(codecs().times.size() >= 4);
    CHECK(codecs().times[0] == 0);
    CHECK(codecs().times[1] == 1'000'000 / 44'100);
    CHECK(codecs().times[2] == 4'000'000 / 44'100);
    CHECK(codecs().times[3] == 1'028'000'000 / 44'100);
    CHECK(std::ranges::is_sorted(codecs().times));
    CHECK(f.packets.size() == 9);
    CHECK(f.inOrder());
    REQUIRE(f.encode(std::span<const std::int16_t>(all).first(1)));  // half a sample is none
    CHECK(codecs().samples == all);
}

TEST_CASE("sound encoder: the header is there before the first packet") {
    Fixture f;
    CHECK_FALSE(f.encoder->header());
    REQUIRE(f.encode(noise(2048)));
    REQUIRE(f.packets.size() == 2);
    REQUIRE(f.encoder->header());
    CHECK(f.encoder->header()->config == kAac48);
    CHECK(f.encoder->header()->delay == 2048);
    // The format may come again, also without the settings.
    codecs().output = {{.number = -2, .format = {}}, {.number = -3}};
    REQUIRE(f.encode(noise(1024)));
    CHECK(f.encoder->header()->config == kAac48);
    CHECK(f.packets.size() == 3);
}

TEST_CASE("sound encoder: settings and empty buffers are no packets") {
    Fixture f;
    f.aac.told = true;
    codecs().output = {{.number = -2, .format = {}}, {.data = kAac44, .flags = kConfig}, {}};
    REQUIRE(f.encode(noise(1024)));
    CHECK(f.packets.size() == 1);
    CHECK(f.encoder->header()->config == kAac44);
}

TEST_CASE("sound encoder: packets without settings are an error") {
    Fixture f;
    f.aac.told = true;
    CHECK_FALSE(f.encode(noise(1024)));
    CHECK(f.packets.empty());
}

TEST_CASE("sound encoder: an end that nobody asked for is an error at the moment it is seen") {
    Fixture f;
    REQUIRE(f.encode(noise(4096)));
    REQUIRE(f.packets.size() == 4);
    codecs().onInput = [] {};
    Status stopped;
    int samples = 0;  // which went in, and have not come out
    SUBCASE("in an empty buffer") {
        f.aac.more();
        codecs().output.push_back({.flags = kEnd});
        f.aac.more();
        stopped = f.encode(noise(1000));
        samples = 4096 - (5 * 1024 - kAacDelay);
    }
    SUBCASE("with a packet, which is passed on") {
        f.aac.more(kEnd);
        f.aac.more();
        stopped = f.encode(noise(1000));
        samples = 4096 - (5 * 1024 - kAacDelay);
    }
    SUBCASE("after the samples went in") {
        codecs().onInput = [&f] { f.aac.more(kEnd); };
        stopped = f.encode(noise(1000));
        samples = 5096 - (5 * 1024 - kAacDelay);
    }
    SUBCASE("while finishing, before it was told") {
        f.aac.more(kEnd);
        stopped = f.encoder->finish(10 * kSecond, f.sink());
        samples = 4096 - (5 * 1024 - kAacDelay);
    }
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().contains("ended by itself"));
    CHECK(stopped.error().contains(std::to_string(samples) + " samples"));
    CHECK(f.packets.size() == 5);
    CHECK(f.inOrder());
    CHECK(f.encode(noise(1000)) == stopped);
    CHECK(f.encoder->finish(10 * kSecond, f.sink()) == stopped);
    CHECK(f.packets.size() == 5);
    CHECK(std::ranges::count(codecs().flags, kEnd) == 0);
    CHECK(Listener::count("ended by itself") == 1);
    CHECK(Listener::count(std::to_string(samples) + " samples") == 1);
}

TEST_CASE("sound encoder: an end before anything came out counts no sample twice") {
    Fixture f;
    f.aac.told = true;
    codecs().onInput = [] {};
    REQUIRE(f.encode(noise(1000)));
    codecs().output = {{.flags = kEnd}};
    const Status stopped = f.encode(noise(10));
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().contains(" 1000 samples"));
}

TEST_CASE("sound encoder: the packets cover the last sample") {
    for (const std::size_t samples : {0, 1, 1023, 1024, 47'999, 48'000}) {
        CAPTURE(samples);
        Fixture f;
        const std::vector<std::int16_t> all = noise(samples);
        REQUIRE(f.encode(all));
        REQUIRE(f.encoder->finish(kSecond, f.sink()));
        CHECK(f.inOrder());
        const std::size_t needed = (samples + kAacDelay + 1023) / 1024;
        CHECK(f.packets.size() >= needed);
        CHECK(f.packets.size() <= needed + 4);
        REQUIRE(codecs().samples.size() == (samples + kFlushSamples) * 2);
        const auto silence = codecs().samples.begin() + std::ptrdiff_t(all.size());
        CHECK(std::equal(all.begin(), all.end(), codecs().samples.begin(), silence));
        CHECK(std::all_of(silence, codecs().samples.end(), [](int sample) { return sample == 0; }));
        CHECK(std::ranges::count(codecs().flags, kEnd) == 1);
        CHECK(codecs().flags.back() == kEnd);
        CHECK(f.encoder->finish(kSecond, f.sink()));  // a second time is harmless
        CHECK(std::ranges::count(codecs().flags, kEnd) == 1);
        CHECK_FALSE(f.encode(noise(10)));
        f.encoder.reset();
        CHECK(codecs().alive == 0);
        CHECK(codecs().buffersOut == 0);
    }
}

TEST_CASE("sound encoder: a second without room loses and moves nothing") {
    Fixture f;
    const std::vector<std::int16_t> all = noise(20'000);
    const std::span<const std::int16_t> samples = all;
    REQUIRE(f.encode(samples.first(10'000)));
    codecs().noRoomBefore = steadyNow() + kSecond;
    REQUIRE(f.encode(samples.subspan(10'000)));
    CHECK(steadyNow() >= codecs().noRoomBefore);
    CHECK(codecs().samples == all);
    CHECK(f.packets.size() == 19);
    CHECK(f.inOrder());
}

TEST_CASE("sound encoder: two seconds without any progress are an error") {
    Fixture f;
    REQUIRE(f.encode(noise(1024)));
    codecs().noRoomBefore = INT64_MAX;
    const Nanos before = steadyNow();
    CHECK_FALSE(f.encode(noise(1024)));
    CHECK(steadyNow() - before >= kSoundPatience);
    CHECK(steadyNow() - before < 3 * kSoundPatience);
}

TEST_CASE("sound encoder: finishing does not take longer than told") {
    Fixture f;
    REQUIRE(f.encode(noise(1024)));
    SUBCASE("it takes nothing") { codecs().noRoomBefore = INT64_MAX; }
    SUBCASE("it never confirms the end") {
        codecs().onEnd = [] {};
    }
    const Nanos before = steadyNow();
    CHECK_FALSE(f.encoder->finish(200 * kMillisecond, f.sink()));
    CHECK(steadyNow() - before >= 200 * kMillisecond);
    CHECK(steadyNow() - before < kSecond);
}

TEST_CASE("sound encoder: time in which the process was frozen does not count") {
    constexpr Nanos kFrozen = 3 * kSecond;
    static Nanos ready;
    Fixture f;
    REQUIRE(f.encode(noise(1024)));
    // Nearly all of the time is over when the freeze begins. What is ready then takes a moment to come after it.
    const auto thawed = [](Nanos before) { return steadyNow() + before + kFrozen + 200 * kMillisecond; };
    SUBCASE("while it has no room for samples") {
        const Freeze freeze(1900 * kMillisecond, kFrozen);
        SUBCASE("which it has again") {
            codecs().noRoomBefore = thawed(1900 * kMillisecond);
            CHECK(f.encode(noise(1024)));
            CHECK(f.packets.size() == 2);
        }
        SUBCASE("which it never has again") {
            ready = thawed(1900 * kMillisecond);
            codecs().noRoomBefore = INT64_MAX;
            CHECK_FALSE(f.encode(noise(1024)));
            CHECK(steadyNow() - ready < kSecond);
        }
    }
    SUBCASE("while the end is waited for") {
        const Freeze freeze(900 * kMillisecond, kFrozen);
        ready = thawed(900 * kMillisecond);
        SUBCASE("which comes") {
            codecs().onEnd = [&f] {
                f.aac.more(kEnd);
                codecs().output.back().notBefore = ready;
            };
            CHECK(f.encoder->finish(kSecond, f.sink()));
            CHECK(f.inOrder());
        }
        SUBCASE("which never comes") {
            codecs().onEnd = [] {};
            CHECK_FALSE(f.encoder->finish(kSecond, f.sink()));
            CHECK(steadyNow() - ready < kSecond);
        }
    }
}

TEST_CASE("sound encoder: an error is final") {
    Fixture f;
    REQUIRE(f.encode(noise(1024)));
    std::string why;
    SUBCASE("no input") {
        codecs().inputError = 1101;
        why = "1101";
    }
    SUBCASE("no input on an old phone") {
        codecs().inputError = -10'000;
        why = "-10000";
    }
    SUBCASE("no input, the smallest number that is no buffer") {
        codecs().inputError = 1000;
        why = "it stopped with 1000 instead";  // a buffer that is refused gives -10004, which has a 1000 in it too
    }
    SUBCASE("no output") {
        codecs().output = {{.number = 1100}, {.data = {1}}};
        why = "1100";
    }
    SUBCASE("a buffer without room") {
        codecs().room = 3;
        why = "3 bytes";
    }
    const Status stopped = f.encode(noise(1024));
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().contains(why));
    codecs().inputError = 0;
    codecs().room = 4096;
    const Nanos before = steadyNow();
    CHECK(f.encode(noise(1024)) == stopped);
    CHECK(f.encoder->finish(10 * kSecond, f.sink()) == stopped);
    CHECK(steadyNow() - before < 5 * kSecond);
    CHECK(f.packets.size() == 1);
    f.encoder.reset();
    CHECK(codecs().alive == 0);
}
