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
        L"无法加载共享 Windows App SDK 1.8 Runtime（HRESULT " + formatHresult(hr) + L"）。\r\n\r\n"
        L"可能原因：未安装 Microsoft.WindowsAppRuntime.1.8 x64 Runtime，或已安装版本低于程序要求的最低版本（框架 "
        L"8000.616.304.0）。\r\n"
        L"请手动安装与系统匹配的 Windows App SDK 1.8 Runtime 后重试。\r\n\r\n"
        L"程序不会自动下载或安装 Runtime，也不会请求管理员权限（UAC）。\r\n"
        L"只读命令行 --scan 和 --verify-agent 不依赖该 Runtime，仍可正常使用。";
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
