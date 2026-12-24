#include "core/log.hpp"
#include "game/controller.hpp"

#include <Geode/Geode.hpp>
#include <Geode/loader/GameEvent.hpp>

using namespace geode::prelude;
using gdr::game::Controller;

namespace {

// Called from any thread, and Geode's log allows that.
void writeToGeode(gdr::LogLevel level, std::string_view line) {
    switch (level) {
        case gdr::LogLevel::debug: log::debug("{}", line); break;
        case gdr::LogLevel::info: log::info("{}", line); break;
        case gdr::LogLevel::warn: log::warn("{}", line); break;
        case gdr::LogLevel::error: log::error("{}", line); break;
    }
}

}  // namespace

$on_mod(Loaded) {
    gdr::setLogSink(writeToGeode);
    gdr::writeLog(gdr::LogLevel::info, fmt::format("{} {}, Geode {}, Geometry Dash {}, {}", Mod::get()->getName(), Mod::get()->getVersion(),
                                                   Loader::get()->getVersion(), Loader::get()->getGameVersion(), platform::getString()));
    Controller::get().modLoaded();
}

$on_game(TexturesLoaded) { Controller::get().texturesLoaded(); }
$on_game(TexturesUnloaded) { Controller::get().texturesUnloaded(); }
$on_game(Loaded) { Controller::get().gameLoaded(); }
$on_game(Exiting) { Controller::get().gameClosing(); }  // Geode ends its log later in the same event
