#pragma once

#include <ribosome/ribosome.hpp>
#include <map>

namespace vinc::ribosome_link {
// The existing parser and resolver own all schema semantics, including constants.
std::map<std::string, std::string> generate(const std::vector<MessageInfo>& messages,
                                            const std::string& capacities);
}
