#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bnp {

struct AgentAdapter {
    std::string version;
    std::string sha256;
    std::string architecture;
    std::uint32_t supportedOffset = 0;
    std::uint32_t displayOffset = 0;
    std::uint32_t elementSize = 0;
    std::uint32_t maskOffset = 0;
    std::map<std::string, std::uint32_t> functions;
    std::uint32_t appendRva = 0;
    std::uint32_t vectorAssignRva = 0;
};

struct AdapterResult {
    std::optional<AgentAdapter> adapter;
    std::string sha256;
    std::string error;
};

std::optional<std::string> sha256File(const std::filesystem::path& path);
AdapterResult verifyAgentAdapter(
    const std::filesystem::path& agentPath,
    const std::filesystem::path& signaturesDirectory);

} // namespace bnp
