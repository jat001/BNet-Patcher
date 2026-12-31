#include "bootstrap.hpp"
#include "i18n.hpp"

#include <WindowsAppSDK-VersionInfo.h>
#include <appmodel.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message);
    }
}

struct FakeCall {
    UINT32 majorMinor = 0;
    std::wstring versionTag;
    uint64_t minVersion = 0;
    MddBootstrapInitializeOptions options = MddBootstrapInitializeOptions_None;
    int calls = 0;
    HRESULT result = E_FAIL;
};

static FakeCall g_fake;

static HRESULT __stdcall fakeBootstrapInitialize(
    UINT32 majorMinor, PCWSTR versionTag, PACKAGE_VERSION minVersion, MddBootstrapInitializeOptions options) noexcept {
    ++g_fake.calls;
    g_fake.majorMinor = majorMinor;
    g_fake.versionTag = versionTag ? versionTag : L"";
    g_fake.minVersion = minVersion.Version;
    g_fake.options = options;
    return g_fake.result;
}

bool containsAll(const std::wstring& text, std::initializer_list<const wchar_t*> needles) {
    for (const auto* needle : needles) {
        if (text.find(needle) == std::wstring::npos) return false;
    }
    return true;
}

} // namespace

int main() {
    bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);
    check(bnp::formatHresult(static_cast<HRESULT>(0x80073CF1)) == L"0x80073CF1", "HRESULT hex formatting is 8 digits");
    check(bnp::formatHresult(S_OK) == L"0x00000000", "S_OK formats as zero HRESULT");

    // 1. Missing package HRESULT -> explicit Chinese error, no auto UI flags, no UAC.
    const HRESULT missingPackageHr = HRESULT_FROM_WIN32(APPMODEL_ERROR_NO_PACKAGE);
    g_fake = {};
    g_fake.result = missingPackageHr;
    const auto missing = bnp::initializeAppRuntime(&fakeBootstrapInitialize, false);
    check(!missing.initialized && missing.hr == missingPackageHr && FAILED(missingPackageHr),
        "missing package result fails initialization and preserves HRESULT");
    check(g_fake.calls == 1 && g_fake.majorMinor == WINDOWSAPPSDK_RELEASE_MAJORMINOR &&
        g_fake.versionTag.empty() && g_fake.minVersion == WINDOWSAPPSDK_RUNTIME_VERSION_UINT64,
        "initialize requests Windows App Runtime 1.8 minimum version and empty tag");
    check(g_fake.options == MddBootstrapInitializeOptions_None,
        "bootstrap options are strictly None (no ShowUI, DebugBreak, FailFast or package-identity noop)");
    check(containsAll(missing.errorMessage, {
        L"Windows App SDK 1.8", L"Microsoft.WindowsAppRuntime.1.8", L"请手动安装",
        L"--scan", L"0x", L"8000.616.304.0",
    }), "missing runtime message concisely names dependency and manual install requirement");

    // 2. Generic failure HRESULT (e.g. E_FAIL) also fails closed with message.
    g_fake = {};
    g_fake.result = E_FAIL;
    const auto genericFailure = bnp::initializeAppRuntime(&fakeBootstrapInitialize, false);
    check(!genericFailure.initialized && genericFailure.hr == E_FAIL &&
        containsAll(genericFailure.errorMessage, { L"0x80004005", L"Windows App SDK 1.8" }),
        "generic bootstrap failure fails closed with HRESULT detail");

    // 3. Success path -> initialized, empty error, exact None options.
    g_fake = {};
    g_fake.result = S_OK;
    const auto success = bnp::initializeAppRuntime(&fakeBootstrapInitialize, false);
    check(success.initialized && SUCCEEDED(success.hr) && success.errorMessage.empty() &&
        g_fake.calls == 1 && g_fake.options == MddBootstrapInitializeOptions_None,
        "success path initializes cleanly with None options");

    // 4. Real Bootstrapper API on this machine with the shared 1.8 Runtime installed.
    const auto realOk = bnp::initializeAppRuntime(&MddBootstrapInitialize2, false);
    check(realOk.initialized && SUCCEEDED(realOk.hr),
        "real MddBootstrapInitialize2 succeeds with shared Windows App Runtime 1.8");
    if (realOk.initialized) {
        MddBootstrapShutdown();
    }

    // 5. Real Bootstrapper API failure without uninstalling the user's Runtime:
    //    request an impossible minimum framework version (major 60000) with options None.
    PACKAGE_VERSION impossible{};
    impossible.Major = 60000;
    const auto realMiss = bnp::initializeAppRuntime(&MddBootstrapInitialize2, false, impossible);
    check(!realMiss.initialized && FAILED(realMiss.hr) && !realMiss.errorMessage.empty() &&
        realMiss.errorMessage.find(bnp::formatHresult(realMiss.hr)) != std::wstring::npos &&
        containsAll(realMiss.errorMessage, { L"请手动安装", L"Windows App SDK 1.8" }),
        "real Bootstrapper failure for unavailable version fails closed with formatted message");
    std::printf("real_missing_version_hr=0x%08X\n", static_cast<unsigned int>(realMiss.hr));

    // 6. English (en-US) bootstrap failure message localization.
    bnp::setActiveUiLanguage(bnp::UiLanguage::EnUS);
    const auto enMessage = bnp::formatBootstrapFailureMessage(missingPackageHr);
    check(containsAll(enMessage, {
        L"Windows App SDK 1.8", L"Microsoft.WindowsAppRuntime.1.8", L"Install",
        L"8000.616.304.0", L"--scan", L"--verify-agent", L"0x",
    }), "en-US bootstrap failure message names runtime, manual install and read-only CLI");
    check(enMessage.find(L"请手动安装") == std::wstring::npos,
        "en-US bootstrap failure message has no Chinese text");
    bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);

    if (failures != 0) {
        std::fprintf(stderr, "%d bootstrap test(s) failed\n", failures);
        return 1;
    }
    std::printf("bootstrap_tests passed\n");
    return 0;
}
