#pragma once

#include "controller.hpp"
#include "settings.hpp"
#include "tray.hpp"

#include <Windows.h>

#include <filesystem>
#include <memory>
#include <string>

namespace bnp {

struct UiSessionCallbacks {
    std::function<void()> showWindow;
    std::function<void()> exitWindow;
};

// Pure Win32 + Controller session state. All public methods are called on the UI thread.
class UiSession {
public:
    UiSession(HINSTANCE instance, std::filesystem::path directory, std::filesystem::path executablePath,
        Settings settings, UiSessionCallbacks callbacks);
    ~UiSession();
    UiSession(const UiSession&) = delete;
    UiSession& operator=(const UiSession&) = delete;

    bool start(std::string& error);
    void shutdown();
    void requestExit();
    void tick();

    AppSnapshot snapshot() const;
    bool exiting() const { return exiting_; }
    bool paused() const;
    bool launchAtLogin() const { return settings_.launchAtLogin; }
    std::string startupError() const { return startupError_; }
    std::string uiLanguagePreference() const { return settings_.uiLanguage; }
    bool setUiLanguagePreference(const std::string& preference);

    // Tracked Win32 modal MessageBox wrapper: while a modal message pump is running on the UI thread,
    // timer ticks skip XAML rebuilds, new modal prompts are not stacked, and exit is deferred safely.
    int showModalBox(HWND owner, const wchar_t* text, const wchar_t* title, UINT flags);
    int modalLoopDepth() const { return modalLoopDepth_; }

    void setOwnerWindow(HWND window) { ownerWindow_ = window; }
    void showStatus();
    void requestRescan();
    void togglePause();
    void toggleStartup();
    void openSettings();
    void openLogs();

    void requestAccountSwitch(const std::string& accountId);
    AccountOpResult captureAccountByLogin(const std::string& loginName, const std::string& alias,
        const std::string& battleTag, std::uint64_t accountLo);
    AccountOpResult deleteAccountSnapshot(const std::string& accountId);
    BattleTagSuggestion suggestBattleTag(const std::string& loginName);

private:
    void switchAccountFromTray(const std::string& accountId);
    void capturePrimaryFromTray();
    std::vector<TrayAccountItem> accountMenuItems();
    void openPath(const std::filesystem::path& path);
    HWND messageOwner() const;

    HINSTANCE instance_;
    std::filesystem::path directory_;
    std::filesystem::path executablePath_;
    Settings settings_;
    UiSessionCallbacks callbacks_;
    std::unique_ptr<Controller> controller_;
    std::unique_ptr<TrayApp> tray_;
    HWND ownerWindow_ = nullptr;
    bool exiting_ = false;
    bool pendingExit_ = false;
    int modalLoopDepth_ = 0;
    bool shutdownDone_ = false;
    std::string startupError_;
};

} // namespace bnp
