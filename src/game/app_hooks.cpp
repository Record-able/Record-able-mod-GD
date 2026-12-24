#include "game/controller.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/AppDelegate.hpp>

using namespace geode::prelude;
using gdr::game::Controller;

class $modify(GdrAppDelegate, AppDelegate) {
    static void onModify(auto& self) {
        if (!self.setHookPriorityPre("AppDelegate::applicationDidEnterBackground", Priority::First) ||
            !self.setHookPriorityPost("AppDelegate::applicationWillEnterForeground", Priority::Last)) {
            log::error("background and foreground: no priority");
        }
    }

    // The game's own code puts the sound to sleep, and after that no FMOD call is allowed. So ours comes before it.
    void applicationDidEnterBackground() override {
        Controller::get().leavingGame();
        AppDelegate::applicationDidEnterBackground();
    }

    void applicationWillEnterForeground() override {
        AppDelegate::applicationWillEnterForeground();
        Controller::get().backInGame();
    }
};
