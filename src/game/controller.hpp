// Owns the recorder, the rules and the overlay, and joins them to the game. Uses Geode.
// Everything here runs on the game thread, which is also the thread that draws.
#pragma once
#include "core/recorder.hpp"
#include "game/floating_button.hpp"
#include "game/frame_log.hpp"
#include "game/messages.hpp"
#include "game/overlay.hpp"
#include "game/session.hpp"
#include <memory>
#include <string>

namespace gdr::game {

inline constexpr Nanos kCloseWait = 3 * kSecond;

class Controller final {
public:
    static Controller& get();   // made at first use and never destroyed

    // From main.cpp.
    void modLoaded();           // settings, log. Nothing that touches the phone's encoder or files
    void texturesLoaded();      // the overlay may draw, the touch pad goes up. May come more than once
    void texturesUnloaded();
    void gameLoaded();          // once, with the main menu up: makeRecorder(), which also looks for what a crash left behind
    void gameClosing();         // Session::closing(kCloseWait), then setLogSink(nullptr)

    // From the hooks.
    void frameDrawn();          // after every other mod drew: copy, then draw our own things on top
    void leavingGame();         // before the game's own code, which puts the sound to sleep. Must not wait
    void backInGame();          // after the game's own code. Also comes at start, without leavingGame()

    // From both buttons, and from the key on Windows.
    void recordPressed();
    ButtonFace face() const;

    // For level_hooks.cpp. Null until gameLoaded().
    Session* session();
    LocalTime clock() const;    // localtime_r

private:
    Controller();
    Scene scene() const;
    std::string levelName() const;   // PlayLayer::get()->m_level->m_levelName, empty in menus
    void settingsChanged();
    void giveHint();                 // about the floating button, once in all
    bool askForStorage(Text question);   // see Session::Outside

    std::unique_ptr<Recorder> m_recorder;   // null until gameLoaded()
    std::unique_ptr<Session> m_session;     // the same
    Messages m_messages;
    FloatingButton m_button;
    Overlay m_overlay;
    FrameLog m_frameLog;
    Wishes m_wishes;
};
// frameDrawn(), in this order: now = steadyNow(), Session::frameDrawn(now) (copy, then events),
// SoundHook::get().tick(now), scene(), Messages::frame, FloatingButton::fingerLost() while the scene changes,
// button shown = support() none and floatingButtonShown(): with the setting off, only to stop a recording by hand;
// Overlay::draw; FrameLog.

} // namespace gdr::game
