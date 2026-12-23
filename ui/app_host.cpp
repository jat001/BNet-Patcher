#include "pch.h"
#include "host_context.hpp"

#include "App.xaml.h"
#include "utility.hpp"

namespace bnp {
namespace {
HostLaunchContext g_context;
}

void setHostLaunchContext(HostLaunchContext context) {
    g_context = std::move(context);
}

const HostLaunchContext& getHostLaunchContext() {
    return g_context;
}

int runWinUiHost(HINSTANCE instance, const Settings& settings,
    const std::filesystem::path& directory, const std::filesystem::path& executablePath) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    setHostLaunchContext({ instance, settings, directory, executablePath });

    int result = 0;
    try {
        winrt::Microsoft::UI::Xaml::Application::Start(
            [](auto&&) { winrt::make<winrt::BNetPatcher::implementation::App>(); });
    } catch (const winrt::hresult_error& error) {
        MessageBoxW(nullptr, error.message().c_str(), L"BNet-Patcher - 界面运行失败", MB_OK | MB_ICONERROR);
        result = 1;
    } catch (const std::exception& error) {
        MessageBoxW(nullptr, widen(error.what()).c_str(), L"BNet-Patcher - 界面运行失败", MB_OK | MB_ICONERROR);
        result = 1;
    } catch (...) {
        MessageBoxW(nullptr, L"WinUI 界面发生未知错误。", L"BNet-Patcher - 界面运行失败", MB_OK | MB_ICONERROR);
        result = 1;
    }

    setHostLaunchContext({});
    winrt::uninit_apartment();
    return result;
}

} // namespace bnp
