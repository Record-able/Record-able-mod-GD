#pragma once
// The steady clock without the time in which the whole process stood still, for limits on how long others may take. Android freezes the
// process of an app that nobody sees, and the clock goes on. Works for whoever looks again and again: only a limited time counts from
// one look to the next.
#include <algorithm>
#include <optional>

#include "core/common.hpp"

namespace gdr {

class AwakeClock {
public:
    explicit AwakeClock(Nanos mostAtOnce) : most_(mostAtOnce) {}

    // The time of this look. Only to be compared with others of the same clock.
    Nanos now() { return at(steadyNow()); }
    Nanos at(Nanos steady) {
        if (last_) skipped_ += std::max<Nanos>(steady - *last_ - most_, 0);
        last_ = steady;
        return steady - skipped_;
    }
    Nanos skipped() const { return skipped_; }  // all that has not counted

private:
    const Nanos most_;
    std::optional<Nanos> last_;
    Nanos skipped_ = 0;
};

}  // namespace gdr
