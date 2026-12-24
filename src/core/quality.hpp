#pragma once
// Bitrate, picture size and H.264 level as plain arithmetic, the same for every system.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/common.hpp"

namespace gdr {

enum class Quality { high, balanced, performance };

struct VideoSettings {
    Quality quality = Quality::balanced;
    int shortSide = 1080;  // 1080 or 720
    int fps = 60;          // 60 or 30
    bool operator==(const VideoSettings&) const = default;
};

struct QualityFactors {
    double high;
    double balanced;
    double performance;
};
inline constexpr QualityFactors kPhoneFactors{0.15, 0.11, 0.07};
inline constexpr std::int64_t kLeastBitrate = 2'000'000;
inline constexpr std::int64_t kMostBitrate = 80'000'000;

// What one H.264 encoder says about itself, already checked for impossible numbers. It only orders the attempts: whether an
// encoder takes a size is known when it has been configured and started.
struct EncoderLimits {
    std::string name;             // empty: the system's own choice, about which nothing else is known
    bool hardware = false;
    int alignWidth = 2;           // 2 to 64
    int alignHeight = 2;
    std::int64_t maxBitrate = 0;  // 0: not known
    bool high = false;            // lists the High profile and gives no B pictures with it, so never on Android 8.0
    bool vbr = false;             // lists variable bitrate
    // Whether it says yes to this size at this rate. Empty: not known. May be called on any thread.
    std::function<bool(Size, int fps)> supports;
};

// width * height * fps * factor, from 2 to 80 Mbps, never above encoderMost when that is not 0.
std::int64_t videoBitrate(Size size, int fps, Quality quality, const QualityFactors& factors, std::int64_t encoderMost = 0);

// The game's picture scaled down so that the short side is at most shortSide, in multiples of the alignment, never scaled up.
Size fitSize(Size game, int shortSide, int alignWidth, int alignHeight);

// The sizes to try, best first: the largest the encoder says yes to, then 960, 720, 540, 480 and 360 on the short side.
// An encoder that says no to everything from 240 up is not believed: then the list is the same as when nothing is known.
// Never empty.
std::vector<Size> sizesToTry(Size game, const VideoSettings& settings, const EncoderLimits& limits);

// Where a picture goes in a video of another shape: as large as it fits, in the middle, with black bars. When the two shapes
// (width / height) differ by less than 2 percent, the picture fills the whole video: rounding to an encoder's steps of 16 must
// not give bars in an ordinary recording.
struct Box {
    int x = 0, y = 0, width = 0, height = 0;
    bool operator==(const Box&) const = default;
};
Box fitInto(Size picture, Size video);

// The lowest level that allows this, as in the standard: 42 is level 4.2.
int h264Level(Size size, int fps, std::int64_t bitrate, bool highProfile);

}  // namespace gdr
