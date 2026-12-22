#pragma once

#include "adapter.hpp"

#include <string>
#include <vector>

namespace bnp {

struct ScriptProduct {
    std::string uid;
    std::string product;
    bool titan = false;
};

std::string buildAgentScript(const AgentAdapter& adapter, const std::vector<ScriptProduct>& products);

} // namespace bnp
