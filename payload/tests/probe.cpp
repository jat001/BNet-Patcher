#include <Windows.h>
#include <cstdio>

BOOL APIENTRY DllMain(HMODULE, DWORD reason, void*) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    wchar_t name[96];
    swprintf_s(name, 96, L"Local\\BNet-Patcher.NativeProbe.%lu", GetCurrentProcessId());
    HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
    if (!event) return FALSE;
    const BOOL result = SetEvent(event);
    CloseHandle(event);
    return result;
}
