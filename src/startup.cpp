#include "startup.hpp"

#include "utility.hpp"

#include <Windows.h>

namespace bnp {

bool applyLaunchAtLogin(bool enabled, const std::filesystem::path& executablePath, std::string& error) {
    HKEY key = nullptr;
    const auto open = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &key, nullptr);
    if (open != ERROR_SUCCESS) {
        error = "startup_registry_open_failed:" + std::to_string(open);
        return false;
    }
    LSTATUS status = ERROR_SUCCESS;
    if (enabled) {
        const std::wstring command = L"\"" + executablePath.wstring() + L"\"";
        status = RegSetValueExW(key, L"BNet-Patcher", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(command.data()),
            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        status = RegDeleteValueW(key, L"BNet-Patcher");
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) {
        error = "startup_registry_write_failed:" + std::to_string(status);
        return false;
    }
    return true;
}

} // namespace bnp
