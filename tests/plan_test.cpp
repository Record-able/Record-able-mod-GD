// The plans that tell the test app what to do.
#include "plan.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace gdrtest;

namespace {

std::string errorOf(const char* plan) {
    const auto steps = parsePlan(plan);
    return steps ? "none" : steps.error();
}

// The parts of a line in one of the lists, see tools/device_tests.sh.
std::vector<std::string> columnsOf(const std::string& line) {
    std::vector<std::string> columns;
    std::istringstream all(line);
    for (std::string one; std::getline(all, one, '|');) {
        const auto begin = one.find_first_not_of(" \t");
        columns.push_back(begin == one.npos ? "" : one.substr(begin, one.find_last_not_of(" \t") - begin + 1));
    }
    return columns;
}

// The word after this one, or nothing.
std::string after(const std::string& text, const std::string& option) {
    std::istringstream words(text);
    for (std::string word; words >> word;) {
        if (word == option && words >> word) return word;
    }
    return {};
}

}  // namespace

TEST_CASE("plan: steps and their values") {
    const auto plan = parsePlan("start:fps=30:quality=high,wait:5.3,resize:800x540,stop,saved:2");
    REQUIRE(plan);
    REQUIRE(plan->size() == 5);
    const Step& start = plan->front();
    CHECK(start.name == "start");
    CHECK(start.value("fps", "60") == "30");
    CHECK(start.value("quality", "") == "high");
    CHECK(start.value("rate", "44100") == "44100");
    CHECK(start.text() == "start:fps=30:quality=high");
    CHECK((*plan)[1].number() == 5.3);
    CHECK((*plan)[2].size() == gdr::Size{800, 540});
    CHECK((*plan)[3].values.empty());
    CHECK((*plan)[3].text() == "stop");
    CHECK((*plan)[4].number() == 2);
}

TEST_CASE("plan: every step") {
    for (const char* good : {
             "encoders", "encoders:name=c2.android.avc.encoder:yes=1280x720x60:yes=1920x1080x30:no=1920x1080x60", "context", "threads",
             "encode", "copyencode", "profile", "beeps",
             "gallery:move", "gallery:copy", "gallery:twice", "gallery:kept", "gallery:again",
             "start", "start:fps=60:height=720:quality=performance:rate=24000:channels=6:offset=-20", "stop", "level", "best:1", "best:99",
             "complete", "reset", "leave", "saved:0", "saved:12", "wait:0", "wait:0.25", "home", "shade", "newcontext", "resize:1x1", "busy",
             "stall:8000", "slow:40", "mute:700", "fill:0", "fill:520", "unfill", "dies", "exits",
             "start:nowait", "start:fps=30:nowait", "stopearly", "stopearly:opening", "codecsleeps:1000", "codecdies", "newactivity", "aborts",
             "told:ended=spaceRanOut", "told:notStarted=noSpace", "told:noSound", "told:silent", "told:software", "told:lost", "told:kept=noPermission",
             "told:ended=encoderFailed:maybe=noSound:maybe=kept=noSpace", "memory:before", "memory:after2:since=before:mib=8:threads=2",
             "memory:b:threads=0:mib=0.5:since=a", "storm:1", "storm:0",
             "deaths:1", "deaths:200", "practice:on", "practice:off", "opened:0", "opened:2", "begun:100", "unfinished:0", "unfinished:2",
         }) {
        CAPTURE(good);
        CHECK(errorOf(good) == "none");
    }
}

TEST_CASE("plan: what is wrong with it") {
    CHECK(errorOf("") == "empty plan");
    CHECK(errorOf("jump") == "unknown step jump");
    CHECK(errorOf("wait:1,") == "unknown step ");
    CHECK(errorOf("wait:1,,stop") == "unknown step ");
    CHECK(errorOf("wait: 1") == "wait needs a number, not \" 1\"");
    CHECK(errorOf(" stop") == "unknown step  stop");
    CHECK(errorOf("Stop") == "unknown step Stop");
    CHECK(errorOf("wait") == "wait needs a number");
    CHECK(errorOf("wait:soon") == "wait needs a number, not \"soon\"");
    for (const char* bad : {"wait:", "wait:-1", "wait:1s", "wait:nan", "wait:inf", "wait:1:2", "stall:", "slow:0", "slow:0.5", "mute:x", "fill:-1",
                            "best", "best:0", "best:100", "best:50.5", "saved", "saved:-1", "saved:1.5", "saved:a", "resize", "resize:800",
                            "resize:800x", "resize:x540", "resize:0x540", "resize:800x540x60", "resize:800x540:1", "stop:1", "home:2", "context:x",
                            "gallery", "gallery:jump", "gallery:move:copy", "encoders:c2", "encoders:name=", "encoders:yes=1280x720",
                            "encoders:maybe=1280x720x60", "encode:1", "copyencode:x", "profile:high", "beeps:48000",
                            "stopearly:1", "stopearly:", "stopearly:opening:opening", "codecsleeps", "codecsleeps:0", "codecsleeps:x", "codecdies:1", "newactivity:300", "aborts:2",
                            "told", "told:", "told:saved", "told:ended", "told:ended=", "told:ended=full", "told:noSound=lost", "told:maybe",
                            "told:maybe=", "told:maybe=maybe=lost", "storm", "storm:-1", "storm:x", "storm:1:2", "calm", "deaths", "deaths:0", "deaths:x", "deaths:2:2",
                            "practice", "practice:", "practice:1", "practice:on:off", "opened", "opened:-1", "opened:x", "begun", "begun:-1", "begun:x", "unfinished", "unfinished:-1", "unfinished:x"}) {
        CAPTURE(bad);
        CHECK(errorOf(bad) != "none");
    }
}

TEST_CASE("plan: a value of start that nobody knows is refused, for it would be left out of the test") {
    for (const char* bad : {"start:30", "start:fps", "start:fps=", "start:fps=25", "start:fsp=30", "start:height=1080p", "start:height=540",
                            "start:quality=best", "start:nowait=", "start:nowait=1", "start:nowait:nowait", "start:rate=0", "start:rate=44.1",
                            "start:channels=0", "start:offset=x", "start:fps=30:fps=60"}) {
        CAPTURE(bad);
        CHECK(errorOf(bad).starts_with("start does not know "));
    }
}

TEST_CASE("plan: a memory to compare with needs its limits, and one without them is no comparison") {
    for (const char* bad : {"memory", "memory:", "memory:a:b", "memory:since=a", "memory:a:since=b", "memory:a:since=b:mib=8", "memory:a:mib=8:threads=2",
                            "memory:a:since=b:mib=8:threads=2:threads=3", "memory:a:since=b:mib=x:threads=2", "memory:a:since=b:mib=8:threads=1.5",
                            "memory:a:since=:mib=8:threads=2", "memory:a:b:since=c:mib=8:threads=2", "memory:a b"}) {
        CAPTURE(bad);
        CHECK(errorOf(bad) != "none");
    }
    const auto plan = parsePlan("memory:after:since=before:mib=8.5:threads=2");
    REQUIRE(plan);
    CHECK(plan->front().values[0] == "after");
    CHECK(plan->front().value("since", "") == "before");
    CHECK(plan->front().value("mib", "") == "8.5");
}

// The lists of the emulator tests are only used hours later.
TEST_CASE("lists: every plan and every switch in them is known, no name comes twice, and slow phones get one set of limits") {
    int lists = 0, storms = 0;
    for (const auto& entry : std::filesystem::directory_iterator(GDR_LISTS)) {
        const std::string list = entry.path().filename();
        if (!list.starts_with("device_tests") || entry.path().extension() != ".txt") continue;
        lists += 1;
        CAPTURE(list);
        std::set<std::string> names;
        std::map<std::string, std::string> limits;  // what the first recording allows for each of these options
        bool afterStorm = false, cutBefore = false;
        std::ifstream file(entry.path());
        for (std::string line; std::getline(file, line);) {
            if (line.empty() || line.starts_with('#') || line.starts_with('!') || line == "permissions denied") continue;
            CAPTURE(line);
            const auto columns = columnsOf(line);
            REQUIRE(columns.size() >= 4);
            CHECK(names.insert(columns[0].substr(columns[0].starts_with('+') ? 1 : 0)).second);
            std::string plan = columns[2];
            if (const auto rest = plan.find("saved:rest"); rest != plan.npos) plan.replace(rest, 10, "saved:1");
            CHECK(errorOf(plan.c_str()) == "none");
            const auto switches = parseSwitches(after(columns[1], "switches"));
            REQUIRE(switches);
            // What makes the checker blind for something, or would show nothing by itself, needs more than a plan that is right.
            const bool storm = plan.contains("storm:") || plan.contains("deaths:"), records = plan.contains("start") || plan.contains("level");
            CHECK(columns[3].contains("--brief") == storm);
            CHECK(!(storm && records));  // an ordinary recording beside it would only be looked at as briefly
            if (std::exchange(afterStorm, storm)) CHECK((columns[0].starts_with('+') && records && !after(columns[3], "--seconds").empty()));
            storms += storm;
            CHECK(columns[3].contains("--resized") == columns[3].contains("--resized measured:"));
            if (switches->encoderNapMs > 0) CHECK((columns[3].contains("--least-empty") && columns.size() > 4 && columns[4].contains("copy on the game's thread: <")));
            // The sound may only end early where the log proves that a recording was cut off, and in what such a test leaves for the next one.
            const std::string proof = columns.size() > 4 ? columns[4] : "";
            const bool cut = proof.starts_with("recorder: recovered 1") || proof.starts_with("recording: it ends by itself");
            CHECK(columns[3].contains("--cut-off") == (cut || (cutBefore && columns[2].contains("saved:rest"))));
            cutBefore = cut;
            if (columns[3] == "none" || plan.contains("gallery") || plan.contains("encode")) continue;
            for (const char* option : {"--keys", "--most-empty", "--most-lost", "--matrix"}) {
                CAPTURE(option);
                const std::string value = after(columns[3], option);
                CHECK(limits.try_emplace(option, value).first->second == value);
            }
        }
        CHECK_FALSE(names.empty());
        CHECK_FALSE(afterStorm);
    }
    CHECK(lists >= 3);
    CHECK(storms >= 8);
}

TEST_CASE("switches: all of them, and none") {
    const auto none = parseSwitches("");
    REQUIRE(none);
    CHECK(!none->copyPath);
    CHECK(none->mayMove);
    CHECK(none->encoderNapMs == 0);
    CHECK(!none->encoderNeverEnds);
    CHECK(!none->abortWhileFinishing);
    const auto all = parseSwitches("copypath,copysave,nap=22,neverends,abort");
    REQUIRE(all);
    CHECK(all->copyPath);
    CHECK(!all->mayMove);
    CHECK(all->encoderNapMs == 22);
    CHECK(all->encoderNeverEnds);
    CHECK(all->abortWhileFinishing);
    CHECK(parseSwitches("nap=5")->encoderNapMs == 5);
}

TEST_CASE("switches: a wrong one is refused") {
    for (const char* bad : {"copy", "copypath,", "nap", "nap=", "nap=x", "nap=-1", "nap=1.5", "abort=1"}) {
        CAPTURE(bad);
        const auto switches = parseSwitches(bad);
        REQUIRE(!switches);
        CHECK(switches.error().starts_with("unknown switch "));
    }
}
