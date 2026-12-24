#include "core/pacer.hpp"

#include <algorithm>
#include <cmath>

namespace gdr {

namespace {

constexpr double kSpeedGain = 0.05;    // the average follows a new speed within a third of a second
constexpr double kLongestFrame = 3;    // in slots: one freeze must not count as a slow game
constexpr double kEarliest = 0.9;      // in slots, when the game is not faster than the video: uneven frames cost nothing
constexpr double kHitch = 1.25;        // in slots, how late a frame may be before slots count as lost
constexpr double kHitchWhenSlow = 0.5; // the same for a slow game, which then keeps an even rhythm
constexpr double kSlowGame = 1.05;     // in slots per game frame: slower than the video
constexpr double kFastGame = 0.75;     // several frames to choose from for each slot
constexpr double kLeanGain = 0.1;
constexpr double kLeanSpare = 0.1;     // in slots, beyond half a step: after a step it stays quiet instead of stepping back

}  // namespace

FramePacer::FramePacer(int fps) : fps_(fps) {}

void FramePacer::begin(Nanos firstPicture, int fps) {
    fps_ = fps;
    observe(firstPicture);
    running_ = true;
    zero_ = firstPicture;
    next_ = 1;
    lean_ = 0;
}

void FramePacer::end() { running_ = false; }

Pick FramePacer::gameFrame(Nanos now) {
    observe(now);
    if (!running_) return {};

    // From here on everything is in slots.
    const double slotsPerNano = fps_ / double(kSecond);
    const double game = interval_ * slotsPerNano;  // the game's frame time
    double off = double(now - zero_) * slotsPerNano - double(next_) - lean_;
    if (off < (game > kEarliest ? -kEarliest : -game / 2)) return {};  // a later frame will be nearer to this slot

    std::int64_t slot = next_;
    if (off > (game > kSlowGame ? kHitchWhenSlow : kHitch)) {
        const std::int64_t lost = std::llround(off);
        slot += lost;
        off -= double(lost);
    }
    next_ = slot + 1;

    // The screen's clock and ours drift apart. The lean follows that, until one whole step puts it right: without it, two
    // neighbouring frames would take turns for minutes. A step is one game frame when there are several to choose from, else a slot.
    lean_ += kLeanGain * std::clamp(off, -0.5, 0.5);
    const bool severalPerSlot = game < kFastGame;
    const double step = severalPerSlot ? game : 1;
    const double most = step / 2 + kLeanSpare;
    if (lean_ > most) {
        lean_ -= step;
        if (!severalPerSlot) next_ += 1;  // the frames have fallen a whole slot behind: this one stays empty
    } else if (lean_ < -most) {
        lean_ += step;
    }
    return {true, slot};
}

double FramePacer::gameFps() const { return interval_ > 0 ? double(kSecond) / interval_ : 0; }

bool FramePacer::running() const { return running_; }

void FramePacer::observe(Nanos now) {
    if (seen_ > 0) {
        const double time = std::clamp(double(now - last_), 0.0, kLongestFrame * double(kSecond) / fps_);
        interval_ += (time - interval_) * std::max(kSpeedGain, 1.0 / double(seen_));  // the plain average of the first 20
    }
    last_ = now;
    seen_ += 1;
}

SlotFiller::SlotFiller(Nanos zero, int fps) : zero_(zero), fps_(fps) {}

SlotFiller::Fill SlotFiller::picture(std::int64_t slot, bool afterBusy) {
    if (slot < next_) {
        late_ += 1;
        return {next_, 0, false};
    }
    const std::int64_t gap = slot - next_;
    const bool canRepeat = any_ && !afterBusy;
    const int repeats = canRepeat ? int(std::min<std::int64_t>(gap, kMostRepeats)) : 0;
    any_ = true;
    empty_ += gap - repeats;
    next_ = slot + 1;
    return {slot - repeats, repeats, true};
}

SlotFiller::Fill SlotFiller::quiet(Nanos now) { return fillTo(slotAt(now - kQuiet)); }

SlotFiller::Fill SlotFiller::until(Nanos end) { return fillTo(slotAt(end - 1)); }

Nanos SlotFiller::wakeAt() const { return timeOf(next_) + kQuiet; }

Nanos SlotFiller::timeOf(std::int64_t slot) const { return zero_ + slotTime(slot, fps_); }

std::int64_t SlotFiller::next() const { return next_; }

std::int64_t SlotFiller::leftEmpty() const { return empty_; }

std::int64_t SlotFiller::late() const { return late_; }

// The last slot that has begun at this time, or -1.
std::int64_t SlotFiller::slotAt(Nanos time) const {
    if (time < zero_) return -1;
    // slotTime() rounds down, so a slot has begun when slot * kSecond < (time since zero + 1) * fps.
    return ((time - zero_ + 1) * fps_ - 1) / kSecond;
}

SlotFiller::Fill SlotFiller::fillTo(std::int64_t last) {
    if (!any_ || last < next_) return {next_, 0, false};
    const std::int64_t missing = last - next_ + 1;
    const int repeats = int(std::min<std::int64_t>(missing, kMostRepeats));
    empty_ += missing - repeats;
    next_ = last + 1;
    return {next_ - repeats, repeats, false};
}

}  // namespace gdr
