#pragma once
// What the video encoder and the sound encoder have in common: Android's codec calls, with their traps taken care of.
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <cstdint>
#include <memory>
#include <string>

#include "core/common.hpp"

struct ANativeWindow;

namespace gdr {

// Calls that Android 7 does not have. With a direct reference to one of them the whole mod would not load there.
struct NewerCodecCalls {
    // Android 8
    media_status_t (*createInputSurface)(AMediaCodec*, ANativeWindow**) = nullptr;
    media_status_t (*signalEndOfInputStream)(AMediaCodec*) = nullptr;
    media_status_t (*setParameters)(AMediaCodec*, const AMediaFormat*) = nullptr;
    // Android 9
    media_status_t (*getName)(AMediaCodec*, char**) = nullptr;
    void (*releaseName)(AMediaCodec*, char*) = nullptr;
};
const NewerCodecCalls& newerCodecCalls();  // null: this phone does not have it

struct FormatDeleter {
    void operator()(AMediaFormat* format) const { AMediaFormat_delete(format); }
};
using CodecFormat = std::unique_ptr<AMediaFormat, FormatDeleter>;

Bytes bytesOf(AMediaFormat* format, const char* key);  // empty when there are none

// The codec that Android chose for a kind of media. Unknown before Android 9.
std::string codecName(AMediaCodec* codec);

// At least since Android 12, the errors 1100 (no room for the codec) and 1101 (the system took it away) come where a buffer's
// number should be. Real numbers are far smaller.
constexpr bool isBuffer(ssize_t number) { return number >= 0 && number < 1000; }

// While Android had frozen the process its codecs went on, but what is ready takes a moment to come after that. So whoever waits for
// something goes on for at least this long.
inline constexpr Nanos kAfterFreeze = 500 * kMillisecond;

// One piece of what a codec gives out.
struct CodecOutput {
    enum class Kind { nothing, format, buffer };
    Kind kind = Kind::nothing;
    // Of a buffer, which the codec already has back:
    Bytes data{};             // can be empty
    std::int64_t micros = 0;  // the time that belongs to it
    bool key = false;
    bool config = false;      // settings, no packet
    bool last = false;        // nothing comes after it
};
// Waits for at most `wait`. An error means that the codec is gone.
Result<CodecOutput> nextOutput(AMediaCodec* codec, Nanos wait);

}  // namespace gdr
