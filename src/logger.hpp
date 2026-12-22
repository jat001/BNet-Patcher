#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace bnp {

class Logger {
public:
    Logger(std::filesystem::path directory, std::uint32_t maximumBytes, std::uint32_t retainedFiles);

    void setLimits(std::uint32_t maximumBytes, std::uint32_t retainedFiles);
    void log(std::string_view event, const nlohmann::json& details = nlohmann::json::object());

private:
    nlohmann::json sanitize(const nlohmann::json& value, std::string_view key = {}) const;
    void rotateLocked(std::size_t incomingBytes);

    std::filesystem::path directory_;
    std::uint32_t maximumBytes_;
    std::uint32_t retainedFiles_;
    std::mutex mutex_;
};

} // namespace bnp
