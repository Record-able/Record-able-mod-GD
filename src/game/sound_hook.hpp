#pragma once

#include <string>

#include "core/common.hpp"
#include "core/sound_tap.hpp"

namespace gdr::game {

// What the game's mixer looks like right now. For the recorder (rate) and for the log (all of it).
struct MixerFormat {
    int rate = 0;                  // 44100, 24000 with Reduce Quality, other mods may set 8000 to 192000
    unsigned int blockFrames = 0;  // 512, or 1024 with the game's Audio Fix 01
    int blocks = 0;                // 4
    int speakerMode = 0;           // FMOD_SPEAKERMODE. Not the channel count of the blocks
    int outputType = 0;            // FMOD_OUTPUTTYPE
    unsigned int version = 0;      // 0x00020230 on Android
    bool reducedQuality = false;
    int musicOffsetMs = 0;         // the player's own Music Offset: it moves the music against the picture on purpose

    std::string text() const;      // one line for the log
};

// Our pass through DSP at the head of FMOD's master channel group.
// Every function is for the game thread only, the one that runs CCDirector::drawScene and the FMOD calls of the game.
// No FMOD call is made while FMODAudioEngine::m_stopped is set.
class SoundHook {
public:
    static SoundHook& get();  // made on first use, never freed

    // What tick() last read while FMOD was awake, so it also answers while the sound is suspended, for example right after the
    // app came back. Fails when FMOD was never awake or when the rate is outside 8000 to 192000. Makes no FMOD call.
    Result<MixerFormat> format() const;

    // Where the blocks go. Lives until the process ends.
    SoundTap& tap() noexcept;

    // Blocks reach tap() from the next mix on. When the mixer is suspended right now, tick() adds the DSP later.
    // An error means that FMOD refused: record without sound.
    Status start();

    // No new block after this. Takes the DSP out at once, or in tick() when the mixer is suspended.
    // Must run before the game suspends its mixer: call it before AppDelegate::applicationDidEnterBackground.
    void stop();

    // Once per frame, after the game has drawn. Reads the format when FMOD is awake for the first time, every time it wakes up
    // again, and at once when the game has another FMOD system. Does what start() and stop() had to put off, and logs once when
    // no block has come for 2 seconds although the sound is not suspended.
    void tick(Nanos now);

    bool attached() const noexcept;

    // Whether the sound since start() can be in the video: blocks have come, and FMOD did not refuse the DSP in tick(), after
    // start() had promised it. Ask before stop().
    bool heard() const noexcept;

    // One line for the log: blocks since start() by channel count, smallest and largest block, longest wait between two
    // blocks, and how long FMOD took to add and to remove the DSP.
    std::string report() const;

private:
    SoundHook();
    ~SoundHook() = delete;
};

}  // namespace gdr::game
