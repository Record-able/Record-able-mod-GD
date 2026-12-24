#pragma once
// Stand-ins for Android's codecs: a libmediandk.so for Ubuntu that answers what a test has prepared and writes down what it is
// asked for. One codec at a time, one thread.
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "core/common.hpp"

namespace gdr::test {

using Settings = std::map<std::string, std::variant<int, std::string, Bytes>>;  // what an AMediaFormat holds

inline constexpr std::uint32_t kKey = 1, kConfig = 2, kEnd = 4;  // the flags of a buffer

// One answer to the question for output.
struct Answer {
    ssize_t number = 0;  // 0: a buffer with the data. Anything else is given as it is, -2 together with a new format
    Bytes data{};
    std::int64_t micros = 0;
    std::uint32_t flags = 0;
    Settings format{};
    Nanos notBefore = 0;  // on the steady clock. It and all that follow wait until then
};

struct Codecs {
    // What a test decides.
    int android = 34;
    std::set<std::string> names;                                 // the encoders that exist
    std::string typeName;                                        // the one that Android chooses. Empty: there is none
    std::function<media_status_t(const Settings&)> configure;    // empty: everything is fine
    media_status_t surface = AMEDIA_OK, start = AMEDIA_OK, end = AMEDIA_OK, wish = AMEDIA_OK;
    std::deque<Answer> output;
    std::function<void()> onEnd;                                 // the end was signalled or came with a buffer
    std::function<void()> onInput;                               // a buffer with samples was taken
    std::size_t room = 4096;                                     // bytes in an input buffer
    Nanos noRoomBefore = 0;                                      // on the steady clock: no input buffer until then
    ssize_t inputError = 0;                                      // not 0: the answer to every question for an input buffer

    // What has happened.
    std::vector<std::string> steps;      // made <name>, stop, delete, release window
    std::vector<Settings> configured;
    int alive = 0, windows = 0;          // codecs and windows that nobody has given back
    int buffersOut = 0;                  // output buffers that nobody has given back
    int wishes = 0, ends = 0;            // for a key frame, and for the end
    std::vector<std::int16_t> samples;   // all that was handed in
    std::vector<std::uint64_t> times;    // of the input buffers, in microseconds
    std::vector<std::uint32_t> flags;
};
Codecs& codecs();  // a test begins with codecs() = {}

}  // namespace gdr::test
