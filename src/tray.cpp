#include "tray.hpp"

#include "i18n.hpp"
#include "status_text.hpp"
#include "utility.hpp"

#include <Shellapi.h>

#include <algorithm>
#include <cmath>

namespace bnp {
namespace {

constexpr wchar_t TRAY_CLASS[] = L"BNet-Patcher.MessageWindow";
constexpr wchar_t TRAY_TITLE[] = L"BNet-Patcher";

HICON createStatusIcon(OverallStatus status) {
    COLORREF color = RGB(128, 128, 128);
    if (status == OverallStatus::Green) color = RGB(42, 167, 83);
    if (status == OverallStatus::Yellow) color = RGB(230, 174, 35);
    if (status == OverallStatus::Red) color = RGB(211, 65, 55);
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof(header);
    header.bV5Width = 32;
    header.bV5Height = -32;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00ff0000;
    header.bV5GreenMask = 0x0000ff00;
    header.bV5BlueMask = 0x000000ff;
    header.bV5AlphaMask = 0xff000000;
    void* pixels = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP bitmap = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&header), DIB_RGB_COLORS, &pixels, nullptr, 0);
    HBITMAP mask = CreateBitmap(32, 32, 1, 1, nullptr);
    ReleaseDC(nullptr, dc);
    if (!bitmap || !mask || !pixels) {
        if (bitmap) DeleteObject(bitmap);
        if (mask) DeleteObject(mask);
        return nullptr;
    }
    auto* target = static_cast<std::uint32_t*>(pixels);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            const double dx = x + 0.5 - 16.0;
            const double dy = y + 0.5 - 16.0;
            const double distance = std::sqrt(dx * dx + dy * dy);
            if (distance > 15.0) {
                target[y * 32 + x] = 0;
                continue;
            }
            const auto alpha = static_cast<std::uint32_t>(std::clamp((15.0 - distance) * 255.0, 0.0, 255.0));
            const auto r = GetRValue(color), g = GetGValue(color), b = GetBValue(color);
            const auto component = [alpha](BYTE value) {
                return (static_cast<std::uint32_t>(value) * alpha) / 255U;
            };
            target[y * 32 + x] = (alpha << 24U) | (component(r) << 16U) | (component(g) << 8U) | component(b);
        }
    }
    ICONINFO info{};
    info.fIcon = TRUE;
    info.hbmColor = bitmap;
    info.hbmMask = mask;
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(bitmap);
    DeleteObject(mask);
    return icon;
}

} // namespace

TrayApp::TrayApp(HINSTANCE instance, std::filesystem::path executablePath, TrayCallbacks callbacks)
    : instance_(instance), executablePath_(std::move(executablePath)),
      directory_(executablePath_.parent_path()), callbacks_(std::move(callbacks)),
      taskbarCreatedMessage_(RegisterWindowMessageW(L"TaskbarCreated")) {}

TrayApp::~TrayApp() { shutdown(); }

bool TrayApp::initialize(std::string& error) {
    WNDCLASSEXW trayClass{sizeof(trayClass)};
    trayClass.lpfnWndProc = trayWindowProc;
    trayClass.hInstance = instance_;
    trayClass.lpszClassName = TRAY_CLASS;
    if (!RegisterClassExW(&trayClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "tray_window_class_failed";
        return false;
    }
    // Hidden top-level window (not HWND_MESSAGE): WinUI's message pump dispatches posted
    // Shell_NotifyIcon and WM_COMMAND messages for regular thread-owned windows.
    trayWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW, TRAY_CLASS, TRAY_TITLE, 0, 0, 0, 0, 0,
        nullptr, nullptr, instance_, this);
    if (!trayWindow_) {
        error = "tray_window_create_failed";
        return false;
    }
    if (!createTrayIcon(error)) {
        shutdown();
        return false;
    }
    iconInitialized_ = true;
    iconStatus_ = OverallStatus::Yellow;
    pollStatus();
    return true;
}

void TrayApp::shutdown() {
    if (shutdownDone_) return;
    shutdownDone_ = true;
    if (trayAdded_ && trayWindow_) {
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = trayWindow_;
        data.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &data);
    }
    trayAdded_ = false;
    for (const auto icon : icons_) {
        if (icon) DestroyIcon(icon);
    }
    icons_.clear();
    if (trayWindow_ && IsWindow(trayWindow_)) {
        SetWindowLongPtrW(trayWindow_, GWLP_USERDATA, 0);
        DestroyWindow(trayWindow_);
    }
    trayWindow_ = nullptr;
    UnregisterClassW(TRAY_CLASS, instance_);
}

LRESULT CALLBACK TrayApp::trayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<TrayApp*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->trayWindow_ = window;
    }
    return self ? self->handleMessage(message, wParam, lParam)
                : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT TrayApp::handleMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreatedMessage_ && message == taskbarCreatedMessage_) {
        if (!shutdownDone_ && trayWindow_) {
            NOTIFYICONDATAW data{sizeof(data)};
            data.hWnd = trayWindow_;
            data.uID = 1;
            data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
            data.uCallbackMessage = WM_TRAY_CALLBACK;
            data.hIcon = icons_.empty() ? LoadIcon(nullptr, IDI_APPLICATION) : icons_[static_cast<int>(iconStatus_)];
            wcscpy_s(data.szTip, L"BNet-Patcher");
            if (Shell_NotifyIconW(NIM_ADD, &data)) {
                data.uVersion = NOTIFYICON_VERSION_4;
                Shell_NotifyIconW(NIM_SETVERSION, &data);
                trayAdded_ = true;
                iconInitialized_ = false;
                pollStatus();
            }
        }
        return 0;
    }
    if (message == WM_TRAY_CALLBACK) {
        const auto event = LOWORD(lParam);
        if (event == WM_LBUTTONUP) {
            if (callbacks_.showStatus) callbacks_.showStatus();
        } else if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
            showMenu();
        }
        return 0;
    }
    switch (message) {
    case WM_SHOW_STATUS_MESSAGE:
        if (callbacks_.showStatus) callbacks_.showStatus();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_TRAY_OPEN: if (callbacks_.showStatus) callbacks_.showStatus(); break;
        case ID_TRAY_SETTINGS: if (callbacks_.openSettings) callbacks_.openSettings(); break;
        case ID_TRAY_LOGS: if (callbacks_.openLogs) callbacks_.openLogs(); break;
        case ID_TRAY_RESCAN: if (callbacks_.rescan) callbacks_.rescan(); break;
        case ID_TRAY_PAUSE: if (callbacks_.togglePause) callbacks_.togglePause(); break;
        case ID_TRAY_STARTUP: if (callbacks_.toggleStartup) callbacks_.toggleStartup(); break;
        case ID_TRAY_ACCOUNT_CAPTURE: if (callbacks_.captureCurrentAccount) callbacks_.captureCurrentAccount(); break;
        case ID_TRAY_LANG_AUTO:
            if (callbacks_.setUiLanguagePreference) callbacks_.setUiLanguagePreference("auto");
            break;
        case ID_TRAY_LANG_ZHCN:
            if (callbacks_.setUiLanguagePreference) callbacks_.setUiLanguagePreference("zh-CN");
            break;
        case ID_TRAY_LANG_ENUS:
            if (callbacks_.setUiLanguagePreference) callbacks_.setUiLanguagePreference("en-US");
            break;
        case ID_TRAY_EXIT: if (callbacks_.exitApplication) callbacks_.exitApplication(); break;
        default: {
            const UINT commandId = LOWORD(wParam);
            if (commandId >= ID_TRAY_ACCOUNT_SWITCH_BASE) {
                const auto index = static_cast<std::size_t>(commandId - ID_TRAY_ACCOUNT_SWITCH_BASE);
                if (index < menuAccountIds_.size() && callbacks_.switchAccount) {
                    callbacks_.switchAccount(menuAccountIds_[index]);
                }
            }
            break;
        }
        }
        return 0;
    case WM_CLOSE:
        return 0;
    case WM_DESTROY:
        trayWindow_ = nullptr;
        return 0;
    default:
        return DefWindowProcW(trayWindow_, message, wParam, lParam);
    }
}

bool TrayApp::createTrayIcon(std::string& error) {
    icons_.resize(4);
    for (int i = 0; i < 4; ++i) {
        icons_[i] = createStatusIcon(static_cast<OverallStatus>(i));
        if (!icons_[i]) {
            error = "tray_icon_create_failed";
            return false;
        }
    }
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = trayWindow_;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = WM_TRAY_CALLBACK;
    data.hIcon = icons_[static_cast<int>(OverallStatus::Yellow)];
    const auto startingTip = tr(StrId::TrayStartingTip);
    wcsncpy_s(data.szTip, startingTip.c_str(), _TRUNCATE);
    lastTip_ = startingTip;
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
    if (!trayAdded_) {
        error = "tray_icon_add_failed";
        return false;
    }
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
    return true;
}

void TrayApp::setOverallIcon(OverallStatus status) {
    if (!trayAdded_ || !trayWindow_) return;
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = trayWindow_;
    data.uID = 1;
    data.uFlags = NIF_ICON | NIF_TIP;
    data.hIcon = icons_[static_cast<int>(status)];
    const auto text = L"BNet-Patcher - " + overallStatusLabel(status);
    wcsncpy_s(data.szTip, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
    iconStatus_ = status;
    lastTip_ = text;
    iconInitialized_ = true;
}

void TrayApp::pollStatus() {
    if (!trayAdded_ || !callbacks_.overallStatus) return;
    const auto status = callbacks_.overallStatus();
    const auto tip = L"BNet-Patcher - " + overallStatusLabel(status);
    if (!iconInitialized_ || status != iconStatus_ || tip != lastTip_) {
        setOverallIcon(status);
    }
}

void TrayApp::showMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const bool paused = callbacks_.paused && callbacks_.paused();
    const bool startup = callbacks_.launchAtLogin && callbacks_.launchAtLogin();
    AppendMenuW(menu, MF_STRING | MF_DEFAULT, ID_TRAY_OPEN, tr(StrId::TrayOpenWindow).c_str());
    AppendMenuW(menu, MF_STRING, ID_TRAY_SETTINGS, tr(StrId::TrayOpenSettings).c_str());
    AppendMenuW(menu, MF_STRING, ID_TRAY_LOGS, tr(StrId::ButtonOpenLogs).c_str());
    AppendMenuW(menu, MF_STRING, ID_TRAY_RESCAN, tr(StrId::ButtonRescan).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    menuAccountIds_.clear();
    const bool accountBusyNow = callbacks_.accountBusy && callbacks_.accountBusy();
    if (HMENU accountMenu = CreatePopupMenu()) {
        const auto items = callbacks_.accountItems
            ? callbacks_.accountItems() : std::vector<TrayAccountItem>{};
        for (const auto& item : items) {
            if (menuAccountIds_.size() >= MAX_TRAY_ACCOUNT_ITEMS) break;
            const UINT commandId = ID_TRAY_ACCOUNT_SWITCH_BASE + static_cast<UINT>(menuAccountIds_.size());
            menuAccountIds_.push_back(item.accountId);
            const UINT flags = MF_STRING | ((accountBusyNow || !item.canSwitch) ? MF_GRAYED : 0);
            AppendMenuW(accountMenu, flags, commandId, widen(item.label).c_str());
        }
        if (menuAccountIds_.empty()) {
            AppendMenuW(accountMenu, MF_GRAYED, 0, tr(StrId::TrayAccountEmpty).c_str());
        }
        AppendMenuW(accountMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(accountMenu, MF_STRING | (accountBusyNow ? MF_GRAYED : 0),
            ID_TRAY_ACCOUNT_CAPTURE, tr(StrId::TrayCaptureCurrent).c_str());
        if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(accountMenu), tr(StrId::TrayAccountMenu).c_str())) {
            DestroyMenu(accountMenu);
        }
    }

    if (HMENU langMenu = CreatePopupMenu()) {
        const std::string pref = callbacks_.uiLanguagePreference ? callbacks_.uiLanguagePreference() : "auto";
        const auto itemFlag = [](bool checked) -> UINT { return MF_STRING | (checked ? MF_CHECKED : 0); };
        AppendMenuW(langMenu, itemFlag(pref == "auto"), ID_TRAY_LANG_AUTO, tr(StrId::LanguageAutoLabel).c_str());
        AppendMenuW(langMenu, itemFlag(pref == "zh-CN"), ID_TRAY_LANG_ZHCN, L"简体中文");
        AppendMenuW(langMenu, itemFlag(pref == "en-US"), ID_TRAY_LANG_ENUS, L"English");
        if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(langMenu), tr(StrId::TrayLanguageMenu).c_str())) {
            DestroyMenu(langMenu);
        }
    }

    AppendMenuW(menu, MF_STRING, ID_TRAY_PAUSE,
        paused ? tr(StrId::ButtonResume).c_str() : tr(StrId::ButtonPause).c_str());
    AppendMenuW(menu, MF_STRING | (startup ? MF_CHECKED : 0), ID_TRAY_STARTUP, tr(StrId::TrayStartup).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, tr(StrId::TrayExit).c_str());
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(trayWindow_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, trayWindow_, nullptr);
    PostMessageW(trayWindow_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

} // namespace bnp
