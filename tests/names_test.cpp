#include <doctest/doctest.h>

#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

#include "core/names.hpp"

using namespace gdr;

namespace {
constexpr LocalTime when{2026, 12, 22, 15, 30, 12};
std::string twice(std::string_view text, int times) {
    std::string out;
    for (int i = 0; i < times; ++i) out += text;
    return out;
}
}  // namespace

TEST_CASE("time stamps") {
    CHECK(timeStamp(when) == "20261222-153012");
    CHECK(timeStamp({2027, 1, 2, 3, 4, 5}) == "20270102-030405");
    CHECK(readTimeStamp("20261222-153012") == when);
    CHECK(!readTimeStamp("20261222-15301"));
    CHECK(!readTimeStamp("20261222-1530123"));
    CHECK(!readTimeStamp("20261222_153012"));
    CHECK(!readTimeStamp("20261322-153012"));
    CHECK(!readTimeStamp("20261200-153012"));
    CHECK(!readTimeStamp("20261222-243012"));
    CHECK(!readTimeStamp("2026122a-153012"));
}
TEST_CASE("names of finished videos") {
    CHECK(videoFileName({.level = "Stereo Madness", .started = when}) == "Stereo Madness 20261222-153012.mp4");
    CHECK(videoFileName({.started = when}) == "GD Record-able 20261222-153012.mp4");
    CHECK(videoFileName({.level = "Stereo Madness", .verdict = Verdict{87}, .started = when}) ==
          "Stereo Madness 87% 20261222-153012.mp4");
    CHECK(videoFileName({.level = "Stereo Madness", .verdict = Verdict{1}, .started = when}) ==
          "Stereo Madness 1% 20261222-153012.mp4");
    CHECK(videoFileName({.level = "The Tower", .verdict = kComplete, .started = when}) ==
          "The Tower complete 20261222-153012.mp4");
    CHECK(videoFileName({.level = "Stereo Madness", .verdict = Verdict{87}, .started = when, .part = 2}) ==
          "Stereo Madness 87% 20261222-153012 part 2.mp4");
    CHECK(videoFileName({.level = "???", .verdict = Verdict{87}, .started = when}) ==
          "GD Record-able 87% 20261222-153012.mp4");
}
TEST_CASE("level names lose only what a file system refuses") {
    CHECK(cleanLevelName("Stereo Madness") == "Stereo Madness");
    CHECK(cleanLevelName("Can't Let Go") == "Can't Let Go");
    CHECK(cleanLevelName("a<b>c:d\"e/f\\g|h?i*j") == "abcdefghij");
    CHECK(cleanLevelName("  two   words \t\n here  ") == "two words here");
    CHECK(cleanLevelName("a / b") == "a b");
    CHECK(cleanLevelName(std::string_view("nul\0byte", 8)) == "nulbyte");
    CHECK(cleanLevelName("\x7f\x01\x1f") == "");
    CHECK(cleanLevelName("..hidden") == "hidden");
    CHECK(cleanLevelName("dots at the end...") == "dots at the end...");
    CHECK(cleanLevelName("") == "");
    CHECK(cleanLevelName("???") == "");
}
TEST_CASE("level names in other scripts") {
    CHECK(cleanLevelName("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82") == "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82");
    CHECK(cleanLevelName("\xF0\x9F\x98\x80 fun") == "\xF0\x9F\x98\x80 fun");
    CHECK(cleanLevelName("a\xFF\xC0\x80z\xE2\x82") == "az");            // broken UTF-8
    CHECK(cleanLevelName("a\xED\xA0\x80z") == "az");                    // half of a surrogate pair
    CHECK(cleanLevelName("a\xE2\x80\xAE" "b\xE2\x80\x8B" "c\xEF\xBB\xBF") == "abc");  // direction, zero width, byte order mark
}
TEST_CASE("very long names are cut between characters") {
    CHECK(cleanLevelName(std::string(300, 'x')) == std::string(80, 'x'));
    CHECK(cleanLevelName(twice("\xE2\x82\xAC", 100)) == twice("\xE2\x82\xAC", 26));  // 78 bytes, a 27th would be 81
    CHECK(cleanLevelName(std::string(79, 'x') + " yy") == std::string(79, 'x'));
    CHECK(videoFileName({.level = std::string(300, 'x'), .verdict = kComplete, .started = when, .part = 99}).size() == 117);
}
TEST_CASE("names that Windows keeps for devices") {
    CHECK(cleanLevelName("aux.level") == "auxlevel");  // the dot goes, "aux.anything" is a device
    CHECK(cleanLevelName("COM7 .x") == "COM7 x");
    CHECK(cleanLevelName("nul..x.y") == "nulx.y");
    CHECK(cleanLevelName("CON . a") == "CON a");
    CHECK(cleanLevelName("CON") == "CON");  // the time follows after a space, so it is no device
    CHECK(cleanLevelName("console.x") == "console.x");
}
TEST_CASE("random bytes never give a name that Android or Windows refuses") {
    std::uint32_t seed = 7;
    const auto roll = [&](std::uint32_t n) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 16) % n;
    };
    const std::string_view pieces[] = {"a", " ", ".", "/", "\\", ":", "*", "?", "\"", "<", ">", "|", "\x01", "\x7f", "\n", "CON", "aux", "COM1",
                                       "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "\xE2\x80\xAE", "\xEF\xBB\xBF", "\xFF", "\xC0", "\xE2\x82"};
    for (int round = 0; round < 20000; ++round) {
        std::string raw;
        for (std::uint32_t i = roll(60); i > 0; i -= 1) raw += pieces[roll(std::size(pieces))];
        const std::string name = videoFileName({.level = raw, .verdict = Verdict{87}, .started = when});
        bool good = name.size() <= 130 && name.front() != '.' && name.front() != ' ' && name.ends_with(" 87% 20261222-153012.mp4");
        good &= name.find_first_of("\"*/:<>?\\|\x7f") == std::string::npos && name.find("  ") == std::string::npos;
        for (const char c : name) good &= static_cast<unsigned char>(c) >= 0x20;
        std::string base = name.substr(0, name.find('.'));
        while (!base.empty() && base.back() == ' ') base.pop_back();
        good &= base != "CON" && base != "aux" && base != "COM1";
        good &= cleanLevelName(cleanLevelName(raw)) == cleanLevelName(raw);  // cleaning twice changes nothing
        CHECK(good);
    }
}
