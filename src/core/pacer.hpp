#pragma once
// The video's grid: slot n is shown n / fps seconds after the recording's zero, and every slot gets one picture.
// FramePacer runs on the game's thread and chooses which game frame goes into which slot.
// SlotFiller runs on the encoder thread and says which slots need a repeat of the last picture.
// Both are plain arithmetic on times that are passed in: no clock, no lock.
#include "core/common.hpp"

#include <cstdint>

namespace gdr {

constexpr Nanos slotTime(std::int64_t slot, int fps) { return slot * kSecond / fps; }

struct Pick {
    bool take = false;      // copy this game frame
    std::int64_t slot = 0;  // where it goes; numbers left out in between are frames the game did not deliver
};

class FramePacer {
public:
    explicit FramePacer(int fps = 60);

    // This game frame becomes slot 0. What is known about the game's speed is kept.
    void begin(Nanos firstPicture, int fps);
    void end();

    // Call for every frame the game draws, also while nothing is recorded: that is how the game's speed is known at the
    // start. Never takes a frame before begin().
    Pick gameFrame(Nanos now);

    double gameFps() const;  // measured, for the log
    bool running() const;

private:
    void observe(Nanos now);

    int fps_;
    bool running_ = false;
    Nanos zero_ = 0;
    Nanos last_ = 0;
    std::int64_t seen_ = 0;
    std::int64_t next_ = 0;  // the next slot without a picture
    double interval_ = 0;    // the game's average frame time, in nanoseconds
    double lean_ = 0;        // how far the frames taken lately were off their slots, in slots
};

class SlotFiller {
public:
    static constexpr Nanos kQuiet = 100 * kMillisecond;  // the game stands still when a slot is this old and still empty
    static constexpr int kMostRepeats = 15;              // at a time; older slots stay empty

    SlotFiller(Nanos zero, int fps);

    // Show the old picture in slots first to first + repeats - 1, then the new one in its own slot if `show` is set.
    struct Fill {
        std::int64_t first = 0;
        int repeats = 0;
        bool show = false;
    };

    // A picture for `slot` has arrived. afterBusy: at least one picture before it was left out because the encoder was
    // late, so the gap stays empty instead of giving the encoder even more to do. show is false when the slot already
    // has a repeat; the picture is still the one to repeat from now on.
    Fill picture(std::int64_t slot, bool afterBusy);
    // Nothing has arrived: slots older than kQuiet.
    Fill quiet(Nanos now);
    // The recording ends here: every slot that begins before `end`.
    Fill until(Nanos end);

    Nanos wakeAt() const;                  // when quiet() has something to do again
    Nanos timeOf(std::int64_t slot) const;  // on the steady clock
    std::int64_t next() const;             // also the length of the video in slots
    std::int64_t leftEmpty() const;        // slots without a picture so far
    std::int64_t late() const;             // pictures that came after their slot was filled

private:
    std::int64_t slotAt(Nanos time) const;
    Fill fillTo(std::int64_t last);

    Nanos zero_;
    int fps_;
    bool any_ = false;
    std::int64_t next_ = 0;
    std::int64_t empty_ = 0;
    std::int64_t late_ = 0;
};

}  // namespace gdr
