// Every text the player sees, except the ones in mod.json and about.md. Standard library and core only.
// Rules: plain words, ASCII only (the game's fonts have nothing else), no dashes as punctuation.
#pragma once
#include "core/names.hpp"
#include "core/recorder.hpp"
#include <string>
#include <string_view>

namespace gdr::game {

struct Text {
    enum class Way {
        line,     // drawn by the overlay after the picture was copied: never in a video
        popup,    // one of the game's own windows: only when nothing records
    };
    enum class Look { info, problem };
    Way way = Way::line;
    Look look = Look::info;
    std::string title;   // popups only
    std::string body;
    bool operator==(Text const&) const = default;
};

namespace texts {

Text firstHint();
Text started();                 // only when the badge is off
Text noSound();                 // while it records
Text soundMissing();            // afterwards: all of it is silent, or everything from some moment on
Text lowQuality();              // while it records: with a software encoder, although the phone has a better one
Text lost();
// leftGame: the recording ended because the player left. problem: it ended by itself.
Text saved(bool leftGame, Problem problem, std::string_view fileName);
// why: noPermission, noSpace or notInGallery. folder comes from launcherFolder(). leftGame and problem as in saved()
Text outsideGallery(Problem why, std::string_view folder, std::string_view fileName, bool leftGame = false, Problem problem = Problem::none);
Text recovered(int count, std::string_view fileName);
Text cannotRecord(Problem problem, std::string_view detail);
Text askForStorage(bool byHand);   // buttons kNotNow and kAllow. byHand: the player has to press again. Otherwise it is for Keep my best runs
Text attemptSaved(Verdict verdict, std::string_view fileName);   // Keep my best runs, only when the badge is off
Text attemptsStopped(Problem problem);      // an attempt ended by itself, and Keep my best runs waits for the next level
Text attemptsNotStarted(Problem problem);   // the same when it could not start: a line, because the player has pressed nothing

inline constexpr char const* kOk = "OK";
inline constexpr char const* kNotNow = "Not now";
inline constexpr char const* kAllow = "Allow";

} // namespace texts
} // namespace gdr::game
