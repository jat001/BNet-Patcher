#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace bnp {

struct Settings {
    std::uint32_t schemaVersion = 1;
    bool protectionEnabled = true;
    bool launchAtLogin = false;
    std::uint32_t scanIntervalMs = 2000;
    std::uint32_t logMaximumBytes = 1024 * 1024;
    std::uint32_t logRetainedFiles = 3;
    // UI text language preference: "auto" (follow Windows UI language), "zh-CN" or "en-US".
    std::string uiLanguage = "auto";
    std::filesystem::path productDatabase;
    std::filesystem::path configurationCache;
};

struct SettingsResult {
    Settings settings;
    std::string error;
};

std::filesystem::path defaultAgentDirectory();
SettingsResult loadSettings(const std::filesystem::path& executableDirectory);
bool saveSettings(const std::filesystem::path& executableDirectory, const Settings& settings);
bool ensurePortableDirectories(const std::filesystem::path& executableDirectory, std::string& error);

} // namespace bnp
