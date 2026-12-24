#include "core/attempts.hpp"

#include <algorithm>
#include <utility>

namespace gdr {

// A new attempt. It gets a file only when it can count and nobody records by hand.
// The one before it has already gone through finish().
std::optional<FileStart> AttemptJudge::begin(bool fromStart, RunFlags flags, const LocalTime& now) {
    m_over = false;
    if (!m_enabled || m_hand || !fromStart || !flags.canCount()) return std::nullopt;
    m_id = WorkId{.started = now, .mode = Mode::automatic, .number = m_id.number + 1, .part = 1};
    m_open = true;
    return FileStart{m_id, m_level.name};
}

// Decides the fate of the attempt's files, if it has any.
std::optional<FileOrder::End> AttemptJudge::finish() {
    if (!m_open && !m_held) return std::nullopt;
    m_open = false;
    m_held = false;
    const bool counted = std::exchange(m_verdict, std::nullopt).has_value();
    return FileOrder::End{m_id, counted ? FileEnd::keep : FileEnd::drop};
}

// Practice mode, a start position and Ignore Damage last until a reset, so an attempt with one of them
// can never count any more, and its file would only fill the phone. What has already counted stays.
FileOrder AttemptJudge::check(RunFlags flags) {
    if (flags.canCount() || m_verdict) return {};
    return {.end = finish()};
}

FileOrder AttemptJudge::setEnabled(bool on) {
    m_enabled = on;
    if (on) return {};
    return {.end = finish()};
}

FileOrder AttemptJudge::startByHand(const LocalTime& now, std::string_view level) {
    if (m_hand) return {};
    m_handNumber += 1;
    m_hand = WorkId{.started = now, .mode = Mode::byHand, .number = m_handNumber, .part = 1};
    return {.end = finish(), .start = FileStart{*m_hand, std::string(level)}};
}

FileOrder AttemptJudge::stopByHand() {
    if (!m_hand) return {};
    const WorkId id = *m_hand;
    m_hand.reset();
    return {.end = FileOrder::End{id, FileEnd::keep}};
}

FileOrder AttemptJudge::stopAll() {
    m_enabled = false;
    if (m_hand) return stopByHand();
    return {.end = finish()};
}

FileOrder AttemptJudge::enter(LevelInfo level, RunFlags flags, const LocalTime& now) {
    FileOrder order = leave();
    m_level = std::move(level);
    m_inLevel = true;
    order.start = begin(true, flags, now);
    return order;
}

FileOrder AttemptJudge::reset(bool fromStart, RunFlags flags, const LocalTime& now) {
    if (!m_inLevel) return {};  // the game resets once or twice before the level is on the screen
    const bool sameRun = m_level.platformer && !fromStart && !m_over;
    if (sameRun) return check(flags);
    FileOrder order;
    order.end = finish();  // first, because begin() gives m_id to the new attempt
    order.start = begin(fromStart, flags, now);
    return order;
}

FileOrder AttemptJudge::died(int bestBefore, int bestAfter, RunFlags flags) {
    if (!flags.canCount()) return check(flags);  // with Ignore Damage the game still raises the best
    const bool hasFiles = m_open || m_held;
    if (!hasFiles || m_over || m_level.platformer || bestAfter <= bestBefore) return {};
    m_verdict = Verdict{std::min(bestAfter, 99)};  // 100 would say that the end was reached
    return {.mark = FileOrder::Mark{m_id, *m_verdict}};
}

FileOrder AttemptJudge::completed(RunFlags flags) {
    if (std::exchange(m_over, true)) return {};
    if (!flags.canCount()) return check(flags);
    if (!m_open && !m_held) return {};
    m_verdict = kComplete;
    return {.mark = FileOrder::Mark{m_id, *m_verdict}};
}

FileOrder AttemptJudge::flagsChanged(RunFlags flags) { return check(flags); }

FileOrder AttemptJudge::leave() {
    m_inLevel = false;
    return {.end = finish()};
}

// The app can be closed while it is away, so what is wanted is saved now. An attempt without a verdict waits.
FileOrder AttemptJudge::background() {
    m_away = true;
    if (m_hand) return stopByHand();
    if (m_verdict) return {.end = finish()};
    if (!m_open) return {};
    m_open = false;
    m_held = true;
    return {.end = FileOrder::End{m_id, FileEnd::hold}};
}

// The game also calls this at its start, and when only the window's focus comes back in the middle of a recording.
FileOrder AttemptJudge::foreground() {
    const bool wasAway = std::exchange(m_away, false);
    if (!wasAway || !m_held) return {};
    m_id.part += 1;
    m_open = true;
    return {.start = FileStart{m_id, m_level.name}};
}

}  // namespace gdr
