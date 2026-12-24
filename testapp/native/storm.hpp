#pragma once
// The step storm: many starts, stops and attempts in quick succession, and what has to be saved of them.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/attempts.hpp"
#include "core/common.hpp"
#include "core/recorder.hpp"
#include "core/workfiles.hpp"
#include "opening.hpp"
#include "plan.hpp"

namespace gdrtest {

// What the mod would order for one of the steps start, stop, level, best, complete, practice, reset and leave. The flags are the
// level's after this step.
gdr::FileOrder orderOf(const Step& step, gdr::AttemptJudge& judge, const gdr::LocalTime& now, const gdr::RunFlags& flags = {});

// A visit to the level with so many deaths, each 0.6 s after its attempt began. Every 20th is a new best.
std::vector<Step> makeDeaths(int count);

// At least 40 of these steps, with a step `wait` of at most 0.4 s after each. The same seed always gives the same steps. Nothing runs
// any more after the last one. Some recordings are stopped right after their start, while the encoder is being opened.
std::vector<Step> makeStorm(std::uint32_t seed);

// Knows from the orders, the events and the log which videos have to come. The log says of every recording how many pictures its own file
// has. One that is too short for a key frame has none, and its pictures are at the end of the video before it, which is then saved for
// it and gets its verdict: that counts only when the log names these two. A rest is left that cannot be known: a recording that takes
// over from another one, never gets a file and is over within half a second. Perhaps no picture of it was taken.
class StormBook {
public:
    // Before the recorder gets the order. `state` is the recorder's at this moment.
    void ordered(const gdr::FileOrder& order, gdr::RecorderState state, gdr::Nanos now);
    void drew(gdr::RecorderState state, gdr::Nanos now);  // after every frame()
    void started(const gdr::WorkId& id);                  // these two as the events say it
    void saved(const gdr::WorkId& id, std::optional<gdr::Verdict> verdict);
    void heard(std::string_view line, gdr::Nanos now);  // every line of the recorder's log, and when it came

    std::string missing() const;  // a video that still has to come, in words, or nothing
    // The first thing that is wrong, or nothing. For the time when no video can come any more.
    std::string fault() const;
    // What a storm has to meet and this one did not, or nothing.
    std::string unproven() const;
    int videos() const;
    std::string describe() const;

private:
    struct File {
        gdr::WorkId id;
        int run = 0;           // of the encoder. All of its files are in one row
        bool cut = false;      // the encoder ran already, so the next picture was for this file
        bool started = false;  // the recorder said that its first picture was taken
        std::optional<gdr::Verdict> verdict{};  // the attempt counts
        std::optional<gdr::Nanos> firstDrawn{}, lastDrawn{};  // by the game, while the encoder ran for this file
        std::optional<gdr::FileEnd> end{};
        std::optional<int> pictures{};  // in its own file, as the log says. 0: that never began
        std::string host{};             // the video that has its pictures at the end, as the log says
        int videos = 0;
        std::optional<gdr::Verdict> saidVerdict{};  // of the video
    };

    File* find(std::string_view name);
    File* find(const gdr::WorkId& id) { return find(gdr::workVideoFile(id)); }
    static gdr::Nanos drawnFor(const File& file);
    static bool hadPicture(const File& file);
    static bool wanted(const File& file) { return file.end == gdr::FileEnd::keep; }
    const File* standIn(std::size_t of) const;
    bool isMissing(std::size_t which) const;
    bool isNeeded(std::size_t which) const;

    std::vector<File> files_;  // in the order in which they were asked for
    std::string wrong_;
    int runs_ = 0;
    int framesOfRun_ = 0;                   // before its first picture
    std::vector<gdr::Nanos> earlyStops_;    // before the first picture, but after a frame
    std::vector<Opening> openings_;         // of the encoder
};

}  // namespace gdrtest
