// The rules of recording, between the hooks and the recorder: buttons, Keep my best runs, badge and messages.
// Standard library and core only: the host tests run it against a pretend recorder.
#pragma once
#include "core/attempts.hpp"
#include "core/recorder.hpp"
#include "game/rules.hpp"
#include "game/texts.hpp"
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gdr::game {

struct Wishes {   // the settings
    VideoSettings video;
    Nanos soundOffset = 0;
    bool showBadge = true;
    ButtonWishes button{};
    bool keepBestRuns = false;   // from 0.2.0
};

struct Badge {
    BadgeKind kind = BadgeKind::none;
    std::string text;            // "REC 1:05", "AUTO 0:42", or for kKeptTime "87% saved"
    bool dotLit = false;
};
inline constexpr Nanos kKeptTime = 2500 * kMillisecond;

// Recorder and judge             face of both buttons   what a press does
// idle                           record                  starts by hand; support() not none: popup says why instead
// a recording by hand            stop                   stops and saves
// an attempt records (0.2.0)     record                 the attempt ends, this becomes a recording by hand
class Session final {
public:
    struct Sound {
        SoundTap* tap = nullptr;   // null: FMOD sleeps or refuses, record without sound
        int rate = 0;
    };
    struct Outside {
        std::function<void(Text)> tell;
        std::function<Sound()> soundOn;    // SoundHook::format() and start(). Before every order that opens the encoder
        // SoundHook::stop(). As soon as nothing is captured any more. False: SoundHook::heard() says that sound is missing
        std::function<bool()> soundOff;
        // Android 8 and 9. Shows this question, and the system's own after it. False: that was done before, for once is enough
        std::function<bool(Text)> askForStorage;
    };
    Session(Recorder& recorder, Outside outside);

    void setWishes(Wishes const& wishes, Nanos now);   // a running recording keeps what it started with
    // The same when the player has changed a setting just now. When Keep my best runs was switched on and this phone cannot record,
    // the player hears why, as after a press on the button. At a start of the game nobody wants to hear that again.
    void changeWishes(Wishes const& wishes, Nanos now);

    // Any of the buttons, or the key. levelName is empty in menus.
    void recordPressed(std::string_view levelName, LocalTime const& clock, Nanos now);
    // The level hooks ask the judge and hand in the answer: carryOut(judge().reset(...), now). Empty orders cost nothing.
    AttemptJudge& judge();
    void carryOut(FileOrder const& order, Nanos now);
    // Instead of judge().enter(): first setEnabled(wish and support() none), so that Keep my best runs is on again after a
    // problem in an earlier level.
    void enter(LevelInfo level, RunFlags flags, LocalTime const& clock, Nanos now);

    // Every frame. Hands the picture on, then works through what the recorder reports. notStarted and ended are answered with
    // carryOut(judge().stopAll()), when they are about the newest recording. Then the question for storage, if it is time for it.
    void frameDrawn(Nanos now);
    // Before the game's own background code, which puts the sound to sleep: soundOff first, then judge().background().
    void leavingGame(Nanos now);
    void backInGame(Nanos now);
    // The game closes. Waits for the files, but never longer than atMost.
    bool closing(Nanos atMost, Nanos now);

    bool recording() const;                 // the recorder is not idle
    ButtonFace face() const;
    Badge badge(Nanos now) const;           // none when the badge is off or no picture was taken yet
    std::optional<Nanos> videoTime(Nanos now) const;   // since the first picture of the newest file, while pictures are taken

private:
    // Why a recording by hand ended before the player stopped it. Kept until its file is saved or lost, because another
    // recording may begin before that.
    struct EarlyEnd {
        WorkId id{};
        bool leftGame = false;
        Problem problem = Problem::none;
    };
    EarlyEnd& earlyEnd(WorkId const& id);       // makes one when there is none
    EarlyEnd takeEarlyEnd(WorkId const& id);    // empty when the player stopped it

    // From soundOn to soundOff. With Keep my best runs that can be many files: attempts, and at the end perhaps one by hand.
    struct SoundTime {
        bool on = false;
        bool expected = false;               // there is a tap
        std::optional<WorkId> kept{};        // the newest file of this time that is wanted for sure
        bool reported = false;               // the recorder says that there is no sound. It does so once for the whole time
        bool missing = false;                // nothing came out of the tap, and the player should hear of it if a file is kept
        bool told = false;                   // the player knows that there is no sound. Once is enough for all of its attempts
        bool toldByHand = false;             // and for the recording by hand, which can begin long after that was told
        std::optional<Nanos> firstPicture{};
        std::deque<WorkId> files{};          // the newest ones. They are saved or dropped later, perhaps in the next time
    };
    void soundOff(Nanos now);
    void soundOffWhenIdle(Nanos now);        // and says so when it is missing in a file that is kept
    SoundTime* soundOf(WorkId const& id);    // null: too long ago
    // Unless the player knows it of this recording, also of its part in another time: an attempt goes on after an interruption.
    void tellNoSound(SoundTime* sound, WorkId const& id, Text text);
    void tellLowQuality(Mode mode);          // of the recording that has begun
    void tellCannotRecord(Problem problem);
    // No button is pressed for an attempt, so its question comes as soon as nothing records after Keep my best runs is on.
    void askForStorageWhenIdle();

    void handle(RecorderEvent const& event, Nanos now);

    Recorder& m_recorder;
    Outside m_outside;
    AttemptJudge m_judge;
    Wishes m_wishes;
    std::optional<WorkId> m_newest;         // the file that was ordered last
    Nanos m_since = 0;                      // and when it began
    std::string m_kept;                     // "87% saved", shown until m_keptUntil
    Nanos m_keptUntil = 0;
    std::vector<EarlyEnd> m_earlyEnds;      // oldest first, only a few
    SoundTime m_sound;                      // the newest
    std::deque<SoundTime> m_earlierSounds;  // oldest first, only a few
    bool m_lowQuality = false;              // a software encoder is open, and the player has not heard that yet
    bool m_toldAttempts = false;            // that attempts are recorded in low quality: once until the next start of the game
    bool m_toldNotStarted = false;          // that an attempt could not start: once until the next level is opened
    bool m_askStorage = false;              // Keep my best runs has come on, and whether to ask for storage is still to be decided
};

// What a PlayLayer shows at one moment.
struct LevelState {
    RunFlags flags{};
    int best = 0;          // m_level->m_normalPercent
    int checkpoints = 0;   // m_checkpointArray->count()
    bool dead = false;     // m_player1->m_isDead
};

// Hands the events of the level hooks to the judge, in the order it expects, and writes one line for each to the log:
//   event 12.345 s: died, best 40 to 87, practice 0, start position 0, ignore damage 0, checkpoints 0
// or "event without video: ..." when nothing records.
// A reset can run inside the game's own destroyPlayer, levelComplete or togglePracticeMode. The judge has to hear of the
// death first, with the flags it had, so such a reset is held back until the outer event was told.
class LevelEvents final {
public:
    // The number of the visit, never 0. The other functions take it: an old PlayLayer can go away after the next one began,
    // and a level is reset once before it is entered. Those events are logged, but the judge does not hear of them.
    int entered(Session& session, LevelInfo level, LevelState const& now, LocalTime const& clock, Nanos time);
    void left(Session& session, int visit, Nanos time);   // nothing when that visit is over already

    void begin();   // before the game's own destroyPlayer, levelComplete or togglePracticeMode. One of these three comes after it:
    void died(Session& session, int visit, LevelState const& before, LevelState const& after, Nanos time);
    void completed(Session& session, int visit, LevelState const& after, Nanos time);
    void practiceSwitched(Session& session, int visit, LevelState const& after, Nanos time);

    void reset(Session& session, int visit, LevelState const& before, LevelState const& after, LocalTime const& clock, Nanos time);

private:
    struct Reset {
        int visit = 0;
        LevelState before;
        LevelState after;
        LocalTime clock{};
        Nanos time = 0;
    };
    bool goesOn(int visit) const;   // never true for 0, which stands for no visit
    void tell(Session& session, Reset const& reset);
    void end(Session& session);

    int m_visit = 0;   // the one that goes on, 0 when no level is open
    int m_visits = 0;
    int m_depth = 0;   // how many of the game's own functions between begin() and their event are running
    std::optional<Reset> m_held;
};

} // namespace gdr::game
