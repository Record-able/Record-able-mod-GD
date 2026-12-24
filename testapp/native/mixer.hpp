#pragma once
// The stand-in for the game's sound. It belongs to the picture of scene.hpp, and tools/check_video.py explains both.
#include <atomic>

#include "core/common.hpp"
#include "core/sound_tap.hpp"

namespace gdrtest {

// The stand-in for FMOD's mixer thread, which starts with it and never ends. It pushes blocks of 512 frames. What a block holds
// follows an even clock: silence, and a beep for the first 100 ms of every full second. It is pushed when the thread really wakes
// up, so blocks come as unevenly as on a phone.
class Mixer {
public:
    Mixer(gdr::SoundTap& tap, gdr::Nanos appStart);  // both outlive the process, and so does this object
    Mixer(const Mixer&) = delete;
    Mixer& operator=(const Mixer&) = delete;

    void play(int rate, int channels);  // with 6 channels, as in 5.1 sound, only the one in the middle is heard
    void sleep(bool asleep) { asleep_ = asleep; }
    // Gives nothing for this long, from shortly after the next beep: a beep that is missing or cut would look like a fault.
    void mute(gdr::Nanos length);
    gdr::Nanos withheld() const { return withheld_; }  // the length of all blocks that were not given because of the last mute()

private:
    void run();

    gdr::SoundTap& tap_;
    const gdr::Nanos appStart_;
    std::atomic<int> rate_ = 44100;
    std::atomic<int> channels_ = 2;
    std::atomic<bool> asleep_ = false;
    std::atomic<gdr::Nanos> muteFrom_ = 0, muteUntil_ = 0;  // on the app's clock
    std::atomic<gdr::Nanos> withheld_ = 0;
};

}  // namespace gdrtest
