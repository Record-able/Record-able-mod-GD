// Where the floating button is and what a finger does to it. Drawing is in overlay.hpp. Uses Geode.
#pragma once
#include "game/rules.hpp"
#include <functional>

namespace gdr::game {

class FloatingButton final {
public:
    explicit FloatingButton(std::function<void()> tapped);

    void loadPlace();              // from the mod's saved values, after the first texture load
    // Hiding it while a finger is on it drops the finger, without a tap. During play it is not movable: a finger that slides
    // over it neither moves nor taps it.
    void setShown(bool shown, bool movable);
    bool shown() const;
    bool pressed() const;
    Point middle() const;          // in the current window and safe area

    // From TouchPad.
    bool fingerDown(Point finger); // true: this finger is ours and the game does not get it
    void fingerMoved(Point finger);   // nothing when the finger was dropped
    void fingerUp();               // a tap calls back, a drag saves the new place
    void fingerLost();

private:
    std::function<void()> m_tapped;
    ButtonGesture m_gesture;
    Place m_place;
    bool m_shown = false;
    bool m_movable = true;
};

} // namespace gdr::game
