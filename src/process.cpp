#include "process.hpp"

#include "settings.hpp"
#include "utility.hpp"

#include <Windows.h>
#include <Wbemidl.h>
#include <comdef.h>
#include <wrl/client.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>

namespace bnp {
namespace {
using Microsoft::WRL::ComPtr;

std::wstring variantString(const VARIANT& value) {
    return value.vt == VT_BSTR && value.bstrVal ? std::wstring(value.bstrVal, SysStringLen(value.bstrVal)) : std::wstring{};
}

bool hasSessionArgument(const std::wstring& commandLine) {
    std::size_t position = 0;
    while ((position = commandLine.find(L"--session=", position)) != std::wstring::npos) {
        const bool boundary = position == 0 || commandLine[position - 1] == L' ' ||
            commandLine[position - 1] == L'\t' || commandLine[position - 1] == L'\"';
        if (boundary) return true;
        position += 10;
    }
    return false;
}

} // namespace

struct ProcessWatcher::Impl {
    bool comInitialized = false;
    bool accessErrorPending = false;
    std::chrono::steady_clock::time_point accessErrorSince{};
    ComPtr<IWbemServices> services;

    Impl() {
        const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hr)) return;
        comInitialized = true;
        const auto security = CoInitializeSecurity(nullptr, -1, nullptr, nullptr,
            RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr,
            EOAC_NONE, nullptr);
        if (FAILED(security) && security != RPC_E_TOO_LATE) return;
        ComPtr<IWbemLocator> locator;
        if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&locator)))) return;
        if (FAILED(locator->ConnectServer(_bstr_t(L"ROOT\\CIMV2"), nullptr, nullptr,
            nullptr, 0, nullptr, nullptr, &services))) return;
        if (FAILED(CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE,
            nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
            nullptr, EOAC_NONE))) services.Reset();
    }

    ~Impl() {
        services.Reset();
        if (comInitialized) CoUninitialize();
    }
};

ProcessWatcher::ProcessWatcher() : impl_(new Impl) {}
ProcessWatcher::~ProcessWatcher() { delete impl_; }

AgentProcessScan ProcessWatcher::scan() {
    AgentProcessScan result;
    if (!impl_ || !impl_->services) {
        result.error = "process_watcher_unavailable";
        return result;
    }
    ComPtr<IEnumWbemClassObject> enumerator;
    const auto query = L"SELECT ProcessId, ExecutablePath, CommandLine FROM Win32_Process WHERE Name='Agent.exe'";
    if (FAILED(impl_->services->ExecQuery(_bstr_t(L"WQL"), _bstr_t(query),
        WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &enumerator))) {
        result.error = "process_query_failed";
        return result;
    }
    struct Candidate {
        AgentProcess process;
        std::uint32_t numericBuild = 0;
    };
    std::vector<Candidate> candidates;
    bool accessError = false;
    while (true) {
        ComPtr<IWbemClassObject> object;
        ULONG returned = 0;
        const auto hr = enumerator->Next(WBEM_INFINITE, 1, &object, &returned);
        if (hr == WBEM_S_FALSE || returned == 0) break;
        if (FAILED(hr)) {
            result.error = "process_enumeration_failed";
            return result;
        }
        VARIANT pidValue{};
        VARIANT pathValue{};
        VARIANT commandValue{};
        object->Get(L"ProcessId", 0, &pidValue, nullptr, nullptr);
        object->Get(L"ExecutablePath", 0, &pathValue, nullptr, nullptr);
        object->Get(L"CommandLine", 0, &commandValue, nullptr, nullptr);
        const auto commandLine = variantString(commandValue);
        if (!hasSessionArgument(commandLine)) {
            VariantClear(&pidValue); VariantClear(&pathValue); VariantClear(&commandValue);
            continue;
        }
        if (pidValue.vt != VT_I4 && pidValue.vt != VT_UI4) {
            VariantClear(&pidValue); VariantClear(&pathValue); VariantClear(&commandValue);
            continue;
        }
        const auto pathText = variantString(pathValue);
        if (pathText.empty()) {
            accessError = true;
            VariantClear(&pidValue); VariantClear(&pathValue); VariantClear(&commandValue);
            continue;
        }
        AgentProcess process;
        process.pid = pidValue.vt == VT_I4 ? static_cast<std::uint32_t>(pidValue.lVal) : pidValue.ulVal;
        process.path = std::filesystem::path(pathText);
        VariantClear(&pidValue); VariantClear(&pathValue); VariantClear(&commandValue);
        std::error_code ec;
        const auto canonical = std::filesystem::weakly_canonical(process.path, ec);
        const auto root = std::filesystem::weakly_canonical(defaultAgentDirectory(), ec);
        if (ec || _wcsicmp(canonical.filename().c_str(), L"Agent.exe") != 0 ||
            canonical.parent_path().parent_path() != root) continue;
        const auto directory = narrow(canonical.parent_path().filename().wstring());
        if (!directory.starts_with("Agent.") || directory.size() <= 6) continue;
        const auto build = directory.substr(6);
        std::uint32_t numericBuild = 0;
        const auto conversion = std::from_chars(build.data(), build.data() + build.size(), numericBuild);
        if (conversion.ec != std::errc{} || conversion.ptr != build.data() + build.size()) continue;
        process.path = canonical;
        process.build = build;
        candidates.push_back({std::move(process), numericBuild});
    }
    if (!candidates.empty()) {
        const auto newest = std::max_element(candidates.begin(), candidates.end(),
            [](const Candidate& left, const Candidate& right) { return left.numericBuild < right.numericBuild; });
        for (auto& candidate : candidates) {
            if (candidate.numericBuild == newest->numericBuild) result.agents.push_back(std::move(candidate.process));
        }
    }
    if (result.agents.empty() && accessError) {
        const auto now = std::chrono::steady_clock::now();
        if (!impl_->accessErrorPending) {
            impl_->accessErrorPending = true;
            impl_->accessErrorSince = now;
        } else if (now - impl_->accessErrorSince >= std::chrono::seconds(2)) {
            result.error = "agent_process_access_denied";
        }
    } else {
        impl_->accessErrorPending = false;
    }
    return result;
}

bool ProcessWatcher::isRunning(std::uint32_t pid) const {
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return false;
    const auto status = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return status == WAIT_TIMEOUT;
}

} // namespace bnp
