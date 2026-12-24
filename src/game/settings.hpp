// Reads the mod's settings page. Uses Geode.
#pragma once
#include "game/session.hpp"
#include <functional>

namespace gdr::game {

Wishes readWishes();
// Calls back on the game thread after any of our settings changed. Once, when the mod is loaded.
void listenForSettings(std::function<void()> changed);

} // namespace gdr::game
