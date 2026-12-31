#include "pch.h"
#include "host_context.hpp"

#include "App.xaml.h"
#include "i18n.hpp"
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
        const auto title = bnp::tr(bnp::StrId::TitleUiRunFailed);
        MessageBoxW(nullptr, error.message().c_str(), title.c_str(), MB_OK | MB_ICONERROR);
        result = 1;
    } catch (const std::exception& error) {
        const auto title = bnp::tr(bnp::StrId::TitleUiRunFailed);
        MessageBoxW(nullptr, widen(error.what()).c_str(), title.c_str(), MB_OK | MB_ICONERROR);
        result = 1;
    } catch (...) {
        const auto text = bnp::tr(bnp::StrId::MsgUiUnknownError);
        const auto title = bnp::tr(bnp::StrId::TitleUiRunFailed);
        MessageBoxW(nullptr, text.c_str(), title.c_str(), MB_OK | MB_ICONERROR);
        result = 1;
    }

    setHostLaunchContext({});
    winrt::uninit_apartment();
    return result;
}

} // namespace bnp
