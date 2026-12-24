#pragma once
// What the game part sees of a recorder: src/android now, src/windows later.
// Every function is called on the game's thread, the one that draws. None of them waits, except finish().
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/common.hpp"
#include "core/names.hpp"
#include "core/quality.hpp"
#include "core/workfiles.hpp"

namespace gdr {

class SoundTap;

// Why something did not work. The game part has one text for each.
enum class Problem {
    none,
    systemTooOld,    // Android 7
    notHere,         // Wine or Proton
    noEncoder,       // no H.264 encoder could be created
    encoderBusy,     // there is one, but it took no size and no setting just now
    encoderFailed,   // it stopped in the middle, or the system took it away
    graphicsFailed,  // the picture could not be copied, or the game has a new OpenGL context
    noSpace,         // too little free space: to start, or to copy a finished video into the gallery
    spaceRanOut,     // stopped because free space got low
    cannotWrite,     // a file could not be made or written, or the disk is too slow
    noPermission,    // Android 8 and 9 without storage access: the video stayed in the mod's own folder
    notInGallery,    // the phone refused: the video stayed in the mod's own folder
};

// Used when an encoder has to be opened. A recording that runs keeps what it started with.
struct RecordingOptions {
    VideoSettings video;
    SoundTap* sound = nullptr;  // where the mixer's blocks arrive, never freed. Null: a video without sound
    int mixerRate = 0;          // Hz, from SoundHook::format() at this moment
    Nanos soundOffset = 0;      // more than 0: the sound comes later
};

enum class RecorderState {
    idle,       // nothing is captured. Files may still be on their way, and a new start is welcome at any time
    starting,   // the encoder is being opened, no picture yet
    recording,
};

struct RecorderEvent {
    enum class Type {
        started,     // the first picture was taken
        notStarted,  // problem says why. Answer with AttemptJudge::stopAll()
        noSound,     // this recording goes on without sound, or was stopped soon after that. It comes up to a second late, and not
                     // at all when the recording ends by itself or is dropped in that time
        ended,       // it ended by itself, problem says why. Answer with AttemptJudge::stopAll(). Never sent for an end order
        saved,       // fileName. folder and problem are set when it is not in the gallery. Then it can also come once after the
                     // start of the game, with an id of no recording: for the videos from earlier that still do not get there
        lost,        // it was wanted and had pictures, but nothing of it could be saved. When all writing has failed, what is on the
                     // disk may still come as recovered after the next start
        recovered,   // once after the start of the game, when `count` videos from earlier reached the gallery
    };
    Type type = Type::started;
    WorkId id{};                         // of the file that was running or was saved
    Problem problem = Problem::none;
    std::optional<Verdict> verdict{};    // saved: an attempt that counted
    std::string fileName{};              // without folder
    std::string folder{};                // the whole path of the folder
    std::string detail{};                // for the log
    int count = 0;
    bool silent = false;                 // saved: it should have sound and has none at all. Never for a video from earlier
    bool software = false;               // started: with a software encoder, because the phone's hardware one did not open
};
// A video shorter than this may end before the first sound comes. Any other one that has none is silent, and that is told.
inline constexpr Nanos kMissingSound = kSecond;

class Recorder {
public:
    virtual ~Recorder() = default;

    virtual Problem support() const = 0;                // none, or why this device can never record. Known at once
    virtual std::string supportDetail() const = 0;      // the Android version, "7.1.2"
    virtual bool needsStoragePermission() const = 0;    // Android 8 and 9 without storage access
    virtual RecorderState state() const = 0;

    // The only way to start, cut, keep, drop and stop. An order with `start` while something runs is a cut: the encoder stays
    // open and the next picture that is taken begins the new file. An order with `end` and no `start` ends the recording at
    // this moment. A mark changes nothing else.
    // An end order for a recording that is over already only decides what happens to its file.
    virtual void order(const FileOrder& order, const RecordingOptions& options) = 0;

    // For every frame the game draws, recording or not, with the finished frame still in the back buffer and before anything of
    // ours is drawn. `now` was read right after the game's own drawScene returned. Asks the window itself for its size, because
    // the game's own numbers are not updated on phones. Leaves the OpenGL state as it was.
    virtual void frame(Nanos now) = 0;

    virtual std::vector<RecorderEvent> takeEvents() = 0;  // oldest first, usually empty. Call it once per frame, after frame()

    // For the end of the game, after the last end order: waits until every file is finished and in its place. False: not in time.
    // The one function that any thread may call: when the process ends with exit(), whichever thread did that calls this from
    // std::atexit, while the game's thread may be inside frame() or order(), with a recording that nobody has ended, and perhaps
    // for the second time. So it ends a recording that still runs, never waits for anything the game's thread would have to do,
    // and keeps to `atMost` in every case. Nothing can be started any more afterwards.
    virtual bool finish(Nanos atMost) = 0;
};

struct RecorderSetup {
    std::string folder;       // Mod::getPersistentDir(). The recorder makes unfinished/ and videos/ inside it
    void* javaVm = nullptr;   // JavaVM* on Android
    struct Switches {         // for the test app only
        bool copyPath = false;            // never glBlitFramebuffer
        bool mayMove = true;              // false: videos go into the gallery by copying
        int encoderNapMs = 0;             // the encoder thread sleeps this long after every picture
        bool encoderNeverEnds = false;    // the end of the stream is never confirmed
        bool abortWhileFinishing = false; // abort() inside the repair of a leftover
    } switches;
};

// Also starts to finish and save what a crash left behind. On the game's thread, once, at GameEventType::Loaded.
// Keep the result for as long as the process runs and never destroy it: threads may still use it when the game exits.
std::unique_ptr<Recorder> makeRecorder(const RecorderSetup& setup);

}  // namespace gdr
