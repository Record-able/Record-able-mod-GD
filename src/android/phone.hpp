#pragma once
// Which phone this is, for the log. Without Java, so it also works when Java does not.
#include <string>

namespace gdr {

std::string describePhone();   // maker, model, chip and Android version
std::string androidVersion();  // "7.1.2"

}  // namespace gdr
