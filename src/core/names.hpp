#pragma once
// Names of finished videos. Plain text work: nothing in here reads a clock or the disk.
#include <compare>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace gdr {

// The name used in menus, and the name of the folder in the gallery.
inline constexpr std::string_view kAppName = "GD Record-able";
// The longest level name inside a file name, in bytes of UTF-8. A whole name stays below 130 bytes.
inline constexpr std::size_t kMaxLevelNameBytes = 80;

// The player's own clock. The caller reads it (localtime_r on Android, localtime_s on Windows).
struct LocalTime {
    int year = 1970;
    int month = 1;
    int day = 1;
    int hour = 0;
    int minute = 0;
    int second = 0;
    auto operator<=>(const LocalTime&) const = default;
};

// What the game counted in an attempt: a new best of 1 to 99 percent, or 100 for reaching the end.
struct Verdict {
    int percent = 0;
    constexpr bool complete() const { return percent >= 100; }
    auto operator<=>(const Verdict&) const = default;  // complete is the highest
};
inline constexpr Verdict kComplete{100};

// "20261222-153012"
std::string timeStamp(const LocalTime& time);
// Reads exactly that form with every number in range, otherwise nothing.
std::optional<LocalTime> readTimeStamp(std::string_view text);

// The level's name without anything a file system refuses, at most kMaxLevelNameBytes long,
// always valid UTF-8. Empty when nothing is left.
std::string cleanLevelName(std::string_view raw);

struct VideoName {
    std::string_view level{};          // as the game gives it, empty in menus
    std::optional<Verdict> verdict{};  // only for an attempt that Keep my best runs keeps
    LocalTime started{};               // when the recording or the attempt began
    int part = 1;                      // 2 and more: the background split the attempt
};
// "Stereo Madness 87% 20261222-153012.mp4"
std::string videoFileName(const VideoName& name);

}  // namespace gdr
