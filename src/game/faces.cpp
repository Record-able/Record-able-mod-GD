#include "game/faces.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>

using namespace geode::prelude;

namespace gdr::game {

CCSprite* makeFace(ButtonFace face, float diameter) {
    bool const stop = face == ButtonFace::stop;
    auto const icon = CCSprite::createWithSpriteFrameName(stop ? "rec-stop.png"_spr : "rec-dot.png"_spr);
    if (!icon) return nullptr;
    auto const sprite = CircleButtonSprite::create(icon, stop ? CircleBaseColor::Red : CircleBaseColor::Gray, CircleBaseSize::Small);
    if (!sprite || sprite->getContentSize().width <= 0) return nullptr;
    sprite->setScale(diameter / sprite->getContentSize().width);
    return sprite;
}

} // namespace gdr::game
