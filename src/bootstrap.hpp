#pragma once

#include <Windows.h>
#include <MddBootstrap.h>

#include <string>

namespace bnp {

using BootstrapInitializeFn = decltype(&MddBootstrapInitialize2);

struct BootstrapOutcome {
    bool initialized = false;
    HRESULT hr = S_OK;
    std::wstring errorMessage;
};

std::wstring formatBootstrapFailureMessage(HRESULT hr);
std::wstring formatHresult(HRESULT hr);

BootstrapOutcome initializeAppRuntime(
    BootstrapInitializeFn initializeFn,
    bool showErrorDialog,
    PACKAGE_VERSION minVersion = {});

} // namespace bnp
