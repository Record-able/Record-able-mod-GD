// Compares the OpenGL state before and after our nodes are drawn and writes what has changed to the log: nobody can look at it
// on somebody else's phone. No Geode in here, the tests run it on Ubuntu with Mesa's software driver.
#pragma once
#include <array>
#include <set>
#include <string>
#include <vector>

namespace gdr::game {

struct GlValue {
    std::string name;
    std::string value;
    // cocos2d remembers it, or sets it anew for everything it draws, or before every texture it uploads (unpack alignment).
    // The game's own nodes change it in the same way, and putting the old value back behind cocos2d would leave the game with
    // wrong textures or blending.
    bool cocosKnows = false;
};
// What the game may rely on, from the current context: about 100 calls. It changes nothing and leaves no OpenGL error.
std::vector<GlValue> readGlValues();

// The first few drawings of every mix of parts, because each part has pictures and texts of its own. Then it costs nothing.
class GlWatch final {
public:
    static constexpr int kDrawings = 3;

    void before(unsigned parts);   // one bit for each part that will be drawn, the lowest four count
    // One line for each value that differs, once: a warning when cocos2d does not know of it. After the last drawing of a mix
    // that it looks at, one line with the result, so that a log without warnings says something too.
    void after();

private:
    struct Mix {
        int drawings = 0;
        int unknownChanges = 0;
    };
    std::array<Mix, 16> m_mixes{};
    unsigned m_parts = 0;
    std::vector<GlValue> m_before;   // empty: this drawing is not looked at
    std::set<std::string> m_told;
};

} // namespace gdr::game
