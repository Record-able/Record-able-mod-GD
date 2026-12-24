#include "core/quality.hpp"

#include <doctest/doctest.h>

#include <vector>

using namespace gdr;

namespace {

using Sizes = std::vector<Size>;

int blocksIn(int pixels) { return (pixels + 15) / 16; }

// An encoder that promises what Android's encoders promise: a largest picture, and blocks of 16 by 16 per picture and per second.
EncoderLimits encoder(Size largest, int blocksPerPicture, std::int64_t blocksPerSecond, int align = 2) {
    EncoderLimits limits;
    limits.alignWidth = limits.alignHeight = align;
    limits.supports = [=](Size size, int fps) {
        const int blocks = blocksIn(size.width) * blocksIn(size.height);
        return size.width % align == 0 && size.height % align == 0 && size.width <= largest.width && size.height <= largest.height &&
               blocks <= blocksPerPicture && std::int64_t{blocks} * fps <= blocksPerSecond;
    };
    return limits;
}

}  // namespace

TEST_CASE("quality: bitrates") {
    CHECK(videoBitrate({1920, 1080}, 60, Quality::high, kPhoneFactors) == 18662400);
    CHECK(videoBitrate({1920, 1080}, 60, Quality::balanced, kPhoneFactors) == 13685760);
    CHECK(videoBitrate({1920, 1080}, 60, Quality::performance, kPhoneFactors) == 8709120);
    CHECK(videoBitrate({2400, 1080}, 60, Quality::balanced, kPhoneFactors) == 17107200);
    CHECK(videoBitrate({1600, 720}, 60, Quality::balanced, kPhoneFactors) == 7603200);
    CHECK(videoBitrate({1280, 720}, 30, Quality::performance, kPhoneFactors) == kLeastBitrate);
    CHECK(videoBitrate({3840, 2160}, 120, Quality::high, kPhoneFactors) == kMostBitrate);

    constexpr QualityFactors windows{0.16, 0.10, 0.06};
    CHECK(videoBitrate({1920, 1080}, 60, Quality::high, windows) == 19906560);
    CHECK(videoBitrate({1920, 1080}, 60, Quality::balanced, windows) == 12441600);
    CHECK(videoBitrate({1920, 1080}, 60, Quality::performance, windows) == 7464960);

    CHECK(videoBitrate({1920, 1080}, 60, Quality::balanced, kPhoneFactors, 12'000'000) == 12'000'000);
    CHECK(videoBitrate({1920, 1080}, 60, Quality::balanced, kPhoneFactors, 50'000'000) == 13685760);
    CHECK(videoBitrate({640, 360}, 30, Quality::high, kPhoneFactors, 1'000'000) == 1'000'000);  // even below our own least
}

TEST_CASE("quality: sizes") {
    CHECK(fitSize({2400, 1080}, 1080, 2, 2) == Size{2400, 1080});
    CHECK(fitSize({2400, 1080}, 720, 2, 2) == Size{1600, 720});
    CHECK(fitSize({2712, 1220}, 1080, 2, 2) == Size{2400, 1080});
    CHECK(fitSize({3200, 1440}, 1080, 2, 2) == Size{2400, 1080});
    CHECK(fitSize({1280, 720}, 1080, 2, 2) == Size{1280, 720});  // never scaled up
    CHECK(fitSize({1365, 767}, 1080, 2, 2) == Size{1364, 766});
    CHECK(fitSize({2340, 1080}, 1080, 16, 16) == Size{2320, 1072});
    CHECK(fitSize({1920, 1080}, 1080, 16, 16) == Size{1904, 1072});
    CHECK(fitSize({1080, 2400}, 1080, 2, 2) == Size{1080, 2400});
    // The alignment belongs to width and height, whichever of them is the short side.
    CHECK(fitSize({1920, 1080}, 1080, 2, 16) == Size{1906, 1072});
    CHECK(fitSize({1080, 2340}, 1080, 2, 16) == Size{1080, 2336});
    CHECK(fitSize({1000, 720}, 1080, 16, 16) == Size{992, 720});  // the nearest step would be 1008
    CHECK(fitSize({40, 30}, 1080, 64, 2) == Size{});              // smaller than one step
}

TEST_CASE("quality: sizes to try") {
    const Sizes allFor2400{{2400, 1080}, {2134, 960}, {1600, 720}, {1200, 540}, {1066, 480}, {800, 360}};
    const VideoSettings best{Quality::balanced, 1080, 60};
    CHECK(sizesToTry({2400, 1080}, best, EncoderLimits{}) == allFor2400);
    CHECK(sizesToTry({2400, 1080}, best, encoder({1920, 1088}, 8160, 489600)) ==
          Sizes{{1920, 864}, {1600, 720}, {1200, 540}, {1066, 480}, {800, 360}});
    const Sizes inSixteens = sizesToTry({2400, 1080}, best, encoder({2560, 1440}, 8160, 489600, 16));
    REQUIRE(!inSixteens.empty());
    CHECK(inSixteens.front() == Size{2128, 960});
    const EncoderLimits emulator = encoder({2048, 2048}, 8192, 245760);
    CHECK(sizesToTry({1280, 720}, best, emulator) == Sizes{{1280, 720}, {960, 540}, {854, 480}, {640, 360}});
    CHECK(sizesToTry({2400, 1080}, {Quality::balanced, 720, 60}, EncoderLimits{}) ==
          Sizes{{1600, 720}, {1200, 540}, {1066, 480}, {800, 360}});
    // 960 is too close to 1000 to be worth a try.
    CHECK(sizesToTry({2000, 1000}, best, EncoderLimits{}) == Sizes{{2000, 1000}, {1440, 720}, {1080, 540}, {960, 480}, {720, 360}});

    // The rate from the settings is the one that is asked about.
    CHECK(sizesToTry({1920, 1080}, {Quality::balanced, 1080, 30}, emulator).front() == Size{1920, 1080});
    CHECK(sizesToTry({1920, 1080}, best, emulator).front() == Size{1336, 752});
}

TEST_CASE("quality: an encoder that says no to every size is not believed") {
    EncoderLimits refuses;
    refuses.supports = [](Size, int) { return false; };
    const VideoSettings best{Quality::balanced, 1080, 60};
    CHECK(sizesToTry({2400, 1080}, best, refuses) ==
          Sizes{{2400, 1080}, {2134, 960}, {1600, 720}, {1200, 540}, {1066, 480}, {800, 360}});
    CHECK(sizesToTry({300, 200}, best, refuses) == Sizes{{300, 200}});

    // Smaller than one step of the encoder: still something to try, so that the encoder is the one to refuse.
    refuses.alignWidth = refuses.alignHeight = 64;
    CHECK(sizesToTry({40, 30}, best, refuses) == Sizes{{64, 64}});
}

TEST_CASE("quality: a picture of another shape gets black bars") {
    CHECK(fitInto({2600, 1268}, {2214, 1080}) == Box{0, 0, 2214, 1080});   // the test phone
    CHECK(fitInto({1280, 720}, {2214, 1080}) == Box{147, 0, 1920, 1080});
    CHECK(fitInto({1000, 1000}, {1920, 1080}) == Box{420, 0, 1080, 1080});
    CHECK(fitInto({3000, 1000}, {1920, 1080}) == Box{0, 220, 1920, 640});
    CHECK(fitInto({0, 0}, {1920, 1080}) == Box{0, 0, 0, 0});
    // An encoder that wants steps of 16 changes the shape a little. That is not worth bars.
    CHECK(fitInto({2400, 1080}, {2368, 1072}) == Box{0, 0, 2368, 1072});
    CHECK(fitInto({1916, 1080}, {1920, 1080}) == Box{0, 0, 1920, 1080});
    CHECK(fitInto({1920, 1076}, {1920, 1080}) == Box{0, 0, 1920, 1080});
    // Bars begin where the wider shape is 1.02 times the other one.
    CHECK(fitInto({2039, 1000}, {2000, 1000}) == Box{0, 0, 2000, 1000});
    CHECK(fitInto({2040, 1000}, {2000, 1000}) == Box{0, 10, 2000, 980});
    CHECK(fitInto({1961, 1000}, {2000, 1000}) == Box{0, 0, 2000, 1000});
    CHECK(fitInto({1960, 1000}, {2000, 1000}) == Box{20, 0, 1960, 1000});
    CHECK(fitInto({1000, 2039}, {1000, 2000}) == Box{0, 0, 1000, 2000});
    CHECK(fitInto({1000, 2040}, {1000, 2000}) == Box{10, 0, 980, 2000});
}

TEST_CASE("quality: levels") {
    CHECK(h264Level({1920, 1080}, 60, 13685760, true) == 42);
    CHECK(h264Level({2400, 1080}, 60, 17107200, true) == 51);
    CHECK(h264Level({2400, 1080}, 30, 8553600, true) == 50);
    CHECK(h264Level({1280, 720}, 60, 6082560, true) == 32);
    CHECK(h264Level({1280, 720}, 30, 3041280, true) == 31);
    CHECK(h264Level({1920, 1080}, 30, 6842880, true) == 40);
    CHECK(h264Level({1920, 1080}, 30, 26000000, true) == 41);
    CHECK(h264Level({3840, 2160}, 60, 54743040, true) == 52);
    // High allows 1.25 times the bitrate: 25 Mbps still are level 4 there, and are not with any other profile.
    CHECK(h264Level({1920, 1080}, 30, 25000000, true) == 40);
    CHECK(h264Level({1920, 1080}, 30, 25000000, false) == 41);
    // A long narrow picture has few blocks, but more of them in one row than level 3 allows.
    CHECK(h264Level({2400, 128}, 30, 2000000, true) == 31);
    CHECK(h264Level({128, 2400}, 30, 2000000, true) == 31);
}
