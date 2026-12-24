#pragma once
// What the encoders give and the file part takes. All times are since the recording's zero, the moment of its first picture.
#include "core/common.hpp"

namespace gdr {

// Comes once, before the first picture.
struct VideoHeader {
    Size size;
    int fps = 60;
    Colour colour;        // what the encoder says it made, not what it was asked for
    Bytes parameterSets;  // SPS and PPS with start codes. May be empty: then the key frames carry them
    bool operator==(const VideoHeader&) const = default;
};

struct VideoPacket {
    Bytes data;        // one coded picture with start codes, no B pictures; may also hold SPS, PPS and delimiters
    Nanos time = 0;    // slotTime(slot, fps), always rising
    bool key = false;  // what the encoder says. SegmentWriter looks at the data itself
};

// Comes once, before the first sound packet. Sound packets are plain Bytes in order, none left out: packet n holds the 1024
// samples that begin at (1024 * n - delay) / rate. The rate is in the config.
struct SoundHeader {
    Bytes config;   // AudioSpecificConfig, two bytes for AAC LC
    int delay = 0;  // samples the encoder starts late
};

}  // namespace gdr
