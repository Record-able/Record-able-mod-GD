#pragma once
// What a run has to tell the host: results/<run>.txt in the app's folder, and logcat under the name GdrTest.
//   pid 1234                                   first
//   video way=moved trouble=none file=PATH     for every video that has reached its place. The path comes last, it may hold spaces
//                                              way=kept: it stays where it is, and no gallery may know it
//   sound file=PATH                            for every sound file, which tools/check_clicks.py looks at
//   ! text                                     a warning or an error from the log
//   host 81234567 shade                        something that only the host can do, and the number it answers with, see
//                                              tools/device_tests.sh
//   recorded 7.012 s                           for every recording by hand, from its first picture to the order that ended it
//   resized 3.017 s                            the game's first picture of another size came so long after the first one of the recording
//   storm: 9 videos                            as many a step storm has made
//   DONE ok | DONE failed WHY | DONE skipped WHY      last
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "core/common.hpp"
#include "core/log.hpp"
#include "room.hpp"

namespace gdrtest {

// Any thread. Every line is in the file when the call returns, because the app may die in the next moment.
class Results {
public:
    explicit Results(std::string folder);

    void begin(const std::string& run);
    void line(std::string_view text);
    // From writeLog(). Lines that begin with "video " are copied as they are.
    void hear(gdr::LogLevel level, std::string_view text);

    // For the time when the disk is full: from now on every line gets some of this room, a file at `path`.
    gdr::Status holdRoom(const std::string& path);
    void dropRoom();

    // What the recorder has said since the last call about its files and about opening an encoder, and when. For StormBook, Beginnings and
    // readOpening().
    struct Heard {
        std::string line;
        gdr::Nanos at = 0;
    };
    std::vector<Heard> takeHeard();

    int troubles() const;  // warnings and errors heard since the run began
    int videos() const;    // lines about a video since then

private:
    void add(std::string_view text);  // mutex_ is held

    mutable std::mutex mutex_;
    std::string folder_;
    std::string file_;  // empty before the first run
    Room room_;
    std::vector<Heard> heard_;
    int troubles_ = 0;
    int videos_ = 0;
};

}  // namespace gdrtest
