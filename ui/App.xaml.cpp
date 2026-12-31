#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "i18n.hpp"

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
            const auto title = bnp::tr(bnp::StrId::TitleWindowCreateFailed);
            MessageBoxW(nullptr, error.message().c_str(), title.c_str(), MB_OK | MB_ICONERROR);
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
        }
    }
}
