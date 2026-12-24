#include "plan.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <system_error>
#include <utility>

namespace gdrtest {

namespace {

template <class Number>
std::optional<Number> readNumber(std::string_view text) {
    Number number{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc() || end != text.data() + text.size()) return std::nullopt;
    return number;
}

bool isNumber(std::string_view text, double least) {
    const auto number = readNumber<double>(text);
    return number && std::isfinite(*number) && *number >= least;
}

bool isWhole(std::string_view text, int least, int most = 1'000'000) {
    const auto number = readNumber<int>(text);
    return number && *number >= least && *number <= most;
}

bool isOneOf(std::string_view text, std::initializer_list<std::string_view> all) { return std::ranges::find(all, text) != all.end(); }

std::vector<std::string_view> split(std::string_view text, char at) {
    std::vector<std::string_view> parts;
    for (;;) {
        const std::size_t end = text.find(at);
        parts.push_back(text.substr(0, end));
        if (end == text.npos) return parts;
        text.remove_prefix(end + 1);
    }
}

// "800x540" with 2 numbers, "1280x720x60" with 3
bool isSize(std::string_view text, std::size_t numbers) {
    const auto parts = split(text, 'x');
    return parts.size() == numbers && std::ranges::all_of(parts, [](std::string_view part) { return isWhole(part, 1); });
}

struct Setting {
    std::string_view key, value;
};
Setting readSetting(std::string_view text) {
    const std::size_t equals = text.find('=');
    if (equals == text.npos) return {text, {}};
    return {text.substr(0, equals), text.substr(equals + 1)};
}

bool isForStart(std::string_view text) {
    if (text == "nowait") return true;
    const auto [key, value] = readSetting(text);
    if (key == "fps") return isOneOf(value, {"60", "30"});
    if (key == "height") return isOneOf(value, {"1080", "720"});
    if (key == "quality") return isOneOf(value, {"high", "balanced", "performance"});
    if (key == "rate") return isWhole(value, 8000);
    if (key == "channels") return isWhole(value, 1, 32);
    return key == "offset" && isWhole(value, -1000, 1000);
}

bool isForEncoders(std::string_view text) {
    const auto [key, value] = readSetting(text);
    if (key == "name") return !value.empty();
    return isOneOf(key, {"yes", "no"}) && isSize(value, 3);
}

constexpr std::pair<gdr::Problem, const char*> kProblems[] = {
    {gdr::Problem::none, "none"},
    {gdr::Problem::systemTooOld, "systemTooOld"},
    {gdr::Problem::notHere, "notHere"},
    {gdr::Problem::noEncoder, "noEncoder"},
    {gdr::Problem::encoderBusy, "encoderBusy"},
    {gdr::Problem::encoderFailed, "encoderFailed"},
    {gdr::Problem::graphicsFailed, "graphicsFailed"},
    {gdr::Problem::noSpace, "noSpace"},
    {gdr::Problem::spaceRanOut, "spaceRanOut"},
    {gdr::Problem::cannotWrite, "cannotWrite"},
    {gdr::Problem::noPermission, "noPermission"},
    {gdr::Problem::notInGallery, "notInGallery"},
};

bool isMessage(std::string_view text) {
    const auto [key, value] = readSetting(text);
    if (key == "maybe") return !value.starts_with("maybe") && isMessage(value);
    if (isOneOf(key, {"ended", "notStarted", "kept"})) {
        return std::ranges::any_of(kProblems, [&](const auto& problem) { return problem.second == value; });
    }
    return isOneOf(text, {"noSound", "silent", "software", "lost"});
}

bool isName(std::string_view text) {
    return !text.empty() && std::ranges::all_of(text, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); });
}

bool isForMemory(std::string_view text) {
    if (isName(text)) return true;
    const auto [key, value] = readSetting(text);
    if (key == "since") return isName(value);
    if (key == "mib") return isNumber(value, 0);
    return key == "threads" && isWhole(value, 0);
}

// A name, and then either nothing or everything that a comparison needs.
bool isWholeMemory(const Step& step) {
    if (!isName(step.values[0])) return false;
    if (step.values.size() == 1) return true;
    const auto has = [&](std::string_view key) { return !step.value(key, "").empty(); };
    return step.values.size() == 4 && has("since") && has("mib") && has("threads");
}

// What a step has to be given: one value of this kind, or as many as it likes of those that are known.
struct Kind {
    std::string_view name;
    const char* needs = nullptr;  // null: no value at all. Of many: empty when it may have none
    bool (*isGood)(std::string_view) = nullptr;
    bool many = false;
};

constexpr const char* kNumber = "a number";
constexpr Kind kKinds[] = {
    {.name = "encoders", .needs = "", .isGood = isForEncoders, .many = true},
    {.name = "context"},
    {.name = "threads"},
    {.name = "gallery",
     .needs = "move, copy, twice, kept or again",
     .isGood = [](std::string_view text) { return isOneOf(text, {"move", "copy", "twice", "kept", "again"}); }},
    {.name = "encode"},
    {.name = "copyencode"},
    {.name = "profile"},
    {.name = "beeps"},
    {.name = "start", .needs = "", .isGood = isForStart, .many = true},
    {.name = "stop"},
    {.name = "stopearly", .needs = "", .isGood = [](std::string_view text) { return text == "opening"; }, .many = true},
    {.name = "level"},
    {.name = "best", .needs = "a whole number from 1 to 99", .isGood = [](std::string_view text) { return isWhole(text, 1, 99); }},
    {.name = "complete"},
    {.name = "reset"},
    {.name = "practice", .needs = "on or off", .isGood = [](std::string_view text) { return isOneOf(text, {"on", "off"}); }},
    {.name = "leave"},
    {.name = "saved", .needs = "a whole number", .isGood = [](std::string_view text) { return isWhole(text, 0); }},
    {.name = "told", .needs = "a message", .isGood = isMessage, .many = true},
    {.name = "storm", .needs = "a whole number", .isGood = [](std::string_view text) { return isWhole(text, 0); }},
    {.name = "deaths", .needs = "a whole number from 1", .isGood = [](std::string_view text) { return isWhole(text, 1); }},
    {.name = "opened", .needs = "a whole number", .isGood = [](std::string_view text) { return isWhole(text, 0); }},
    {.name = "begun", .needs = "a whole number", .isGood = [](std::string_view text) { return isWhole(text, 0); }},
    {.name = "unfinished", .needs = "a whole number", .isGood = [](std::string_view text) { return isWhole(text, 0); }},
    {.name = "wait", .needs = kNumber, .isGood = [](std::string_view text) { return isNumber(text, 0); }},
    {.name = "home"},
    {.name = "shade"},
    {.name = "codecsleeps", .needs = "a number from 1", .isGood = [](std::string_view text) { return isNumber(text, 1); }},
    {.name = "codecdies"},
    {.name = "newactivity"},
    {.name = "newcontext"},
    {.name = "resize", .needs = "a size like 800x540", .isGood = [](std::string_view text) { return isSize(text, 2); }},
    {.name = "busy"},
    {.name = "stall", .needs = kNumber, .isGood = [](std::string_view text) { return isNumber(text, 0); }},
    {.name = "slow", .needs = "a number from 1", .isGood = [](std::string_view text) { return isNumber(text, 1); }},
    {.name = "mute", .needs = kNumber, .isGood = [](std::string_view text) { return isNumber(text, 0); }},
    {.name = "fill", .needs = kNumber, .isGood = [](std::string_view text) { return isNumber(text, 0); }},
    {.name = "unfill"},
    {.name = "memory", .needs = "a name", .isGood = isForMemory, .many = true},
    {.name = "dies"},
    {.name = "exits"},
    {.name = "aborts"},
};

std::string inQuotes(std::string_view text) { return "\"" + std::string(text) + "\""; }

// What is wrong with a step, or nothing.
std::string problem(const Step& step) {
    const auto kind = std::ranges::find(kKinds, step.name, &Kind::name);
    if (kind == std::end(kKinds)) return "unknown step " + step.name;
    if (kind->many) {
        if (step.values.empty() && *kind->needs) return step.name + " needs " + kind->needs;
        std::vector<std::string_view> keys;
        for (const std::string& value : step.values) {
            const std::string_view key = readSetting(value).key;
            // Of two frame rates one would be left out. Two sizes to ask an encoder about are fine.
            const bool again = isOneOf(step.name, {"start", "stopearly", "memory"}) && std::ranges::find(keys, key) != keys.end();
            if (again || !kind->isGood(value)) return step.name + " does not know " + inQuotes(value);
            keys.push_back(key);
        }
        if (step.name == "memory" && !isWholeMemory(step)) return "memory needs a name, and to compare it also since, mib and threads";
        return {};
    }
    if (!kind->needs) return step.values.empty() ? "" : step.name + " takes no value";
    if (step.values.empty()) return step.name + " needs " + kind->needs;
    if (step.values.size() == 1 && kind->isGood(step.values[0])) return {};
    return step.name + " needs " + kind->needs + ", not " + inQuotes(step.text().substr(step.name.size() + 1));
}

}  // namespace

double Step::number() const { return values.empty() ? 0 : readNumber<double>(values[0]).value_or(0); }

gdr::Size Step::size() const {
    const auto parts = split(values.empty() ? std::string_view() : values[0], 'x');
    if (parts.size() < 2) return {};
    return {readNumber<int>(parts[0]).value_or(0), readNumber<int>(parts[1]).value_or(0)};
}

std::string Step::value(std::string_view key, std::string_view otherwise) const {
    for (const std::string& value : values) {
        if (const Setting setting = readSetting(value); setting.key == key) return std::string(setting.value);
    }
    return std::string(otherwise);
}

std::string Step::text() const {
    std::string all = name;
    for (const std::string& value : values) all.append(":").append(value);
    return all;
}

gdr::Result<std::vector<Step>> parsePlan(std::string_view text) {
    if (text.empty()) return std::unexpected("empty plan");
    std::vector<Step> steps;
    for (const std::string_view one : split(text, ',')) {
        const auto parts = split(one, ':');
        Step step{std::string(parts[0]), {parts.begin() + 1, parts.end()}};
        if (std::string wrong = problem(step); !wrong.empty()) return std::unexpected(std::move(wrong));
        steps.push_back(std::move(step));
    }
    return steps;
}

const char* nameOf(gdr::Problem problem) {
    const auto found = std::ranges::find(kProblems, problem, [](const auto& entry) { return entry.first; });
    return found == std::end(kProblems) ? "unknown" : found->second;
}

gdr::Result<gdr::RecorderSetup::Switches> parseSwitches(std::string_view text) {
    gdr::RecorderSetup::Switches switches;
    if (text.empty()) return switches;
    for (const std::string_view one : split(text, ',')) {
        const auto [key, value] = readSetting(one);
        if (one == "copypath") switches.copyPath = true;
        else if (one == "copysave") switches.mayMove = false;
        else if (one == "neverends") switches.encoderNeverEnds = true;
        else if (one == "abort") switches.abortWhileFinishing = true;
        else if (key == "nap" && isWhole(value, 0)) switches.encoderNapMs = *readNumber<int>(value);
        else return std::unexpected("unknown switch " + std::string(one));
    }
    return switches;
}

}  // namespace gdrtest
