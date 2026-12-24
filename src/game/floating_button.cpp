#include "game/floating_button.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/general.hpp>

#include <utility>

using namespace geode::prelude;

namespace gdr::game {

namespace {

// In the window as it is now: the player can change the launcher's display mode between two starts.
Area range() {
    auto const safe = geode::utils::getSafeAreaRect();
    return buttonRange({safe.origin.x, safe.origin.y, safe.size.width, safe.size.height});
}

} // namespace

FloatingButton::FloatingButton(std::function<void()> tapped) : m_tapped(std::move(tapped)) {}

void FloatingButton::loadPlace() {
    Place const standard;
    m_place.x = static_cast<float>(Mod::get()->getSavedValue<double>("button-x", standard.x));
    m_place.y = static_cast<float>(Mod::get()->getSavedValue<double>("button-y", standard.y));
}

void FloatingButton::setShown(bool shown, bool movable) {
    m_shown = shown;
    m_movable = movable;
    if (!shown) fingerLost();
}

bool FloatingButton::shown() const { return m_shown; }

bool FloatingButton::pressed() const { return m_gesture.active(); }

Point FloatingButton::middle() const { return pointOf(m_place, range()); }

bool FloatingButton::fingerDown(Point finger) { return m_shown && m_gesture.begin(finger, middle()); }

void FloatingButton::fingerMoved(Point finger) {
    if (!m_gesture.active()) return;
    auto const room = range();
    auto const middle = m_gesture.move(finger, room);
    if (m_movable) m_place = placeOf(middle, room);
}

void FloatingButton::fingerUp() {
    switch (m_gesture.end()) {
        case ButtonGesture::End::none: break;
        case ButtonGesture::End::tap: m_tapped(); break;
        case ButtonGesture::End::dropped:
            Mod::get()->setSavedValue<double>("button-x", m_place.x);
            Mod::get()->setSavedValue<double>("button-y", m_place.y);
            break;
    }
}

void FloatingButton::fingerLost() { m_gesture.cancel(); }

} // namespace gdr::game
