#include "core/key_frames.hpp"

namespace gdr {

KeyFrameWish::KeyFrameWish(int fps) : fps_(fps) {}

bool KeyFrameWish::want(std::int64_t slot, Nanos now) {
    wanted_ = slot;
    regular_ = false;
    askedAt_ = now;
    return true;
}

bool KeyFrameWish::handedIn(std::int64_t slot, Nanos now) {
    if (open() || slot - lastKey_ < fps_ + kSpareSlots) return false;
    want(slot, now);
    regular_ = true;
    return true;
}

bool KeyFrameWish::cameOut(std::int64_t slot, bool key, Nanos now) {
    if (key) {
        lastKey_ = slot;
        if (regular_ || slot >= wanted_) wanted_ = -1;
        return false;
    }
    if (!open() || slot < wanted_) return false;
    // The wish landed on an older picture. The next one may still be inside, so it gets a moment before the encoder is asked again.
    if (now - askedAt_ < kAskAgain) return false;
    askedAt_ = now;
    return true;
}

bool KeyFrameWish::open() const { return wanted_ >= 0; }

}  // namespace gdr
