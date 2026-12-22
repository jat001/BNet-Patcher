#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace bnp {

struct AgentProcess {
    std::uint32_t pid = 0;
    std::filesystem::path path;
    std::string build;
};

struct AgentProcessScan {
    std::vector<AgentProcess> agents;
    std::string error;
};

class ProcessWatcher {
public:
    ProcessWatcher();
    ~ProcessWatcher();
    ProcessWatcher(const ProcessWatcher&) = delete;
    ProcessWatcher& operator=(const ProcessWatcher&) = delete;

    AgentProcessScan scan();
    bool isRunning(std::uint32_t pid) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace bnp
