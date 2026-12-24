// Draws the badge, the floating button and the short messages on top of the finished frame, after the
// picture was copied. The nodes are in no scene, so nothing else ever draws them. Uses Geode.
#pragma once
#include "game/gl_watch.hpp"
#include "game/message_line.hpp"
#include "game/session.hpp"
#include <Geode/utils/cocos.hpp>
#include <optional>

namespace gdr::game {

class Overlay final {
public:
    struct View {
        Badge badge;
        bool buttonShown = false;
        bool buttonPressed = false;
        bool buttonFaint = false;   // during play, so that the level is seen through it
        Point button;
        ButtonFace face = ButtonFace::record;
        std::optional<ShownText> text;
    };

    void texturesLoaded();         // from now on draw() may make the nodes
    void texturesUnloaded();       // drops them, before the game throws its textures away
    void draw(View const& view);   // once per frame, last of all

private:
    void build();
    void place(View const& view);  // window size and safe area are read every time

    geode::Ref<cocos2d::CCNode> m_root;
    GlWatch m_watch;
    bool m_ready = false;
};

} // namespace gdr::game
