#pragma once
// Carries out a plan. The steps run one after the other inside the calls that the game would get from Android, because the
// recorder belongs to the thread that draws.
#include <jni.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/attempts.hpp"
#include "core/common.hpp"
#include "core/recorder.hpp"
#include "core/sound_tap.hpp"
#include "beginnings.hpp"
#include "focus.hpp"
#include "memory.hpp"
#include "messages.hpp"
#include "mixer.hpp"
#include "opening.hpp"
#include "plan.hpp"
#include "results.hpp"
#include "scene.hpp"
#include "services.hpp"
#include "storm.hpp"

namespace gdrtest {

inline constexpr int kMixerRate = 44100;

// Made once and never destroyed: its threads run until the process ends.
class Runner {
public:
    Runner(JavaVM* vm, Folders folders);

    Results& results() { return results_; }

    // Any thread. The next picture begins the plan.
    void command(std::string run, std::string plan, std::string switches);
    void skip(std::string why);  // this phone cannot do what the test needs: every plan ends at once
    void focus(bool has) { focus_.change(has); }
    void newActivity() { activities_ += 1; }

    // GL thread, each in a call from Java.
    void newContext();
    void resized(gdr::Size size);
    void frame();
    void pause();
    void resume();

    // Main thread, while the app is in the background. The GL thread stands still then.
    void away();

private:
    using Over = std::function<gdr::Result<bool>()>;  // whether a step is over. Empty: it is as soon as it has begun
    struct Command {
        std::string run, plan, switches;
    };

    void begin(const Command& command);
    gdr::Status makeRecorder(const std::string& switches);
    void goOn(bool drawing);
    void end(std::string_view how);
    void endWell();  // unless there was a message that the plan does not know of, or no silence after a step mute

    gdr::Result<Over> begin(const Step& step);
    Over askHost(const Step& step);
    Over stopWhileOpening();
    Over waitForVideos(int count);
    Over waitForMessages(const Step& step);
    void goOnWith(std::vector<Step> steps);  // after this step, before the rest of the plan. So the results show when each of them came
    Over waitForCalm();
    Over waitForUnfinished(int count);
    gdr::Result<std::vector<std::string>> unfinishedFiles() const;
    gdr::Result<Over> lookAtMemory(const Step& step);
    void carryOut(const gdr::FileOrder& order);
    void listen();  // to the recorder
    gdr::Status play(const Step& step);  // the recorder's steps
    gdr::Status fillDisk(std::int64_t free);
    gdr::Status unfillDisk();
    void ask(const std::string& what);  // the activity, which does it on the main thread
    std::int64_t milliseconds() const;  // since the app's start

    JavaVM* const vm_;
    const Folders folders_;
    const std::string filler_;  // the file that takes up the room on the disk
    const std::string room_;    // and the one that keeps some for the results
    const gdr::Nanos appStart_ = gdr::steadyNow();
    Results results_;
    gdr::SoundTap tap_;
    Mixer mixer_{tap_, appStart_};
    Scene scene_;
    gdr::AttemptJudge judge_;
    gdr::RecordingOptions options_{.video = {}, .sound = &tap_, .mixerRate = kMixerRate};
    // From the first plan on that needs it. Its switches cannot change after that.
    std::unique_ptr<gdr::Recorder> recorder_;
    std::string switches_;

    std::mutex mutex_;  // for the next two
    std::optional<Command> next_;
    std::string skip_;
    Focus focus_;
    std::atomic<int> activities_ = 0;  // that were made after the first one

    // Of the GL thread, and of the main thread while that one stands still.
    std::vector<Step> steps_;  // those that are not over yet. Empty: nothing runs
    std::optional<Over> over_;  // of the first one, when it has begun
    bool javaStarted_ = false;
    bool away_ = false;
    bool busy_ = false;
    gdr::Size size_, drawnSize_;  // of the picture now, and of the last one that was drawn
    std::optional<Opening> lastOpening_;  // of an encoder
    int openings_ = 0;                    // since the plan began
    Beginnings beginnings_;               // of the videos, since then as well
    gdr::RunFlags flags_;                 // of the level
    gdr::Nanos muted_ = 0;                // for so long, as the last step mute of this plan wants it
    std::int64_t mostFree_ = 0;  // on the disk that was filled
    int videos_ = 0;  // that the steps `saved` and `storm` of this plan have waited for
    Messages messages_;
    std::optional<StormBook> storm_;  // while one is on
    std::map<std::string, Memory> memories_;
    std::uint32_t startedAt_ = 0;  // pictures_ at the last step that began a recording
    std::optional<gdr::Nanos> recordingSince_;  // the time of the first picture of a recording by hand
    gdr::Nanos frameTime_ = 0;                  // of the last picture, as the recorder got it
    int contexts_ = 0;
    std::uint32_t pictures_ = 0;
    double mostPictures_ = 0;  // a second, 0: as many as the screen takes
    gdr::Nanos lastPicture_ = 0;
};

}  // namespace gdrtest
