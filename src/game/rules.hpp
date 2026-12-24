// What the game part decides, as plain functions. Standard library and core only: the host tests build this too.
// Lengths are the game's own units: the window is 320 high on phones, the origin is the lower left corner.
#pragma once
#include "core/common.hpp"
#include "core/quality.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace gdr::game {

struct Point {
    float x = 0;
    float y = 0;
};
struct Area {   // lower left corner and size
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
};

// What the game shows, read once per frame.
struct Scene {
    bool inLevel = false;         // PlayLayer::get() is set
    bool levelPaused = false;     // PlayLayer::m_isPaused
    bool levelOver = false;       // PlayLayer::m_hasCompletedLevel: the end screen or the retry screen is up
    bool editorPlaying = false;   // LevelEditorLayer::m_playbackMode is Playing
    bool changing = false;        // the running scene is a CCTransitionScene, or noTextures
    bool noTextures = false;      // they are being loaded again, so nothing of ours can be drawn
};
// True while a tap anywhere is a jump: messages wait, and the floating button takes only what is meant for it.
bool tapsAreJumps(Scene const& scene);
// Short messages wait during play, and while the overlay cannot draw them. A fade between two scenes does not hide them.
bool messagesHeld(Scene const& scene);
// Popups are part of the game's picture, so they wait until nothing records and nothing is being played.
bool popupsAllowed(Scene const& scene, bool recording);
// Whether the floating button is there. It lies on top of popups too, and a recording that is started there has the popup in its
// picture, so the button goes while one of ours is open. Without its setting it still comes up while a recording by hand runs (face
// is stop), because nothing else on the screen could stop that one outside of a level. In the pause menu of a level the other
// button does. During play it needs both settings, and in the editor's own play it is never there.
enum class ButtonFace { record, stop };
struct ButtonWishes {
    bool on = true;
    bool whilePlaying = true;
};
bool floatingButtonShown(Scene const& scene, bool popupOpen, ButtonWishes wishes, ButtonFace face);
// The same for every way to start: with a popup of ours open a press can only stop.
bool pressAllowed(bool recording, bool popupOpen);

// Badge
enum class BadgeKind { none, byHand, automatic };
std::string badgeText(BadgeKind kind, Nanos elapsed);   // "REC 1:05", "AUTO 0:42", "REC 1:02:05"
bool badgeDotLit(Nanos elapsed);                        // on for half a second, off for half a second

// Buttons
inline constexpr float kButtonSize = 30;    // diameter of the floating button
inline constexpr float kTouchRadius = 22;   // a finger needs more room than the picture
inline constexpr float kDragStart = 8;      // less movement than this is a tap
inline constexpr float kEdgeGap = 4;        // the button stays this far from the edge of the safe area

struct Place {        // of the floating button, as a share of the room it has: fits any screen shape
    float x = 1.0f;   // 0 is the left end, 1 the right end
    float y = 0.3f;   // 0 is the lower end, 1 the upper end
};
Area buttonRange(Area safe);               // where the middle of the button may be
Point pointOf(Place place, Area range);    // values outside 0 to 1, or not a number, are pulled in
Place placeOf(Point middle, Area range);

// One finger on the floating button: a tap or a drag.
class ButtonGesture final {
public:
    enum class End { none, tap, dropped };
    bool begin(Point finger, Point middle);   // false: not on the button, or another finger is on it already
    Point move(Point finger, Area range);     // the new middle of the button
    End end();
    void cancel();                            // the finger was taken away from us: no tap
    bool active() const;

private:
    bool m_active = false;
    bool m_dragging = false;
    Point m_start;
    Point m_middle;
    Point m_offset;   // from the finger to the middle, so the button does not jump under the finger
};

// Pause menu without the Node IDs mod: the first free place, right side from the bottom up, then left side.
inline constexpr float kSideColumn = 36;   // the game's own side buttons stand this far from the edge
inline constexpr float kSideStep = 34;     // and this far apart
inline constexpr float kSideButton = 28;
Point freePausePlace(Area window, Area safe, std::span<Area const> taken);

// Settings: an unknown text gives the default, because Geode does not check values it loads from disk.
Quality qualityFrom(std::string_view choice);     // "High", "Balanced", "Performance"
int shortSideFrom(std::string_view choice);       // "1080p", "720p"
int framesPerSecondFrom(std::string_view choice); // "60 FPS", "30 FPS"
Nanos soundOffsetFrom(std::int64_t milliseconds); // not more than 500 ms either way

// The folder as the launcher's file manager and Android's Files app show it: what comes after /Android/media/<app>/ or
// /Android/data/<app>/, with > between the parts. The whole path when that is not in it.
std::string launcherFolder(std::string_view path);

} // namespace gdr::game
