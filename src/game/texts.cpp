#include "game/texts.hpp"

#include <format>
#include <utility>

// Popups break their lines by themselves. The line ends in here only keep one thought on a line.
namespace gdr::game::texts {

namespace {

Text info(std::string body) { return {Text::Way::line, Text::Look::info, {}, std::move(body)}; }
Text problemLine(std::string body) { return {Text::Way::line, Text::Look::problem, {}, std::move(body)}; }
Text popup(std::string title, std::string body) { return {Text::Way::popup, Text::Look::problem, std::move(title), std::move(body)}; }

Text attemptsOff(Problem problem, std::string_view otherwise) {
    std::string_view why = otherwise;
    if (problem == Problem::spaceRanOut || problem == Problem::noSpace) why = "Your phone is almost full.";
    if (problem == Problem::encoderBusy) why = "Another app may be recording right now.";
    return problemLine(std::format("{}\nKeep my best runs is off until you open a level again.", why));
}

} // namespace

Text firstHint() { return info("Tap the red dot to record. Drag it to move it."); }

Text started() { return info("Recording"); }

Text noSound() { return problemLine("Recording without sound. The game's sound could not be reached."); }

Text soundMissing() { return problemLine("Sound is missing in the video. The game's sound could not be reached."); }

Text lowQuality() {
    return problemLine("Recording in low quality because the phone's video hardware did not start.\nClose other screen recorders and try again.");
}

Text lost() { return problemLine("The recording failed and could not be saved. The Geode log says why."); }

Text saved(bool leftGame, Problem problem, std::string_view fileName) {
    if (problem == Problem::spaceRanOut) {
        return problemLine(std::format("Your phone is almost full. The recording was stopped and saved.\n{}", fileName));
    }
    if (problem != Problem::none) {
        return problemLine(std::format("The recording stopped early because of a problem. What was recorded is saved.\n{}", fileName));
    }
    if (leftGame) return info(std::format("You left the game, so the recording was stopped and saved.\n{}", fileName));
    return info(std::format("Video saved to your gallery.\n{}", fileName));
}

Text outsideGallery(Problem why, std::string_view folder, std::string_view fileName, bool leftGame, Problem problem) {
    std::string_view early;
    if (problem == Problem::spaceRanOut) {
        early = "Your phone is almost full, so the recording was stopped.\n";
    } else if (problem != Problem::none) {
        early = "The recording stopped early because of a problem.\n";
    } else if (leftGame) {
        early = "You left the game, so the recording was stopped.\n";
    }
    std::string_view reason = "Your phone did not let the video into the gallery, but it is safe.";
    if (why == Problem::noPermission) {
        reason = "Geode has no access to your gallery, but the video is safe.\n"
                 "Allow storage for Geode in your phone's settings and start the game again.";
    } else if (why == Problem::noSpace) {
        reason = "There is no room for the video in your gallery, but it is safe.\n"
                 "Free some space and start the game again.";
    }
    return popup("Not in the gallery",
                 std::format("{}{}\nIn the Geode launcher tap the gear, then Open file manager, and go to\n<cy>{}</c>\n{}", early, reason, folder, fileName));
}

Text recovered(int count, std::string_view fileName) {
    if (count == 1) return info(std::format("A recording from last time was saved to your gallery.\n{}", fileName));
    return info(std::format("{} recordings from last time were saved to your gallery.", count));
}

Text cannotRecord(Problem problem, std::string_view detail) {
    switch (problem) {
        case Problem::systemTooOld:
            return popup("Android 8 needed", std::format("GD Record-able can only record on Android 8 or newer. This phone has Android {}.", detail));
        case Problem::notHere:
            return popup("Cannot record here", "Recording does not work under Wine or Proton.");
        case Problem::noEncoder:
            return popup("Cannot record here", "This phone cannot make the kind of video this mod needs, so it cannot record.");
        case Problem::encoderBusy:
            return popup("Could not start", "Another app may be recording right now. Close other screen recorders and try again.");
        case Problem::noSpace:
            return popup("Not enough space", "Recording needs at least 600 MB of free space on your phone.\nDelete something and try again.");
        case Problem::cannotWrite:
            return popup("Could not start", "The mod could not create a file for the video.\nRestart the game and try again. The Geode log says why.");
        default:
            return popup("Could not start", "Something went wrong when the recording started.\nTry again, or restart the game. The Geode log says why.");
    }
}

Text askForStorage(bool byHand) {
    return popup("Allow storage?", std::format("Android asks for storage access before a video can go into your gallery.\nTap Allow, {}.",
                                               byHand ? "then start the recording again" : "so that your best runs get there"));
}

Text attemptSaved(Verdict verdict, std::string_view fileName) {
    if (verdict.complete()) return info(std::format("Completion saved to your gallery.\n{}", fileName));
    return info(std::format("New best, {}%, saved to your gallery.\n{}", verdict.percent, fileName));
}

Text attemptsStopped(Problem problem) { return attemptsOff(problem, "The recording stopped because of a problem."); }

Text attemptsNotStarted(Problem problem) { return attemptsOff(problem, "The recording did not start because of a problem."); }

} // namespace gdr::game::texts
