// Takes the touches for the floating button. It draws nothing and stands in Geode's OverlayManager:
// Geode 6.1.0 gives touches only to nodes under the running scene or under that node. Uses Geode.
#pragma once
#include <Geode/cocos/layers_scenes_transitions_nodes/CCLayer.h>
#include <Geode/cocos/touch_dispatcher/CCTouch.h>

namespace gdr::game {

class FloatingButton;

class TouchPad final : public cocos2d::CCLayer {
public:
    // Again after every texture load: Geode empties the OverlayManager when textures go.
    static void putUp(FloatingButton& button);
    static bool isUp();

    void registerWithTouchDispatcher() override;   // one finger at a time, swallows what it takes
    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchCancelled(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;

private:
    bool setUp(FloatingButton& button);
    FloatingButton* m_button = nullptr;
};

} // namespace gdr::game
