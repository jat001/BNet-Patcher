#include "ui_session.hpp"

#include "startup.hpp"
#include "utility.hpp"

#include <Shellapi.h>

namespace bnp {

UiSession::UiSession(HINSTANCE instance, std::filesystem::path directory,
    std::filesystem::path executablePath, Settings settings, UiSessionCallbacks callbacks)
    : instance_(instance), directory_(std::move(directory)),
      executablePath_(std::move(executablePath)), settings_(std::move(settings)),
      callbacks_(std::move(callbacks)) {}

UiSession::~UiSession() { shutdown(); }

bool UiSession::start(std::string& error) {
    controller_ = std::make_unique<Controller>(directory_, settings_);

    TrayCallbacks trayCallbacks;
    trayCallbacks.showStatus = [this] { showStatus(); };
    trayCallbacks.rescan = [this] { requestRescan(); };
    trayCallbacks.togglePause = [this] { togglePause(); };
    trayCallbacks.toggleStartup = [this] { toggleStartup(); };
    trayCallbacks.openSettings = [this] { openSettings(); };
    trayCallbacks.openLogs = [this] { openLogs(); };
    trayCallbacks.exitApplication = [this] { requestExit(); };
    trayCallbacks.overallStatus = [this] {
        return controller_ ? controller_->snapshot().overall : OverallStatus::Gray;
    };
    trayCallbacks.paused = [this] { return paused(); };
    trayCallbacks.launchAtLogin = [this] { return launchAtLogin(); };

    tray_ = std::make_unique<TrayApp>(instance_, executablePath_, std::move(trayCallbacks));
    if (!tray_->initialize(error)) {
        tray_.reset();
        return false;
    }

    if (settings_.launchAtLogin && !applyLaunchAtLogin(true, executablePath_, startupError_)) {
        settings_.launchAtLogin = false;
        saveSettings(directory_, settings_);
    }

    controller_->start();
    return true;
}

void UiSession::shutdown() {
    if (shutdownDone_) return;
    shutdownDone_ = true;
    if (controller_) {
        controller_->stop();
        controller_.reset();
    }
    if (tray_) {
        tray_->shutdown();
        tray_.reset();
    }
}

void UiSession::requestExit() {
    if (exiting_) return;
    exiting_ = true;
    shutdown();
    if (callbacks_.exitWindow) callbacks_.exitWindow();
}

void UiSession::tick() {
    if (exiting_ || !tray_) return;
    tray_->pollStatus();
}

AppSnapshot UiSession::snapshot() const {
    return controller_ ? controller_->snapshot() : AppSnapshot{};
}

bool UiSession::paused() const {
    return controller_ ? controller_->paused() : !settings_.protectionEnabled;
}

HWND UiSession::messageOwner() const {
    if (ownerWindow_ && IsWindow(ownerWindow_)) return ownerWindow_;
    if (tray_ && tray_->messageWindow()) return tray_->messageWindow();
    return nullptr;
}

void UiSession::showStatus() {
    if (!exiting_ && callbacks_.showWindow) callbacks_.showWindow();
}

void UiSession::requestRescan() {
    if (controller_ && !exiting_) controller_->requestRescan();
}

void UiSession::togglePause() {
    if (!controller_ || exiting_) return;
    const bool pause = !controller_->paused();
    if (pause && MessageBoxW(messageOwner(),
        L"暂停保护后，后续战网更新可能重新应用官方语言限制。\n是否继续？", L"BNet-Patcher",
        MB_YESNO | MB_ICONWARNING) != IDYES) {
        return;
    }
    settings_.protectionEnabled = !pause;
    if (!saveSettings(directory_, settings_)) {
        MessageBoxW(messageOwner(), L"设置文件无法写入，保护状态未更改。", L"BNet-Patcher", MB_OK | MB_ICONERROR);
        return;
    }
    controller_->setPaused(pause);
}

void UiSession::toggleStartup() {
    if (exiting_) return;
    const bool enabled = !settings_.launchAtLogin;
    std::string error;
    if (!applyLaunchAtLogin(enabled, executablePath_, error)) {
        startupError_ = error;
        MessageBoxW(messageOwner(), L"无法更新登录 Windows 后启动设置。程序不会请求管理员权限。",
            L"BNet-Patcher", MB_OK | MB_ICONERROR);
        return;
    }
    startupError_.clear();
    settings_.launchAtLogin = enabled;
    if (!saveSettings(directory_, settings_)) {
        applyLaunchAtLogin(!enabled, executablePath_, error);
        settings_.launchAtLogin = !enabled;
        MessageBoxW(messageOwner(), L"设置文件无法写入，开机启动设置已回滚。", L"BNet-Patcher", MB_OK | MB_ICONERROR);
    }
}

void UiSession::openSettings() {
    openPath(directory_ / L"settings.json");
}

void UiSession::openLogs() {
    openPath(directory_ / L"logs");
}

void UiSession::openPath(const std::filesystem::path& path) {
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(
        messageOwner(), L"open", path.wstring().c_str(), nullptr,
        directory_.wstring().c_str(), SW_SHOWNORMAL));
    if (result <= 32) {
        MessageBoxW(messageOwner(), L"无法打开请求的文件或目录。", L"BNet-Patcher", MB_OK | MB_ICONERROR);
    }
}

} // namespace bnp
