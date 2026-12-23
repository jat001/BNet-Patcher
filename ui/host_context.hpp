#pragma once

#include "settings.hpp"

#include <Windows.h>

#include <filesystem>

namespace bnp {

struct HostLaunchContext {
    HINSTANCE instance = nullptr;
    Settings settings;
    std::filesystem::path directory;
    std::filesystem::path executablePath;
};

void setHostLaunchContext(HostLaunchContext context);
const HostLaunchContext& getHostLaunchContext();

} // namespace bnp
