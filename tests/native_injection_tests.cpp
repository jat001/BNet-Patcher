#include "native_injector.hpp"

#include <Windows.h>

#include <filesystem>
#include <cstdio>
#include <iostream>
#include <string>

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        std::cerr << "native_injection_tests requires target and probe paths\n";
        return 2;
    }
    const std::filesystem::path target = argv[1];
    const std::filesystem::path probe = argv[2];
    const std::wstring command = L"\"" + target.wstring() + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION processInfo{};
    if (!CreateProcessW(target.c_str(), const_cast<wchar_t*>(command.c_str()), nullptr, nullptr,
        FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &processInfo)) {
        std::cerr << "CreateProcess failed: " << GetLastError() << '\n';
        return 1;
    }
    CloseHandle(processInfo.hThread);
    wchar_t name[96];
    swprintf_s(name, 96, L"Local\\BNet-Patcher.NativeProbe.%lu", processInfo.dwProcessId);
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, name);
    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
        PROCESS_VM_WRITE | PROCESS_VM_OPERATION | SYNCHRONIZE, FALSE, processInfo.dwProcessId);
    int result = 1;
    std::string error;
    std::uint32_t targetBase = 0, loadLibrary = 0, probeBase = 0;
    if (ready && process &&
        bnp::native::resolveAgentAddresses(processInfo.dwProcessId, target, targetBase, loadLibrary, error) &&
        bnp::native::injectX86Dll(process, probe, loadLibrary, probeBase, error) &&
        WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0) {
        std::cout << "Native x64-to-x86 injection passed\n";
        result = 0;
    } else {
        std::cerr << "Native injection failed: " << error << '\n';
    }
    TerminateProcess(processInfo.hProcess, 0);
    WaitForSingleObject(processInfo.hProcess, 3000);
    if (process) CloseHandle(process);
    if (ready) CloseHandle(ready);
    CloseHandle(processInfo.hProcess);
    return result;
}
