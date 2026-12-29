#pragma once

#include "MainWindow.g.h"
#include "ui_session.hpp"

#include <string>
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
        void syncHeaderWidth();
        void renderSnapshot();
        void renderAccountCard(bnp::AppSnapshot const& snap, bool dark);
        void confirmSwitchSelectedAccount();
        void showCaptureAccountDialog();
        std::string selectedAccountId();

        bool hostInitialized_ = false;
        bool allowClose_ = false;
        bool subclassAttached_ = false;
        bool updatingAccountCombo_ = false;
        HWND hwnd_ = nullptr;
        winrt::Microsoft::UI::Windowing::AppWindow appWindow_{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer timer_{ nullptr };
        std::wstring lastRenderSignature_;
        std::wstring lastAccountListSignature_;
        winrt::Windows::Foundation::IAsyncOperation<
            winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult> captureDialogOp_{ nullptr };
        std::unique_ptr<bnp::UiSession> session_;
    };
}

namespace winrt::BNetPatcher::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};
}
