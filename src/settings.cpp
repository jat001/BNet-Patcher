#include "settings.hpp"

#include "i18n.hpp"
#include "utility.hpp"

#include <Windows.h>

#include <nlohmann/json.hpp>

#include <system_error>

namespace bnp {

std::filesystem::path defaultAgentDirectory() {
    const auto length = GetEnvironmentVariableW(L"ProgramData", nullptr, 0);
    std::wstring value(length ? length - 1 : 0, L'\0');
    if (length > 1) GetEnvironmentVariableW(L"ProgramData", value.data(), length);
    if (value.empty()) value = L"C:\\ProgramData";
    return std::filesystem::path(value) / L"Battle.net" / L"Agent";
}

bool saveSettings(const std::filesystem::path& executableDirectory, const Settings& settings) {
    const auto agent = defaultAgentDirectory();
    nlohmann::json json{
        {"schema_version", 1},
        {"protection_enabled", settings.protectionEnabled},
        {"launch_at_login", settings.launchAtLogin},
        {"scan_interval_ms", settings.scanIntervalMs},
        {"log_maximum_bytes", settings.logMaximumBytes},
        {"log_retained_files", settings.logRetainedFiles},
        {"ui_language", normalizeUiLanguagePreference(settings.uiLanguage)},
        {"product_database_override", ""},
        {"configuration_cache_override", ""},
    };
    if (!settings.productDatabase.empty() && settings.productDatabase != agent / L"product.db") {
        json["product_database_override"] = narrow(settings.productDatabase.wstring());
    }
    if (!settings.configurationCache.empty() && settings.configurationCache != agent / L"data" / L"cache") {
        json["configuration_cache_override"] = narrow(settings.configurationCache.wstring());
    }
    return writeTextAtomic(executableDirectory / L"settings.json", json.dump(2) + "\n");
}

SettingsResult loadSettings(const std::filesystem::path& executableDirectory) {
    SettingsResult result;
    const auto agent = defaultAgentDirectory();
    result.settings.productDatabase = agent / L"product.db";
    result.settings.configurationCache = agent / L"data" / L"cache";
    const auto path = executableDirectory / L"settings.json";
    const auto text = readTextFile(path, 1024 * 1024);
    if (!text) {
        if (!saveSettings(executableDirectory, result.settings)) result.error = "settings_create_failed";
        return result;
    }
    try {
        const auto json = nlohmann::json::parse(*text);
        if (!json.is_object()) {
            result.error = "settings_invalid";
            return result;
        }
        const auto version = json.value("schema_version", 0);
        if (version > 1) {
            result.error = "settings_newer_schema";
            return result;
        }
        if (version == 0) {
            std::error_code ec;
            std::filesystem::copy_file(path, executableDirectory / L"settings.schema-v0.backup.json",
                std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                result.error = "settings_backup_failed";
                return result;
            }
        }
        auto& settings = result.settings;
        settings.schemaVersion = 1;
        settings.protectionEnabled = json.value("protection_enabled", true);
        settings.launchAtLogin = json.value("launch_at_login", false);
        settings.scanIntervalMs = json.value("scan_interval_ms", 2000U);
        settings.logMaximumBytes = json.value("log_maximum_bytes", 1024U * 1024U);
        settings.logRetainedFiles = json.value("log_retained_files", 3U);
        settings.uiLanguage = normalizeUiLanguagePreference(json.value("ui_language", std::string("auto")));
        if (settings.scanIntervalMs < 50 || settings.scanIntervalMs > 60000 ||
            settings.logMaximumBytes < 16384 || settings.logMaximumBytes > 64U * 1024U * 1024U ||
            settings.logRetainedFiles == 0 || settings.logRetainedFiles > 20) {
            result.error = "settings_value_out_of_range";
            return result;
        }
        const auto readOverride = [&](std::string_view key, std::filesystem::path& target) {
            const auto value = json.value(std::string(key), "");
            if (value.empty()) return true;
            const auto candidate = std::filesystem::path(widen(value));
            if (!candidate.is_absolute()) return false;
            target = candidate;
            return true;
        };
        if (!readOverride("product_database_override", settings.productDatabase) ||
            !readOverride("configuration_cache_override", settings.configurationCache)) {
            result.error = "settings_override_not_absolute";
            return result;
        }
        if (version == 0 && !saveSettings(executableDirectory, settings)) {
            result.error = "settings_migration_failed";
        }
        return result;
    } catch (const nlohmann::json::exception&) {
        result.error = "settings_invalid_json";
        return result;
    }
}

bool ensurePortableDirectories(const std::filesystem::path& executableDirectory, std::string& error) {
    std::error_code ec;
    for (const auto* name : {L"logs", L"state", L"backups", L"signatures"}) {
        std::filesystem::create_directories(executableDirectory / name, ec);
        if (ec) {
            error = "portable_directory_create_failed";
            return false;
        }
    }
    const auto probe = executableDirectory / L"state" / L".write-test";
    if (!writeTextAtomic(probe, "write-test")) {
        error = "executable_directory_not_writable";
        return false;
    }
    std::filesystem::remove(probe, ec);
    return !ec;
}

} // namespace bnp
