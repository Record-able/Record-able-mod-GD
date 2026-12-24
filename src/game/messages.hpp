// Shows the texts: lines through the overlay, popups through Geode when nothing records. Uses Geode.
#pragma once
#include "game/message_line.hpp"
#include "game/rules.hpp"
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/utils/cocos.hpp>
#include <functional>

namespace gdr::game {

class Messages final {
public:
    void tell(Text text);
    void ask(Text text, std::function<void(bool allowed)> answered);   // popup with kNotNow and kAllow
    // Every frame. Gives back the line to draw, and lets popups out one after the other when popupsAllowed(). One that is
    // open when the scene changes comes again afterwards.
    std::optional<ShownText> frame(Nanos now, Scene const& scene, bool recording);
    bool popupOpen() const;   // one of ours is in the game's picture

private:
    MessageLine m_line;
    PopupLine m_popups;
    geode::Ref<FLAlertLayer> m_open;   // the popup that was shown last
    Popup m_shown;                     // what m_open says, to show it again after a scene change
};

} // namespace gdr::game
