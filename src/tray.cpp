#include "tray.hpp"

#include "logger.hpp"
#include "startup.hpp"
#include "utility.hpp"

#include <CommCtrl.h>
#include <Shellapi.h>

#include <algorithm>
#include <cmath>
#include <map>

namespace bnp {
namespace {

constexpr UINT WM_TRAY_CALLBACK = WM_APP + 1;
constexpr UINT WM_SHOW_STATUS = WM_APP + 2;
constexpr UINT TIMER_STATUS = 1;
constexpr UINT ID_OPEN = 1001;
constexpr UINT ID_SETTINGS = 1002;
constexpr UINT ID_LOGS = 1003;
constexpr UINT ID_RESCAN = 1004;
constexpr UINT ID_PAUSE = 1005;
constexpr UINT ID_STARTUP = 1006;
constexpr UINT ID_EXIT = 1007;
constexpr wchar_t TRAY_CLASS[] = L"BNet-Patcher.MessageWindow";
constexpr wchar_t STATUS_CLASS[] = L"BNet-Patcher.StatusWindow";

std::wstring agentStatusText(const AppSnapshot& snapshot) {
    const std::map<std::string, std::wstring> labels{
        {"not_running", L"未运行"}, {"attaching", L"正在接管"}, {"attached", L"已接管"},
        {"unsupported", L"不受支持"}, {"error", L"错误"}, {"paused", L"已暂停"},
        {"not_required", L"无需处理"},
    };
    const auto it = labels.find(snapshot.agentStatus);
    std::wstring result = L"Agent：" + (it == labels.end() ? L"未知" : it->second);
    if (!snapshot.agentVersion.empty()) result += L"（" + widen(snapshot.agentVersion) + L"）";
    return result;
}

std::wstring productStatusText(std::string_view status) {
    const std::map<std::string_view, std::wstring> labels{
        {"skipped_global", L"全球版，跳过"}, {"read_only", L"PTR/Beta，只读"},
        {"skipped_unknown", L"身份未确认，跳过"}, {"error", L"错误"},
        {"protected", L"已保护"}, {"waiting", L"已接管，等待产品状态读取"},
        {"pending_agent", L"等待 Agent"}, {"unprotected", L"未保护"},
        {"paused", L"保护已暂停"},
    };
    const auto it = labels.find(status);
    return it == labels.end() ? L"未知" : it->second;
}

std::wstring overallText(OverallStatus status) {
    switch (status) {
    case OverallStatus::Green: return L"正常";
    case OverallStatus::Yellow: return L"等待或警告";
    case OverallStatus::Red: return L"未保护或错误";
    case OverallStatus::Gray: return L"保护已暂停";
    }
    return L"未知";
}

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
            const auto component = [alpha](BYTE value) { return (static_cast<std::uint32_t>(value) * alpha) / 255U; };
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

TrayApp::TrayApp(HINSTANCE instance, std::filesystem::path executablePath, Settings settings)
    : instance_(instance), executablePath_(std::move(executablePath)),
      directory_(executablePath_.parent_path()), settings_(std::move(settings)) {}

TrayApp::~TrayApp() {
    if (controller_) controller_->stop();
    if (trayAdded_) {
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = trayWindow_;
        data.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &data);
    }
    for (const auto icon : icons_) if (icon) DestroyIcon(icon);
    if (font_) DeleteObject(font_);
    if (statusWindow_) DestroyWindow(statusWindow_);
    if (trayWindow_) DestroyWindow(trayWindow_);
    UnregisterClassW(STATUS_CLASS, instance_);
    UnregisterClassW(TRAY_CLASS, instance_);
}

bool TrayApp::initialize(std::string& error) {
    WNDCLASSEXW trayClass{sizeof(trayClass)};
    trayClass.lpfnWndProc = trayWindowProc;
    trayClass.hInstance = instance_;
    trayClass.lpszClassName = TRAY_CLASS;
    if (!RegisterClassExW(&trayClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "tray_window_class_failed";
        return false;
    }
    WNDCLASSEXW statusClass{sizeof(statusClass)};
    statusClass.lpfnWndProc = statusWindowProc;
    statusClass.hInstance = instance_;
    statusClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    statusClass.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    statusClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    statusClass.lpszClassName = STATUS_CLASS;
    if (!RegisterClassExW(&statusClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "status_window_class_failed";
        return false;
    }
    trayWindow_ = CreateWindowExW(0, TRAY_CLASS, L"BNet-Patcher", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, instance_, this);
    statusWindow_ = CreateWindowExW(WS_EX_CONTROLPARENT, STATUS_CLASS, L"BNet-Patcher 状态",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT, 880, 520,
        nullptr, nullptr, instance_, this);
    if (!trayWindow_ || !statusWindow_) {
        error = "window_create_failed";
        return false;
    }
    if (!createTrayIcon(error)) return false;
    controller_ = std::make_unique<Controller>(directory_, settings_);
    controller_->start();
    SetTimer(trayWindow_, TIMER_STATUS, 1000, nullptr);
    if (settings_.launchAtLogin && !applyLaunchAtLogin(true, executablePath_, startupError_)) {
        settings_.launchAtLogin = false;
        saveSettings(directory_, settings_);
    }
    updateStatus();
    return true;
}

int TrayApp::run() {
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (statusWindow_ && IsDialogMessageW(statusWindow_, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

LRESULT CALLBACK TrayApp::trayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<TrayApp*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->trayWindow_ = window;
    }
    return self ? self->handleTrayMessage(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK TrayApp::statusWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<TrayApp*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->statusWindow_ = window;
    }
    return self ? self->handleStatusMessage(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT TrayApp::handleTrayMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_TRAY_CALLBACK) {
        const auto event = LOWORD(lParam);
        if (event == WM_LBUTTONUP) showStatus();
        if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) showMenu();
        return 0;
    }
    switch (message) {
    case WM_TIMER:
        if (wParam == TIMER_STATUS) updateStatus();
        return 0;
    case WM_SHOW_STATUS:
        showStatus();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_OPEN: showStatus(); break;
        case ID_SETTINGS: openPath(directory_ / L"settings.json"); break;
        case ID_LOGS: openPath(directory_ / L"logs"); break;
        case ID_RESCAN: if (controller_) controller_->requestRescan(); break;
        case ID_PAUSE: togglePause(); break;
        case ID_STARTUP: toggleStartup(); break;
        case ID_EXIT: DestroyWindow(trayWindow_); break;
        default: break;
        }
        return 0;
    case WM_DESTROY:
        KillTimer(trayWindow_, TIMER_STATUS);
        exiting_ = true;
        if (controller_) controller_->stop();
        if (trayAdded_) {
            NOTIFYICONDATAW data{sizeof(data)};
            data.hWnd = trayWindow_;
            data.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &data);
            trayAdded_ = false;
        }
        if (statusWindow_) DestroyWindow(statusWindow_);
        statusWindow_ = nullptr;
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(trayWindow_, message, wParam, lParam);
    }
}

LRESULT TrayApp::handleStatusMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&controls);
        summary_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 18, 15, 820, 78,
            statusWindow_, nullptr, instance_, nullptr);
        productList_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            18, 105, 820, 315, statusWindow_, reinterpret_cast<HMENU>(1), instance_, nullptr);
        note_ = CreateWindowExW(0, L"STATIC", L"语言安装、移除及文本/语音选择由战网管理。全球版和 PTR/Beta 不会被修改。",
            WS_CHILD | WS_VISIBLE, 18, 434, 820, 35, statusWindow_, nullptr, instance_, nullptr);
        ListView_SetExtendedListViewStyle(productList_, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
        const std::pair<const wchar_t*, int> columns[]{{L"产品", 210}, {L"类型", 90}, {L"区域", 65},
            {L"版本", 110}, {L"状态", 160}, {L"简短错误", 165}};
        for (int i = 0; i < 6; ++i) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            column.pszText = const_cast<wchar_t*>(columns[i].first);
            column.cx = columns[i].second;
            column.iSubItem = i;
            ListView_InsertColumn(productList_, i, &column);
        }
        const auto dpi = GetDpiForWindow(statusWindow_);
        font_ = CreateFontW(-MulDiv(16, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        if (font_) {
            SendMessageW(summary_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            SendMessageW(productList_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            SendMessageW(note_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        }
        return 0;
    }
    case WM_SIZE: {
        const auto width = LOWORD(lParam), height = HIWORD(lParam);
        if (summary_) MoveWindow(summary_, 18, 15, static_cast<int>(width) - 36, 78, TRUE);
        if (productList_) MoveWindow(productList_, 18, 105, static_cast<int>(width) - 36,
            std::max(80, static_cast<int>(height) - 175), TRUE);
        if (note_) MoveWindow(note_, 18, static_cast<int>(height) - 54,
            static_cast<int>(width) - 36, 35, TRUE);
        return 0;
    }
    case WM_CLOSE:
        ShowWindow(statusWindow_, SW_HIDE);
        return 0;
    case WM_DESTROY:
        summary_ = nullptr;
        productList_ = nullptr;
        note_ = nullptr;
        statusWindow_ = nullptr;
        return 0;
    default:
        return DefWindowProcW(statusWindow_, message, wParam, lParam);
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
    wcscpy_s(data.szTip, L"BNet-Patcher - 正在启动");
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
    if (!trayAdded_) return;
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = trayWindow_;
    data.uID = 1;
    data.uFlags = NIF_ICON | NIF_TIP;
    data.hIcon = icons_[static_cast<int>(status)];
    const auto text = L"BNet-Patcher - " + overallText(status);
    wcsncpy_s(data.szTip, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
    iconStatus_ = status;
}

void TrayApp::updateStatus() {
    if (!controller_) return;
    const auto snapshot = controller_->snapshot();
    setOverallIcon(snapshot.overall);
    if (!statusWindow_ || !IsWindowVisible(statusWindow_)) return;
    std::wstring text = agentStatusText(snapshot) + L"\r\n总体状态：" + overallText(snapshot.overall);
    text += L"\r\n最近成功配置刷新：" + (snapshot.lastRefresh.empty() ? L"暂无" : widen(snapshot.lastRefresh));
    if (!snapshot.error.empty() && snapshot.error != "protection_paused_warning") {
        text += L"\r\n简短错误：" + widen(snapshot.error).substr(0, 120);
    }
    if (!startupError_.empty()) text += L"\r\n开机启动设置失败，请查看日志或重试。";
    SetWindowTextW(summary_, text.c_str());
    ListView_DeleteAllItems(productList_);
    for (int i = 0; i < static_cast<int>(snapshot.products.size()); ++i) {
        const auto& item = snapshot.products[i];
        const auto name = widen(productDisplayName(item.product.kind, item.product.product));
        LVITEMW row{};
        row.mask = LVIF_TEXT;
        row.iItem = i;
        row.pszText = const_cast<wchar_t*>(name.c_str());
        ListView_InsertItem(productList_, &row);
        const std::wstring values[]{widen(productKindName(item.product.kind)), widen(regionName(item.product.region)),
            widen(item.product.version), productStatusText(item.status), widen(item.error).substr(0, 100)};
        for (int column = 1; column < 6; ++column) {
            ListView_SetItemText(productList_, i, column, const_cast<wchar_t*>(values[column - 1].c_str()));
        }
    }
    SetWindowTextW(note_, snapshot.paused
        ? L"保护已暂停：后续战网更新可能重新应用官方语言限制。右键托盘图标可恢复保护。"
        : L"语言安装、移除及文本/语音选择由战网管理。全球版和 PTR/Beta 不会被修改。");
}

void TrayApp::showStatus() {
    if (!statusWindow_) return;
    updateStatus();
    ShowWindow(statusWindow_, IsIconic(statusWindow_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(statusWindow_);
}

void TrayApp::showMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | MF_DEFAULT, ID_OPEN, L"打开状态窗口");
    AppendMenuW(menu, MF_STRING, ID_SETTINGS, L"打开设置文件");
    AppendMenuW(menu, MF_STRING, ID_LOGS, L"打开日志目录");
    AppendMenuW(menu, MF_STRING, ID_RESCAN, L"重新扫描");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_PAUSE, controller_ && controller_->paused() ? L"恢复保护" : L"暂停保护");
    AppendMenuW(menu, MF_STRING | (settings_.launchAtLogin ? MF_CHECKED : 0), ID_STARTUP, L"登录 Windows 后启动");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"退出");
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(trayWindow_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, trayWindow_, nullptr);
    PostMessageW(trayWindow_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void TrayApp::openPath(const std::filesystem::path& path) {
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(
        trayWindow_, L"open", path.wstring().c_str(), nullptr, directory_.wstring().c_str(), SW_SHOWNORMAL));
    if (result <= 32) MessageBoxW(statusWindow_, L"无法打开请求的文件或目录。", L"BNet-Patcher", MB_OK | MB_ICONERROR);
}

void TrayApp::togglePause() {
    if (!controller_) return;
    const bool pause = !controller_->paused();
    if (pause && MessageBoxW(statusWindow_,
        L"暂停保护后，后续战网更新可能重新应用官方语言限制。\n是否继续？", L"BNet-Patcher",
        MB_YESNO | MB_ICONWARNING) != IDYES) return;
    settings_.protectionEnabled = !pause;
    if (!saveSettings(directory_, settings_)) {
        MessageBoxW(statusWindow_, L"设置文件无法写入，保护状态未更改。", L"BNet-Patcher", MB_OK | MB_ICONERROR);
        return;
    }
    controller_->setPaused(pause);
    updateStatus();
}

void TrayApp::toggleStartup() {
    const bool enabled = !settings_.launchAtLogin;
    std::string error;
    if (!applyLaunchAtLogin(enabled, executablePath_, error)) {
        startupError_ = error;
        MessageBoxW(statusWindow_, L"无法更新登录 Windows 后启动设置。程序不会请求管理员权限。",
            L"BNet-Patcher", MB_OK | MB_ICONERROR);
        return;
    }
    startupError_.clear();
    settings_.launchAtLogin = enabled;
    if (!saveSettings(directory_, settings_)) {
        applyLaunchAtLogin(!enabled, executablePath_, error);
        settings_.launchAtLogin = !enabled;
        MessageBoxW(statusWindow_, L"设置文件无法写入，开机启动设置已回滚。", L"BNet-Patcher", MB_OK | MB_ICONERROR);
    }
}

} // namespace bnp
