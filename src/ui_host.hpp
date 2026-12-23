#pragma once

#include "settings.hpp"

#include <Windows.h>

#include <filesystem>

namespace bnp {

int runWinUiHost(HINSTANCE instance, const Settings& settings,
    const std::filesystem::path& directory, const std::filesystem::path& executablePath);

} // namespace bnp
