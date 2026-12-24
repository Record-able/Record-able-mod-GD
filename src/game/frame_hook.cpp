// The one place where the finished frame is still there and every other mod has drawn. swapBuffers would be the usual one, but on
// Android it is an empty function, too short for a hook.
#include "game/controller.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/CCDirector.hpp>

using namespace geode::prelude;

class $modify(GdrDirector, CCDirector) {
    static void onModify(auto& self) {
        if (!self.setHookPriorityPost("cocos2d::CCDirector::drawScene", Priority::Last)) {
            log::error("drawScene: no priority, so what other mods draw can be missing in the video");
        }
    }

    void drawScene() {
        CCDirector::drawScene();
        gdr::game::Controller::get().frameDrawn();
    }
};
