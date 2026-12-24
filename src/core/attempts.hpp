#pragma once
// Which file is being written at any moment: recordings by hand, and the attempts of Keep my best runs.
//
// Transition table. "can count" is RunFlags::canCount(). "has files" means that a file of this
// attempt is being written or that closed parts of it wait. "fate" is keep when the attempt was
// marked, otherwise drop. Whatever is not listed answers with an empty order.
//
//   leave            has files: end with fate. The visit is over.
//   enter            like leave, then begin.
//   begin            setting on, nothing by hand, from the start, can count: start, next number, part 1.
//   reset            only inside a level.
//                    Platformer, not from the start, end not reached: the same run goes on; if it can
//                    no longer count, see below.
//                    Otherwise: has files: end with fate; then begin.
//   died             can count, classic level, has files, best went up: mark with the new best.
//   completed        can count, has files: mark complete. From now on every reset begins a new attempt.
//   no longer counts (seen in reset, died, completed, flagsChanged) has files, not marked: end, drop.
//   setEnabled(false) has files: end with fate.
//   startByHand      has files: end with fate; then start by hand. Does nothing while one runs.
//   stopByHand       end, keep. The setting goes on with the next begin.
//   stopAll          by hand: end, keep. Otherwise has files: end with fate. The setting is then off.
//   background       by hand: end, keep. Marked: end, keep. A file is being written: end, hold.
//   foreground       closed parts wait: start, same attempt, next part.
#include <optional>
#include <string>
#include <string_view>

#include "core/names.hpp"
#include "core/workfiles.hpp"

namespace gdr {

struct LevelInfo {
    std::string name{};       // GJGameLevel::m_levelName
    bool platformer = false;  // GJBaseGameLayer::m_isPlatformer
};

// Read from the PlayLayer again for every call, after the game's own function has returned.
struct RunFlags {
    bool practice = false;      // m_isPracticeMode
    bool testMode = false;      // m_isTestMode, true while a start position is active
    bool ignoreDamage = false;  // m_ignoreDamageInAttempt
    constexpr bool canCount() const { return !practice && !testMode && !ignoreDamage; }
};

// Game thread only. No clock, no disk, no threads. Every call returns what the recorder has to do
// now. Most of the time that is nothing.
class AttemptJudge {
public:
    // The setting Keep my best runs. Off at first. Switched on inside a level, it begins with the
    // next attempt. Switched off, it treats the running attempt as if the level were left.
    FileOrder setEnabled(bool on);
    // The REC button, the floating button or the key. Comes before Keep my best runs, which waits.
    // `level` is the name for the file, empty in menus.
    FileOrder startByHand(const LocalTime& now, std::string_view level);
    FileOrder stopByHand();
    // The disk is full, the encoder failed or the game closes. Keep my best runs then stays off until
    // the next setEnabled(true).
    FileOrder stopAll();

    // PlayLayer::onEnterTransitionDidFinish, after the original, once for every PlayLayer object.
    // Also with the setting off, because the setting can be switched on inside the level.
    FileOrder enter(LevelInfo level, RunFlags flags, const LocalTime& now);
    // PlayLayer::resetLevel, after the original. fromStart: m_checkpointArray->count() == 0.
    FileOrder reset(bool fromStart, RunFlags flags, const LocalTime& now);
    // PlayLayer::destroyPlayer, after the original. m_level->m_normalPercent.value() before and after it.
    FileOrder died(int bestBefore, int bestAfter, RunFlags flags);
    // PlayLayer::levelComplete, after the original.
    FileOrder completed(RunFlags flags);
    // PlayLayer::togglePracticeMode, after the original.
    FileOrder flagsChanged(RunFlags flags);
    // PlayLayer::onQuit, PauseLayer::goEdit and EndLevelLayer::goEdit, all before the original, and the
    // destruction of the PlayLayer when none of them came. More than one call does no harm.
    FileOrder leave();

    // Android only. AppDelegate::applicationDidEnterBackground, before the original.
    // Ends a recording by hand for good and splits a running attempt.
    FileOrder background();
    // Android only. AppDelegate::applicationWillEnterForeground, after the original.
    FileOrder foreground();

    bool inLevel() const { return m_inLevel; }
    bool byHand() const { return m_hand.has_value(); }  // the badge shows REC
    bool automatic() const { return m_open; }           // the badge shows AUTO

private:
    std::optional<FileStart> begin(bool fromStart, RunFlags flags, const LocalTime& now);
    std::optional<FileOrder::End> finish();
    FileOrder check(RunFlags flags);

    LevelInfo m_level;
    std::optional<WorkId> m_hand;  // the running recording by hand
    int m_handNumber = 0;
    WorkId m_id{.mode = Mode::automatic, .number = 0};  // the attempt that has files now or had them last
    std::optional<Verdict> m_verdict;
    bool m_enabled = false;
    bool m_inLevel = false;
    bool m_away = false;  // the app is in the background
    bool m_open = false;  // a file of this attempt is being written
    bool m_held = false;  // closed parts of this attempt wait for its verdict
    bool m_over = false;  // the end was reached: the next reset begins a new attempt in any case
};

}  // namespace gdr
