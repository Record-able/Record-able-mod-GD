#include "messages.hpp"

#include <algorithm>
#include <string_view>

#include "plan.hpp"

namespace gdrtest {

namespace {

constexpr std::string_view kMaybe = "maybe=";

std::string joined(const std::vector<std::string>& texts) {
    std::string all;
    for (const std::string& text : texts) all += (all.empty() ? "" : ", ") + text;
    return all;
}

}  // namespace

void Messages::hear(const gdr::RecorderEvent& event) {
    using Type = gdr::RecorderEvent::Type;
    const std::string problem = nameOf(event.problem);
    switch (event.type) {
        case Type::started:
            if (event.software) heard_.push_back("software");
            return;
        case Type::recovered: return;
        case Type::notStarted: return heard_.push_back("notStarted=" + problem);
        case Type::ended: return heard_.push_back("ended=" + problem);
        case Type::noSound: return heard_.push_back("noSound");
        case Type::lost: return heard_.push_back("lost");
        case Type::saved:
            if (event.silent) heard_.push_back("silent");
            if (event.problem != gdr::Problem::none) heard_.push_back("kept=" + problem);
            return;
    }
}

gdr::Result<bool> Messages::told(const std::vector<std::string>& values) {
    std::vector<std::string> expected;
    for (const std::string& value : values) {
        if (!value.starts_with(kMaybe)) expected.push_back(value);
        else if (std::ranges::find(maybe_, value.substr(kMaybe.size())) == maybe_.end()) maybe_.push_back(value.substr(kMaybe.size()));
    }
    for (const std::string& one : heard_) {
        if (std::ranges::find(maybe_, one) != maybe_.end()) continue;
        const auto found = std::ranges::find(expected, one);
        if (found == expected.end()) return std::unexpected("the recorder said " + joined(heard_));
        expected.erase(found);
    }
    if (!expected.empty()) return false;
    heard_.clear();
    return true;
}

std::string Messages::unexpected() const {
    std::vector<std::string> others = heard_;
    std::erase_if(others, [this](const std::string& one) { return std::ranges::find(maybe_, one) != maybe_.end(); });
    return joined(others);
}

void Messages::forget() {
    heard_.clear();
    maybe_.clear();
}

}  // namespace gdrtest
