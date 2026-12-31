#pragma once

#include "controller.hpp"
#include "settings.hpp"

#include <Windows.h>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace bnp {

inline constexpr UINT WM_TRAY_CALLBACK = WM_APP + 1;
inline constexpr UINT WM_SHOW_STATUS_MESSAGE = WM_APP + 2;

constexpr UINT ID_TRAY_OPEN = 1001;
constexpr UINT ID_TRAY_SETTINGS = 1002;
constexpr UINT ID_TRAY_LOGS = 1003;
constexpr UINT ID_TRAY_RESCAN = 1004;
constexpr UINT ID_TRAY_PAUSE = 1005;
constexpr UINT ID_TRAY_STARTUP = 1006;
constexpr UINT ID_TRAY_EXIT = 1007;
constexpr UINT ID_TRAY_ACCOUNT_CAPTURE = 1008;
constexpr UINT ID_TRAY_LANG_AUTO = 1009;
constexpr UINT ID_TRAY_LANG_ZHCN = 1010;
constexpr UINT ID_TRAY_LANG_ENUS = 1011;
constexpr UINT ID_TRAY_ACCOUNT_SWITCH_BASE = 2000;
constexpr std::size_t MAX_TRAY_ACCOUNT_ITEMS = 128;

struct TrayAccountItem {
    std::string accountId;
    std::string label;
    bool canSwitch = false;
};

struct TrayCallbacks {
    std::function<void()> showStatus;
    std::function<void()> rescan;
    std::function<void()> togglePause;
    std::function<void()> toggleStartup;
    std::function<void()> openSettings;
    std::function<void()> openLogs;
    std::function<void()> exitApplication;
    std::function<OverallStatus()> overallStatus;
    std::function<bool()> paused;
    std::function<bool()> launchAtLogin;
    std::function<std::vector<TrayAccountItem>()> accountItems;
    std::function<void(const std::string& accountId)> switchAccount;
    std::function<void()> captureCurrentAccount;
    std::function<bool()> accountBusy;
    std::function<std::string()> uiLanguagePreference;
    std::function<void(const std::string&)> setUiLanguagePreference;
};

// Native Win32 tray icon and hidden message window. Runs on the WinUI UI thread so
// WinUI's message pump dispatches tray, single-instance and menu messages.
class TrayApp {
public:
    TrayApp(HINSTANCE instance, std::filesystem::path executablePath, TrayCallbacks callbacks);
    ~TrayApp();
    TrayApp(const TrayApp&) = delete;
    TrayApp& operator=(const TrayApp&) = delete;

    bool initialize(std::string& error);
    void pollStatus();
    void shutdown();
    HWND messageWindow() const { return trayWindow_; }

private:
    static LRESULT CALLBACK trayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT message, WPARAM wParam, LPARAM lParam);

    bool createTrayIcon(std::string& error);
    void showMenu();
    void setOverallIcon(OverallStatus status);

    HINSTANCE instance_;
    std::filesystem::path executablePath_;
    std::filesystem::path directory_;
    TrayCallbacks callbacks_;
    HWND trayWindow_ = nullptr;
    std::vector<HICON> icons_;
    OverallStatus iconStatus_ = OverallStatus::Gray;
    std::wstring lastTip_;
    bool iconInitialized_ = false;
    bool trayAdded_ = false;
    bool shutdownDone_ = false;
    UINT taskbarCreatedMessage_ = 0;
    std::vector<std::string> menuAccountIds_;
};

} // namespace bnp
