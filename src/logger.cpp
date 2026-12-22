#include "logger.hpp"

#include "utility.hpp"

#include <fstream>

namespace bnp {

Logger::Logger(std::filesystem::path directory, std::uint32_t maximumBytes, std::uint32_t retainedFiles)
    : directory_(std::move(directory)), maximumBytes_(maximumBytes), retainedFiles_(retainedFiles) {}

void Logger::setLimits(std::uint32_t maximumBytes, std::uint32_t retainedFiles) {
    std::lock_guard lock(mutex_);
    maximumBytes_ = maximumBytes;
    retainedFiles_ = retainedFiles;
}

nlohmann::json Logger::sanitize(const nlohmann::json& value, std::string_view key) const {
    const auto lowerKey = lowerAscii(key);
    if (lowerKey.find("authorization") != std::string::npos ||
        lowerKey.find("cookie") != std::string::npos || lowerKey.find("token") != std::string::npos ||
        lowerKey == "command_line" || lowerKey == "session_id") {
        return "<redacted>";
    }
    if (value.is_string()) return redactPaths(value.get<std::string>());
    if (value.is_array()) {
        nlohmann::json result = nlohmann::json::array();
        for (const auto& item : value) result.push_back(sanitize(item, key));
        return result;
    }
    if (value.is_object()) {
        nlohmann::json result = nlohmann::json::object();
        for (const auto& [childKey, child] : value.items()) result[childKey] = sanitize(child, childKey);
        return result;
    }
    return value;
}

void Logger::rotateLocked(std::size_t incomingBytes) {
    const auto current = directory_ / L"bnet-patcher.log";
    std::error_code ec;
    const auto size = std::filesystem::file_size(current, ec);
    if (ec || size + incomingBytes <= maximumBytes_) return;
    for (std::uint32_t i = retainedFiles_; i > 0; --i) {
        const auto source = i == 1 ? current
            : directory_ / (L"bnet-patcher." + std::to_wstring(i - 1) + L".log");
        const auto target = directory_ / (L"bnet-patcher." + std::to_wstring(i) + L".log");
        if (!std::filesystem::exists(source)) continue;
        std::filesystem::remove(target, ec);
        ec.clear();
        std::filesystem::rename(source, target, ec);
        if (ec) ec.clear();
    }
}

void Logger::log(std::string_view event, const nlohmann::json& details) {
    nlohmann::json record{{"time", utcNow()}, {"event", redactPaths(event)}};
    if (details.is_object()) {
        for (const auto& [key, value] : details.items()) record[key] = sanitize(value, key);
    }
    const auto line = record.dump() + "\n";
    std::lock_guard lock(mutex_);
    std::error_code ec;
    std::filesystem::create_directories(directory_, ec);
    if (ec) return;
    rotateLocked(line.size());
    std::ofstream stream(directory_ / L"bnet-patcher.log", std::ios::binary | std::ios::app);
    if (stream) stream.write(line.data(), static_cast<std::streamsize>(line.size()));
}

} // namespace bnp
