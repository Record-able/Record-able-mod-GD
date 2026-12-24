#pragma once
// When to ask an encoder for a key frame. A wish goes to the encoder at once and lands on whatever picture it takes next, which
// can be an older one that is still inside. Plain rules on slots and times, so they are tested without an encoder.
#include <cstdint>

#include "core/common.hpp"

namespace gdr {

class KeyFrameWish {
public:
    static constexpr Nanos kAskAgain = 50 * kMillisecond;  // between two wishes for the same key frame
    static constexpr int kSpareSlots = 15;                 // how late the regular key frame every second may be

    explicit KeyFrameWish(int fps);

    // All three give back true when the encoder has to be asked now.

    // The picture in this slot is about to be drawn and should begin a new file.
    bool want(std::int64_t slot, Nanos now);
    // A picture was drawn. True when no wish is open and the last key frame is fps + kSpareSlots slots old: the encoder counts
    // its interval in pictures, and some were left out. Any key frame that comes out from now on fulfils this wish.
    bool handedIn(std::int64_t slot, Nanos now);
    // A packet came out. True when it is the wanted one or a later one, is no key frame, and the last wish is kAskAgain old.
    // A wish from want() has come true with a key frame in its slot or a later one.
    bool cameOut(std::int64_t slot, bool key, Nanos now);

    bool open() const;  // a wish has not come true yet

private:
    int fps_;
    std::int64_t wanted_ = -1;
    bool regular_ = false;  // the open wish is from handedIn()
    std::int64_t lastKey_ = 0;
    Nanos askedAt_ = 0;
};

}  // namespace gdr
