#include "storm.hpp"

#include <algorithm>
#include <cstdio>
#include <format>
#include <map>
#include <random>
#include <string_view>
#include <utility>

namespace gdrtest {

namespace {

using gdr::Nanos;
using gdr::RecorderState;

constexpr int kLeastSteps = 48;
constexpr int kLeastOfEach = 3;
constexpr int kLongestWait = 400;  // ms
constexpr int kShortWait = 60;     // an encoder needs longer than this to open
constexpr Nanos kHadPicture = 500 * gdr::kMillisecond;   // even a slow phone has taken one of the game's pictures by then
constexpr Nanos kHasKeyFrame = 2500 * gdr::kMillisecond;  // and its encoder has given a key frame, which was asked for at once

// Writes the steps down and knows what makes sense next.
class StormMaker {
public:
    explicit StormMaker(std::uint32_t seed) : random_(seed) {}

    std::vector<Step> make() {
        while (!isEnough()) next();
        if (hand_) add("stop");
        if (inLevel_) add("leave");
        steps_.pop_back();  // nobody waits after the last one
        return std::move(steps_);
    }

private:
    // Not with a distribution of the standard library: each library has another one.
    int below(int most) { return static_cast<int>(random_() % static_cast<std::uint32_t>(most)); }

    bool isEnough() const {
        if (total_ < kLeastSteps || quickStops_ < kLeastOfEach) return false;
        return std::ranges::all_of(kNames, [this](const char* name) { return count_.contains(name) && count_.at(name) >= kLeastOfEach; });
    }

    void next() {
        std::vector<std::string_view> choices{hand_ ? "stop" : "start"};
        if (inLevel_) choices.insert(choices.end(), {"reset", "reset", "best", "best", "complete", "leave"});
        else choices.insert(choices.end(), {hand_ ? "stop" : "start", "level"});
        const std::string_view name = choices[static_cast<std::size_t>(below(static_cast<int>(choices.size())))];
        const bool opens = name == "start" && !automatic_;
        if (opens && below(3) != 0) {
            quickStops_ += 1;
            add(name, 1 + below(kShortWait));
            add("stop");
        } else {
            add(name);
        }
    }

    void add(std::string_view name) { add(name, below(5) == 0 ? 0 : below(kLongestWait + 1)); }
    void add(std::string_view name, int wait) {
        if (name == "start" || name == "stop") hand_ = name == "start";
        if (name == "level" || name == "leave") inLevel_ = name == "level";
        if (name == "level" || name == "reset") automatic_ = !hand_;
        if (name == "start" || name == "leave") automatic_ = false;
        Step step{std::string(name), {}};
        if (name == "best") step.values.push_back(std::to_string(1 + below(99)));
        steps_.push_back(std::move(step));
        steps_.push_back({"wait", {std::format("{}.{:03}", wait / 1000, wait % 1000)}});
        count_[std::string(name)] += 1;
        total_ += 1;
    }

    static constexpr const char* kNames[] = {"start", "stop", "level", "reset", "best", "complete", "leave"};

    std::mt19937 random_;
    std::vector<Step> steps_;
    std::map<std::string, int> count_;
    int total_ = 0;
    int quickStops_ = 0;
    bool hand_ = false;       // a recording by hand runs
    bool inLevel_ = false;
    bool automatic_ = false;  // an attempt is being recorded
};

}  // namespace

gdr::FileOrder orderOf(const Step& step, gdr::AttemptJudge& judge, const gdr::LocalTime& now, const gdr::RunFlags& flags) {
    if (step.name == "start") return judge.startByHand(now, "");
    if (step.name == "stop") return judge.stopByHand();
    if (step.name == "level") {
        (void)judge.setEnabled(true);  // switching it on orders nothing
        return judge.enter({.name = "Test"}, flags, now);
    }
    if (step.name == "best") return judge.died(0, static_cast<int>(step.number()), flags);
    if (step.name == "complete") return judge.completed(flags);
    if (step.name == "practice") return judge.flagsChanged(flags);
    if (step.name == "reset") return judge.reset(true, flags, now);
    if (step.name == "leave") return judge.leave();
    return {};
}

std::vector<Step> makeDeaths(int count) {
    constexpr int kBestEvery = 20;
    std::vector<Step> steps{{"level", {}}};
    for (int death = 1; death <= count; death += 1) {
        steps.push_back({"wait", {"0.6"}});
        if (death % kBestEvery == 0) steps.push_back({"best", {std::to_string(std::min(death / kBestEvery, 99))}});
        steps.push_back({"reset", {}});
    }
    steps.push_back({"leave", {}});
    return steps;
}

std::vector<Step> makeStorm(std::uint32_t seed) { return StormMaker(seed).make(); }

void StormBook::ordered(const gdr::FileOrder& order, RecorderState state, Nanos now) {
    if (order.mark) {
        if (File* const file = find(order.mark->id)) file->verdict = std::max(file->verdict, std::optional(order.mark->verdict));
    }
    if (order.end) {
        if (File* const file = find(order.end->id)) file->end = order.end->how;
    }
    if (order.start) {
        if (state == RecorderState::idle) {
            runs_ += 1;
            framesOfRun_ = 0;
        }
        files_.push_back({.id = order.start->id, .run = runs_, .cut = state == RecorderState::recording});
    } else if (order.end && state == RecorderState::starting && framesOfRun_ > 0) {
        earlyStops_.push_back(now);
    }
}

void StormBook::drew(RecorderState state, Nanos now) {
    if (state == RecorderState::starting) framesOfRun_ += 1;
    if (state != RecorderState::recording || files_.empty()) return;
    File& file = files_.back();
    if (!file.firstDrawn) file.firstDrawn = now;
    file.lastDrawn = now;
}

void StormBook::started(const gdr::WorkId& id) {
    if (File* const file = find(id)) file->started = true;
}

void StormBook::saved(const gdr::WorkId& id, std::optional<gdr::Verdict> verdict) {
    File* const file = find(id);
    if (!file) {
        if (wrong_.empty()) wrong_ = gdr::workVideoFile(id) + " was saved, and nobody has asked for it";
        return;
    }
    file->videos += 1;
    file->saidVerdict = verdict;
}

// The lines of core/file_desk.cpp, and the one that readOpening() knows.
void StormBook::heard(std::string_view line, Nanos now) {
    if (const auto opening = readOpening(line, now)) openings_.push_back(*opening);
    constexpr std::string_view kFiles = "files: ", kGuest = " is at the end of ";
    if (!line.starts_with(kFiles)) return;
    line.remove_prefix(kFiles.size());
    const std::string_view name = line.substr(0, line.find(' '));
    File* const file = find(name);
    if (!file) return;
    line.remove_prefix(name.size());
    int pictures = 0;
    if (line == " never began") file->pictures = 0;
    else if (line.starts_with(kGuest)) file->host = line.substr(kGuest.size());
    else if (std::sscanf(std::string(line).c_str(), " is closed: %*d ms, %d pictures", &pictures) == 1) file->pictures = pictures;
}

StormBook::File* StormBook::find(std::string_view name) {
    const auto file = std::ranges::find(files_, name, [](const File& one) { return gdr::workVideoFile(one.id); });
    return file == files_.end() ? nullptr : &*file;
}

Nanos StormBook::drawnFor(const File& file) { return file.firstDrawn ? *file.lastDrawn - *file.firstDrawn : 0; }

bool StormBook::hadPicture(const File& file) {
    // Without a picture nothing by hand is at the end of a video. An attempt that counted may be: the video before it shows its time.
    const bool atAnEnd = !file.host.empty() && !file.verdict;
    return file.started || file.pictures > 0 || atAnEnd || drawnFor(file) >= kHadPicture;
}

// The video that has the pictures of this one at its end. Only the log knows that, and it has to make sense.
const StormBook::File* StormBook::standIn(std::size_t of) const {
    const File& guest = files_[of];
    if (guest.host.empty() || guest.pictures != 0) return nullptr;
    if (guest.started || drawnFor(guest) >= kHasKeyFrame) return nullptr;  // the first of a run begins with a key frame
    for (std::size_t i = of; i > 0 && files_[i - 1].run == guest.run; i -= 1) {
        const File& before = files_[i - 1];
        if (gdr::workVideoFile(before.id) == guest.host) return before.videos > 0 && before.saidVerdict >= guest.verdict ? &before : nullptr;
        if (before.pictures > 0) return nullptr;  // then the pictures would be in this one
    }
    return nullptr;
}

// An attempt that counted is saved even when the encoder was too slow for any picture of it: the video before it shows that time.
bool StormBook::isNeeded(std::size_t which) const {
    const File& file = files_[which];
    return wanted(file) && (hadPicture(file) || (file.cut && file.verdict));
}

bool StormBook::isMissing(std::size_t which) const { return isNeeded(which) && files_[which].videos == 0 && !standIn(which); }

std::string StormBook::missing() const {
    for (std::size_t i = 0; i < files_.size(); i += 1) {
        if (!isMissing(i)) continue;
        return gdr::workVideoFile(files_[i].id) + (hadPicture(files_[i]) ? " had its first picture and is not saved" : " counted and is not saved");
    }
    return {};
}

std::string StormBook::fault() const {
    if (!wrong_.empty()) return wrong_;
    for (std::size_t i = 0; i < files_.size(); i += 1) {
        const File& file = files_[i];
        const std::string name = gdr::workVideoFile(file.id);
        if (!file.end) return name + " was never ended";
        if (!file.pictures) return "the log does not say what became of " + name;
        if (file.videos > 1) return std::format("{} was saved {} times", name, file.videos);
        if (file.videos > 0 && file.saidVerdict < file.verdict) return name + " was saved without its verdict";
        if (file.videos == 0 || wanted(file)) continue;
        bool forAnother = false;
        for (std::size_t j = i + 1; j < files_.size() && !forAnother; j += 1) {
            const File& guest = files_[j];
            forAnother = wanted(guest) && guest.videos == 0 && (guest.verdict || guest.firstDrawn) && standIn(j) == &file;
        }
        if (!forAnother) return name + " was saved, and it was not wanted";
    }
    return {};
}

std::string StormBook::unproven() const {
    if (videos() == 0) return "not one video was wanted";
    if (earlyStops_.empty()) return "no recording was stopped before its first picture";
    return {};
}

int StormBook::videos() const {
    int all = 0;
    for (const File& file : files_) all += file.videos;
    return all;
}

std::string StormBook::describe() const {
    int asked = 0, standIns = 0, without = 0;
    for (std::size_t i = 0; i < files_.size(); i += 1) {
        if (!wanted(files_[i])) continue;
        asked += 1;
        if (files_[i].videos > 0) continue;
        if (standIn(i)) standIns += 1;
        else without += 1;
    }
    // The others came while the phone or the encoder before was waited for. How many of each depends on how fast the phone is.
    const auto whileOpening = std::ranges::count_if(
        earlyStops_, [this](Nanos stop) { return std::ranges::any_of(openings_, [stop](const Opening& opening) { return opening.had(stop); }); });
    return std::format("{} recordings, {} of them wanted: {} videos, {} at the end of the video before, {} over before a picture; "
                       "{} runs of the encoder, {} stopped before the first picture, {} of these while the encoder was being opened",
                       files_.size(), asked, videos(), standIns, without, runs_, earlyStops_.size(), whileOpening);
}

}  // namespace gdrtest
