// The pictures of both record buttons: one of Geode's round bases with our icon on it. Uses Geode.
#pragma once
#include "game/rules.hpp"
#include <Geode/cocos/sprite_nodes/CCSprite.h>

namespace gdr::game {

// record: grey base, red dot. stop: red base, white square.
// Null only when the pictures are missing. Not kept by us: the caller adds it to a node.
cocos2d::CCSprite* makeFace(ButtonFace face, float diameter);

} // namespace gdr::game
