#include "bootstrap.hpp"

#include <WindowsAppSDK-VersionInfo.h>

#include <cstdio>

namespace bnp {

std::wstring formatHresult(HRESULT hr) {
    wchar_t buffer[32]{};
    std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]), L"0x%08X", static_cast<unsigned int>(hr));
    return buffer;
}

std::wstring formatBootstrapFailureMessage(HRESULT hr) {
    return
        L"无法加载 Windows App SDK 1.8 Runtime（HRESULT " + formatHresult(hr) + L"）。\r\n"
        L"请手动安装 Microsoft.WindowsAppRuntime.1.8 x64（框架版本 ≥ 8000.616.304.0）后重试。\r\n"
        L"只读命令行 --scan、--verify-agent 不受影响。";
}

BootstrapOutcome initializeAppRuntime(
    BootstrapInitializeFn initializeFn, bool showErrorDialog, PACKAGE_VERSION minVersion) {
    BootstrapOutcome outcome;
    if (!initializeFn) {
        outcome.hr = E_INVALIDARG;
    } else {
        if (minVersion.Version == 0) {
            minVersion.Version = WINDOWSAPPSDK_RUNTIME_VERSION_UINT64;
        }
        outcome.hr = initializeFn(
            WINDOWSAPPSDK_RELEASE_MAJORMINOR,
            WINDOWSAPPSDK_RELEASE_VERSION_TAG_W,
            minVersion,
            MddBootstrapInitializeOptions_None);
    }
    if (SUCCEEDED(outcome.hr)) {
        outcome.initialized = true;
        return outcome;
    }
    outcome.errorMessage = formatBootstrapFailureMessage(outcome.hr);
    if (showErrorDialog) {
        MessageBoxW(nullptr, outcome.errorMessage.c_str(), L"BNet-Patcher - 缺少运行时",
            MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
    return outcome;
}

} // namespace bnp
