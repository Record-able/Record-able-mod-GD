#include "android/encoders.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "android/java.hpp"
#include "services/phone.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

// What the user's phone answered on 2026-12-22, see docs/phone-tests. The software encoder's ranges would allow 1280x720.
const std::vector<std::string> kUsersPhone = {
    "name=c2.android.avc.encoder hardware=false minW=16 maxW=1808 minH=16 maxH=1808 maxBits=12000000 blocksPerPicture=1620 "
    "levels=1:16384,65536:16384,2:16384 points=null",
    "name=OMX.google.h264.encoder alias=true hardware=false minW=16 maxW=1808 minH=16 maxH=1808 maxBits=12000000",
    "name=c2.mtk.avc.encoder minW=128 maxW=3840 minH=128 maxH=3840 levels=1:65536,2:65536,8:65536,16:65536 "
    "points=3840:2160:60,1920:1088:180",
    "name=OMX.MTK.VIDEO.ENCODER.AVC alias=true minW=128 maxW=3840 minH=128 maxH=3840",
};

std::vector<std::string> names(const std::vector<EncoderLimits>& encoders) {
    std::vector<std::string> all;
    for (const EncoderLimits& encoder : encoders) all.push_back(encoder.name);
    return all;
}
using Names = std::vector<std::string>;

bool isUnknown(const EncoderLimits& limits) {
    return limits.alignWidth == 16 && limits.alignHeight == 16 && limits.maxBitrate == 0 && !limits.supports;
}

}  // namespace

TEST_CASE("encoders: the user's phone") {
    Phone phone;
    for (const std::string& encoder : kUsersPhone) phone.addEncoder(encoder);
    const auto encoders = findEncoders();
    REQUIRE(names(encoders) == Names{"c2.mtk.avc.encoder", "c2.android.avc.encoder", ""});

    const EncoderLimits& mtk = encoders[0];
    CHECK(mtk.hardware);
    CHECK(mtk.alignWidth == 2);
    CHECK(mtk.alignHeight == 2);
    CHECK(mtk.maxBitrate == 160'000'000);
    CHECK(mtk.high);
    CHECK(mtk.vbr);
    CHECK(mtk.supports({2214, 1080}, 60));
    CHECK(!mtk.supports({4096, 2160}, 60));
    CHECK(sizesToTry({2600, 1268}, {}, mtk).front() == Size{2214, 1080});

    const EncoderLimits& software = encoders[1];
    CHECK(!software.hardware);
    CHECK(!software.high);
    CHECK(software.maxBitrate == 12'000'000);
    REQUIRE(software.supports);
    CHECK(!software.supports({1280, 720}, 60));
    CHECK(sizesToTry({2600, 1268}, {}, software).front() == Size{886, 432});

    CHECK(phone.heard() ==
          "encoder c2.mtk.avc.encoder: hardware, 128x128 to 3840x3840, 1920x1080 at 60 yes, steps 2x2, up to 160000 kbps, VBR, "
          "profiles 1:65536 2:65536 8:65536 16:65536, points [PerformancePoint(3840x2160@60), PerformancePoint(1920x1088@180)]\n"
          "encoder c2.android.avc.encoder: software, 16x16 to 1808x1808, 1920x1080 at 60 no, steps 2x2, up to 12000 kbps, VBR, "
          "profiles 1:16384 65536:16384 2:16384, points none\n");
}

TEST_CASE("encoders: the last one is Android's own choice, about which nothing is known") {
    Phone phone;
    const auto encoders = findEncoders();
    REQUIRE(encoders.size() == 1);
    CHECK(encoders[0].name == "");
    CHECK(isUnknown(encoders[0]));
    CHECK(!encoders[0].hardware);
    CHECK(!encoders[0].high);
    CHECK(!encoders[0].vbr);
    CHECK(phone.heard() == "! encoders: this phone lists none for H.264, only Android's own choice is left\n");
}

TEST_CASE("encoders: without Java there is still Android's own choice") {
    Phone phone;
    java::forget();
    CHECK(names(findEncoders()) == Names{""});
    CHECK(phone.heard().starts_with("! encoders: no Java on this thread\n"));
}

TEST_CASE("encoders: hardware first, then those that list surface input, then the phone's order") {
    Phone phone;
    phone.addEncoder("name=software hardware=false");
    phone.addEncoder("name=without.surface colors=0x7F420888");
    phone.addEncoder("name=first");
    phone.addEncoder("name=second");
    phone.addEncoder("name=software.without.surface hardware=false colors=null");
    CHECK(names(findEncoders()) == Names{"first", "second", "without.surface", "software", "software.without.surface", ""});
    CHECK(phone.heard().contains("encoder without.surface: hardware, no surface input listed, "));
}

TEST_CASE("encoders: what is not for us is left out") {
    Phone phone;
    phone.addEncoder("name=an.alias alias=true");
    phone.addEncoder("name=c2.x.avc.decoder encoder=false");
    phone.addEncoder("name=c2.x.avc.encoder.secure");
    phone.addEncoder("name=c2.x.hevc.encoder types=video/hevc");
    phone.addEncoder("name=c2.x.avc.encoder types=video/hevc:VIDEO/AVC");  // asked by the spelling it uses itself
    const auto encoders = findEncoders();
    CHECK(names(encoders) == Names{"c2.x.avc.encoder", ""});
    CHECK(encoders[0].maxBitrate == 160'000'000);
}

TEST_CASE("encoders: Android before 10 says neither what is hardware nor what is an alias") {
    Phone phone(28);
    phone.addEncoder("name=OMX.google.h264.encoder");
    phone.addEncoder("name=c2.android.avc.encoder");
    phone.addEncoder("name=OMX.MTK.VIDEO.ENCODER.AVC");
    const auto encoders = findEncoders();
    REQUIRE(names(encoders) == Names{"OMX.MTK.VIDEO.ENCODER.AVC", "OMX.google.h264.encoder", "c2.android.avc.encoder", ""});
    CHECK(encoders[0].hardware);
    CHECK(!encoders[1].hardware);
    CHECK(!encoders[2].hardware);
    CHECK(encoders[0].high);
    CHECK(!phone.heard().contains("doubts"));
}

TEST_CASE("encoders: Android 8.0 never gets the High profile") {
    Phone phone(26);
    phone.addEncoder("name=OMX.x");
    CHECK(!findEncoders()[0].high);
    phone.changeSdk(27);
    CHECK(findEncoders()[0].high);
}

TEST_CASE("encoders: numbers that cannot be true are not known") {
    Phone phone;
    const auto only = [&](const std::string& facts) {
        phone.set("android.media.MediaCodecList.installed", "null");
        phone.addEncoder("name=x " + facts);
        return findEncoders().front();
    };
    SUBCASE("steps") {
        const EncoderLimits odd = only("stepW=3 stepH=0");
        CHECK(odd.alignWidth == 16);
        CHECK(odd.alignHeight == 16);
        CHECK(phone.heard().contains("width step 3; height step 0\n"));
        const EncoderLimits fine = only("stepW=1 stepH=64");  // odd sizes do not work with this kind of picture
        CHECK(fine.alignWidth == 2);
        CHECK(fine.alignHeight == 64);
        CHECK(!phone.heard().contains("doubts"));
        CHECK(only("stepW=128 stepH=-2").alignWidth == 16);
    }
    SUBCASE("sizes") {
        for (const char* facts : {"maxW=0 maxH=0", "maxW=176 maxH=144", "minW=3840 maxW=1920", "minH=1088"}) {
            CAPTURE(facts);
            const EncoderLimits limits = only(facts);
            CHECK(!limits.supports);
            CHECK(limits.maxBitrate == 160'000'000);
            CHECK(phone.heard().contains("doubts: sizes "));
        }
    }
    SUBCASE("bitrate") {
        for (const char* facts : {"maxBits=0", "maxBits=64000", "minBits=9000000 maxBits=8000000"}) {
            CAPTURE(facts);
            const EncoderLimits limits = only(facts);
            CHECK(limits.maxBitrate == 0);
            CHECK(limits.supports);
            CHECK(phone.heard().contains("doubts: bitrate "));
        }
    }
}

TEST_CASE("encoders: one that throws or gives nothing stays in the list, with what it did say") {
    Phone phone;
    phone.addEncoder("name=caps broken=caps");
    phone.addEncoder("name=video broken=video");
    phone.addEncoder("name=nothing broken=video_null");
    phone.addEncoder("name=widths broken=widths");
    phone.addEncoder("name=range broken=widths_null");
    phone.addEncoder("name=bitrate broken=bitrate");
    phone.addEncoder("name=modes broken=modes levels=null");
    phone.addEncoder("name=points broken=points");
    phone.addEncoder("name=fits broken=fits");
    phone.addEncoder("name=good");
    const auto encoders = findEncoders();
    REQUIRE(encoders.size() == 11);
    const auto called = [&](std::string_view name) { return *std::ranges::find(encoders, name, &EncoderLimits::name); };

    CHECK(isUnknown(called("caps")));
    for (const char* name : {"video", "nothing"}) {
        CAPTURE(name);
        CHECK(isUnknown(called(name)));
        CHECK(called(name).high);
        CHECK(called(name).vbr);
    }
    for (const char* name : {"widths", "range"}) {
        CAPTURE(name);
        CHECK(!called(name).supports);
        CHECK(called(name).alignWidth == 2);
        CHECK(called(name).maxBitrate == 160'000'000);
    }
    CHECK(called("bitrate").maxBitrate == 0);
    CHECK(called("bitrate").supports);
    CHECK(!called("modes").vbr);
    CHECK(!called("modes").high);
    CHECK(called("modes").supports);
    CHECK(called("points").supports);
    CHECK(!called("fits").supports);  // its answer is worth nothing
    CHECK(called("good").supports);

    const std::string log = phone.heard();
    CHECK(log.contains("doubts: MediaCodecInfo.getCapabilitiesForType: java.lang.IllegalStateException: broken caps\n"));
    CHECK(log.contains("doubts: MediaCodecInfo$CodecCapabilities.getVideoCapabilities: java.lang.IllegalStateException: broken video\n"));
    CHECK(log.contains("doubts: video capabilities: nothing came back\n"));
    CHECK(log.contains("doubts: MediaCodecInfo$VideoCapabilities.areSizeAndRateSupported: java.lang.IllegalStateException: broken fits\n"));
}

TEST_CASE("encoders: a codec that cannot even say what it is does not hide the others") {
    Phone phone;
    phone.addEncoder("name=x broken=kind");
    phone.addEncoder("name=y broken=name");
    phone.addEncoder("name=good");
    CHECK(names(findEncoders()) == Names{"good", ""});
    const std::string log = phone.heard();
    CHECK(log.contains("! encoders: one is left out: MediaCodecInfo.isEncoder: java.lang.IllegalStateException: broken kind\n"));
    CHECK(log.contains("! encoders: one is left out: MediaCodecInfo.getName: java.lang.IllegalStateException: broken name\n"));
}

TEST_CASE("encoders: supports may be asked on any thread, for as long as the list lives") {
    Phone phone;
    phone.addEncoder("name=x");
    auto encoders = findEncoders();
    phone.set("android.media.MediaCodecList.installed", "null");  // it does not depend on the list any more
    auto supports = encoders[0].supports;
    encoders.clear();
    bool small = false, large = false;
    std::thread([&] {
        small = supports({1280, 720}, 60);
        large = supports({3840, 2160}, 120);
        supports = nullptr;  // the last one lets go of the Java object, here on a thread that Java does not know
    }).join();
    CHECK(small);
    CHECK(!large);
}

TEST_CASE("encoders: a question that fails later is answered with no, and logged") {
    Phone phone;
    phone.addEncoder("name=x");
    const auto encoders = findEncoders();
    phone.heard();
    java::forget();
    CHECK(!encoders[0].supports({1280, 720}, 60));
    CHECK(phone.heard() == "! encoder x: 1280x720 at 60: no Java on this thread\n");
    phone.changeSdk(36);  // Java is needed to let go of its object
}
