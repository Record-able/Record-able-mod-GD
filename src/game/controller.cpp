#include "game/controller.hpp"

#include "core/log.hpp"
#include "game/settings.hpp"
#include "game/sound_hook.hpp"
#include "game/touch_pad.hpp"

#include <Geode/Geode.hpp>
#include <Geode/cocos/platform/android/jni/JniHelper.h>
#include <Geode/utils/AndroidEvent.hpp>
#include <Geode/utils/general.hpp>
#include <Geode/utils/permission.hpp>

#include <cstdlib>
#include <ctime>
#include <format>
#include <utility>

using namespace geode::prelude;

namespace gdr::game {

namespace {

constexpr Nanos kExitWait = 300 * kMillisecond;

Recorder* g_recorder = nullptr;  // for finishBeforeExit() only, which cannot ask the controller for it

// For Android 8 to 10: a restart through Geode's menu ends there in exit(), which runs destructors while our threads still run, and
// tells nobody before. What is not finished after this short time is finished at the next start.
// From Android 11 on such a restart ends in _exit() and never comes here. It counts like a crash, and the next start repairs the file.
void finishBeforeExit() {
    setLogSink(nullptr);  // Geode's log may be gone before our threads are
    if (g_recorder) g_recorder->finish(kExitWait);
}

double inMilliseconds(Nanos time) { return static_cast<double>(time) / kMillisecond; }

void logFrames(FrameLog& log, Nanos now, bool flush) {
    for (auto const& line : log.lines(now, flush)) writeLog(LogLevel::info, line);
}

Session::Sound soundOn() {
    auto const format = SoundHook::get().format();
    if (!format) {
        writeLog(LogLevel::error, "no sound: " + format.error());
        return {};
    }
    if (auto const started = SoundHook::get().start(); !started) {
        writeLog(LogLevel::error, "no sound: " + started.error());
        return {};
    }
    writeLog(LogLevel::info, format->text());
    return {&SoundHook::get().tap(), format->rate};
}

bool soundOff() {
    bool const heard = SoundHook::get().heard();
    SoundHook::get().stop();
    writeLog(LogLevel::info, SoundHook::get().report());
    return heard;
}

// What a log from somebody else's phone has to answer first.
void logPhone() {
    auto const window = CCDirector::get()->getWinSize();
    auto const frame = CCEGLView::get()->getFrameSize();
    auto const safe = geode::utils::getSafeAreaRect();
    writeLog(LogLevel::info, std::format("launcher {}, window {:.1f} x {:.1f}, frame {:.0f} x {:.0f}, safe area {:.1f} {:.1f} {:.1f} x {:.1f}",
                                         geode::utils::getLauncherVersion().unwrapOr(0), window.width, window.height, frame.width, frame.height,
                                         safe.origin.x, safe.origin.y, safe.size.width, safe.size.height));
    for (auto const hook : Mod::get()->getHooks()) {
        writeLog(hook->isEnabled() ? LogLevel::info : LogLevel::error,
                 std::format("hook {}: {}, priority {}", hook->getDisplayName(), hook->isEnabled() ? "on" : "OFF", hook->getPriority()));
    }
}

} // namespace

Controller& Controller::get() {
    static auto* const one = new Controller;
    return *one;
}

Controller::Controller() : m_button([this] { recordPressed(); }) {}

void Controller::modLoaded() {
    m_wishes = readWishes();
    listenForSettings([this] { settingsChanged(); });
}

void Controller::texturesLoaded() {
    writeLog(LogLevel::info, "textures loaded");
    m_overlay.texturesLoaded();
    m_button.loadPlace();
    TouchPad::putUp(m_button);
}

void Controller::texturesUnloaded() {
    writeLog(LogLevel::info, "textures unloaded");
    m_overlay.texturesUnloaded();
    m_button.fingerLost();  // Geode takes the touch pad down now, so nobody will say that the finger went up
}

void Controller::gameLoaded() {
    if (m_session) return;
    logPhone();
    RecorderSetup setup;
    setup.folder = Mod::get()->getPersistentDir().string();
    setup.javaVm = JniHelper::getJavaVM();
    m_recorder = makeRecorder(setup);
    g_recorder = m_recorder.get();
    if (std::atexit(finishBeforeExit) != 0) writeLog(LogLevel::warn, "no atexit: on Android 8 to 10 a restart will not wait for the recorder");
    m_session = std::make_unique<Session>(*m_recorder, Session::Outside{[this](Text text) { m_messages.tell(std::move(text)); }, soundOn, soundOff,
                                                                        [this](Text question) { return askForStorage(std::move(question)); }});
    m_session->setWishes(m_wishes, steadyNow());
    giveHint();
}

void Controller::gameClosing() {
    if (m_session) {
        Nanos const now = steadyNow();
        logFrames(m_frameLog, now, true);
        bool const finished = m_session->closing(kCloseWait, now);
        writeLog(finished ? LogLevel::info : LogLevel::warn,
                 std::format("closing took {:.0f} ms, {}", inMilliseconds(steadyNow() - now),
                             finished ? "every file is finished" : "not every file was finished in time, the next start does it"));
    }
    setLogSink(nullptr);
}

void Controller::frameDrawn() {
    Nanos const now = steadyNow();
    if (!m_session) return;
    bool const wasRecording = m_session->recording();
    m_session->frameDrawn(now);
    SoundHook::get().tick(now);

    bool const recording = m_session->recording();
    auto const seen = scene();
    bool const playing = tapsAreJumps(seen);
    auto const text = m_messages.frame(now, seen, recording);  // first: it may open a popup, and then the button goes at once
    // cocos2d drops every touch during a fade, so nobody will say that the finger went up. The button stays, or it would blink at
    // every change of the menu.
    if (seen.changing) m_button.fingerLost();
    m_button.setShown(floatingButtonShown(seen, m_messages.popupOpen(), m_wishes.button, m_session->face()) && m_recorder->support() == Problem::none,
                      !playing);
    m_overlay.draw({
        .badge = m_session->badge(now),
        .buttonShown = m_button.shown(),
        .buttonPressed = m_button.pressed(),
        .buttonFaint = playing,
        .button = m_button.middle(),
        .face = m_session->face(),
        .text = text,
    });

    m_frameLog.add(now, steadyNow() - now, playing, recording);
    logFrames(m_frameLog, now, recording != wasRecording);
}

void Controller::leavingGame() {
    m_button.fingerLost();
    if (!m_session) return;
    Nanos const now = steadyNow();
    writeLog(LogLevel::info, "leaving the game");
    m_session->leavingGame(now);
    logFrames(m_frameLog, now, true);
}

void Controller::backInGame() {
    if (!m_session) return;
    writeLog(LogLevel::info, "back in the game");
    m_session->backInGame(steadyNow());
}

void Controller::recordPressed() {
    if (!m_session) return;
    writeLog(LogLevel::info, face() == ButtonFace::stop ? "button: stop" : "button: record");
    if (!pressAllowed(m_session->recording(), m_messages.popupOpen())) {
        writeLog(LogLevel::info, "nothing starts while one of our popups is open: it would be in the video");
        return;
    }
    bool const wasRecording = m_session->recording();
    Nanos const now = steadyNow();
    m_session->recordPressed(levelName(), clock(), now);
    logFrames(m_frameLog, now, m_session->recording() != wasRecording);
}

ButtonFace Controller::face() const { return m_session ? m_session->face() : ButtonFace::record; }

Session* Controller::session() { return m_session.get(); }

LocalTime Controller::clock() const {
    auto const seconds = std::time(nullptr);
    std::tm local{};
    localtime_r(&seconds, &local);
    return {local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec};
}

Scene Controller::scene() const {
    Scene seen;
    auto* const running = CCDirector::get()->getRunningScene();
    seen.noTextures = !TouchPad::isUp();  // it is away exactly as long as the textures
    seen.changing = !running || typeinfo_cast<CCTransitionScene*>(running) || seen.noTextures;  // a popup would have no pictures
    if (auto const play = PlayLayer::get()) {
        seen.inLevel = true;
        seen.levelPaused = play->m_isPaused;
        seen.levelOver = play->m_hasCompletedLevel;
    } else if (auto const editor = LevelEditorLayer::get()) {
        seen.editorPlaying = editor->m_playbackMode == PlaybackMode::Playing;
    }
    return seen;
}

std::string Controller::levelName() const {
    auto const play = PlayLayer::get();
    return play && play->m_level ? std::string(play->m_level->m_levelName) : std::string();
}

void Controller::settingsChanged() {
    m_wishes = readWishes();
    if (!m_session) return;
    m_session->changeWishes(m_wishes, steadyNow());
    giveHint();
}

void Controller::giveHint() {
    auto const mod = Mod::get();
    if (m_wishes.button.on && m_recorder->support() == Problem::none && !mod->getSavedValue<bool>("hint-shown")) {
        mod->setSavedValue("hint-shown", true);
        m_messages.tell(texts::firstHint());
    }
}

bool Controller::askForStorage(Text question) {
    auto const mod = Mod::get();
    if (mod->getSavedValue<bool>("asked-for-storage")) return false;
    mod->setSavedValue("asked-for-storage", true);
    m_messages.ask(std::move(question), [](bool allowed) {
        writeLog(LogLevel::info, allowed ? "storage: the player agrees" : "storage: not now");
        if (!allowed) return;
        permission::requestPermission(permission::Permission::ReadAllFiles, [](bool granted) {
            writeLog(LogLevel::info, granted ? "storage: allowed" : "storage: refused");
        });
    });
    return true;
}

} // namespace gdr::game
