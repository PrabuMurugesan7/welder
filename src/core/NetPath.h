// Path substitutions for project files and render workers.
#pragma once

#include <string>
#include <vector>
#include <utility>

namespace strata::netpath {

void setSubstitutions(std::vector<std::pair<std::string,std::string>> mappings);
// A thread-safe snapshot for frame-server invocation context.
std::vector<std::pair<std::string,std::string>> getSubstitutions();
std::string substitute(const std::string& path);

}  // namespace strata::netpath
