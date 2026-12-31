#include "pch.h"
#include "MainWindow.xaml.h"

#include "host_context.hpp"
#include "i18n.hpp"
#include "logger.hpp"
#include "status_text.hpp"
#include "utility.hpp"

#include <microsoft.ui.xaml.window.h>
#include <CommCtrl.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <sstream>

namespace winrt::BNetPatcher::implementation
{
    namespace
    {
        constexpr UINT_PTR SUBCLASS_ID = 0x42504E55; // 'BPN U'
        constexpr int MIN_WIDTH_DIP = 720;
        constexpr int MIN_HEIGHT_DIP = 560;
        constexpr int DEFAULT_WIDTH_DIP = 1040;
        constexpr int DEFAULT_HEIGHT_DIP = 790;
        constexpr double ROW_HORIZONTAL_PADDING = 30.0; // 16 left + 14 right on each row

        using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
        using winrt::Microsoft::UI::Xaml::Controls::Border;
        using winrt::Microsoft::UI::Xaml::Controls::ColumnDefinition;
        using winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem;
        using winrt::Microsoft::UI::Xaml::Controls::ContentDialog;
        using winrt::Microsoft::UI::Xaml::Controls::ContentDialogButton;
        using winrt::Microsoft::UI::Xaml::Controls::Grid;
        using winrt::Microsoft::UI::Xaml::Controls::StackPanel;
        using winrt::Microsoft::UI::Xaml::Controls::TextBox;
        using winrt::Microsoft::UI::Xaml::Controls::TextBlock;
        using winrt::Microsoft::UI::Xaml::Controls::ToolTipService;
        using winrt::Microsoft::UI::Xaml::CornerRadius;
        using winrt::Microsoft::UI::Xaml::ElementTheme;
        using winrt::Microsoft::UI::Xaml::FrameworkElement;
        using winrt::Microsoft::UI::Xaml::GridLength;
        using winrt::Microsoft::UI::Xaml::GridUnitType;
        using winrt::Microsoft::UI::Xaml::HorizontalAlignment;
        using winrt::Microsoft::UI::Xaml::Media::SolidColorBrush;
        using winrt::Microsoft::UI::Xaml::Shapes::Ellipse;
        using winrt::Microsoft::UI::Xaml::TextTrimming;
        using winrt::Microsoft::UI::Xaml::TextWrapping;
        using winrt::Microsoft::UI::Xaml::Thickness;
        using winrt::Microsoft::UI::Xaml::VerticalAlignment;
        using winrt::Microsoft::UI::Xaml::Visibility;
        using winrt::Windows::Foundation::TimeSpan;
        using winrt::Windows::UI::Color;
        using winrt::Windows::UI::Text::FontWeights;

        enum class ToneKind { Green, Amber, Red, Gray, Blue };

        struct StatusTone {
            Color text;
            Color dot;
            Color background;
            Color border;
        };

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

        CornerRadius radius(double value)
        {
            CornerRadius r{};
            r.TopLeft = value;
            r.TopRight = value;
            r.BottomRight = value;
            r.BottomLeft = value;
            return r;
        }

        SolidColorBrush brush(Color color)
        {
            SolidColorBrush b;
            b.Color(color);
            return b;
        }

        void setSolidBrushColor(SolidColorBrush const& b, Color color)
        {
            b.Color(color);
        }

        StatusTone toneFor(ToneKind kind, bool dark)
        {
            switch (kind)
            {
            case ToneKind::Green:
                return dark
                    ? StatusTone{ Color{ 255, 108, 203, 95 }, Color{ 255, 108, 203, 95 }, Color{ 255, 31, 59, 36 }, Color{ 255, 50, 92, 59 } }
                    : StatusTone{ Color{ 255, 16, 124, 16 }, Color{ 255, 16, 124, 16 }, Color{ 255, 223, 246, 221 }, Color{ 255, 188, 227, 181 } };
            case ToneKind::Amber:
                return dark
                    ? StatusTone{ Color{ 255, 242, 198, 97 }, Color{ 255, 242, 198, 97 }, Color{ 255, 60, 47, 20 }, Color{ 255, 100, 80, 36 } }
                    : StatusTone{ Color{ 255, 131, 80, 0 }, Color{ 255, 131, 80, 0 }, Color{ 255, 255, 244, 206 }, Color{ 255, 242, 216, 138 } };
            case ToneKind::Red:
                return dark
                    ? StatusTone{ Color{ 255, 255, 153, 164 }, Color{ 255, 255, 153, 164 }, Color{ 255, 63, 34, 38 }, Color{ 255, 104, 53, 59 } }
                    : StatusTone{ Color{ 255, 196, 43, 28 }, Color{ 255, 196, 43, 28 }, Color{ 255, 253, 231, 233 }, Color{ 255, 245, 196, 200 } };
            case ToneKind::Blue:
                return dark
                    ? StatusTone{ Color{ 255, 108, 194, 255 }, Color{ 255, 108, 194, 255 }, Color{ 255, 23, 50, 74 }, Color{ 255, 43, 84, 120 } }
                    : StatusTone{ Color{ 255, 0, 103, 184 }, Color{ 255, 0, 103, 184 }, Color{ 255, 229, 241, 251 }, Color{ 255, 196, 221, 245 } };
            case ToneKind::Gray:
            default:
                return dark
                    ? StatusTone{ Color{ 255, 200, 198, 196 }, Color{ 255, 200, 198, 196 }, Color{ 255, 46, 46, 46 }, Color{ 255, 70, 70, 70 } }
                    : StatusTone{ Color{ 255, 93, 90, 88 }, Color{ 255, 93, 90, 88 }, Color{ 255, 243, 243, 243 }, Color{ 255, 224, 224, 224 } };
            }
        }

        ToneKind productToneKind(std::string const& status)
        {
            if (status == "protected") return ToneKind::Green;
            if (status == "waiting" || status == "pending_agent" || status == "skipped_unknown") return ToneKind::Amber;
            if (status == "error" || status == "unprotected") return ToneKind::Red;
            return ToneKind::Gray;
        }

        ToneKind agentToneKind(std::string const& status)
        {
            if (status == "attached") return ToneKind::Green;
            if (status == "attaching") return ToneKind::Amber;
            if (status == "error" || status == "unsupported") return ToneKind::Red;
            return ToneKind::Gray;
        }

        std::wstring shortProductStatusLabel(std::string const& status)
        {
            if (status == "skipped_global") return bnp::tr(bnp::StrId::ShortSkippedGlobal);
            if (status == "read_only") return bnp::tr(bnp::StrId::ShortReadOnly);
            if (status == "skipped_unknown") return bnp::tr(bnp::StrId::ShortSkippedUnknown);
            if (status == "error") return bnp::tr(bnp::StrId::LabelError);
            if (status == "protected") return bnp::tr(bnp::StrId::ProductStatusProtected);
            if (status == "waiting") return bnp::tr(bnp::StrId::ShortWaiting);
            if (status == "pending_agent") return bnp::tr(bnp::StrId::ProductStatusPendingAgent);
            if (status == "unprotected") return bnp::tr(bnp::StrId::ProductStatusUnprotected);
            if (status == "paused") return bnp::tr(bnp::StrId::ShortPaused);
            return bnp::productStatusLabel(status);
        }

        void setStarColumns(Grid const& grid)
        {
            const double weights[]{ 26.0, 12.0, 7.0, 12.5, 17.0, 25.5 };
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

        void setTwoColumns(Grid const& grid)
        {
            auto columns = grid.ColumnDefinitions();
            columns.Clear();
            ColumnDefinition autoColumn;
            GridLength autoLength{};
            autoLength.GridUnitType = GridUnitType::Auto;
            autoColumn.Width(autoLength);
            ColumnDefinition starColumn;
            GridLength starLength{};
            starLength.Value = 1.0;
            starLength.GridUnitType = GridUnitType::Star;
            starColumn.Width(starLength);
            columns.Append(autoColumn);
            columns.Append(starColumn);
        }

        void setTooltip(FrameworkElement const& element, std::wstring const& text)
        {
            if (!text.empty()) ToolTipService::SetToolTip(element, winrt::box_value(winrt::hstring(text)));
        }

        TextBlock makeTextCell(std::wstring const& value, std::wstring const& tooltip,
            int columnIndex, double fontSize, bool strong, bool dark)
        {
            TextBlock text;
            text.Text(winrt::hstring(value));
            text.TextTrimming(TextTrimming::CharacterEllipsis);
            text.TextWrapping(TextWrapping::NoWrap);
            text.VerticalAlignment(VerticalAlignment::Center);
            text.FontSize(fontSize);
            if (strong)
            {
                text.FontWeight(FontWeights::SemiBold());
            }
            else
            {
                text.Foreground(brush(dark ? Color{ 200, 255, 255, 255 } : Color{ 158, 0, 0, 0 }));
            }
            AutomationProperties::SetAutomationId(text, winrt::hstring(L"ProductCell_") + std::to_wstring(columnIndex));
            setTooltip(text, tooltip.empty() ? value : tooltip);
            return text;
        }

        FrameworkElement makeRegionCell(bnp::Region region, std::wstring const& regionText, bool dark)
        {
            if (region != bnp::Region::CN)
            {
                return makeTextCell(regionText, regionText, 2, 12.0, false, dark);
            }

            const auto tone = toneFor(ToneKind::Blue, dark);
            Grid host;
            host.VerticalAlignment(VerticalAlignment::Center);
            host.HorizontalAlignment(HorizontalAlignment::Stretch);

            Border chip;
            chip.HorizontalAlignment(HorizontalAlignment::Left);
            chip.VerticalAlignment(VerticalAlignment::Center);
            chip.CornerRadius(radius(4));
            chip.Padding(Thickness{ 7, 1, 7, 1 });
            chip.BorderThickness(Thickness{ 1, 1, 1, 1 });
            chip.Background(brush(tone.background));
            chip.BorderBrush(brush(tone.border));

            TextBlock label;
            label.Text(winrt::hstring(regionText));
            label.FontSize(11);
            label.FontWeight(FontWeights::SemiBold());
            label.Foreground(brush(tone.text));
            label.TextTrimming(TextTrimming::CharacterEllipsis);
            AutomationProperties::SetAutomationId(label, L"ProductCell_2");
            setTooltip(label, bnp::trFormat(bnp::StrId::RegionTooltip, { L"CN" }));

            chip.Child(label);
            host.Children().Append(chip);
            return host;
        }

        FrameworkElement makeStatusCell(bnp::ProductRuntimeStatus const& item, bool dark)
        {
            const auto tone = toneFor(productToneKind(item.status), dark);
            const std::wstring fullStatus = bnp::productStatusLabel(item.status);

            Grid host;
            host.HorizontalAlignment(HorizontalAlignment::Stretch);
            host.VerticalAlignment(VerticalAlignment::Center);

            Border pill;
            pill.HorizontalAlignment(HorizontalAlignment::Left);
            pill.VerticalAlignment(VerticalAlignment::Center);
            pill.CornerRadius(radius(11));
            pill.Padding(Thickness{ 8, 2, 10, 2 });
            pill.BorderThickness(Thickness{ 1, 1, 1, 1 });
            pill.Background(brush(tone.background));
            pill.BorderBrush(brush(tone.border));

            Grid inner;
            inner.ColumnSpacing(6);
            setTwoColumns(inner);

            Ellipse dot;
            dot.Width(6);
            dot.Height(6);
            dot.Fill(brush(tone.dot));
            dot.VerticalAlignment(VerticalAlignment::Center);
            Grid::SetColumn(dot, 0);
            inner.Children().Append(dot);

            TextBlock label;
            label.Text(winrt::hstring(shortProductStatusLabel(item.status)));
            label.FontSize(12);
            label.FontWeight(FontWeights::Medium());
            label.Foreground(brush(tone.text));
            label.TextTrimming(TextTrimming::CharacterEllipsis);
            label.VerticalAlignment(VerticalAlignment::Center);
            AutomationProperties::SetAutomationId(label, L"ProductCell_4");
            AutomationProperties::SetName(label, winrt::hstring(fullStatus));
            Grid::SetColumn(label, 1);
            inner.Children().Append(label);

            pill.Child(inner);
            std::wstring tip = fullStatus;
            if (!item.error.empty()) tip += L"\n" + bnp::localizedErrorDisplay(item.error);
            setTooltip(pill, tip);

            host.SizeChanged([pill](auto&&, auto&& args) {
                const double width = args.NewSize().Width;
                if (width > 0) pill.MaxWidth(width);
            });
            host.Children().Append(pill);
            return host;
        }

        std::wstring accountListLabel(bnp::AccountItemStatus const& item)
        {
            std::wstring text = bnp::widen(bnp::accountDisplayLabel(item));
            if (item.isPrimary) text += bnp::tr(bnp::StrId::AccountCurrentSuffix);
            return text;
        }

        std::wstring accountResultText(bnp::AccountOpResult const& result)
        {
            if (result.messageId == bnp::StrId::None) return bnp::widen(result.message);
            return bnp::formatAccountMessage(result.messageId, result.messageArg0, result.messageArg1);
        }

        std::string trimText(std::string_view value)
        {
            const auto first = value.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos) return {};
            const auto last = value.find_last_not_of(" \t\r\n");
            return std::string(value.substr(first, last - first + 1));
        }

        std::wstring formatLastRefresh(std::string const& raw, std::wstring& tooltip)
        {
            tooltip.clear();
            if (raw.empty()) return bnp::tr(bnp::StrId::LabelNone);

            tooltip = bnp::trFormat(bnp::StrId::LastRefreshTooltipUtc, { bnp::widen(raw) });
            int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
            if (sscanf_s(raw.c_str(), "%d-%d-%dT%d:%d:%dZ",
                &year, &month, &day, &hour, &minute, &second) == 6 &&
                year >= 2000 && year <= 3000 && month >= 1 && month <= 12 &&
                day >= 1 && day <= 31 && hour >= 0 && hour <= 23 &&
                minute >= 0 && minute <= 59 && second >= 0 && second <= 61)
            {
                SYSTEMTIME utc{};
                utc.wYear = static_cast<WORD>(year);
                utc.wMonth = static_cast<WORD>(month);
                utc.wDay = static_cast<WORD>(day);
                utc.wHour = static_cast<WORD>(hour);
                utc.wMinute = static_cast<WORD>(minute);
                utc.wSecond = static_cast<WORD>(second);
                SYSTEMTIME local{};
                if (SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
                {
                    wchar_t buffer[32]{};
                    swprintf_s(buffer, L"%04u-%02u-%02u %02u:%02u:%02u",
                        local.wYear, local.wMonth, local.wDay,
                        local.wHour, local.wMinute, local.wSecond);
                    return buffer;
                }
            }
            return bnp::widen(raw);
        }
    }

    struct MainWindow::CaptureDialogState
    {
        winrt::Microsoft::UI::Xaml::Controls::ContentDialog dialog{ nullptr };
        winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult> op{ nullptr };
    };

    MainWindow::MainWindow()
    {
        InitializeComponent();
        Title(L"BNet-Patcher");
        applyStaticTexts();

        ProductRows().SizeChanged([this](auto&&, auto&&) {
            try { if (!exitingUi_) syncHeaderWidth(); } catch (...) {}
        });
        ProductScroll().SizeChanged([this](auto&&, auto&&) {
            try { if (!exitingUi_) syncHeaderWidth(); } catch (...) {}
        });
        RootGrid().ActualThemeChanged([this](auto&&, auto&&) {
            try {
                if (exitingUi_) return;
                lastRenderSignature_.clear();
                lastAccountListSignature_.clear();
                productStructureSig_.clear();
                renderSnapshotSafe("theme_changed");
            } catch (...) {}
        });

        RescanButton().Click([this](auto&&, auto&&) {
            try { if (session_ && !exitingUi_) session_->requestRescan(); } catch (...) {}
        });
        PauseButton().Click([this](auto&&, auto&&) {
            try {
                if (session_ && !exitingUi_) {
                    session_->togglePause();
                    renderSnapshotSafe("pause_click");
                }
            } catch (...) {}
        });
        LogsButton().Click([this](auto&&, auto&&) {
            try { if (session_ && !exitingUi_) session_->openLogs(); } catch (...) {}
        });
        StartupButton().Click([this](auto&&, auto&&) {
            try {
                if (session_ && !exitingUi_) {
                    session_->toggleStartup();
                    renderSnapshotSafe("startup_click");
                }
            } catch (...) {}
        });
        AccountSwitchButton().Click([this](auto&&, auto&&) {
            try {
                if (!exitingUi_ && (!session_ || session_->modalLoopDepth() == 0)) confirmSwitchSelectedAccount();
            } catch (const winrt::hresult_error& e) { logUiException("switch_click", e.code().value); }
            catch (...) { logUiException("switch_click_unknown", -2); }
        });
        AccountDeleteButton().Click([this](auto&&, auto&&) {
            try {
                if (!exitingUi_ && (!session_ || session_->modalLoopDepth() == 0)) confirmDeleteSelectedAccount();
            } catch (const winrt::hresult_error& e) { logUiException("delete_click", e.code().value); }
            catch (...) { logUiException("delete_click_unknown", -2); }
        });
        AccountCaptureButton().Click([this](auto&&, auto&&) {
            try {
                if (!exitingUi_ && (!session_ || session_->modalLoopDepth() == 0)) showCaptureAccountDialog();
            } catch (const winrt::hresult_error& e) { logUiException("capture_click", e.code().value); }
            catch (...) { logUiException("capture_click_unknown", -2); }
        });
        UiLanguageComboBox().SelectionChanged([this](auto&&, auto&&) {
            try {
                if (updatingUiLanguageCombo_ || !session_ || exitingUi_) return;
                const int index = UiLanguageComboBox().SelectedIndex();
                const std::string pref = index == 1 ? "zh-CN" : (index == 2 ? "en-US" : "auto");
                if (index < 0 || index > 2) return;
                const bool changed = pref != session_->uiLanguagePreference();
                session_->setUiLanguagePreference(pref);
                applyStaticTexts();
                if (changed) {
                    lastRenderSignature_.clear();
                    lastAccountListSignature_.clear();
                    renderSnapshotSafe("ui_language_changed");
                }
            } catch (const winrt::hresult_error& e) { logUiException("ui_language_changed", e.code().value); }
            catch (...) { logUiException("ui_language_changed_unknown", -2); }
        });

        Activated([this](auto&&, auto&&) {
            try {
                if (!hostInitialized_ && !exitingUi_) {
                    hostInitialized_ = true;
                    initializeHostWindow();
                }
            } catch (const winrt::hresult_error& e) { logUiException("activated", e.code().value); }
            catch (...) { logUiException("activated_unknown", -2); }
        });
    }

    MainWindow::~MainWindow()
    {
        exitingUi_ = true;
        if (uiAlive_) *uiAlive_ = false;
        try { if (timer_) timer_.Stop(); } catch (...) {}
        timer_ = nullptr;
        // Never cancel a ContentDialog async operation on an already-closing window. It is hidden beforehand.
        try { captureState_.reset(); } catch (...) {}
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
            const auto msg = bnp::tr(bnp::StrId::MsgNoWindowHandle);
            MessageBoxW(nullptr, msg.c_str(), L"BNet-Patcher", MB_OK | MB_ICONERROR);
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
            return;
        }

        if (const HICON icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1)))
        {
            SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
            SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
            SetClassLongPtrW(hwnd_, GCLP_HICON, reinterpret_cast<LONG_PTR>(icon));
            SetClassLongPtrW(hwnd_, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(icon));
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
        callbacks.showWindow = [this] {
            try { if (!exitingUi_) showWindowNow(); } catch (...) {}
        };
        callbacks.exitWindow = [this] {
            if (exitingUi_) return;
            exitingUi_ = true;
            allowClose_ = true;
            if (uiAlive_) *uiAlive_ = false;
            if (timer_)
            {
                try { timer_.Stop(); } catch (...) {}
                timer_ = nullptr;
            }
            try { closeCaptureDialogSafely(); } catch (...) {}
            // Controller/Tray were already shut down and released by UiSession::shutdown(). UiSession itself
            // is released in ~MainWindow so we never destroy UiSession inside its own member function call.
            // Let XAML complete Window.Close() and Application.Exit() in order. Posting WM_QUIT here used to
            // interrupt XAML's modal/teardown pumps mid-close (observed WinUIEdit/TSF crash).
            try { Close(); } catch (...) {}
            try { winrt::Microsoft::UI::Xaml::Application::Current().Exit(); } catch (...) {}
        };

        const auto& context = bnp::getHostLaunchContext();
        session_ = std::make_unique<bnp::UiSession>(
            context.instance, context.directory, context.executablePath, context.settings, std::move(callbacks));
        session_->setOwnerWindow(hwnd_);
        std::string error;
        if (!session_->start(error))
        {
            const auto msg = bnp::trFormat(bnp::StrId::MsgTrayInitFailed, { bnp::widen(error) });
            MessageBoxW(hwnd_, msg.c_str(), L"BNet-Patcher", MB_OK | MB_ICONERROR);
            session_.reset();
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
            PostQuitMessage(0);
            return;
        }

        applyStaticTexts();
        renderSnapshotSafe("init_render");

        timer_ = winrt::Microsoft::UI::Xaml::DispatcherTimer();
        timer_.Interval(TimeSpan{ 5'000'000 }); // 500 ms on the UI thread
        timer_.Tick([this](auto&&, auto&&) {
            if (!session_ || session_->exiting() || exitingUi_) return;
            try
            {
                // While a Win32 modal MessageBox loop is active on the UI thread, do not pump tray logic or
                // rebuild XAML trees inside the nested message loop.
                if (session_->modalLoopDepth() > 0) return;
                session_->tick();
                if (!session_ || session_->exiting() || exitingUi_) return;
                if (session_->modalLoopDepth() > 0) return;
                bool captureDialogBusy = false;
                if (captureState_ && captureState_->op)
                {
                    try { captureDialogBusy = captureState_->op.Status() == winrt::Windows::Foundation::AsyncStatus::Started; }
                    catch (...) { captureDialogBusy = false; }
                }
                if (!captureDialogBusy) captureState_.reset();
                if (!pendingCaptureError_.empty() && !captureDialogBusy)
                {
                    const std::wstring err = pendingCaptureError_;
                    pendingCaptureError_.clear();
                    const auto title = bnp::tr(bnp::StrId::TitleCaptureAccount);
                    session_->showModalBox(hwnd_, err.c_str(), title.c_str(),
                        MB_OK | MB_ICONWARNING);
                    return;
                }
                if (hwnd_ && IsWindowVisible(hwnd_))
                {
                    renderSnapshotSafe("timer_tick");
                }
            }
            catch (const winrt::hresult_error& e)
            {
                logUiException("timer_tick", e.code().value);
            }
            catch (...)
            {
                logUiException("timer_tick_unknown", -2);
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
            // Close open popups/dialogs cleanly before hiding HWND so XAML never owns an open popup on a
            // hidden window, and keep AppWindow visibility state in sync with Win32 visibility.
            try { self->closeCaptureDialogSafely(); } catch (...) {}
            try { if (self->AccountComboBox()) self->AccountComboBox().IsDropDownOpen(false); } catch (...) {}
            try { if (self->appWindow_) self->appWindow_.Hide(); } catch (...) {}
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
        if (!hwnd_ || exitingUi_) return;
        if (appWindow_) appWindow_.Show();
        ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd_);
        renderSnapshotSafe("show_window");
    }

    void MainWindow::applyStaticTexts()
    {
        using namespace bnp;
        AgentStatusHeader().Text(tr(StrId::HeaderAgentStatus));
        AgentVersionHeader().Text(tr(StrId::HeaderAgentVersion));
        LastRefreshHeader().Text(tr(StrId::HeaderLastRefresh));

        RescanButtonLabel().Text(tr(StrId::ButtonRescan));
        AutomationProperties::SetName(RescanButton(), tr(StrId::ButtonRescan));
        LogsButtonLabel().Text(tr(StrId::ButtonOpenLogs));
        AutomationProperties::SetName(LogsButton(), tr(StrId::ButtonOpenLogs));

        AccountCardTitleText().Text(tr(StrId::AccountCardTitle));
        AutomationProperties::SetName(AccountComboBox(), tr(StrId::AccountSwitchAutomation));
        AutomationProperties::SetName(AccountSwitchButton(), tr(StrId::AccountSwitchAutomation));
        AccountDeleteButtonLabel().Text(tr(StrId::AccountDeleteButton));
        AutomationProperties::SetName(AccountDeleteButton(), tr(StrId::AccountDeleteButton));
        ToolTipService::SetToolTip(AccountDeleteButton(),
            winrt::box_value(winrt::hstring(tr(StrId::AccountDeleteTooltip))));
        AccountCaptureButtonLabel().Text(tr(StrId::AccountCaptureButton));
        AutomationProperties::SetName(AccountCaptureButton(), tr(StrId::AccountCaptureAutomation));

        ProductSectionTitleText().Text(tr(StrId::ProductSectionTitle));
        HeaderProductText().Text(tr(StrId::HeaderProduct));
        HeaderKindText().Text(tr(StrId::HeaderKind));
        HeaderRegionText().Text(tr(StrId::HeaderRegion));
        HeaderVersionText().Text(tr(StrId::HeaderVersion));
        HeaderStatusText().Text(tr(StrId::HeaderStatus));
        HeaderErrorText().Text(tr(StrId::LabelError));
        EmptyProductsText().Text(tr(StrId::EmptyProducts));

        ToolTipService::SetToolTip(UiLanguageComboBox(),
            winrt::box_value(winrt::hstring(tr(StrId::LanguageSelectorAutomation))));
        AutomationProperties::SetName(UiLanguageComboBox(), tr(StrId::LanguageSelectorAutomation));
        syncUiLanguageCombo();
    }

    void MainWindow::syncUiLanguageCombo()
    {
        using namespace bnp;
        const std::string pref = session_ ? session_->uiLanguagePreference() : std::string("auto");
        const int targetIndex = pref == "zh-CN" ? 1 : (pref == "en-US" ? 2 : 0);
        updatingUiLanguageCombo_ = true;
        try
        {
            auto items = UiLanguageComboBox().Items();
            if (items.Size() != 3)
            {
                items.Clear();
                items.Append(winrt::box_value(winrt::hstring(tr(StrId::LanguageAutoLabel))));
                items.Append(winrt::box_value(winrt::hstring(L"简体中文")));
                items.Append(winrt::box_value(winrt::hstring(L"English")));
            }
            else
            {
                items.SetAt(0, winrt::box_value(winrt::hstring(tr(StrId::LanguageAutoLabel))));
            }
            if (UiLanguageComboBox().SelectedIndex() != targetIndex)
            {
                UiLanguageComboBox().SelectedIndex(targetIndex);
            }
        }
        catch (...) { updatingUiLanguageCombo_ = false; throw; }
        updatingUiLanguageCombo_ = false;
    }

    void MainWindow::syncHeaderWidth()
    {
        if (ProductRows() && ColumnHeaderGrid())
        {
            const double width = ProductRows().ActualWidth() - ROW_HORIZONTAL_PADDING;
            if (width > 0) ColumnHeaderGrid().Width(width);
        }
    }

    void MainWindow::logUiException(std::string_view handler, long hresultCode)
    {
        try
        {
            const auto& ctx = bnp::getHostLaunchContext();
            bnp::Logger logger(ctx.directory / L"logs", ctx.settings.logMaximumBytes, ctx.settings.logRetainedFiles);
            char hex[24]{};
            sprintf_s(hex, "0x%08lX", static_cast<unsigned long>(hresultCode));
            logger.log("ui_exception_caught", {{"handler", std::string(handler)}, {"hresult", hex}});
        }
        catch (...) {}
    }

    void MainWindow::renderSnapshotSafe(std::string_view handler)
    {
        if (rendering_ || exitingUi_) return;
        rendering_ = true;
        try
        {
            renderSnapshot();
            rendering_ = false;
        }
        catch (const winrt::hresult_error& e)
        {
            rendering_ = false;
            logUiException(handler, e.code().value);
        }
        catch (...)
        {
            rendering_ = false;
            logUiException(handler, -2);
        }
    }

    void MainWindow::closeCaptureDialogSafely()
    {
        if (captureState_)
        {
            auto st = captureState_;
            captureState_.reset();
            try { if (st->dialog) st->dialog.Hide(); } catch (...) {}
            try { st->op = nullptr; } catch (...) {}
            try { st->dialog = nullptr; } catch (...) {}
        }
    }

    void MainWindow::renderSnapshot()
    {
        if (!session_) return;
        const auto snap = session_->snapshot();
        const bool dark = RootGrid().ActualTheme() == ElementTheme::Dark;

        std::wostringstream sig;
        sig << static_cast<int>(bnp::activeUiLanguage()) << L'|'
            << bnp::widen(snap.agentStatus) << L'|' << bnp::widen(snap.agentVersion) << L'|' << static_cast<int>(snap.overall)
            << L'|' << bnp::widen(snap.lastRefresh) << L'|' << bnp::widen(snap.error) << L'|' << snap.paused
            << L'|' << snap.agentPid << L'|' << session_->launchAtLogin() << L'|' << bnp::widen(session_->startupError());
        for (const auto& item : snap.products)
        {
            sig << L'#' << bnp::widen(item.product.uid) << L',' << bnp::widen(item.product.version)
                << L',' << bnp::widen(item.status) << L',' << bnp::widen(item.error)
                << L',' << static_cast<int>(item.product.kind) << L',' << static_cast<int>(item.product.region);
        }
        for (const auto& item : snap.accounts.accounts)
        {
            sig << L'@' << bnp::widen(item.id) << L',' << bnp::widen(item.alias) << L',' << bnp::widen(item.login)
                << bnp::widen(item.battleTag) << bnp::widen(item.region)
                << item.hasSnapshot << item.isPrimary << item.tokenPresentNow << bnp::widen(item.updatedAt);
        }
        sig << L'#' << bnp::widen(snap.accounts.primaryLogin) << bnp::widen(snap.accounts.primaryBattleTag)
            << bnp::widen(snap.accounts.primaryRegion);
        sig << L'~' << snap.accounts.busy << bnp::widen(snap.accounts.statusText)
            << bnp::widen(snap.accounts.lastResultKind) << L'!' << bnp::widen(selectedAccountId());
        const auto signature = sig.str();
        if (signature == lastRenderSignature_) return;
        lastRenderSignature_ = signature;

        ToneKind overallTone = ToneKind::Gray;
        std::wstring overallTitle;
        std::wstring subtitle;
        switch (snap.overall)
        {
        case bnp::OverallStatus::Green:
            overallTone = ToneKind::Green;
            overallTitle = bnp::tr(bnp::StrId::HeroGreenTitle);
            subtitle = bnp::tr(bnp::StrId::HeroGreenSubtitle);
            break;
        case bnp::OverallStatus::Yellow:
            overallTone = ToneKind::Amber;
            overallTitle = bnp::tr(bnp::StrId::HeroYellowTitle);
            if (snap.agentStatus == "not_running")
                subtitle = bnp::tr(bnp::StrId::HeroYellowNotRunning);
            else if (snap.agentStatus == "attaching")
                subtitle = bnp::tr(bnp::StrId::HeroYellowAttaching);
            else
                subtitle = bnp::tr(bnp::StrId::HeroYellowDefault);
            break;
        case bnp::OverallStatus::Red:
            overallTone = ToneKind::Red;
            overallTitle = bnp::tr(bnp::StrId::HeroRedTitle);
            if (snap.agentStatus == "unsupported")
                subtitle = bnp::tr(bnp::StrId::HeroRedUnsupported);
            else
                subtitle = bnp::tr(bnp::StrId::HeroRedDefault);
            break;
        case bnp::OverallStatus::Gray:
            overallTone = ToneKind::Gray;
            overallTitle = bnp::tr(bnp::StrId::HeroGrayTitle);
            subtitle = bnp::tr(bnp::StrId::HeroGraySubtitle);
            break;
        }

        const auto heroColors = toneFor(overallTone, dark);
        HeroMedallion().Background(brush(heroColors.background));
        HeroMedallion().BorderBrush(brush(heroColors.border));
        HeroIconGreen().Stroke(brush(heroColors.text));
        HeroIconYellow().Stroke(brush(heroColors.text));
        HeroIconRed().Stroke(brush(heroColors.text));
        HeroIconGray().Stroke(brush(heroColors.text));
        HeroIconGreen().Visibility(snap.overall == bnp::OverallStatus::Green ? Visibility::Visible : Visibility::Collapsed);
        HeroIconYellow().Visibility(snap.overall == bnp::OverallStatus::Yellow ? Visibility::Visible : Visibility::Collapsed);
        HeroIconRed().Visibility(snap.overall == bnp::OverallStatus::Red ? Visibility::Visible : Visibility::Collapsed);
        HeroIconGray().Visibility(snap.overall == bnp::OverallStatus::Gray ? Visibility::Visible : Visibility::Collapsed);

        OverallSummaryText().Text(overallTitle);
        OverallSubtitleText().Text(subtitle);

        const std::wstring agentLine = bnp::trFormat(bnp::StrId::AgentLine, { bnp::agentStatusLabel(snap.agentStatus) });
        AgentStatusText().Text(agentLine);
        AgentStatusDot().Fill(brush(toneFor(agentToneKind(snap.agentStatus), dark).dot));
        const std::wstring agentVersion = snap.agentVersion.empty() ? L"—" : bnp::widen(snap.agentVersion);
        AgentVersionText().Text(agentVersion);
        setTooltip(AgentVersionText(), snap.agentVersion.empty() ? std::wstring{} : agentVersion);
        setTooltip(AgentStatusText(), agentLine);

        std::wstring refreshTooltip;
        LastRefreshText().Text(formatLastRefresh(snap.lastRefresh, refreshTooltip));
        setTooltip(LastRefreshText(), refreshTooltip);

        std::wstring errorText;
        std::wstring fullError;
        if (!snap.error.empty() && snap.error != "protection_paused_warning")
        {
            fullError = bnp::localizedErrorDisplay(snap.error);
            errorText = fullError.substr(0, 160);
        }
        if (!session_->startupError().empty())
        {
            const std::wstring startupFull = bnp::tr(bnp::StrId::StartupErrorPrefix) + bnp::widen(session_->startupError());
            if (!fullError.empty()) fullError += L"\n";
            fullError += startupFull;
            if (!errorText.empty()) errorText += L"\n";
            errorText += startupFull;
        }
        if (errorText.empty())
        {
            ErrorBanner().Visibility(Visibility::Collapsed);
        }
        else
        {
            const auto bannerTone = toneFor(
                snap.overall == bnp::OverallStatus::Red ? ToneKind::Red : ToneKind::Amber, dark);
            ErrorBanner().Visibility(Visibility::Visible);
            ErrorBanner().Background(brush(bannerTone.background));
            ErrorBanner().BorderBrush(brush(bannerTone.border));
            ErrorBannerIcon().Stroke(brush(bannerTone.text));
            ShortErrorText().Foreground(brush(bannerTone.text));
            ShortErrorText().Text(errorText);
            setTooltip(ErrorBanner(), fullError);
        }

        const std::wstring pauseLabel = bnp::tr(snap.paused ? bnp::StrId::ButtonResume : bnp::StrId::ButtonPause);
        PauseButtonLabel().Text(pauseLabel);
        PauseIconPause().Visibility(snap.paused ? Visibility::Collapsed : Visibility::Visible);
        PauseIconPlay().Visibility(snap.paused ? Visibility::Visible : Visibility::Collapsed);
        AutomationProperties::SetName(PauseButton(), winrt::hstring(pauseLabel));

        const std::wstring startupLabel = bnp::tr(session_->launchAtLogin() ? bnp::StrId::ButtonStartupOn : bnp::StrId::ButtonStartupOff);
        StartupButtonLabel().Text(startupLabel);
        AutomationProperties::SetName(StartupButton(), winrt::hstring(startupLabel));

        FooterNoteText().Visibility(snap.paused ? Visibility::Visible : Visibility::Collapsed);
        if (snap.paused) FooterNoteText().Text(bnp::tr(bnp::StrId::FooterPaused));

        auto rows = ProductRows().Children();
        std::size_t protectedCount = 0;
        for (const auto& item : snap.products)
        {
            if (item.status == "protected") ++protectedCount;
        }

        const std::size_t total = snap.products.size();
        // Only tear down and recreate row containers when product identities/theme actually change.
        // Status/refresh changes update Text/Brush in place so open ToolTips and pointer-over elements
        // are never destroyed underneath XAML (which caused 0x80070490 Element not found in callbacks).
        std::wostringstream structSig;
        structSig << L"dark=" << (dark ? 1 : 0) << L";";
        for (const auto& item : snap.products)
        {
            structSig << bnp::widen(item.product.uid) << L",";
        }
        bool rebuildRows = (rows.Size() != total) || (structSig.str() != productStructureSig_);

        if (rebuildRows)
        {
            rows.Clear();
            for (std::size_t index = 0; index < total; ++index)
            {
                const auto& item = snap.products[index];
                Border row;
                row.MinHeight(44);
                row.Padding(Thickness{ 16, 0, 14, 0 });
                row.HorizontalAlignment(HorizontalAlignment::Stretch);
                row.BorderThickness(index + 1 == total
                    ? Thickness{ 0, 0, 0, 0 }
                    : Thickness{ 0, 0, 0, 1 });
                row.BorderBrush(brush(dark ? Color{ 22, 255, 255, 255 } : Color{ 16, 0, 0, 0 }));

                SolidColorBrush normalBrush;
                setSolidBrushColor(normalBrush, Color{ 0, 0, 0, 0 });
                SolidColorBrush hoverBrush;
                setSolidBrushColor(hoverBrush, dark ? Color{ 14, 255, 255, 255 } : Color{ 10, 0, 0, 0 });
                row.Background(normalBrush);
                const auto weakRow = winrt::make_weak(row);
                row.PointerEntered([weakRow, hoverBrush](auto&&, auto&&) {
                    try { if (auto strongRow = weakRow.get()) strongRow.Background(hoverBrush); } catch (...) {}
                });
                row.PointerExited([weakRow, normalBrush](auto&&, auto&&) {
                    try { if (auto strongRow = weakRow.get()) strongRow.Background(normalBrush); } catch (...) {}
                });

                AutomationProperties::SetAutomationId(row, winrt::hstring(L"ProductRow_") + bnp::widen(item.product.uid));
                const std::wstring rowName = bnp::productDisplayNameUi(item.product.kind, item.product.product);
                AutomationProperties::SetName(row, rowName);

                Grid rowGrid;
                rowGrid.ColumnSpacing(10);
                setStarColumns(rowGrid);

                const std::wstring displayName = rowName;
                const std::wstring kindName = bnp::productKindNameUi(item.product.kind);
                const std::wstring regionText = bnp::widen(bnp::regionName(item.product.region));
                const std::wstring version = bnp::widen(item.product.version);
                const std::wstring error = bnp::localizedErrorDisplay(item.error);

                FrameworkElement cells[]{
                    makeTextCell(displayName, displayName, 0, 13.0, true, dark),
                    makeTextCell(kindName, kindName, 1, 12.0, false, dark),
                    makeRegionCell(item.product.region, regionText, dark),
                    makeTextCell(version.empty() ? L"—" : version, version, 3, 12.0, false, dark),
                    makeStatusCell(item, dark),
                    makeTextCell(error.empty() ? L"—" : error.substr(0, 120), error, 5, 12.0, false, dark),
                };
                if (!error.empty())
                {
                    cells[5].as<TextBlock>().Foreground(brush(toneFor(ToneKind::Red, dark).text));
                }

                for (int column = 0; column < 6; ++column)
                {
                    Grid::SetColumn(cells[column], column);
                    rowGrid.Children().Append(cells[column]);
                }
                row.Child(rowGrid);
                rows.Append(row);
            }
            productStructureSig_ = structSig.str();
        }
        else
        {
            for (std::size_t index = 0; index < total; ++index)
            {
                try
                {
                    const auto& item = snap.products[index];
                    const auto row = rows.GetAt(static_cast<uint32_t>(index)).as<Border>();
                    const auto rowGrid = row.Child().as<Grid>();
                    const auto ch = rowGrid.Children();

                    ch.GetAt(0).as<TextBlock>().Text(bnp::productDisplayNameUi(item.product.kind, item.product.product));
                    ch.GetAt(1).as<TextBlock>().Text(bnp::productKindNameUi(item.product.kind));

                    const std::wstring regionText = bnp::widen(bnp::regionName(item.product.region));
                    auto regionCell = ch.GetAt(2);
                    if (item.product.region == bnp::Region::CN)
                    {
                        const auto host = regionCell.try_as<Grid>();
                        if (!host)
                        {
                            auto fresh = makeRegionCell(item.product.region, regionText, dark);
                            Grid::SetColumn(fresh, 2);
                            ch.RemoveAt(2);
                            ch.InsertAt(2, fresh);
                        }
                        else
                        {
                            host.Children().GetAt(0).as<Border>().Child().as<TextBlock>().Text(regionText);
                        }
                    }
                    else
                    {
                        if (auto tb = regionCell.try_as<TextBlock>()) tb.Text(regionText);
                        else
                        {
                            auto fresh = makeRegionCell(item.product.region, regionText, dark);
                            Grid::SetColumn(fresh, 2);
                            ch.RemoveAt(2);
                            ch.InsertAt(2, fresh);
                        }
                    }

                    const std::wstring version = bnp::widen(item.product.version);
                    ch.GetAt(3).as<TextBlock>().Text(version.empty() ? L"—" : version);

                    const auto tone = toneFor(productToneKind(item.status), dark);
                    const std::wstring fullStatus = bnp::productStatusLabel(item.status);
                    const auto statusHost = ch.GetAt(4).as<Grid>();
                    const auto pill = statusHost.Children().GetAt(0).as<Border>();
                    const auto inner = pill.Child().as<Grid>();
                    inner.Children().GetAt(0).as<Ellipse>().Fill(brush(tone.dot));
                    const auto label = inner.Children().GetAt(1).as<TextBlock>();
                    label.Text(winrt::hstring(shortProductStatusLabel(item.status)));
                    label.Foreground(brush(tone.text));
                    AutomationProperties::SetName(label, winrt::hstring(fullStatus));
                    pill.Background(brush(tone.background));
                    pill.BorderBrush(brush(tone.border));
                    std::wstring tip = fullStatus;
                    if (!item.error.empty()) tip += L"\n" + bnp::localizedErrorDisplay(item.error);
                    setTooltip(pill, tip);

                    const std::wstring error = bnp::localizedErrorDisplay(item.error);
                    const auto errCell = ch.GetAt(5).as<TextBlock>();
                    errCell.Text(error.empty() ? L"—" : error.substr(0, 120));
                    errCell.Foreground(brush(!error.empty()
                        ? toneFor(ToneKind::Red, dark).text
                        : (dark ? Color{ 200, 255, 255, 255 } : Color{ 158, 0, 0, 0 })));
                }
                catch (...)
                {
                    // Fall back to a full structure rebuild on the next tick if a child layout changed.
                    productStructureSig_.clear();
                    lastRenderSignature_.clear();
                    throw;
                }
            }
        }

        if (total == 0)
        {
            ProductSummaryText().Text(bnp::trFormat(bnp::StrId::ProductSummaryTotal, { L"0" }));
            EmptyProductsText().Visibility(Visibility::Visible);
        }
        else
        {
            ProductSummaryText().Text(protectedCount > 0
                ? bnp::trFormat(bnp::StrId::ProductSummaryProtected, { std::to_wstring(protectedCount), std::to_wstring(total) })
                : bnp::trFormat(bnp::StrId::ProductSummaryTotal, { std::to_wstring(total) }));
            EmptyProductsText().Visibility(Visibility::Collapsed);
        }
        AutomationProperties::SetName(ProductRows(), bnp::trFormat(bnp::StrId::ProductRowsAutomationName, { std::to_wstring(total) }));
        syncHeaderWidth();
        renderAccountCard(snap, dark);
    }

    std::string MainWindow::selectedAccountId()
    {
        if (!session_ || !AccountComboBox()) return {};
        const auto selected = AccountComboBox().SelectedItem();
        if (!selected) return {};
        const auto labelText = selected.try_as<winrt::hstring>();
        if (!labelText) return {};
        // Items store plain label strings (data items, not UIElement containers): WinUI's selection box
        // always renders string items reliably, whereas reusing/mutating ComboBoxItem UIElements in place
        // can leave SelectionBoxContent visually blank while UIA still reports SelectedItem.
        const auto accounts = session_->snapshot().accounts.accounts;
        const std::wstring wanted = labelText->c_str();
        const auto it = std::find_if(accounts.begin(), accounts.end(), [&wanted](const bnp::AccountItemStatus& item) {
            return accountListLabel(item) == wanted;
        });
        return it == accounts.end() ? std::string{} : it->id;
    }

    void MainWindow::renderAccountCard(bnp::AppSnapshot const& snap, bool dark)
    {
        const auto& acc = snap.accounts;
        std::string desiredId = selectedAccountId();
        const auto hasId = [&acc](const std::string& id) {
            return std::any_of(acc.accounts.begin(), acc.accounts.end(),
                [&id](const bnp::AccountItemStatus& item) { return item.id == id; });
        };
        if (!hasId(desiredId))
        {
            desiredId.clear();
            for (const auto& item : acc.accounts)
            {
                if (item.isPrimary) { desiredId = item.id; break; }
            }
            if (desiredId.empty() && !acc.accounts.empty()) desiredId = acc.accounts.front().id;
        }

        std::wostringstream listSig;
        listSig << static_cast<int>(bnp::activeUiLanguage()) << L'|';
        for (const auto& item : acc.accounts)
        {
            listSig << bnp::widen(item.id) << L',' << bnp::widen(item.login) << L',' << bnp::widen(item.alias)
                << bnp::widen(item.battleTag) << bnp::widen(item.region) << item.isPrimary << L';';
        }
        AccountComboBox().PlaceholderText(bnp::tr(acc.accounts.empty()
            ? bnp::StrId::AccountPlaceholderEmpty : bnp::StrId::AccountPlaceholderSelect));
        // Never clear/rebuild a ComboBox's items while its dropdown popup is open; defer to next tick after close.
        if (listSig.str() != lastAccountListSignature_ && !AccountComboBox().IsDropDownOpen())
        {
            lastAccountListSignature_ = listSig.str();
            updatingAccountCombo_ = true;
            try
            {
                auto items = AccountComboBox().Items();
                // Store plain strings (data items) instead of ComboBoxItem UIElements so WinUI owns both the
                // dropdown container generation and the selection-box content presentation.
                while (items.Size() > acc.accounts.size())
                {
                    items.RemoveAt(items.Size() - 1);
                }
                for (std::size_t i = 0; i < acc.accounts.size(); ++i)
                {
                    const auto label = winrt::box_value(winrt::hstring(accountListLabel(acc.accounts[i])));
                    if (i < items.Size())
                    {
                        items.SetAt(static_cast<uint32_t>(i), label);
                    }
                    else
                    {
                        items.Append(label);
                    }
                }

                int selectIndex = -1;
                for (std::size_t i = 0; i < acc.accounts.size(); ++i)
                {
                    if (acc.accounts[i].id == desiredId) { selectIndex = static_cast<int>(i); break; }
                }
                if (selectIndex < 0 && items.Size() > 0) selectIndex = 0;
                if (selectIndex >= 0)
                {
                    AccountComboBox().SelectedIndex(selectIndex);
                }
                else
                {
                    AccountComboBox().SelectedIndex(-1);
                }
            }
            catch (...)
            {
                lastAccountListSignature_.clear();
                throw;
            }
            updatingAccountCombo_ = false;
        }

        const auto currentSelectedId = selectedAccountId();
        const bnp::AccountItemStatus* selectedItem = nullptr;
        for (const auto& item : acc.accounts)
        {
            if (item.id == currentSelectedId) selectedItem = &item;
        }

        if (!acc.primaryLogin.empty())
        {
            std::wstring primaryText = bnp::trFormat(bnp::StrId::AccountPrimaryLine, { bnp::widen(acc.primaryLogin) });
            if (!acc.primaryBattleTag.empty())
            {
                const bool zh = bnp::activeUiLanguage() == bnp::UiLanguage::ZhCN;
                primaryText += (zh ? L"（" : L" (") + bnp::widen(acc.primaryBattleTag) + (zh ? L"）" : L")");
            }
            AccountPrimaryText().Text(primaryText);
            setTooltip(AccountPrimaryText(), primaryText);
        }
        else
        {
            AccountPrimaryText().Text(bnp::tr(bnp::StrId::AccountPrimaryNone));
            setTooltip(AccountPrimaryText(), bnp::tr(bnp::StrId::AccountPrimaryNone));
        }

        AccountSwitchButton().IsEnabled(!acc.busy && selectedItem && selectedItem->hasSnapshot);
        AccountDeleteButton().IsEnabled(!acc.busy && selectedItem != nullptr);
        AccountCaptureButton().IsEnabled(!acc.busy);
        AccountSwitchButtonLabel().Text(bnp::tr(acc.busy ? bnp::StrId::AccountSwitchBusy : bnp::StrId::AccountSwitchButton));

        const std::wstring feedback = acc.statusTextId == bnp::StrId::None
            ? bnp::widen(acc.statusText)
            : bnp::formatAccountMessage(acc.statusTextId, acc.statusTextArg0, acc.statusTextArg1);
        AccountFeedbackText().Text(feedback);
        Color feedbackColor = dark ? Color{ 200, 255, 255, 255 } : Color{ 158, 0, 0, 0 };
        if (acc.lastResultKind == "error") feedbackColor = toneFor(ToneKind::Red, dark).text;
        else if (acc.lastResultKind == "warning") feedbackColor = toneFor(ToneKind::Amber, dark).text;
        else if (acc.lastResultKind == "success") feedbackColor = toneFor(ToneKind::Green, dark).text;
        AccountFeedbackText().Foreground(brush(feedbackColor));
        setTooltip(AccountFeedbackText(), feedback);
    }

    void MainWindow::confirmSwitchSelectedAccount()
    {
        if (!session_ || !hwnd_ || session_->modalLoopDepth() > 0) return;
        const auto id = selectedAccountId();
        const auto accounts = session_->snapshot().accounts.accounts;
        const auto it = std::find_if(accounts.begin(), accounts.end(),
            [&id](const bnp::AccountItemStatus& item) { return item.id == id; });
        const std::wstring title = bnp::tr(bnp::StrId::TitleSwitchAccount);
        if (it == accounts.end())
        {
            session_->showModalBox(hwnd_, bnp::tr(bnp::StrId::MsgSelectSwitchFirst).c_str(),
                title.c_str(), MB_OK | MB_ICONINFORMATION);
            return;
        }
        if (!it->hasSnapshot)
        {
            session_->showModalBox(hwnd_, bnp::tr(bnp::StrId::MsgNoAccountCredential).c_str(),
                title.c_str(), MB_OK | MB_ICONINFORMATION);
            return;
        }
        const std::wstring label = bnp::widen(bnp::accountDisplayLabel(*it));
        const std::wstring prompt = bnp::trFormat(bnp::StrId::PromptSwitchAccount, { label });
        if (session_->showModalBox(hwnd_, prompt.c_str(), title.c_str(),
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
        session_->requestAccountSwitch(id);
        lastRenderSignature_.clear();
        renderSnapshotSafe("after_switch_request");
    }

    void MainWindow::confirmDeleteSelectedAccount()
    {
        if (!session_ || !hwnd_ || session_->modalLoopDepth() > 0) return;
        if (AccountComboBox() && AccountComboBox().IsDropDownOpen()) AccountComboBox().IsDropDownOpen(false);
        const auto id = selectedAccountId();
        const auto accounts = session_->snapshot().accounts.accounts;
        const auto it = std::find_if(accounts.begin(), accounts.end(),
            [&id](const bnp::AccountItemStatus& item) { return item.id == id; });
        const std::wstring title = bnp::tr(bnp::StrId::TitleDeleteAccount);
        if (it == accounts.end())
        {
            session_->showModalBox(hwnd_, bnp::tr(bnp::StrId::MsgSelectDeleteFirst).c_str(),
                title.c_str(), MB_OK | MB_ICONINFORMATION);
            return;
        }
        const std::wstring label = bnp::widen(bnp::accountDisplayLabel(*it));
        const std::wstring prompt = bnp::trFormat(bnp::StrId::PromptDeleteConfirm, { label });
        if (session_->showModalBox(hwnd_, prompt.c_str(), title.c_str(),
            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        if (!session_ || session_->exiting() || exitingUi_) return;
        const auto result = session_->deleteAccountSnapshot(id);
        lastRenderSignature_.clear();
        lastAccountListSignature_.clear();
        renderSnapshotSafe("after_delete");
        // Modal confirmation loop has already unwound (modalLoopDepth_ == 0) before showing any failure prompt.
        if (!result.ok && result.code != "snapshot_not_found" && session_ && !session_->exiting() && !exitingUi_)
        {
            const std::wstring text = accountResultText(result);
            session_->showModalBox(hwnd_, text.c_str(), title.c_str(), MB_OK | MB_ICONWARNING);
        }
    }

    void MainWindow::showCaptureAccountDialog()
    {
        if (!session_ || !hwnd_ || session_->modalLoopDepth() > 0) return;
        try
        {
            if (captureState_ && captureState_->op &&
                captureState_->op.Status() == winrt::Windows::Foundation::AsyncStatus::Started) return;
        } catch (...) {}
        captureState_.reset();

        const auto accState = session_->snapshot().accounts;
        const auto savedAccounts = accState.accounts;

        std::vector<std::string> candidateLogins;
        auto addCandidate = [&candidateLogins](const std::string& login) {
            if (bnp::canonicalAccountLogin(login).empty()) return;
            for (const auto& existing : candidateLogins) {
                if (bnp::canonicalAccountLogin(existing) == bnp::canonicalAccountLogin(login)) return;
            }
            candidateLogins.push_back(login);
        };
        for (const auto& login : accState.rememberedLogins) addCandidate(login);
        for (const auto& item : savedAccounts) addCandidate(item.login);

        ContentDialog dialog;
        dialog.Title(winrt::box_value(winrt::hstring(bnp::tr(bnp::StrId::CaptureDialogTitle))));
        dialog.PrimaryButtonText(bnp::tr(bnp::StrId::CaptureDialogPrimary));
        dialog.CloseButtonText(bnp::tr(bnp::StrId::CaptureDialogClose));
        dialog.DefaultButton(ContentDialogButton::Primary);
        try
        {
            dialog.XamlRoot(RootGrid().XamlRoot());
            auto styleValue = winrt::Microsoft::UI::Xaml::Application::Current().Resources().Lookup(
                winrt::box_value(L"DefaultContentDialogStyle"));
            if (styleValue) dialog.Style(styleValue.as<winrt::Microsoft::UI::Xaml::Style>());
        } catch (...) {}

        StackPanel content;
        content.Spacing(8);
        content.MinWidth(420);

        TextBlock info;
        info.Text(bnp::tr(bnp::StrId::CaptureInfo));
        info.TextWrapping(TextWrapping::Wrap);
        info.FontSize(12);

        TextBlock emailLabel;
        emailLabel.Text(bnp::tr(bnp::StrId::CaptureEmailLabel));
        emailLabel.FontSize(12);

        winrt::Microsoft::UI::Xaml::Controls::ComboBox accountPicker;
        accountPicker.MinHeight(32);
        accountPicker.IsEditable(true);
        accountPicker.HorizontalAlignment(HorizontalAlignment::Stretch);
        AutomationProperties::SetAutomationId(accountPicker, L"AccountCaptureDialogCombo");
        for (const auto& login : candidateLogins)
        {
            ComboBoxItem option;
            option.Content(winrt::box_value(winrt::hstring(bnp::widen(login))));
            accountPicker.Items().Append(option);
        }

        TextBlock tagLabel;
        tagLabel.Text(bnp::tr(bnp::StrId::CaptureTagLabel));
        tagLabel.FontSize(12);
        tagLabel.TextWrapping(TextWrapping::Wrap);

        winrt::Microsoft::UI::Xaml::Controls::ComboBox tagPicker;
        tagPicker.MinHeight(32);
        tagPicker.IsEditable(true);
        tagPicker.HorizontalAlignment(HorizontalAlignment::Stretch);
        AutomationProperties::SetAutomationId(tagPicker, L"AccountCaptureTagCombo");
        for (const auto& opt : accState.availableBattleTags)
        {
            ComboBoxItem option;
            option.Content(winrt::box_value(winrt::hstring(bnp::widen(opt.battleTag))));
            option.Tag(winrt::box_value(winrt::hstring(std::to_wstring(opt.accountLo))));
            tagPicker.Items().Append(option);
        }

        TextBlock tagHint;
        tagHint.FontSize(11);
        tagHint.TextWrapping(TextWrapping::Wrap);
        tagHint.Foreground(brush(RootGrid().ActualTheme() == ElementTheme::Dark
            ? Color{ 200, 255, 255, 255 } : Color{ 158, 0, 0, 0 }));
        AutomationProperties::SetAutomationId(tagHint, L"AccountCaptureTagHint");

        struct CaptureDialogGuard
        {
            bool suppressAccountChange = false;
            bool updatingTag = false;
        };
        auto guard = std::make_shared<CaptureDialogGuard>();

        auto itemTextOf = [](const winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem& item) -> std::wstring {
            if (!item || !item.Content()) return {};
            const auto text = item.Content().try_as<winrt::hstring>();
            return text ? std::wstring(*text) : std::wstring{};
        };

        // Use weak references to dialog controls inside every event lambda so handlers never create
        // self-owning cycles (which previously leaked editable ComboBoxes and their WinUIEdit/TSF text stores
        // and let handlers touch detached controls). A shared alive token protects MainWindow/session access.
        const auto weakHint = winrt::make_weak(tagHint);
        const auto weakEmail = winrt::make_weak(accountPicker);
        const auto weakTag = winrt::make_weak(tagPicker);
        const auto uiAlive = uiAlive_;

        auto updateTagHint = [weakHint, accState](const std::wstring& overrideRegion, const std::wstring& tagText) mutable {
            try
            {
                auto tagHint = weakHint.get();
                if (!tagHint) return;
                const std::string tag = trimText(bnp::narrow(winrt::hstring(tagText)));
                if (!overrideRegion.empty())
                {
                    tagHint.Text(bnp::trFormat(bnp::StrId::CaptureRefRegion, { overrideRegion }));
                    return;
                }
                if (tag.empty())
                {
                    tagHint.Text(bnp::tr(bnp::StrId::CaptureTagHintEmpty));
                    return;
                }
                std::vector<std::string> regions;
                for (const auto& opt : accState.availableBattleTags)
                {
                    if (opt.battleTag == tag && !opt.region.empty() &&
                        std::find(regions.begin(), regions.end(), opt.region) == regions.end())
                    {
                        regions.push_back(opt.region);
                    }
                }
                if (regions.empty())
                {
                    tagHint.Text(bnp::tr(bnp::StrId::CaptureTagHintUnmatched));
                    return;
                }
                std::wstring joined;
                const std::wstring sep = bnp::activeUiLanguage() == bnp::UiLanguage::ZhCN ? L"、" : L", ";
                for (std::size_t i = 0; i < regions.size(); ++i)
                {
                    if (i) joined += sep;
                    joined += bnp::widen(regions[i]);
                }
                tagHint.Text(bnp::trFormat(bnp::StrId::CaptureMatchedRegions, { joined }));
            }
            catch (...) {}
        };

        // Editable ComboBox syncs TextBox.Text from SelectedItem when its template loads, so assigning
        // only Text before ShowAsync gets wiped on open. Set SelectedItem + Text together after Opened.
        auto applyTagValue = [guard, itemTextOf](winrt::Microsoft::UI::Xaml::Controls::ComboBox const& picker,
                                                 const std::wstring& value) mutable {
            struct TagFlagGuard { bool& f; explicit TagFlagGuard(bool& v) : f(v) { f = true; } ~TagFlagGuard() { f = false; } };
            try
            {
                winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem matched{ nullptr };
                if (!value.empty())
                {
                    for (uint32_t i = 0; i < picker.Items().Size(); ++i)
                    {
                        const auto item = picker.Items().GetAt(i).try_as<winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem>();
                        if (item && itemTextOf(item) == value)
                        {
                            matched = item;
                            break;
                        }
                    }
                }
                TagFlagGuard flag(guard->updatingTag);
                picker.SelectedItem(matched);
                picker.Text(winrt::hstring(value));
            }
            catch (...) {}
        };

        TextBox aliasBox;
        aliasBox.Header(winrt::box_value(winrt::hstring(bnp::tr(bnp::StrId::CaptureAliasHeader))));
        aliasBox.PlaceholderText(bnp::tr(bnp::StrId::CaptureAliasPlaceholder));
        aliasBox.MaxLength(32);
        const auto weakAliasBox = winrt::make_weak(aliasBox);

        auto findAliasForLogin = [savedAccounts](const std::string& login) -> std::wstring {
            const auto canonical = bnp::canonicalAccountLogin(login);
            if (canonical.empty()) return {};
            for (const auto& item : savedAccounts)
            {
                if (bnp::canonicalAccountLogin(item.login) == canonical) return bnp::widen(item.alias);
            }
            return {};
        };

        auto applyLoginPrefill = [weakTag, weakAliasBox, uiAlive, rawSession = session_.get(),
                                  applyTagValue, updateTagHint, findAliasForLogin](const std::string& login) mutable {
            try
            {
                if (!uiAlive || !*uiAlive || !rawSession) return;
                auto tagPicker = weakTag.get();
                auto aliasBox = weakAliasBox.get();
                if (!tagPicker || !aliasBox) return;
                const auto suggestion = rawSession->suggestBattleTag(login);
                const std::wstring tagText = bnp::widen(suggestion.battleTag);
                applyTagValue(tagPicker, tagText);
                updateTagHint(bnp::widen(suggestion.region), tagText);
                aliasBox.Text(findAliasForLogin(login));
            }
            catch (...) {}
        };

        accountPicker.SelectionChanged([guard, applyLoginPrefill](auto&& sender, auto&&) mutable {
            try
            {
                if (guard->suppressAccountChange) return;
                const auto accountPicker = sender.as<winrt::Microsoft::UI::Xaml::Controls::ComboBox>();
                if (!accountPicker) return;
                const std::string login = trimText(bnp::narrow(accountPicker.Text()));
                if (bnp::canonicalAccountLogin(login).empty()) return;
                applyLoginPrefill(login);
            }
            catch (...) {}
        });

        tagPicker.SelectionChanged([updateTagHint, itemTextOf, guard](auto&& sender, auto&&) mutable {
            try
            {
                if (guard->updatingTag) return;
                const auto tagPicker = sender.as<winrt::Microsoft::UI::Xaml::Controls::ComboBox>();
                if (!tagPicker) return;
                std::wstring text;
                const auto selectedItem = tagPicker.SelectedItem();
                const auto selected = selectedItem
                    ? selectedItem.try_as<winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem>()
                    : winrt::Microsoft::UI::Xaml::Controls::ComboBoxItem{ nullptr };
                if (selected) text = itemTextOf(selected);
                if (text.empty()) text = std::wstring(tagPicker.Text());
                if (selected && !text.empty())
                {
                    guard->updatingTag = true;
                    try { tagPicker.Text(winrt::hstring(text)); } catch (...) {}
                    guard->updatingTag = false;
                }
                updateTagHint(L"", text);
            }
            catch (...) {}
        });

        // "Save current account" defaults to Battle.net's current login (primaryLogin), matching the card's
        // "战网当前" line and the tray action — never the main switcher dropdown's selected target profile.
        std::string initialLogin = accState.primaryLogin;
        if (bnp::canonicalAccountLogin(initialLogin).empty() && !candidateLogins.empty())
        {
            initialLogin = candidateLogins.front();
        }

        dialog.Opened([weakEmail, weakTag, weakAliasBox, initialLogin,
                       primaryLogin = accState.primaryLogin,
                       initialTag = accState.primaryBattleTag, initialRegion = accState.primaryRegion,
                       applyTagValue, updateTagHint, applyLoginPrefill, findAliasForLogin, guard, uiAlive](auto&&, auto&&) mutable {
            struct OpenFlagGuard { bool& f; explicit OpenFlagGuard(bool& v) : f(v) { f = true; } ~OpenFlagGuard() { f = false; } };
            OpenFlagGuard flag(guard->suppressAccountChange);
            try
            {
                if (!uiAlive || !*uiAlive) return;
                auto accountPicker = weakEmail.get();
                auto tagPicker = weakTag.get();
                auto aliasBox = weakAliasBox.get();
                if (!accountPicker || !tagPicker || !aliasBox) return;
                accountPicker.Text(winrt::hstring(bnp::widen(initialLogin)));
                if (bnp::canonicalAccountLogin(initialLogin) == bnp::canonicalAccountLogin(primaryLogin) && !initialTag.empty())
                {
                    const std::wstring tagText = bnp::widen(initialTag);
                    applyTagValue(tagPicker, tagText);
                    updateTagHint(bnp::widen(initialRegion), tagText);
                    aliasBox.Text(findAliasForLogin(initialLogin));
                }
                else
                {
                    applyLoginPrefill(initialLogin);
                }
            }
            catch (...) {}
        });

        content.Children().Append(info);
        content.Children().Append(emailLabel);
        content.Children().Append(accountPicker);
        content.Children().Append(tagLabel);
        content.Children().Append(tagPicker);
        content.Children().Append(tagHint);
        content.Children().Append(aliasBox);
        dialog.Content(content);

        dialog.PrimaryButtonClick([this, weakEmail, weakTag, weakAliasBox, uiAlive](auto&&, auto&&) {
            if (!uiAlive || !*uiAlive || !session_) return;
            try
            {
                auto accountPicker = weakEmail.get();
                auto tagPicker = weakTag.get();
                auto aliasBox = weakAliasBox.get();
                if (!accountPicker || !tagPicker || !aliasBox) return;
                const std::string login = trimText(bnp::narrow(accountPicker.Text()));
                const std::string alias = bnp::narrow(aliasBox.Text());
                const std::string tag = trimText(bnp::narrow(tagPicker.Text()));
                std::uint64_t accountLo = 0;
                try
                {
                    const auto selectedTag = tagPicker.SelectedItem()
                        ? tagPicker.SelectedItem().try_as<ComboBoxItem>() : nullptr;
                    if (selectedTag && selectedTag.Content())
                    {
                        const auto selectedContent = selectedTag.Content().try_as<winrt::hstring>();
                        if (selectedContent && *selectedContent == tagPicker.Text())
                        {
                            const auto tagValue = selectedTag.Tag();
                            if (tagValue) accountLo = std::stoull(bnp::narrow(winrt::unbox_value<winrt::hstring>(tagValue)));
                        }
                    }
                } catch (...) { accountLo = 0; }

                const auto result = session_->captureAccountByLogin(login, alias, tag, accountLo);
                lastRenderSignature_.clear();
                renderSnapshotSafe("after_capture");
                // Never show a Win32 modal MessageBox inside PrimaryButtonClick while ContentDialog is closing.
                // Timer tick displays it once dialog is fully closed and no modal loop is active.
                if (!result.ok) {
                    pendingCaptureError_ = accountResultText(result);
                }
            }
            catch (const winrt::hresult_error& e)
            {
                logUiException("capture_primary", e.code().value);
            }
            catch (...)
            {
                logUiException("capture_primary_unknown", -2);
            }
        });

        auto state = std::make_shared<CaptureDialogState>();
        state->dialog = dialog;
        state->op = dialog.ShowAsync();
        captureState_ = state;
        const std::weak_ptr<CaptureDialogState> weakState(state);
        // Closed only clears weak state; never touches MainWindow or dialog itself, so zero reference cycle.
        dialog.Closed([weakState](auto&&, auto&&) mutable {
            try
            {
                if (auto st = weakState.lock())
                {
                    st->dialog = nullptr;
                }
            }
            catch (...) {}
        });
    }
}
