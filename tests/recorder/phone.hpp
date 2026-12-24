#pragma once
// A phone for the tests of the recorder: a libEGL.so.1 for Ubuntu whose pictures are numbers, two encoders that give out packets with
// these numbers in them, a working folder on the disk and a gallery beside it. So a finished video tells which of the game's pictures
// are in it. A test can make any part of the phone slow, stuck or broken, from any thread.
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

#include "core/common.hpp"

namespace gdr::test {

// Whoever comes to a shut gate waits there until it is opened.
class Gate {
public:
    void shut(int most = std::numeric_limits<int>::max());  // so many are held. All who come after them pass
    void open();
    void pass();
    int waiting() const;  // how many stand before it now

private:
    mutable std::mutex mutex_;
    std::condition_variable news_;
    bool shut_ = false;
    int toHold_ = 0;
    int waiting_ = 0;
};

// The input surface of an encoder, and what the encoder remembers of its pictures.
struct EncoderWindow {
    static constexpr std::size_t kRoom = 17;  // pictures that a surface can hold. Handing in one more waits
    struct Picture {
        int number = 0;
        Nanos time = 0;
    };
    std::deque<Picture> pictures;  // handed in, not yet out
    int surfaces = 0;              // EGL surfaces on it
    bool keyNext = true;
    int sinceKey = 0;
};

// What one sound encoder was given.
struct Sound {
    std::int64_t samples = 0, loud = 0;
    std::int64_t firstLoud = -1;
    std::int64_t lastLoud = -1, lastHole = -1;  // where the last pause of more than 10 ms between two loud samples ended
};

struct Phone {
    // What a test decides.
    std::atomic<int> width{320}, height{180};       // of the game's window. 0: it has no size just now
    std::atomic<bool> secondContext{true};          // whether a shared one can be made
    std::atomic<bool> encoderExists{true};
    std::vector<std::string> encoderNames{"pretend.avc"};  // the list, before Android's own choice. This and the next two before the game opens
    std::vector<std::string> silentEncoders;        // these are always as encoderStuck
    std::vector<std::string> refusingEncoders;      // and these cannot be opened
    std::vector<std::string> softwareEncoders;      // all others in the list are hardware
    std::atomic<bool> encoderOpens{true};
    std::atomic<int> encodersAtOnce{100};           // the phone refuses one more
    std::atomic<int> encoderFailsAfter{-1};         // pictures. Less than 0: never
    std::atomic<bool> encoderBroken{false};         // from its first picture on, so it never takes one
    std::atomic<bool> encoderStuck{false};          // it takes pictures while there is room and gives none out
    std::atomic<int> insideEncoder{2};              // pictures that only come out when others follow
    std::atomic<int> encoderNeeds{0};               // milliseconds for each picture, one after the other
    std::atomic<bool> chipStuck{false};             // the graphics chip reads no texture to its end
    std::atomic<bool> soundOpens{true}, soundSilent{false};
    std::atomic<std::int64_t> soundFailsAfter{-1};  // samples. Less than 0: never
    std::atomic<bool> soundEndFails{false};         // it gives its last packets and says that this was not all
    std::atomic<std::int64_t> freeBytes{10'000'000'000};
    std::atomic<bool> galleryOpen{true};            // else every video is kept
    Gate list, opening, ending, drawing, soundOpening, soundEncoding, saving;
    std::string gallery;                            // the folder
    std::atomic<int> questionNap{0};                // milliseconds that each question to the driver on the game's thread takes
    std::atomic<bool> notesFull{false};             // nothing can be added to a note
    std::atomic<bool> notesThrow{false};            // that throws, as when there is no memory
    std::atomic<int> diskSteps{-1};                 // then the game has ended, and nothing on the disk changes any more. Less than 0: never

    // What has happened.
    std::atomic<int> encoders{0}, mostEncoders{0}, opened{0}, soundEncoders{0};
    std::atomic<int> questions{0};                  // to the driver on the game's thread. A real one may first draw all that waits
    void wrong(const std::string& what);            // something that must never happen
    std::vector<std::string> faults() const;
    void heard(const Sound& sound);                 // when a sound encoder goes away
    std::vector<Sound> sounds() const;
    void opens(const std::string& encoder);
    std::vector<std::string> openedNames() const;   // of the encoders for pictures, in their order
    bool diskStep();                                // before every change on the disk. False: it must not happen

    // The game's thread.
    void makeGameCurrent();
    void newGameContext();   // at the same address, as it can happen
    void otherGameContext();  // at another address, as it is most of the time
    int marks() const;       // the shaders in its context
    void draw(int picture);  // into the back buffer

private:
    mutable std::mutex mutex_;
    std::vector<std::string> faults_;
    std::vector<Sound> sounds_;
    std::vector<std::string> names_;
};
Phone& phone();   // the one in use
void newPhone();  // a test begins with this. Everything on the old one has to be over

}  // namespace gdr::test
