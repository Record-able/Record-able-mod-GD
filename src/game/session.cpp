#include "game/session.hpp"

#include "core/log.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace gdr::game {

namespace {

constexpr std::size_t kMostRemembered = 32;  // files of one time with sound, and such times: a video is saved soon after its end

// For the log, never for the player.
std::string_view nameOf(Problem problem) {
    switch (problem) {
        case Problem::none: return "no problem";
        case Problem::systemTooOld: return "system too old";
        case Problem::notHere: return "not here";
        case Problem::noEncoder: return "no encoder";
        case Problem::encoderBusy: return "encoder busy";
        case Problem::encoderFailed: return "encoder failed";
        case Problem::graphicsFailed: return "graphics failed";
        case Problem::noSpace: return "no space";
        case Problem::spaceRanOut: return "space ran out";
        case Problem::cannotWrite: return "cannot write";
        case Problem::noPermission: return "no permission";
        case Problem::notInGallery: return "not in the gallery";
    }
    return "unknown problem";
}

std::string_view nameOf(RecorderEvent::Type type) {
    switch (type) {
        case RecorderEvent::Type::started: return "started";
        case RecorderEvent::Type::notStarted: return "not started";
        case RecorderEvent::Type::noSound: return "no sound";
        case RecorderEvent::Type::ended: return "ended";
        case RecorderEvent::Type::saved: return "saved";
        case RecorderEvent::Type::lost: return "lost";
        case RecorderEvent::Type::recovered: return "recovered";
    }
    return "unknown event";
}

std::string_view nameOf(Quality quality) {
    switch (quality) {
        case Quality::high: return "high";
        case Quality::balanced: return "balanced";
        case Quality::performance: return "performance";
    }
    return "unknown";
}

std::string_view nameOf(FileEnd end) {
    switch (end) {
        case FileEnd::keep: return "keep";
        case FileEnd::drop: return "drop";
        case FileEnd::hold: return "hold";
    }
    return "unknown";
}

void logOptions(RecordingOptions const& options) {
    auto const sound = options.sound ? std::format("sound {} Hz", options.mixerRate) : std::string("no sound");
    writeLog(LogLevel::info, std::format("opening: {}p, {} FPS, quality {}, {}, offset {} ms", options.video.shortSide, options.video.fps,
                                         nameOf(options.video.quality), sound, options.soundOffset / kMillisecond));
}

void logOrder(FileOrder const& order) {
    std::string line;
    if (order.mark) line += std::format(", mark {} {}%", workVideoFile(order.mark->id), order.mark->verdict.percent);
    if (order.end) line += std::format(", end {} {}", workVideoFile(order.end->id), nameOf(order.end->how));
    if (order.start) line += std::format(", start {}", workVideoFile(order.start->id));
    writeLog(LogLevel::info, "order: " + line.substr(2));
}

// tools/death_sync.py reads the line that says which recording started.
void logEvent(RecorderEvent const& event) {
    using Type = RecorderEvent::Type;
    std::string line = std::format("recorder: {} ", nameOf(event.type));
    line += event.type == Type::recovered ? std::to_string(event.count) : workVideoFile(event.id);
    if (event.problem != Problem::none) line += std::format(", {}", nameOf(event.problem));
    for (std::string const& part : {event.fileName, event.folder, event.detail}) {
        if (!part.empty()) line += ", " + part;
    }
    if (event.silent) line += ", without sound";
    if (event.software) line += ", with a software encoder";
    bool const bad = event.problem != Problem::none || event.type == Type::noSound || event.type == Type::lost || event.silent || event.software;
    writeLog(bad ? LogLevel::warn : LogLevel::info, line);
}

// tools/death_sync.py reads the deaths: the seconds count from the first picture of the video.
void logLevelEvent(Session const& session, Nanos time, std::string_view what) {
    auto const inVideo = session.videoTime(time);
    auto const when = inVideo ? std::format("{:.3f} s", static_cast<double>(*inVideo) / kSecond) : std::string("without video");
    writeLog(LogLevel::info, std::format("event {}: {}", when, what));
}

std::string describe(LevelState const& state) {
    return std::format("practice {:d}, start position {:d}, ignore damage {:d}, checkpoints {}", state.flags.practice, state.flags.testMode,
                       state.flags.ignoreDamage, state.checkpoints);
}

} // namespace

Session::Session(Recorder& recorder, Outside outside) : m_recorder(recorder), m_outside(std::move(outside)) {}

void Session::setWishes(Wishes const& wishes, Nanos now) {
    if (wishes.keepBestRuns != m_wishes.keepBestRuns) m_askStorage = wishes.keepBestRuns;
    m_wishes = wishes;
    carryOut(m_judge.setEnabled(m_wishes.keepBestRuns && m_recorder.support() == Problem::none), now);
}

void Session::changeWishes(Wishes const& wishes, Nanos now) {
    bool const switchedOn = wishes.keepBestRuns && !m_wishes.keepBestRuns;
    setWishes(wishes, now);
    if (auto const problem = m_recorder.support(); switchedOn && problem != Problem::none) tellCannotRecord(problem);
}

void Session::recordPressed(std::string_view levelName, LocalTime const& clock, Nanos now) {
    if (m_judge.byHand()) return carryOut(m_judge.stopByHand(), now);
    if (auto const problem = m_recorder.support(); problem != Problem::none) return tellCannotRecord(problem);
    // The system's question sends the game to the background, which would end any recording. So it comes before one, and the player
    // presses again after it.
    if (!recording() && m_recorder.needsStoragePermission() && m_outside.askForStorage(texts::askForStorage(true))) return;
    carryOut(m_judge.startByHand(clock, levelName), now);
}

AttemptJudge& Session::judge() { return m_judge; }

void Session::carryOut(FileOrder const& order, Nanos now) {
    if (order.empty()) return;
    RecordingOptions options{.video = m_wishes.video, .soundOffset = m_wishes.soundOffset};
    auto const before = m_recorder.state();
    bool const cut = order.start && before != RecorderState::idle;  // the encoder is open already
    if (order.start && !cut) {
        auto const sound = m_outside.soundOn();
        m_earlierSounds.push_back(std::exchange(m_sound, {.on = true, .expected = sound.tap != nullptr}));
        if (m_earlierSounds.size() > kMostRemembered) m_earlierSounds.pop_front();
        m_lowQuality = false;  // it is known when the first picture comes
        options.sound = sound.tap;
        options.mixerRate = sound.rate;
        logOptions(options);
    }
    logOrder(order);
    m_recorder.order(order, options);
    if (order.start) {
        m_newest = order.start->id;
        m_since = now;
        m_sound.files.push_back(order.start->id);
        if (m_sound.files.size() > kMostRemembered) m_sound.files.pop_front();
        if (order.start->id.mode == Mode::byHand) {  // it goes on with the encoder of an attempt
            // Then nobody says `started` again, unless the attempt had no picture yet.
            if (before == RecorderState::recording && !m_wishes.showBadge) m_outside.tell(texts::started());
            tellLowQuality(Mode::byHand);
        }
        // The recorder has said for an attempt that there is no tap. It does not say so again, nor does it call such a video silent.
        if (cut && order.start->id.mode == Mode::byHand && m_sound.reported && !m_sound.expected) m_sound.missing = true;
    }
    // An attempt on hold can still be dropped. When it is saved, soundOf() knows whether its sound was missing.
    if (order.mark) m_sound.kept = order.mark->id;
    if (order.end && order.end->how == FileEnd::keep) m_sound.kept = order.end->id;
    if (order.start && order.start->id.mode == Mode::byHand) m_sound.kept = order.start->id;
    soundOffWhenIdle(now);
}

// Decided at the end: in between, the game's mixer may only be asleep, and whether blocks come in a paused level is not known.
void Session::soundOff(Nanos now) {
    if (!std::exchange(m_sound.on, false)) return;
    bool const heard = m_outside.soundOff();
    if (heard || !m_sound.expected || !m_sound.firstPicture || now - *m_sound.firstPicture < kMissingSound) return;
    writeLog(LogLevel::warn, "sound is missing in what was recorded");
    m_sound.missing = true;
}

void Session::soundOffWhenIdle(Nanos now) {
    if (recording() || !m_sound.on) return;
    soundOff(now);
    if (m_sound.missing && m_sound.kept) tellNoSound(&m_sound, *m_sound.kept, texts::soundMissing());
}

Session::SoundTime* Session::soundOf(WorkId const& id) {
    if (std::ranges::contains(m_sound.files, id)) return &m_sound;
    auto const earlier = std::ranges::find_if(m_earlierSounds, [&](SoundTime const& sound) { return std::ranges::contains(sound.files, id); });
    return earlier == m_earlierSounds.end() ? nullptr : &*earlier;
}

void Session::tellNoSound(SoundTime* sound, WorkId const& id, Text text) {
    bool const byHand = id.mode == Mode::byHand;
    auto const told = [&](SoundTime const& time) { return byHand ? time.toldByHand : time.told; };
    auto const toldOfPart = [&](SoundTime const& time) {
        return told(time) && std::ranges::any_of(time.files, [&](WorkId const& file) { return sameRecording(file, id); });
    };
    if ((sound && told(*sound)) || toldOfPart(m_sound) || std::ranges::any_of(m_earlierSounds, toldOfPart)) return;
    if (sound) {
        sound->told = true;  // the attempts before a recording by hand have lost their sound for the same reason
        if (byHand) sound->toldByHand = true;
    }
    m_outside.tell(std::move(text));
}

void Session::tellLowQuality(Mode mode) {
    if (!m_lowQuality || (mode == Mode::automatic && std::exchange(m_toldAttempts, true))) return;
    m_lowQuality = false;
    m_outside.tell(texts::lowQuality());
}

void Session::tellCannotRecord(Problem problem) {
    writeLog(LogLevel::warn, std::format("cannot record: {}, {}", nameOf(problem), m_recorder.supportDetail()));
    m_outside.tell(texts::cannotRecord(problem, m_recorder.supportDetail()));
}

void Session::askForStorageWhenIdle() {
    if (!m_askStorage || recording()) return;
    m_askStorage = false;
    if (m_recorder.support() == Problem::none && m_recorder.needsStoragePermission()) m_outside.askForStorage(texts::askForStorage(false));
}

void Session::enter(LevelInfo level, RunFlags flags, LocalTime const& clock, Nanos now) {
    m_toldNotStarted = false;
    setWishes(m_wishes, now);  // a problem in an earlier level has switched Keep my best runs off
    carryOut(m_judge.enter(std::move(level), flags, clock), now);
}

void Session::frameDrawn(Nanos now) {
    m_recorder.frame(now);
    for (auto const& event : m_recorder.takeEvents()) handle(event, now);
    soundOffWhenIdle(now);
    askForStorageWhenIdle();
}

void Session::leavingGame(Nanos now) {
    soundOff(now);
    auto const order = m_judge.background();
    if (order.end && order.end->id.mode == Mode::byHand) earlyEnd(order.end->id).leftGame = true;
    carryOut(order, now);
    if (m_sound.missing && m_sound.kept) tellNoSound(&m_sound, *m_sound.kept, texts::soundMissing());  // only the order says what is kept
}

void Session::backInGame(Nanos now) { carryOut(m_judge.foreground(), now); }

bool Session::closing(Nanos atMost, Nanos now) {
    soundOff(now);  // nobody would see a message now: the log has it
    carryOut(m_judge.stopAll(), now);
    return m_recorder.finish(atMost);
}

bool Session::recording() const { return m_recorder.state() != RecorderState::idle; }

ButtonFace Session::face() const { return m_judge.byHand() ? ButtonFace::stop : ButtonFace::record; }

Badge Session::badge(Nanos now) const {
    if (!m_wishes.showBadge) return {};
    if (now < m_keptUntil && !m_judge.byHand()) return {BadgeKind::automatic, m_kept, true};
    if (m_recorder.state() != RecorderState::recording) return {};
    auto const kind = m_judge.byHand() ? BadgeKind::byHand : BadgeKind::automatic;
    return {kind, badgeText(kind, now - m_since), badgeDotLit(now - m_since)};
}

std::optional<Nanos> Session::videoTime(Nanos now) const {
    if (m_recorder.state() != RecorderState::recording) return std::nullopt;
    return now - m_since;
}

Session::EarlyEnd& Session::earlyEnd(WorkId const& id) {
    auto const known = std::ranges::find(m_earlyEnds, id, &EarlyEnd::id);
    if (known != m_earlyEnds.end()) return *known;
    // Nothing more is heard of a recording that never had a picture, so its entry would stay forever.
    if (m_earlyEnds.size() == 8) m_earlyEnds.erase(m_earlyEnds.begin());
    return m_earlyEnds.emplace_back(EarlyEnd{.id = id});
}

Session::EarlyEnd Session::takeEarlyEnd(WorkId const& id) {
    auto const known = std::ranges::find(m_earlyEnds, id, &EarlyEnd::id);
    if (known == m_earlyEnds.end()) return {};
    auto const early = *known;
    m_earlyEnds.erase(known);
    return early;
}

void Session::handle(RecorderEvent const& event, Nanos now) {
    logEvent(event);
    switch (event.type) {
        case RecorderEvent::Type::started:
            m_since = now;
            if (!m_sound.firstPicture) m_sound.firstPicture = now;
            if (!m_wishes.showBadge && m_judge.byHand()) m_outside.tell(texts::started());
            m_lowQuality = event.software;
            tellLowQuality(event.id.mode);
            break;
        case RecorderEvent::Type::notStarted:
            if (event.id != m_newest) break;  // another one runs by now
            takeEarlyEnd(event.id);
            carryOut(m_judge.stopAll(), now);
            if (event.id.mode == Mode::byHand) {
                m_outside.tell(texts::cannotRecord(event.problem, m_recorder.supportDetail()));
            } else if (m_wishes.keepBestRuns && !std::exchange(m_toldNotStarted, true)) {
                m_outside.tell(texts::attemptsNotStarted(event.problem));
            }
            break;
        case RecorderEvent::Type::noSound:
            if (auto* const sound = soundOf(event.id)) sound->reported = true;  // also when the player knows it already
            tellNoSound(soundOf(event.id), event.id, texts::noSound());
            break;
        case RecorderEvent::Type::ended:
            if (event.id != m_newest) break;
            carryOut(m_judge.stopAll(), now);
            if (event.id.mode == Mode::byHand) {
                earlyEnd(event.id).problem = event.problem;  // told when the video is saved, in one message
            } else if (m_wishes.keepBestRuns) {
                m_outside.tell(texts::attemptsStopped(event.problem));  // now: most attempts are dropped without a word
            }
            break;
        case RecorderEvent::Type::saved: {
            auto const early = takeEarlyEnd(event.id);
            auto const sound = soundOf(event.id);
            if (event.silent || (sound && sound->missing)) tellNoSound(sound, event.id, texts::soundMissing());
            if (!event.folder.empty()) {
                m_outside.tell(texts::outsideGallery(event.problem, launcherFolder(event.folder), event.fileName, early.leftGame, early.problem));
            } else if (event.verdict && m_wishes.showBadge && !m_judge.byHand()) {
                m_kept = event.verdict->complete() ? "complete saved" : std::format("{}% saved", event.verdict->percent);
                m_keptUntil = now + kKeptTime;
            } else if (event.verdict) {
                m_outside.tell(texts::attemptSaved(*event.verdict, event.fileName));
            } else {
                m_outside.tell(texts::saved(early.leftGame, early.problem, event.fileName));
            }
            break;
        }
        case RecorderEvent::Type::lost:
            takeEarlyEnd(event.id);
            m_outside.tell(texts::lost());
            break;
        case RecorderEvent::Type::recovered:
            if (event.count > 0) m_outside.tell(texts::recovered(event.count, event.fileName));
            break;
    }
}

int LevelEvents::entered(Session& session, LevelInfo level, LevelState const& now, LocalTime const& clock, Nanos time) {
    m_visits += 1;
    m_visit = m_visits;
    logLevelEvent(session, time, std::format("entered, best {}, {}", now.best, describe(now)));
    session.enter(std::move(level), now.flags, clock, time);
    return m_visit;
}

void LevelEvents::left(Session& session, int visit, Nanos time) {
    if (!goesOn(visit)) return;
    m_visit = 0;
    logLevelEvent(session, time, "left");
    session.carryOut(session.judge().leave(), time);
}

void LevelEvents::begin() { m_depth += 1; }

void LevelEvents::died(Session& session, int visit, LevelState const& before, LevelState const& after, Nanos time) {
    LevelState const& atDeath = m_held ? m_held->before : after;
    // The game calls destroyPlayer in every step of its physics while something keeps the player alive in a spike, and once more
    // for the second player of a dual.
    if ((atDeath.dead && !before.dead) || atDeath.best > before.best) {
        logLevelEvent(session, time, std::format("died, best {} to {}, {}", before.best, atDeath.best, describe(atDeath)));
        if (goesOn(visit)) session.carryOut(session.judge().died(before.best, atDeath.best, atDeath.flags), time);
    }
    end(session);
}

void LevelEvents::completed(Session& session, int visit, LevelState const& after, Nanos time) {
    LevelState const& atEnd = m_held ? m_held->before : after;
    logLevelEvent(session, time, std::format("completed, best {}, {}", atEnd.best, describe(atEnd)));
    if (goesOn(visit)) session.carryOut(session.judge().completed(atEnd.flags), time);
    end(session);
}

void LevelEvents::practiceSwitched(Session& session, int visit, LevelState const& after, Nanos time) {
    logLevelEvent(session, time, std::format("practice switched, best {}, {}", after.best, describe(after)));
    if (goesOn(visit)) session.carryOut(session.judge().flagsChanged(after.flags), time);
    end(session);
}

void LevelEvents::reset(Session& session, int visit, LevelState const& before, LevelState const& after, LocalTime const& clock, Nanos time) {
    Reset const reset{visit, before, after, clock, time};
    if (m_depth == 0) {
        tell(session, reset);
    } else if (m_held) {
        m_held->after = after;  // reset twice: the event before them still needs what was true before the first one
        m_held->clock = clock;
        m_held->time = time;
    } else {
        m_held = reset;
    }
}

bool LevelEvents::goesOn(int visit) const { return visit != 0 && visit == m_visit; }

void LevelEvents::tell(Session& session, Reset const& reset) {
    logLevelEvent(session, reset.time, std::format("reset, best {}, {}", reset.after.best, describe(reset.after)));
    if (!goesOn(reset.visit)) return;
    session.carryOut(session.judge().reset(reset.after.checkpoints == 0, reset.after.flags, reset.clock), reset.time);
}

void LevelEvents::end(Session& session) {
    m_depth -= 1;
    if (m_depth == 0 && m_held) tell(session, *std::exchange(m_held, std::nullopt));
}

} // namespace gdr::game
