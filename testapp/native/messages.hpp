#pragma once
// What the player would be told about trouble. A plan names all of it, so that no test passes beside a message that nobody expected.
#include <string>
#include <vector>

#include "core/common.hpp"
#include "core/recorder.hpp"

namespace gdrtest {

class Messages {
public:
    void hear(const gdr::RecorderEvent& event);

    // For the values of a step told, see plan.hpp: true when all of these messages have come, each once, which are forgotten then. False
    // when one has not come yet. An error when there is another one.
    gdr::Result<bool> told(const std::vector<std::string>& values);
    std::string unexpected() const;  // what no step has named so far, or nothing
    void forget();

private:
    std::vector<std::string> heard_;
    std::vector<std::string> maybe_;  // may come at any time until forget()
};

}  // namespace gdrtest
