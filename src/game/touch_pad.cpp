#include "game/touch_pad.hpp"

#include "core/log.hpp"
#include "game/floating_button.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/OverlayManager.hpp>

using namespace geode::prelude;

namespace gdr::game {

namespace {

constexpr int kAboveOtherOverlays = 1000;

Point pointOf(CCTouch* touch) {
    auto const at = touch->getLocation();
    return {at.x, at.y};
}

} // namespace

void TouchPad::putUp(FloatingButton& button) {
    if (isUp()) return;
    auto const pad = new TouchPad();
    if (!pad->setUp(button)) {
        delete pad;
        writeLog(LogLevel::error, "the floating button gets no touches: its layer could not be made");
        return;
    }
    pad->autorelease();
    OverlayManager::get()->addChild(pad, kAboveOtherOverlays);
}

bool TouchPad::isUp() { return OverlayManager::get()->getChildByID("touch-pad"_spr) != nullptr; }

bool TouchPad::setUp(FloatingButton& button) {
    if (!CCLayer::init()) return false;
    m_button = &button;
    setID("touch-pad"_spr);
    setTouchEnabled(true);
    return true;
}

// Geode asks the overlay before the scene and does not look at the priority number.
void TouchPad::registerWithTouchDispatcher() { CCTouchDispatcher::get()->addTargetedDelegate(this, 0, true); }

bool TouchPad::ccTouchBegan(CCTouch* touch, CCEvent*) { return m_button->fingerDown(pointOf(touch)); }

void TouchPad::ccTouchMoved(CCTouch* touch, CCEvent*) { m_button->fingerMoved(pointOf(touch)); }

void TouchPad::ccTouchEnded(CCTouch*, CCEvent*) { m_button->fingerUp(); }

void TouchPad::ccTouchCancelled(CCTouch*, CCEvent*) { m_button->fingerLost(); }

} // namespace gdr::game
