#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <Windows.h>

namespace bnp::native {

std::optional<std::uint32_t> peExportRva(
    const std::vector<std::uint8_t>& bytes, std::string_view exportName);

bool validX86DllFile(const std::filesystem::path& path);

bool resolveAgentAddresses(std::uint32_t pid, const std::filesystem::path& agentPath,
    std::uint32_t& agentBase, std::uint32_t& loadLibrary, std::string& error);

bool injectX86Dll(HANDLE process, const std::filesystem::path& payloadPath,
    std::uint32_t loadLibraryAddress, std::uint32_t& moduleBase, std::string& error);

} // namespace bnp::native
