#include "beginnings.hpp"

#include <algorithm>
#include <cstdio>
#include <format>

namespace gdrtest {

namespace {

// Takes this off the front of the line, when it is there.
bool cut(std::string_view& line, std::string_view front) {
    if (!line.starts_with(front)) return false;
    line.remove_prefix(front.size());
    return true;
}

}  // namespace

// The lines of core/file_desk.cpp, and one of android/recorder.cpp. They come from two threads, so in any order.
void Beginnings::heard(std::string_view line) {
    constexpr std::string_view kBegun = " bytes, begun ";
    if (!cut(line, "files: ")) return;
    const std::string name(line.substr(0, line.find(' ')));
    line.remove_prefix(name.size());
    int late = 0;
    if (cut(line, " got its first picture ")) {
        if (std::sscanf(std::string(line).c_str(), "%d ms after its order", &late) == 1) untilPicture_[name] = late;
    } else if (line.starts_with(" is closed: ") && line.contains(kBegun)) {
        const std::string behind(line.substr(line.find(kBegun) + kBegun.size()));
        if (std::sscanf(behind.c_str(), "%d ms after its first picture", &late) == 1) untilKey_[name] = late;
    } else if (cut(line, " is at the end of ")) {
        if (without_.empty()) without_ = std::format("{} has no video of its own, it is at the end of {}", name, line);
    } else if (line.starts_with(" can be saved as ") && untilKey_.contains(name)) {
        saved_.insert(name);
    }
}

void Beginnings::forget() { *this = {}; }

std::string Beginnings::later(int most) const {
    if (!without_.empty()) return without_;
    if (saved_.empty()) return "no video was saved";
    const auto late = [this](const std::string& name) {
        const auto waited = untilPicture_.find(name);
        return untilKey_.at(name) + (waited == untilPicture_.end() ? 0 : waited->second);
    };
    const std::string& worst = *std::ranges::max_element(saved_, {}, late);
    return late(worst) > most ? std::format("{} begins {} ms after its attempt", worst, late(worst)) : "";
}

}  // namespace gdrtest
