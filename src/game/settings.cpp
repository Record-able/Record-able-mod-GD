#include "game/settings.hpp"

#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

using namespace geode::prelude;

namespace gdr::game {

Wishes readWishes() {
    auto const mod = Mod::get();
    Wishes wishes;
    wishes.video.quality = qualityFrom(mod->getSettingValue<std::string>("quality"));
    wishes.video.shortSide = shortSideFrom(mod->getSettingValue<std::string>("resolution"));
    wishes.video.fps = framesPerSecondFrom(mod->getSettingValue<std::string>("frame-rate"));
    wishes.keepBestRuns = mod->getSettingValue<bool>("keep-best-runs");
    wishes.soundOffset = soundOffsetFrom(mod->getSettingValue<std::int64_t>("sound-offset"));
    wishes.showBadge = mod->getSettingValue<bool>("show-badge");
    wishes.button.on = mod->getSettingValue<bool>("floating-button");
    wishes.button.whilePlaying = mod->getSettingValue<bool>("button-while-playing");
    return wishes;
}

void listenForSettings(std::function<void()> changed) {
    listenForAllSettingChanges([changed = std::move(changed)](std::string_view, std::shared_ptr<SettingV3>) { changed(); });
}

} // namespace gdr::game
