#pragma once
// The stand-in for the game's picture: every frame can be told from the others. tools/check_video.py explains it, and reads it out
// of the finished video.
#include <cstdint>

#include <GLES2/gl2.h>

#include "core/common.hpp"

namespace gdrtest {

// GL thread, OpenGL ES 2.
class Scene {
public:
    void newContext();  // what belonged to the one before is gone
    // clock: since the app's start, of the same moment that the recorder gets for this picture. Draws with the scissor test and
    // leaves it on with a tiny box, on purpose: the recorder has to cope with whatever the game leaves behind.
    void draw(gdr::Size size, std::uint32_t number, gdr::Nanos clock, bool busy);
    // After the recorder took its copy: badge and floating button in pure magenta. They must never be in a video.
    void drawBadge(gdr::Size size);

private:
    void drawNoise(gdr::Size size, float seed);

    GLuint noise_ = 0;  // the program
};

}  // namespace gdrtest
