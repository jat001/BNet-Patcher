#pragma once

#include "MainWindow.g.h"
#include "ui_session.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace winrt::BNetPatcher::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        ~MainWindow();

    private:
        static LRESULT CALLBACK WindowSubclassProc(HWND window, UINT message,
            WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR referenceData);

        void initializeHostWindow();
        void showWindowNow();
        void applyStaticTexts();
        void syncUiLanguageCombo();
        void syncHeaderWidth();
        void renderSnapshot();
        void renderSnapshotSafe(std::string_view handler = "render");
        void renderAccountCard(bnp::AppSnapshot const& snap, bool dark);
        void confirmSwitchSelectedAccount();
        void confirmDeleteSelectedAccount();
        void showCaptureAccountDialog();
        void closeCaptureDialogSafely();
        void logUiException(std::string_view handler, long hresultCode);
        std::string selectedAccountId();

        struct CaptureDialogState;
        std::shared_ptr<CaptureDialogState> captureState_;

        bool hostInitialized_ = false;
        bool allowClose_ = false;
        bool subclassAttached_ = false;
        bool updatingAccountCombo_ = false;
        bool updatingUiLanguageCombo_ = false;
        bool exitingUi_ = false;
        bool rendering_ = false;
        HWND hwnd_ = nullptr;
        winrt::Microsoft::UI::Windowing::AppWindow appWindow_{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer timer_{ nullptr };
        std::wstring lastRenderSignature_;
        std::wstring lastAccountListSignature_;
        std::wstring productStructureSig_;
        std::wstring pendingCaptureError_;
        std::shared_ptr<bool> uiAlive_ = std::make_shared<bool>(true);
        std::size_t captureDialogSeq_ = 0;
        std::unique_ptr<bnp::UiSession> session_;
    };
}

namespace winrt::BNetPatcher::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};
}
