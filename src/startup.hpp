#pragma once

#include <filesystem>
#include <string>

namespace bnp {

bool applyLaunchAtLogin(bool enabled, const std::filesystem::path& executablePath, std::string& error);

} // namespace bnp
