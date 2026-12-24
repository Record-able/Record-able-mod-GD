// Frame times with and without recording, for the log. Standard library and core only, no memory use per frame.
#pragma once
#include "core/common.hpp"
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace gdr::game {

class FrameTimes final {   // one kind of frame
public:
    void add(Nanos interval, Nanos ownTime);   // over a second is a break (loading, away), not a frame
    bool empty() const;
    std::string line(std::string_view kind) const;
    void clear();

private:
    static constexpr Nanos kStep = 250'000;    // a quarter of a millisecond
    std::array<int, 400> m_steps{};            // up to 100 ms, the last one takes the rest
    int m_count = 0;
    int m_breaks = 0;
    Nanos m_total = 0;
    Nanos m_longest = 0;
    Nanos m_own = 0;
    Nanos m_ownLongest = 0;
};

class FrameLog final {
public:
    // Once per frame, after all of our own work in it. ownTime is that work.
    void add(Nanos now, Nanos ownTime, bool playing, bool recording);
    // Lines for the log: every minute, or at once with flush. Starts over after that.
    std::vector<std::string> lines(Nanos now, bool flush);

private:
    std::array<FrameTimes, 4> m_kinds;   // playing or not, recording or not
    int m_lastKind = -1;                 // a frame that changes kind is not counted
    Nanos m_last = 0;
    Nanos m_reported = 0;
};

} // namespace gdr::game
