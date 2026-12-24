#pragma once
// What a test run does, for example "start:fps=30,wait:5.3,stop,saved:1". Commas between steps, colons between a step and its
// values. No spaces, so the text needs no quotation marks on its way through adb and two shells.
//
// Of the Android services:
//   encoders:name=c2.android.avc.encoder:yes=1280x720x60:no=1920x1080x60
//                     this encoder is found, it says yes to this size and frame rate and no to that. Each may come more than once
//   context           java::start() finds a Context in each of its three ways
//   threads           200 threads use Java, keep their names, and none is left behind
//   gallery:move      puts the sample video into the gallery. Also copy, twice (names that are taken), kept (no permission, so it
//                     stays in videos/) and again (what was kept before is moved)
// Of the two encoders, see encoder_steps.hpp. Each takes up to 30 s, and the host looks at its files:
//   encode            ten seconds of picture and sound
//   copyencode        the same with the Copy path
//   profile           an encoder that refuses the High profile is opened without it
//   beeps             the sound encoder's start delay and length
// Of the recorder, by the hand of the player and of the game. A step that starts a recording lasts until its first picture:
//   start             values fps height quality rate channels offset, as in start:fps=30:quality=high. rate and channels: the mixer's.
//                     With nowait it is over at once: start:nowait
//   stop
//   stopearly         stop before the first picture. Fails when there was one, and when no frame came since the start. The recorder may
//                     still wait for the phone's list of encoders, or for the encoder of the recording before
//   stopearly:opening stop as soon as the encoder is being opened, and fails unless the recorder's log shows that it was
//   level             switches Keep my best runs on and enters the level Test
//   best:87  complete  reset  leave
//   practice:on       practice mode, until practice:off. As in the game, a new attempt that can count needs a reset after that
//   deaths:200        a visit to the level with so many quick deaths, one after the other: 0.6 s, then a reset. Every 20th death is a new
//                     best. Its steps are written into the results one by one
//   saved:2           waits until so many more videos have been saved, since the step saved before it or since the plan began, and
//                     fails when there are more. The host adds up the numbers of all these steps. In a list, saved:rest stands for
//                     those that the test before has left for the next start of the app, see tools/device_tests.sh
//   told:ended=encoderFailed      waits for this message about trouble. Also notStarted= and kept= with a Problem of core/recorder.hpp,
//                     noSound, silent (a video without any sound was saved), software (a hardware encoder refused, so it is a software
//                     one) and lost. Of more than one value, each has to come. maybe=noSound may come, now or later
//                     A plan fails at its end when there was a message that no such step has named
//   storm:7           at least 40 of these steps in quick succession, see storm.hpp. The number decides which. Fails unless exactly the
//                     videos have come that had to, and nothing is left in the folder for unfinished files. The host gets their number
//   opened:2          fails unless the recorder has opened its video encoder so many times since the plan began
//   begun:100         fails when one of the videos that were saved since then begins more than so many ms after its attempt, or when
//                     an attempt has none of its own and is at the end of the one before. How late the first video after the
//                     encoder was opened begins is not counted, see beginnings.hpp
//   unfinished:0      waits until there are so many files in the folder for unfinished files. A recording has two: the video and its note
// Of the phone, the player and the game around it:
//   wait:5.3          seconds
//   home              into the background. Only wait, saved, told, unfill and dies go on there
//   newcontext        the system takes the OpenGL context away, and there is a new one
//   resize:800x540    the size of the picture that the game draws
//   busy              noise in the picture, so that the encoder needs all of its bitrate
//   stall:500         the game draws nothing for so many ms
//   slow:40           the game draws so many pictures a second from now on
//   mute:700          the mixer gives nothing for so many ms, between two beeps when they fit there. The plan fails at its end when the
//                     mixer did not hold back as much
//   fill:520  unfill  fills the disk until so many MiB are free, and gives the room back
//   memory:before     notes the app's memory and its number of threads under this name
//   memory:after:since=before:mib=8:threads=2      the same, and fails when one of them has grown by more than that since then. What is
//                     still ending gets some seconds to go away
//   dies              the system kills the app
//   exits             the app ends itself with exit(), as Geode does to start the game again
//   aborts            the last step of a plan with the switch abort: the app has to crash now
// What only the host can do, see tools/device_tests.sh. Such a step is over when the host says that it is done, and fails when the phone
// has refused it:
//   shade             the notification shade opens and closes
//   codecsleeps:1000  the process with the software codecs gets no time for so many ms
//   codecdies         that process is killed. Android starts it again
//   newactivity       a setting of the system changes, for which Android makes the activity anew in the same process
#include <string>
#include <string_view>
#include <vector>

#include "core/common.hpp"
#include "core/recorder.hpp"

namespace gdrtest {

struct Step {
    std::string name;
    std::vector<std::string> values;

    // What parsePlan() let through can be read by these.
    double number() const;                                                      // the first value
    gdr::Size size() const;                                                     // the same, of "800x540"
    std::string value(std::string_view key, std::string_view otherwise) const;  // "30" for fps in "fps=30"
    std::string text() const;                                                   // "start:fps=30", as it was written
};

// Fails for an empty plan, a step or value that nobody knows, and one that is missing, so that a slip of the pen is no good test.
gdr::Result<std::vector<Step>> parsePlan(std::string_view text);

const char* nameOf(gdr::Problem problem);  // as it is written in core/recorder.hpp

// RecorderSetup::switches: "copypath,copysave,nap=22,neverends,abort". Empty: none.
gdr::Result<gdr::RecorderSetup::Switches> parseSwitches(std::string_view text);

}  // namespace gdrtest
