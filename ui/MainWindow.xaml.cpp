#include "pch.h"
#include "MainWindow.xaml.h"

#include "host_context.hpp"
#include "status_text.hpp"
#include "utility.hpp"

#include <microsoft.ui.xaml.window.h>
#include <CommCtrl.h>

#include <algorithm>
#include <sstream>

namespace winrt::BNetPatcher::implementation
{
    namespace
    {
        constexpr UINT_PTR SUBCLASS_ID = 0x42504E55; // 'BPN U'
        constexpr int MIN_WIDTH_DIP = 720;
        constexpr int MIN_HEIGHT_DIP = 480;
        constexpr int DEFAULT_WIDTH_DIP = 1040;
        constexpr int DEFAULT_HEIGHT_DIP = 680;

        using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
        using winrt::Microsoft::UI::Xaml::Controls::ColumnDefinition;
        using winrt::Microsoft::UI::Xaml::Controls::Grid;
        using winrt::Microsoft::UI::Xaml::Controls::TextBlock;
        using winrt::Microsoft::UI::Xaml::GridLength;
        using winrt::Microsoft::UI::Xaml::GridUnitType;
        using winrt::Microsoft::UI::Xaml::Media::SolidColorBrush;
        using winrt::Windows::Foundation::TimeSpan;
        using winrt::Windows::UI::Color;

        HWND windowHandle(winrt::Microsoft::UI::Xaml::Window const& window)
        {
            HWND handle = nullptr;
            winrt::com_ptr<IWindowNative> nativeWindow;
            const auto result = window.as(__uuidof(IWindowNative), nativeWindow.put_void());
            if (SUCCEEDED(static_cast<HRESULT>(result.value)) && nativeWindow)
            {
                nativeWindow->get_WindowHandle(&handle);
            }
            return handle;
        }

        void setStarColumns(Grid const& grid)
        {
            const double weights[]{ 24.0, 11.0, 8.0, 13.0, 19.0, 25.0 };
            auto columns = grid.ColumnDefinitions();
            columns.Clear();
            for (double weight : weights)
            {
                ColumnDefinition column;
                GridLength length{};
                length.Value = weight;
                length.GridUnitType = GridUnitType::Star;
                column.Width(length);
                columns.Append(column);
            }
        }

        TextBlock makeCell(std::wstring const& value, int columnIndex, bool header)
        {
            TextBlock text;
            text.Text(winrt::hstring(value));
            text.TextTrimming(winrt::Microsoft::UI::Xaml::TextTrimming::CharacterEllipsis);
            text.VerticalAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Center);
            if (header) text.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            AutomationProperties::SetAutomationId(text, winrt::hstring(L"ProductCell_") + std::to_wstring(columnIndex));
            if (!value.empty()) winrt::Microsoft::UI::Xaml::Controls::ToolTipService::SetToolTip(
                text, winrt::box_value(winrt::hstring(value)));
            return text;
        }
    }

    MainWindow::MainWindow()
    {
        InitializeComponent();
        Title(L"BNet-Patcher 状态");
        syncHeaderWidth();
        ColumnHeaderGrid().SizeChanged([this](auto&&, auto&&) { syncHeaderWidth(); });
        ProductRows().SizeChanged([this](auto&&, auto&&) { syncHeaderWidth(); });
        ProductScroll().SizeChanged([this](auto&&, auto&&) { syncHeaderWidth(); });

        RescanButton().Click([this](auto&&, auto&&) {
            if (session_) session_->requestRescan();
        });
        PauseButton().Click([this](auto&&, auto&&) {
            if (session_) {
                session_->togglePause();
                renderSnapshot();
            }
        });
        LogsButton().Click([this](auto&&, auto&&) {
            if (session_) session_->openLogs();
        });
        StartupButton().Click([this](auto&&, auto&&) {
            if (session_) {
                session_->toggleStartup();
                renderSnapshot();
            }
        });

        Activated([this](auto&&, auto&&) {
            if (!hostInitialized_) {
                hostInitialized_ = true;
                initializeHostWindow();
            }
        });
    }

    MainWindow::~MainWindow()
    {
        if (timer_)
        {
            timer_.Stop();
            timer_ = nullptr;
        }
        session_.reset();
        if (subclassAttached_ && hwnd_ && IsWindow(hwnd_))
        {
            RemoveWindowSubclass(hwnd_, &WindowSubclassProc, SUBCLASS_ID);
        }
        subclassAttached_ = false;
        hwnd_ = nullptr;
    }

    void MainWindow::initializeHostWindow()
    {
        winrt::Microsoft::UI::Xaml::Window selfWindow = *this;
        hwnd_ = windowHandle(selfWindow);
        if (!hwnd_)
        {
            MessageBoxW(nullptr, L"无法获取 WinUI 窗口句柄。", L"BNet-Patcher", MB_OK | MB_ICONERROR);
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
            return;
        }

        try { selfWindow.SystemBackdrop(winrt::Microsoft::UI::Xaml::Media::MicaBackdrop()); }
        catch (...) {}

        const UINT dpi = std::max(96U, GetDpiForWindow(hwnd_));
        appWindow_ = selfWindow.AppWindow();
        appWindow_.Resize(winrt::Windows::Graphics::SizeInt32{
            MulDiv(DEFAULT_WIDTH_DIP, static_cast<int>(dpi), 96),
            MulDiv(DEFAULT_HEIGHT_DIP, static_cast<int>(dpi), 96) });

        if (SetWindowSubclass(hwnd_, &WindowSubclassProc, SUBCLASS_ID, reinterpret_cast<DWORD_PTR>(this)))
        {
            subclassAttached_ = true;
        }

        bnp::UiSessionCallbacks callbacks;
        callbacks.showWindow = [this] { showWindowNow(); };
        callbacks.exitWindow = [this] {
            allowClose_ = true;
            if (timer_)
            {
                timer_.Stop();
            }
            try { Close(); } catch (...) {}
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
            PostQuitMessage(0);
        };

        const auto& context = bnp::getHostLaunchContext();
        session_ = std::make_unique<bnp::UiSession>(
            context.instance, context.directory, context.executablePath, context.settings, std::move(callbacks));
        session_->setOwnerWindow(hwnd_);
        std::string error;
        if (!session_->start(error))
        {
            MessageBoxW(hwnd_, bnp::widen("托盘初始化失败：" + error).c_str(), L"BNet-Patcher", MB_OK | MB_ICONERROR);
            session_.reset();
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
            PostQuitMessage(0);
            return;
        }

        renderSnapshot();

        timer_ = winrt::Microsoft::UI::Xaml::DispatcherTimer();
        timer_.Interval(TimeSpan{ 5'000'000 }); // 500 ms on the UI thread
        timer_.Tick([this](auto&&, auto&&) {
            if (session_ && !session_->exiting())
            {
                session_->tick();
                if (hwnd_ && IsWindowVisible(hwnd_))
                {
                    renderSnapshot();
                }
            }
        });
        timer_.Start();

        // Start minimized to the tray like the development build; single click opens or focuses it.
        appWindow_.Hide();
        ShowWindow(hwnd_, SW_HIDE);
    }

    LRESULT CALLBACK MainWindow::WindowSubclassProc(HWND window, UINT message,
        WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR referenceData)
    {
        auto* self = reinterpret_cast<MainWindow*>(referenceData);
        if (message == WM_CLOSE && self && !self->allowClose_)
        {
            ShowWindow(window, SW_HIDE);
            return 0;
        }
        if (message == WM_GETMINMAXINFO && self)
        {
            LRESULT result = DefSubclassProc(window, message, wParam, lParam);
            auto* limits = reinterpret_cast<MINMAXINFO*>(lParam);
            const UINT dpi = std::max(96U, GetDpiForWindow(window));
            limits->ptMinTrackSize.x = MulDiv(MIN_WIDTH_DIP, static_cast<int>(dpi), 96);
            limits->ptMinTrackSize.y = MulDiv(MIN_HEIGHT_DIP, static_cast<int>(dpi), 96);
            return result;
        }
        if (message == WM_NCDESTROY && self)
        {
            self->subclassAttached_ = false;
            self->hwnd_ = nullptr;
            RemoveWindowSubclass(window, &WindowSubclassProc, subclassId);
        }
        return DefSubclassProc(window, message, wParam, lParam);
    }

    void MainWindow::showWindowNow()
    {
        if (!hwnd_) return;
        renderSnapshot();
        if (appWindow_) appWindow_.Show();
        ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd_);
    }

    void MainWindow::syncHeaderWidth()
    {
        if (ProductRows() && ColumnHeaderGrid())
        {
            const double width = ProductRows().ActualWidth();
            if (width > 0) ColumnHeaderGrid().Width(width);
        }
    }

    void MainWindow::renderSnapshot()
    {
        if (!session_) return;
        const auto snap = session_->snapshot();

        std::wostringstream sig;
        sig << bnp::widen(snap.agentStatus) << L'|' << bnp::widen(snap.agentVersion) << L'|' << static_cast<int>(snap.overall)
            << L'|' << bnp::widen(snap.lastRefresh) << L'|' << bnp::widen(snap.error) << L'|' << snap.paused
            << L'|' << snap.agentPid << L'|' << session_->launchAtLogin() << L'|' << bnp::widen(session_->startupError());
        for (const auto& item : snap.products)
        {
            sig << L'#' << bnp::widen(item.product.uid) << L',' << bnp::widen(item.product.version)
                << L',' << bnp::widen(item.status) << L',' << bnp::widen(item.error)
                << L',' << static_cast<int>(item.product.kind) << L',' << static_cast<int>(item.product.region);
        }
        const auto signature = sig.str();
        if (signature == lastRenderSignature_) return;
        lastRenderSignature_ = signature;

        using winrt::Microsoft::UI::Xaml::Controls::InfoBarSeverity;
        std::wstring overallTitle;
        std::wstring overallMessage;
        switch (snap.overall)
        {
        case bnp::OverallStatus::Green:
            overallTitle = L"保护正常";
            OverallInfoBar().Severity(InfoBarSeverity::Success);
            break;
        case bnp::OverallStatus::Yellow:
            overallTitle = L"等待或警告";
            OverallInfoBar().Severity(InfoBarSeverity::Warning);
            break;
        case bnp::OverallStatus::Red:
            overallTitle = L"未保护或错误";
            OverallInfoBar().Severity(InfoBarSeverity::Error);
            break;
        case bnp::OverallStatus::Gray:
            overallTitle = L"保护已暂停";
            OverallInfoBar().Severity(InfoBarSeverity::Informational);
            break;
        }

        std::wstring agentLine = L"Agent：" + bnp::agentStatusLabel(snap.agentStatus);
        if (!snap.agentVersion.empty()) agentLine += L"（" + bnp::widen(snap.agentVersion) + L"）";
        overallMessage = overallTitle + L" · " + agentLine;
        if (!snap.error.empty() && snap.error != "protection_paused_warning")
        {
            std::wstring shortError = bnp::widen(snap.error).substr(0, 120);
            overallMessage += L" · " + shortError;
        }
        OverallSummaryText().Text(bnp::overallStatusLabel(snap.overall));
        OverallInfoBar().Title(overallTitle);
        OverallInfoBar().Message(overallMessage);
        AgentStatusText().Text(agentLine);
        LastRefreshText().Text(L"最近成功配置刷新：" + (snap.lastRefresh.empty() ? L"暂无" : bnp::widen(snap.lastRefresh)));

        std::wstring errorText;
        if (!snap.error.empty() && snap.error != "protection_paused_warning")
        {
            errorText = L"简短错误：" + bnp::widen(snap.error).substr(0, 160);
        }
        if (!session_->startupError().empty())
        {
            if (!errorText.empty()) errorText += L"\n";
            errorText += L"开机启动设置失败，请查看日志或重试。";
        }
        ShortErrorText().Visibility(errorText.empty()
            ? winrt::Microsoft::UI::Xaml::Visibility::Collapsed
            : winrt::Microsoft::UI::Xaml::Visibility::Visible);
        ShortErrorText().Text(errorText);

        PauseButton().Content(winrt::box_value(winrt::hstring(snap.paused ? L"恢复保护" : L"暂停保护")));
        StartupButton().Content(winrt::box_value(winrt::hstring(
            session_->launchAtLogin() ? L"登录启动：开启" : L"登录启动：关闭")));
        FooterNoteText().Text(snap.paused
            ? L"保护已暂停：后续战网更新可能重新应用官方语言限制。可通过右键托盘菜单或上方按钮恢复。"
            : L"语言安装、移除及文本/语音选择由战网管理。全球版和 PTR/Beta 不会被修改。");

        auto rows = ProductRows().Children();
        rows.Clear();
        int rowIndex = 0;
        for (const auto& item : snap.products)
        {
            Grid row;
            row.ColumnSpacing(8);
            row.MinHeight(34);
            row.HorizontalAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch);
            setStarColumns(row);

            AutomationProperties::SetAutomationId(row, winrt::hstring(L"ProductRow_") + bnp::widen(item.product.uid));
            AutomationProperties::SetName(row, bnp::widen(bnp::productDisplayName(item.product.kind, item.product.product)));

            const std::wstring values[]{
                bnp::widen(bnp::productDisplayName(item.product.kind, item.product.product)),
                bnp::widen(bnp::productKindName(item.product.kind)),
                bnp::widen(bnp::regionName(item.product.region)),
                bnp::widen(item.product.version),
                bnp::productStatusLabel(item.status),
                bnp::widen(item.error).substr(0, 120),
            };

            for (int column = 0; column < 6; ++column)
            {
                TextBlock cell = makeCell(values[column], column, false);
                if (column == 0) cell.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
                if (column == 4)
                {
                    Color color{ 255, 110, 110, 110 };
                    if (item.status == "protected") color = Color{ 255, 36, 140, 74 };
                    else if (item.status == "error" || item.status == "unprotected") color = Color{ 255, 196, 52, 45 };
                    else if (item.status == "pending_agent" || item.status == "waiting") color = Color{ 255, 176, 118, 18 };
                    SolidColorBrush brush;
                    brush.Color(color);
                    cell.Foreground(brush);
                }
                Grid::SetColumn(cell, column);
                row.Children().Append(cell);
            }
            rows.Append(row);
            ++rowIndex;
        }
        AutomationProperties::SetName(ProductRows(), std::to_wstring(rowIndex) + L" 个产品");
        syncHeaderWidth();
    }
}
