#include "game/frame_log.hpp"

#include <algorithm>
#include <cstddef>
#include <format>

namespace gdr::game {

namespace {

constexpr Nanos kReportEvery = 60 * kSecond;

double inMilliseconds(Nanos time) { return static_cast<double>(time) / kMillisecond; }

} // namespace

void FrameTimes::add(Nanos interval, Nanos ownTime) {
    if (interval <= 0) return;
    if (interval > kSecond) {
        m_breaks += 1;
        return;
    }
    m_count += 1;
    m_total += interval;
    m_longest = std::max(m_longest, interval);
    m_own += ownTime;
    m_ownLongest = std::max(m_ownLongest, ownTime);
    m_steps[std::min(static_cast<std::size_t>(interval / kStep), m_steps.size() - 1)] += 1;
}

bool FrameTimes::empty() const { return m_count == 0; }

void FrameTimes::clear() { *this = {}; }

std::string FrameTimes::line(std::string_view kind) const {
    int const most = m_count - m_count / 100;  // 99 of 100 frames, rounded up
    Nanos within = m_longest;                  // also when they reach into the last step, which has no upper end
    int seen = 0;
    for (std::size_t i = 0; i + 1 < m_steps.size(); i += 1) {
        seen += m_steps[i];
        if (seen >= most) {
            within = static_cast<Nanos>(i + 1) * kStep;
            break;
        }
    }
    int const count = std::max(m_count, 1);  // nothing is divided by zero
    double const seconds = static_cast<double>(m_total) / kSecond;
    return std::format("frames, {}: {} in {:.1f} s, {:.1f} a second, 99 of 100 within {:.2f} ms, longest {:.1f} ms, our part {:.2f} ms, "
                       "at most {:.2f} ms, breaks {}",
                       kind, m_count, seconds, m_count / std::max(seconds, 1e-9), inMilliseconds(within), inMilliseconds(m_longest),
                       inMilliseconds(m_own) / count, inMilliseconds(m_ownLongest), m_breaks);
}

void FrameLog::add(Nanos now, Nanos ownTime, bool playing, bool recording) {
    int const kind = (playing ? 2 : 0) + (recording ? 1 : 0);
    if (m_lastKind < 0) m_reported = now;  // the first frame of all: the first minute begins
    if (m_lastKind == kind) m_kinds[static_cast<std::size_t>(kind)].add(now - m_last, ownTime);
    m_lastKind = kind;
    m_last = now;
}

std::vector<std::string> FrameLog::lines(Nanos now, bool flush) {
    if (!flush && now - m_reported < kReportEvery) return {};
    constexpr std::array<std::string_view, 4> names{"menus", "menus while recording", "playing", "playing while recording"};
    std::vector<std::string> all;
    for (std::size_t i = 0; i < names.size(); i += 1) {
        if (m_kinds[i].empty()) continue;
        all.push_back(m_kinds[i].line(names[i]));
        m_kinds[i].clear();
    }
    m_reported = now;
    return all;
}

} // namespace gdr::game
