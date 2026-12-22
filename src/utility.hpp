#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bnp {

std::wstring widen(std::string_view value);
std::string narrow(std::wstring_view value);
std::string lowerAscii(std::string_view value);
bool iequals(std::string_view left, std::string_view right);
std::vector<std::string> split(std::string_view value, char delimiter);

std::optional<std::vector<std::uint8_t>> readFileBytes(
    const std::filesystem::path& path,
    std::size_t maximumSize = 8 * 1024 * 1024);
std::optional<std::string> readTextFile(
    const std::filesystem::path& path,
    std::size_t maximumSize = 8 * 1024 * 1024);
bool writeTextAtomic(const std::filesystem::path& path, std::string_view content);
std::string utcNow();
std::string redactPaths(std::string_view value);

} // namespace bnp
