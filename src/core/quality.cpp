#include "core/quality.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace gdr {

namespace {

constexpr int kSmallerSides[] = {960, 720, 540, 480, 360};
constexpr double kClearlySmaller = 0.95;  // a size closer to the first one would be refused for the same reason
constexpr int kSearchStep = 16;           // fits every alignment seen on phones
constexpr int kSearchEnd = 240;
constexpr int kSameShape = 102;           // percent: how much wider than the other a shape may be and still count as the same

// Table A-1 of the H.264 standard. Lower levels are left out: even 480x360 at 30 pictures a second needs level 3.
struct Level {
    int number;
    std::int64_t blocksPerSecond;
    int blocksPerPicture;
    std::int64_t kilobits;  // per second, for the Baseline and Main profiles
};
constexpr int kHighestLevel = 62;
constexpr Level kLevels[] = {
    {30, 40'500, 1'620, 10'000},          {31, 108'000, 3'600, 14'000},         {32, 216'000, 5'120, 20'000},
    {40, 245'760, 8'192, 20'000},         {41, 245'760, 8'192, 50'000},         {42, 522'240, 8'704, 50'000},
    {50, 589'824, 22'080, 135'000},       {51, 983'040, 36'864, 240'000},       {52, 2'073'600, 36'864, 240'000},
    {60, 4'177'920, 139'264, 240'000},    {61, 8'355'840, 139'264, 480'000},    {kHighestLevel, 16'711'680, 139'264, 800'000},
};

double factorOf(Quality quality, const QualityFactors& factors) {
    switch (quality) {
        case Quality::high: return factors.high;
        case Quality::balanced: return factors.balanced;
        case Quality::performance: return factors.performance;
    }
    std::unreachable();
}

int shortSideOf(Size size) { return std::min(size.width, size.height); }

// As sizesToTry(), but without a size when `supports` refuses them all.
std::vector<Size> supportedSizes(Size game, const VideoSettings& settings, const EncoderLimits& limits) {
    std::vector<Size> sizes;
    const auto add = [&](int side) {
        const Size size = fitSize(game, side, limits.alignWidth, limits.alignHeight);
        if (shortSideOf(size) <= 0) return false;
        if (limits.supports && !limits.supports(size, settings.fps)) return false;
        sizes.push_back(size);
        return true;
    };

    const int wanted = std::min(settings.shortSide, shortSideOf(game));
    if (!add(wanted)) {
        int side = (wanted - 1) / kSearchStep * kSearchStep;
        while (side >= kSearchEnd && !add(side)) side -= kSearchStep;
    }
    if (sizes.empty()) return sizes;
    const double most = shortSideOf(sizes.front()) * kClearlySmaller;
    for (const int side : kSmallerSides) {
        if (side <= most) add(side);
    }
    return sizes;
}

}  // namespace

std::int64_t videoBitrate(Size size, int fps, Quality quality, const QualityFactors& factors, std::int64_t encoderMost) {
    const double wanted = double(size.width) * size.height * fps * factorOf(quality, factors);
    const std::int64_t bitrate = std::clamp<std::int64_t>(std::llround(wanted), kLeastBitrate, kMostBitrate);
    return encoderMost > 0 ? std::min(bitrate, encoderMost) : bitrate;
}

Size fitSize(Size game, int shortSide, int alignWidth, int alignHeight) {
    const bool wide = game.width >= game.height;
    const int gameLong = std::max(game.width, game.height);
    const int gameShort = std::min(game.width, game.height);
    const int alignLong = wide ? alignWidth : alignHeight;
    const int alignShort = wide ? alignHeight : alignWidth;

    const int shorter = std::min(shortSide, gameShort) / alignShort * alignShort;
    if (shorter <= 0) return {};
    // Rounded to the nearest step for the truest shape, unless that would scale up.
    int longer = int(std::lround(double(gameLong) * shorter / gameShort / alignLong)) * alignLong;
    if (longer > gameLong) longer = gameLong / alignLong * alignLong;
    if (longer <= 0) return {};
    return wide ? Size{longer, shorter} : Size{shorter, longer};
}

std::vector<Size> sizesToTry(Size game, const VideoSettings& settings, const EncoderLimits& limits) {
    std::vector<Size> sizes = supportedSizes(game, settings, limits);
    if (!sizes.empty()) return sizes;
    EncoderLimits unknown = limits;
    unknown.supports = nullptr;
    sizes = supportedSizes(game, settings, unknown);
    // The game's picture is smaller than one step of the encoder.
    if (sizes.empty()) sizes.push_back({limits.alignWidth, limits.alignHeight});
    return sizes;
}

Box fitInto(Size picture, Size video) {
    if (picture.width <= 0 || picture.height <= 0) return {};
    // width / height of both, multiplied by both heights to stay in whole numbers
    const std::int64_t pictureShape = std::int64_t{picture.width} * video.height;
    const std::int64_t videoShape = std::int64_t{video.width} * picture.height;
    const auto [narrow, wide] = std::minmax(pictureShape, videoShape);
    if (wide * 100 < narrow * kSameShape) return {0, 0, video.width, video.height};
    const double scale = std::min(double(video.width) / picture.width, double(video.height) / picture.height);
    const int width = int(std::lround(picture.width * scale));
    const int height = int(std::lround(picture.height * scale));
    return {(video.width - width) / 2, (video.height - height) / 2, width, height};
}

int h264Level(Size size, int fps, std::int64_t bitrate, bool highProfile) {
    const std::int64_t width = (size.width + 15) / 16;  // in blocks of 16 by 16 pixels, which is what the standard counts
    const std::int64_t height = (size.height + 15) / 16;
    const std::int64_t blocks = width * height;
    const int bitsPerKilobit = highProfile ? 1250 : 1000;  // High may use a quarter more
    const auto allows = [&](const Level& level) {
        const std::int64_t longestSideSquared = 8 * std::int64_t{level.blocksPerPicture};
        return blocks <= level.blocksPerPicture && blocks * fps <= level.blocksPerSecond && width * width <= longestSideSquared &&
               height * height <= longestSideSquared && bitrate <= level.kilobits * bitsPerKilobit;
    };
    const auto lowest = std::ranges::find_if(kLevels, allows);
    return lowest == std::end(kLevels) ? kHighestLevel : lowest->number;
}

}  // namespace gdr
