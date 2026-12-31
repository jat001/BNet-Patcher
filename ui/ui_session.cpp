#include "ui_session.hpp"

#include "i18n.hpp"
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
    trayCallbacks.accountItems = [this] { return accountMenuItems(); };
    trayCallbacks.switchAccount = [this](const std::string& id) { switchAccountFromTray(id); };
    trayCallbacks.captureCurrentAccount = [this] { capturePrimaryFromTray(); };
    trayCallbacks.accountBusy = [this] { return controller_ && controller_->snapshot().accounts.busy; };
    trayCallbacks.uiLanguagePreference = [this] { return settings_.uiLanguage; };
    trayCallbacks.setUiLanguagePreference = [this](const std::string& pref) {
        setUiLanguagePreference(pref);
    };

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

int UiSession::showModalBox(HWND owner, const wchar_t* text, const wchar_t* title, UINT flags) {
    struct ModalGuard {
        int& depth;
        explicit ModalGuard(int& d) : depth(d) { ++depth; }
        ~ModalGuard() { --depth; }
    } guard(modalLoopDepth_);
    return MessageBoxW(owner, text, title, flags);
}

void UiSession::requestExit() {
    if (exiting_) return;
    // Never tear down the XAML window underneath an active modal dialog message pump
    // (observed WinUIEdit/textinputframework AV during nested NtdllDialogWndProc pump after exit).
    if (modalLoopDepth_ > 0) {
        pendingExit_ = true;
        return;
    }
    pendingExit_ = false;
    exiting_ = true;
    shutdown();
    if (callbacks_.exitWindow) callbacks_.exitWindow();
}

void UiSession::tick() {
    if (exiting_ || modalLoopDepth_ > 0) return;
    if (pendingExit_) {
        requestExit();
        return;
    }
    if (!tray_) return;
    tray_->pollStatus();
}

AppSnapshot UiSession::snapshot() const {
    return controller_ ? controller_->snapshot() : AppSnapshot{};
}

bool UiSession::paused() const {
    return controller_ ? controller_->paused() : !settings_.protectionEnabled;
}

bool UiSession::setUiLanguagePreference(const std::string& preference) {
    const std::string normalized = normalizeUiLanguagePreference(preference);
    Settings updated = settings_;
    updated.uiLanguage = normalized;
    if (!saveSettings(directory_, updated)) {
        showModalBox(messageOwner(), tr(StrId::MsgSettingsSaveFailedGeneric).c_str(),
            L"BNet-Patcher", MB_OK | MB_ICONERROR);
        return false;
    }
    settings_ = std::move(updated);
    setActiveUiLanguage(resolveUiLanguage(settings_.uiLanguage));
    return true;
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
    if (!controller_ || exiting_ || modalLoopDepth_ > 0) return;
    const bool pause = !controller_->paused();
    if (pause && showModalBox(messageOwner(), tr(StrId::PromptPauseConfirm).c_str(), L"BNet-Patcher",
        MB_YESNO | MB_ICONWARNING) != IDYES) {
        return;
    }
    settings_.protectionEnabled = !pause;
    if (!saveSettings(directory_, settings_)) {
        showModalBox(messageOwner(), tr(StrId::MsgSettingsSaveFailedPause).c_str(),
            L"BNet-Patcher", MB_OK | MB_ICONERROR);
        return;
    }
    controller_->setPaused(pause);
}

void UiSession::toggleStartup() {
    if (exiting_ || modalLoopDepth_ > 0) return;
    const bool enabled = !settings_.launchAtLogin;
    std::string error;
    if (!applyLaunchAtLogin(enabled, executablePath_, error)) {
        startupError_ = error;
        showModalBox(messageOwner(), tr(StrId::MsgStartupSetFailed).c_str(),
            L"BNet-Patcher", MB_OK | MB_ICONERROR);
        return;
    }
    startupError_.clear();
    settings_.launchAtLogin = enabled;
    if (!saveSettings(directory_, settings_)) {
        applyLaunchAtLogin(!enabled, executablePath_, error);
        settings_.launchAtLogin = !enabled;
        showModalBox(messageOwner(), tr(StrId::MsgStartupSaveRollback).c_str(),
            L"BNet-Patcher", MB_OK | MB_ICONERROR);
    }
}

void UiSession::openSettings() {
    openPath(directory_ / L"settings.json");
}

void UiSession::openLogs() {
    openPath(directory_ / L"logs");
}

void UiSession::requestAccountSwitch(const std::string& accountId) {
    if (controller_ && !exiting_) controller_->requestAccountSwitch(accountId);
}

AccountOpResult UiSession::captureAccountByLogin(const std::string& loginName, const std::string& alias,
    const std::string& battleTag, std::uint64_t accountLo) {
    if (!controller_ || exiting_) {
        return makeAccountOpResult(false, "controller_unavailable", StrId::AccountMsgControllerUnavailable);
    }
    return controller_->captureAccountByLogin(loginName, alias, battleTag, accountLo);
}

AccountOpResult UiSession::deleteAccountSnapshot(const std::string& accountId) {
    if (!controller_ || exiting_ || modalLoopDepth_ > 0) {
        return makeAccountOpResult(false, "controller_unavailable", StrId::AccountMsgControllerUnavailableOrBusy);
    }
    return controller_->deleteAccountSnapshot(accountId);
}

BattleTagSuggestion UiSession::suggestBattleTag(const std::string& loginName) {
    if (!controller_) return {};
    return controller_->suggestBattleTag(loginName);
}

std::vector<TrayAccountItem> UiSession::accountMenuItems() {
    std::vector<TrayAccountItem> items;
    if (!controller_) return items;
    for (const auto& account : controller_->snapshot().accounts.accounts) {
        TrayAccountItem item;
        item.accountId = account.id;
        item.label = bnp::accountDisplayLabel(account);
        if (account.isPrimary) item.label += bnp::trUtf8(StrId::AccountCurrentSuffix);
        item.canSwitch = account.hasSnapshot;
        items.push_back(std::move(item));
    }
    return items;
}

void UiSession::switchAccountFromTray(const std::string& accountId) {
    if (!controller_ || exiting_ || modalLoopDepth_ > 0) return;
    std::string label;
    bool canSwitch = false;
    for (const auto& account : controller_->snapshot().accounts.accounts) {
        if (account.id != accountId) continue;
        label = bnp::accountDisplayLabel(account);
        canSwitch = account.hasSnapshot;
        break;
    }
    const std::wstring title = tr(StrId::TitleSwitchAccount);
    if (!canSwitch) {
        showModalBox(messageOwner(), tr(StrId::MsgNoAccountCredential).c_str(),
            title.c_str(), MB_OK | MB_ICONINFORMATION);
        return;
    }
    const std::wstring prompt = trFormat(StrId::PromptSwitchAccount, {widen(label)});
    if (showModalBox(messageOwner(), prompt.c_str(), title.c_str(),
        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    if (controller_->requestAccountSwitch(accountId)) showStatus();
}

void UiSession::capturePrimaryFromTray() {
    if (!controller_ || exiting_ || modalLoopDepth_ > 0) return;
    const auto accountsState = controller_->snapshot().accounts;
    const std::string primaryLogin = accountsState.primaryLogin;
    const std::wstring title = tr(StrId::TitleCaptureAccount);
    if (primaryLogin.empty()) {
        showModalBox(messageOwner(), tr(StrId::MsgNoPrimaryLogin).c_str(),
            title.c_str(), MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring prompt = trFormat(StrId::PromptCaptureConfirm, {widen(primaryLogin)});
    if (!accountsState.primaryBattleTag.empty()) {
        prompt += trFormat(StrId::PromptCaptureTagLine, {widen(accountsState.primaryBattleTag)});
    }
    prompt += tr(StrId::PromptCaptureConfirmFooter);
    if (showModalBox(messageOwner(), prompt.c_str(), title.c_str(),
        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    const auto result = controller_->capturePrimaryAccount();
    const std::wstring text = result.messageId == StrId::None
        ? widen(result.message)
        : formatAccountMessage(result.messageId, result.messageArg0, result.messageArg1);
    showModalBox(messageOwner(), text.c_str(), title.c_str(),
        result.ok ? (MB_OK | MB_ICONINFORMATION) : (MB_OK | MB_ICONWARNING));
}

void UiSession::openPath(const std::filesystem::path& path) {
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(
        messageOwner(), L"open", path.wstring().c_str(), nullptr,
        directory_.wstring().c_str(), SW_SHOWNORMAL));
    if (result <= 32 && modalLoopDepth_ == 0) {
        showModalBox(messageOwner(), tr(StrId::MsgOpenPathFailed).c_str(),
            L"BNet-Patcher", MB_OK | MB_ICONERROR);
    }
}

} // namespace bnp
