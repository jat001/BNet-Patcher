#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

namespace winrt::BNetPatcher::implementation
{
    App::App()
    {
        InitializeComponent();
    }

    void App::OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const&)
    {
        try
        {
            auto window = winrt::make<MainWindow>();
            m_window = window;
            window.Activate();
        }
        catch (const winrt::hresult_error& error)
        {
            MessageBoxW(nullptr, error.message().c_str(), L"BNet-Patcher - 窗口创建失败", MB_OK | MB_ICONERROR);
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
        }
    }
}
