#include "../src/native_protocol.hpp"

#include <Windows.h>
#include <TlHelp32.h>
#include <detours.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

using namespace bnp::native;

static HMODULE g_module = nullptr;
static HANDLE g_mapping = nullptr;
static HANDLE g_stopEvent = nullptr;
static HANDLE g_readyEvent = nullptr;
static HANDLE g_stoppedEvent = nullptr;
static HANDLE g_hostProcess = nullptr;
static SharedBlock* g_shared = nullptr;
static CRITICAL_SECTION g_eventLock;
static bool g_eventLockReady = false;
static volatile LONG g_activeCalls = 0;
static bool g_reported[MAX_PRODUCTS]{};
static char g_lastError[MAX_PRODUCTS][64]{};
static char g_lastErrorLayer[MAX_PRODUCTS][16]{};

struct AgentString {
    unsigned char storage[24];
};
static AgentString g_titanTemplates[10]{};
static std::uint32_t g_generalMask = 3;

static const char* const TITAN_CODES[10] = {
    "enUS", "esMX", "ptBR", "deDE", "esES", "frFR", "ruRU", "koKR", "zhTW", "zhCN"
};

using AppendFn = void(__thiscall*)(void*, const void*, const void*);
using AssignFn = void*(__thiscall*)(void*, const void*);
static AppendFn g_append = nullptr;
static AssignFn g_assign = nullptr;

using RootFn = void(__fastcall*)(void*, void*, void*);
using OverlayFn = void(__fastcall*)(void*, void*, void*, void*);
using EffectiveFn = void*(__fastcall*)(void*, void*, void*, void*, std::uint8_t);
static RootFn g_rootOriginal = nullptr;
static OverlayFn g_overlayOriginal = nullptr;
static EffectiveFn g_effectiveOriginal = nullptr;

struct ActiveCall {
    ActiveCall() { InterlockedIncrement(&g_activeCalls); }
    ~ActiveCall() { InterlockedDecrement(&g_activeCalls); }
};

static void copyText(char* destination, std::size_t capacity, const char* source) {
    if (!destination || !capacity) return;
    if (!source) source = "";
    std::size_t i = 0;
    while (i + 1 < capacity && source[i]) {
        destination[i] = source[i];
        ++i;
    }
    destination[i] = '\0';
}

static bool safeRead(const void* source, void* destination, std::size_t size) {
    if (!source || !destination || size > 4096) return false;
    __try {
        std::memcpy(destination, source, size);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ||
                GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

static bool safeWrite(void* destination, const void* source, std::size_t size) {
    if (!source || !destination || size > 4096) return false;
    __try {
        std::memcpy(destination, source, size);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ||
                GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

static bool readU32(const void* address, std::uint32_t& value) {
    return safeRead(address, &value, sizeof(value));
}

static bool readAgentString(const void* object, char* output, std::size_t outputCapacity) {
    if (!object || !output || outputCapacity < 2 || outputCapacity > 129) return false;
    std::uint32_t size = 0, capacity = 0;
    if (!readU32(static_cast<const unsigned char*>(object) + 16, size) ||
        !readU32(static_cast<const unsigned char*>(object) + 20, capacity) ||
        size >= outputCapacity || size > 128 || capacity > 4096 || capacity < size) return false;
    const void* data = object;
    std::uint32_t pointer = 0;
    if (capacity >= 16) {
        if (!readU32(object, pointer) || !pointer) return false;
        data = reinterpret_cast<const void*>(pointer);
    }
    if (size && !safeRead(data, output, size)) return false;
    output[size] = '\0';
    return true;
}

struct Locales {
    Locale items[MAX_LOCALES];
    std::uint32_t count = 0;
    bool valid = true;
    bool inherit = false;
    std::uint32_t debugFailure = 0;
    std::uint32_t debugBegin = 0;
    std::uint32_t debugEnd = 0;
    std::uint32_t debugCapacity = 0;
    std::uint32_t debugItem = 0;
};

struct PatchResult {
    bool ok = true;
    bool unchanged = false;
    char error[64]{};
    Locales before{};
    Locales after{};
};

static Locales readVector(const void* vector) {
    Locales result;
    std::uint32_t begin = 0, end = 0, capacity = 0;
    if (!readU32(vector, begin) || !readU32(static_cast<const unsigned char*>(vector) + 4, end)) {
        result.valid = false;
        result.debugFailure = 1;
        return result;
    }
    readU32(static_cast<const unsigned char*>(vector) + 8, capacity);
    result.debugBegin = begin;
    result.debugEnd = end;
    result.debugCapacity = capacity;
    if (begin == end) return result;
    if (!begin || !end || end < begin) {
        result.valid = false;
        result.debugFailure = 2;
        return result;
    }
    const auto bytes = end - begin;
    if (bytes % 28 != 0 || bytes / 28 > MAX_LOCALES) {
        result.valid = false;
        result.debugFailure = 3;
        return result;
    }
    result.count = bytes / 28;
    for (std::uint32_t i = 0; i < result.count; ++i) {
        result.debugItem = i;
        const auto item = reinterpret_cast<const void*>(begin + i * 28);
        if (!readAgentString(item, result.items[i].code, sizeof(result.items[i].code)) ||
            !readU32(static_cast<const unsigned char*>(item) + 24, result.items[i].mask) ||
            result.items[i].code[0] == '\0' || result.items[i].mask < 1 || result.items[i].mask > 3) {
            result.valid = false;
            result.debugFailure = 4;
            result.count = 0;
            return result;
        }
    }
    return result;
}

static Locales readDisplayVector(const void* display) {
    std::uint32_t marker = 0;
    if (readU32(display, marker) && marker == 0x3f800000U) {
        std::uint32_t zero[3]{}, seven = 0, eight = 0;
        const bool readable = readU32(static_cast<const unsigned char*>(display) + 12, zero[0]) &&
            readU32(static_cast<const unsigned char*>(display) + 16, zero[1]) &&
            readU32(static_cast<const unsigned char*>(display) + 20, zero[2]) &&
            readU32(static_cast<const unsigned char*>(display) + 24, seven) &&
            readU32(static_cast<const unsigned char*>(display) + 28, eight);
        const auto span = zero[1] >= zero[0] ? zero[1] - zero[0] : 0xffffffffU;
        const bool validStorage = zero[0] && zero[1] >= zero[0] && zero[2] >= zero[1] &&
            span <= 4096 && span % 16 == 0;
        Locales result;
        result.debugBegin = zero[0];
        result.debugEnd = zero[1];
        result.debugCapacity = seven;
        result.debugItem = eight;
        if (readable && validStorage && seven == 7 && eight == 8) {
            result.inherit = true;
        } else {
            result.valid = false;
            result.debugFailure = 5;
        }
        return result;
    }
    return readVector(display);
}

static bool sameSet(const Locales& left, const Locales& right) {
    if (!left.valid || !right.valid || left.count != right.count) return false;
    bool matched[MAX_LOCALES]{};
    for (std::uint32_t i = 0; i < left.count; ++i) {
        bool found = false;
        for (std::uint32_t j = 0; j < right.count; ++j) {
            if (!matched[j] && left.items[i].mask == right.items[j].mask &&
                std::strcmp(left.items[i].code, right.items[j].code) == 0) {
                matched[j] = true;
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

static Locales titanTarget() {
    Locales target;
    target.count = 10;
    for (std::uint32_t i = 0; i < target.count; ++i) {
        copyText(target.items[i].code, sizeof(target.items[i].code), TITAN_CODES[i]);
        target.items[i].mask = 3;
    }
    return target;
}

static PatchResult failure(const char* code, const Locales& before = {}) {
    PatchResult result;
    result.ok = false;
    result.before = before;
    copyText(result.error, sizeof(result.error), code);
    return result;
}

static PatchResult withContext(PatchResult result, const char* prefix) {
    if (!result.before.valid && result.before.debugFailure) {
        char debug[64];
        sprintf_s(debug, sizeof(debug), "%sf%lu/b%08lX/e%08lX/c%08lX/i%lu", prefix,
            result.before.debugFailure, result.before.debugBegin, result.before.debugEnd,
            result.before.debugCapacity, result.before.debugItem);
        copyText(result.error, sizeof(result.error), debug);
        return result;
    }
    char original[64];
    copyText(original, sizeof(original), result.error);
    copyText(result.error, sizeof(result.error), prefix);
    const auto length = std::strlen(result.error);
    copyText(result.error + length, sizeof(result.error) - length, original);
    return result;
}

static void appendLocale(void* vector, std::uint32_t index) {
    g_append(vector, &g_titanTemplates[index], &g_generalMask);
}

static PatchResult patchTitan(void* vector, bool allowEmpty, bool displayObject = false) {
    const auto before = displayObject ? readDisplayVector(vector) : readVector(vector);
    if (!before.valid) return failure("invalid_source_vector", before);
    if (before.inherit) {
        PatchResult result;
        result.unchanged = true;
        result.before = before;
        result.after = before;
        return result;
    }
    const auto target = titanTarget();
    if (sameSet(before, target)) {
        PatchResult result;
        result.unchanged = true;
        result.before = before;
        result.after = before;
        return result;
    }
    if (!before.count && !allowEmpty) {
        PatchResult result;
        result.unchanged = true;
        result.before = before;
        result.after = before;
        return result;
    }
    if (!before.count) {
        for (std::uint32_t i = 0; i < 10; ++i) appendLocale(vector, i);
    } else if (before.count == 1 && std::strcmp(before.items[0].code, "zhCN") == 0 &&
               before.items[0].mask == 3) {
        std::uint32_t first = 0, capacity = 0;
        if (!readU32(vector, first) || !first ||
            !readU32(reinterpret_cast<const void*>(first + 20), capacity) || capacity < 4) {
            return failure("invalid_inline_string", before);
        }
        std::uint32_t data = first;
        if (capacity >= 16 && !readU32(reinterpret_cast<const void*>(first), data)) {
            return failure("invalid_inline_string", before);
        }
        const std::uint32_t size = 4;
        if (!safeWrite(reinterpret_cast<void*>(data), "enUS\0", 5) ||
            !safeWrite(reinterpret_cast<void*>(first + 16), &size, 4)) {
            return failure("titan_string_write_failed", before);
        }
        const std::uint32_t mask = 3;
        safeWrite(reinterpret_cast<void*>(first + 24), &mask, 4);
        for (std::uint32_t i = 1; i < 10; ++i) appendLocale(vector, i);
    } else {
        return failure("unexpected_titan_source", before);
    }
    const auto after = readVector(vector);
    if (!after.valid || !sameSet(after, target)) return failure("target_validation_failed", before);
    PatchResult result;
    result.before = before;
    result.after = after;
    return result;
}

static PatchResult restoreProduct(void* vector, const void* supportedVector, bool effectiveOutput,
    bool displayObject = false) {
    const auto before = displayObject ? readDisplayVector(vector) : readVector(vector);
    const auto supported = readVector(supportedVector);
    if (!before.valid) return failure("display_vector_invalid", before);
    if (!supported.valid) return failure("supported_vector_invalid", supported);
    if (!supported.count) return failure("supported_vector_empty", supported);
    if (before.inherit) {
        PatchResult result;
        result.unchanged = true;
        result.before = before;
        result.after = before;
        return result;
    }
    if (sameSet(before, supported) || (!before.count && !effectiveOutput)) {
        PatchResult result;
        result.unchanged = true;
        result.before = before;
        result.after = before;
        return result;
    }
    if (before.count != 1 || std::strcmp(before.items[0].code, "zhCN") != 0 ||
        before.items[0].mask != 3) {
        return failure("unexpected_product_display_source", before);
    }
    g_assign(vector, supportedVector);
    const auto after = readVector(vector);
    if (!after.valid || !sameSet(after, supported)) return failure("target_validation_failed", before);
    PatchResult result;
    result.before = before;
    result.after = after;
    return result;
}

static int findTarget(const void* configuration) {
    char product[64];
    if (!readAgentString(configuration, product, sizeof(product))) return -1;
    for (std::uint32_t i = 0; i < g_shared->productCount; ++i) {
        if (_stricmp(product, g_shared->products[i].product) == 0) return static_cast<int>(i);
    }
    return -1;
}

static int findTargetForParser(const void* parser) {
    std::uint32_t configuration = 0;
    if (!readU32(parser, configuration) || !configuration) return -1;
    return findTarget(reinterpret_cast<const void*>(configuration));
}

static void report(std::uint32_t index, const char* layer, const PatchResult& result) {
    if (!g_eventLockReady || index >= g_shared->productCount) return;
    EnterCriticalSection(&g_eventLock);
    const auto* product = &g_shared->products[index];
    if (!result.ok) {
        g_reported[index] = false;
        if (std::strcmp(g_lastError[index], result.error) == 0 &&
            std::strcmp(g_lastErrorLayer[index], layer) == 0) {
            LeaveCriticalSection(&g_eventLock);
            return;
        }
        copyText(g_lastError[index], sizeof(g_lastError[index]), result.error);
        copyText(g_lastErrorLayer[index], sizeof(g_lastErrorLayer[index]), layer);
    } else {
        g_lastError[index][0] = '\0';
        g_lastErrorLayer[index][0] = '\0';
        if (g_reported[index]) {
            LeaveCriticalSection(&g_eventLock);
            return;
        }
        g_reported[index] = true;
    }
    const auto pending = g_shared->writeIndex - g_shared->readIndex;
    if (pending >= EVENT_CAPACITY) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_shared->queueDrops));
        LeaveCriticalSection(&g_eventLock);
        return;
    }
    auto& event = g_shared->events[g_shared->writeIndex % EVENT_CAPACITY];
    std::memset(&event, 0, sizeof(event));
    event.kind = result.ok ? EventProtected : EventProductError;
    copyText(event.uid, sizeof(event.uid), product->uid);
    copyText(event.layer, sizeof(event.layer), layer);
    copyText(event.code, sizeof(event.code), result.error);
    event.unchanged = result.unchanged ? 1U : 0U;
    event.localeCount = result.ok && result.after.valid && result.after.count <= MAX_LOCALES
        ? result.after.count : 0U;
    for (std::uint32_t i = 0; i < event.localeCount; ++i) event.locales[i] = result.after.items[i];
    MemoryBarrier();
    ++g_shared->writeIndex;
    LeaveCriticalSection(&g_eventLock);
}

static void applyObjectLayer(void* parser, std::uint32_t index, const char* layer) {
    std::uint32_t configurationAddress = 0;
    if (!readU32(parser, configurationAddress) || !configurationAddress) {
        report(index, layer, failure("empty_product_configuration"));
        return;
    }
    const auto configuration = reinterpret_cast<void*>(configurationAddress);
    const auto supported = static_cast<unsigned char*>(configuration) + g_shared->supportedOffset;
    const auto display = static_cast<unsigned char*>(configuration) + g_shared->displayOffset;
    const bool titan = g_shared->products[index].kind == ProductTitan;
    PatchResult supportedResult;
    PatchResult displayResult;
    if (titan) {
        supportedResult = patchTitan(supported, true);
        displayResult = patchTitan(display, false, true);
    } else {
        supportedResult.before = readVector(supported);
        supportedResult.after = supportedResult.before;
        supportedResult.unchanged = true;
        displayResult = restoreProduct(display, supported, false, true);
    }
    if (!supportedResult.ok) {
        report(index, layer, withContext(supportedResult, titan ? "titan_supported:" : "supported:"));
        return;
    }
    if (!displayResult.ok) {
        report(index, layer, withContext(displayResult, titan ? "titan_display:" : "display:"));
        return;
    }
    PatchResult result;
    result.unchanged = supportedResult.unchanged && displayResult.unchanged;
    result.before = displayResult.before;
    result.after = readVector(titan && displayResult.after.count ? display : supported);
    report(index, layer, result);
}

static void __fastcall rootHook(void* ecx, void* edx, void* json) {
    ActiveCall active;
    int target = findTargetForParser(ecx);
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_shared->rootCalls));
    g_rootOriginal(ecx, edx, json);
    if (target < 0) target = findTargetForParser(ecx);
    if (target >= 0) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_shared->rootTargetCalls));
        applyObjectLayer(ecx, static_cast<std::uint32_t>(target), "root");
    }
}

static void __fastcall overlayHook(void* ecx, void* edx, void* json, void* region) {
    ActiveCall active;
    int target = findTargetForParser(ecx);
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_shared->overlayCalls));
    g_overlayOriginal(ecx, edx, json, region);
    if (target < 0) target = findTargetForParser(ecx);
    if (target >= 0) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_shared->overlayTargetCalls));
        applyObjectLayer(ecx, static_cast<std::uint32_t>(target), "overlay");
    }
}

static void* __fastcall effectiveHook(void* ecx, void* edx, void* output, void* request, std::uint8_t flag) {
    ActiveCall active;
    const auto configuration = static_cast<unsigned char*>(ecx) - g_shared->supportedOffset;
    const int target = findTarget(configuration);
    InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_shared->effectiveCalls));
    void* result = g_effectiveOriginal(ecx, edx, output, request, flag);
    if (target >= 0) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_shared->effectiveTargetCalls));
        const auto supported = configuration + g_shared->supportedOffset;
        const bool titan = g_shared->products[target].kind == ProductTitan;
        const auto patch = titan ? patchTitan(output, true)
            : restoreProduct(output, supported, true);
        report(static_cast<std::uint32_t>(target), "effective", patch);
    }
    return result;
}

static bool verifyBytes(std::uint32_t address, const unsigned char* expected, std::size_t size) {
    unsigned char actual[16]{};
    return size <= sizeof(actual) && safeRead(reinterpret_cast<const void*>(address), actual, size) &&
        std::memcmp(actual, expected, size) == 0;
}

static bool verifyRuntime() {
    const auto base = g_shared->agentBase;
    static const unsigned char root[]{0x6a, 0x20, 0xb8};
    static const unsigned char overlay[]{0x68, 0xb0, 0, 0, 0, 0xb8};
    static const unsigned char effective[]{0x68, 0x98, 0, 0, 0, 0xb8};
    static const unsigned char append[]{0x55, 0x8b, 0xec, 0x8b, 0x41, 0x04, 0x3b, 0x41};
    static const unsigned char assign[]{0x55, 0x8b, 0xec, 0x56, 0x8b, 0xf1, 0x8b, 0x4d, 0x08};
    return verifyBytes(base + g_shared->rootRva, root, sizeof(root)) &&
        verifyBytes(base + g_shared->overlayRva, overlay, sizeof(overlay)) &&
        verifyBytes(base + g_shared->effectiveRva, effective, sizeof(effective)) &&
        verifyBytes(base + g_shared->appendRva, append, sizeof(append)) &&
        verifyBytes(base + g_shared->assignRva, assign, sizeof(assign));
}

static void prepareTemplates() {
    for (std::uint32_t i = 0; i < 10; ++i) {
        std::memset(&g_titanTemplates[i], 0, sizeof(g_titanTemplates[i]));
        const auto length = std::strlen(TITAN_CODES[i]);
        std::memcpy(g_titanTemplates[i].storage, TITAN_CODES[i], length + 1);
        const auto size = static_cast<std::uint32_t>(length);
        const std::uint32_t capacity = 15;
        std::memcpy(g_titanTemplates[i].storage + 16, &size, 4);
        std::memcpy(g_titanTemplates[i].storage + 20, &capacity, 4);
    }
}

static void setState(std::uint32_t state) {
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_shared->state), static_cast<LONG>(state));
}

static void setError(const char* code) {
    copyText(g_shared->error, sizeof(g_shared->error), code);
    MemoryBarrier();
    setState(StateError);
    SetEvent(g_readyEvent);
}

struct ThreadUpdates {
    HANDLE handles[256]{};
    std::uint32_t count = 0;
};

static void closeThreadUpdates(ThreadUpdates& updates) {
    for (std::uint32_t i = 0; i < updates.count; ++i) CloseHandle(updates.handles[i]);
    updates.count = 0;
}

static LONG updateAgentThreads(ThreadUpdates& updates) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return static_cast<LONG>(GetLastError());
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    LONG status = NO_ERROR;
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != GetCurrentProcessId()) continue;
            if (entry.th32ThreadID == GetCurrentThreadId()) {
                status = DetourUpdateThread(GetCurrentThread());
                if (status != NO_ERROR) break;
                continue;
            }
            HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                THREAD_SET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
            if (!thread) {
                if (GetLastError() == ERROR_INVALID_PARAMETER) continue; // Thread exited after the snapshot.
                status = static_cast<LONG>(GetLastError());
                break;
            }
            status = DetourUpdateThread(thread);
            if (status != NO_ERROR) {
                CloseHandle(thread);
                break;
            }
            if (updates.count >= 256) {
                CloseHandle(thread);
                status = ERROR_BUFFER_OVERFLOW;
                break;
            }
            updates.handles[updates.count++] = thread;
        } while (Thread32Next(snapshot, &entry));
    } else {
        status = static_cast<LONG>(GetLastError());
    }
    CloseHandle(snapshot);
    return status;
}

static LONG attachHooks() {
    const auto base = g_shared->agentBase;
    g_rootOriginal = reinterpret_cast<RootFn>(base + g_shared->rootRva);
    g_overlayOriginal = reinterpret_cast<OverlayFn>(base + g_shared->overlayRva);
    g_effectiveOriginal = reinterpret_cast<EffectiveFn>(base + g_shared->effectiveRva);
    LONG status = DetourTransactionBegin();
    if (status != NO_ERROR) return status;
    ThreadUpdates updates;
    status = updateAgentThreads(updates);
    if (status == NO_ERROR) status = DetourAttach(&(PVOID&)g_rootOriginal, rootHook);
    if (status == NO_ERROR) status = DetourAttach(&(PVOID&)g_overlayOriginal, overlayHook);
    if (status == NO_ERROR) status = DetourAttach(&(PVOID&)g_effectiveOriginal, effectiveHook);
    if (status != NO_ERROR) {
        DetourTransactionAbort();
        closeThreadUpdates(updates);
        return status;
    }
    status = DetourTransactionCommit();
    closeThreadUpdates(updates);
    return status;
}

static LONG detachHooks() {
    LONG status = DetourTransactionBegin();
    if (status != NO_ERROR) return status;
    ThreadUpdates updates;
    status = updateAgentThreads(updates);
    if (status == NO_ERROR) status = DetourDetach(&(PVOID&)g_rootOriginal, rootHook);
    if (status == NO_ERROR) status = DetourDetach(&(PVOID&)g_overlayOriginal, overlayHook);
    if (status == NO_ERROR) status = DetourDetach(&(PVOID&)g_effectiveOriginal, effectiveHook);
    if (status != NO_ERROR) {
        DetourTransactionAbort();
        closeThreadUpdates(updates);
        return status;
    }
    status = DetourTransactionCommit();
    closeThreadUpdates(updates);
    return status;
}

static void closeHandles() {
    if (g_hostProcess) CloseHandle(g_hostProcess);
    if (g_stopEvent) CloseHandle(g_stopEvent);
    if (g_readyEvent) CloseHandle(g_readyEvent);
    if (g_stoppedEvent) CloseHandle(g_stoppedEvent);
    if (g_shared) UnmapViewOfFile(g_shared);
    if (g_mapping) CloseHandle(g_mapping);
    g_hostProcess = g_stopEvent = g_readyEvent = g_stoppedEvent = nullptr;
    g_shared = nullptr;
    g_mapping = nullptr;
}

static DWORD WINAPI worker(void*) {
    if (g_shared->abiVersion != ABI_VERSION || g_shared->size != sizeof(SharedBlock) ||
        g_shared->state != StateConfigReady || g_shared->agentPid != GetCurrentProcessId() ||
        !g_shared->productCount || g_shared->productCount > MAX_PRODUCTS ||
        g_shared->elementSize != 28 || g_shared->maskOffset != 24) {
        setError("native_config_invalid");
        SetEvent(g_stoppedEvent);
        closeHandles();
        FreeLibraryAndExitThread(g_module, 0);
    }
    setState(StateAttaching);
    InitializeCriticalSection(&g_eventLock);
    g_eventLockReady = true;
    prepareTemplates();
    g_hostProcess = OpenProcess(SYNCHRONIZE, FALSE, g_shared->hostPid);
    if (!g_hostProcess) {
        setError("native_host_watchdog_unavailable");
        SetEvent(g_stoppedEvent);
        if (g_eventLockReady) DeleteCriticalSection(&g_eventLock);
        closeHandles();
        FreeLibraryAndExitThread(g_module, 0);
    }
    const auto base = g_shared->agentBase;
    g_append = reinterpret_cast<AppendFn>(base + g_shared->appendRva);
    g_assign = reinterpret_cast<AssignFn>(base + g_shared->assignRva);
    if (!verifyRuntime()) {
        setError("native_runtime_prologue_mismatch");
        SetEvent(g_stoppedEvent);
        DeleteCriticalSection(&g_eventLock);
        closeHandles();
        FreeLibraryAndExitThread(g_module, 0);
    }
    const LONG attached = attachHooks();
    if (attached != NO_ERROR) {
        copyText(g_shared->error, sizeof(g_shared->error), "native_detour_attach_failed:");
        const auto length = std::strlen(g_shared->error);
        _itoa_s(attached, g_shared->error + length, sizeof(g_shared->error) - length, 10);
        MemoryBarrier();
        setState(StateError);
        SetEvent(g_readyEvent);
        SetEvent(g_stoppedEvent);
        DeleteCriticalSection(&g_eventLock);
        closeHandles();
        FreeLibraryAndExitThread(g_module, 0);
    }
    setState(StateReady);
    SetEvent(g_readyEvent);
    HANDLE waits[]{g_stopEvent, g_hostProcess};
    WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    const LONG detached = detachHooks();
    if (detached != NO_ERROR) {
        copyText(g_shared->error, sizeof(g_shared->error), "native_detour_detach_failed");
        setState(StateError);
        SetEvent(g_stoppedEvent);
        return 1; // Keep code, trampolines, IPC and locks alive; unloading could crash Agent.
    }
    for (unsigned i = 0; i < 300 && g_activeCalls != 0; ++i) Sleep(10);
    if (g_activeCalls != 0) {
        copyText(g_shared->error, sizeof(g_shared->error), "native_active_hook_drain_timeout");
        setState(StateError);
        SetEvent(g_stoppedEvent);
        return 1; // A call may still be executing plugin code.
    }
    setState(StateStopped);
    SetEvent(g_stoppedEvent);
    DeleteCriticalSection(&g_eventLock);
    g_eventLockReady = false;
    closeHandles();
    FreeLibraryAndExitThread(g_module, 0);
}

static void objectName(wchar_t* output, std::size_t capacity, const wchar_t* prefix, const wchar_t* suffix) {
    swprintf_s(output, capacity, L"%ls%lu%ls", prefix, GetCurrentProcessId(), suffix);
}

} // namespace

BOOL APIENTRY DllMain(HMODULE instance, DWORD reason, void*) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    g_module = instance;
    DisableThreadLibraryCalls(instance);
    wchar_t name[96];
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Shared.", L"");
    g_mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (!g_mapping) return FALSE;
    g_shared = static_cast<SharedBlock*>(MapViewOfFile(g_mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(SharedBlock)));
    if (!g_shared) {
        closeHandles();
        return FALSE;
    }
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Stop.", L"");
    g_stopEvent = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Ready.", L"");
    g_readyEvent = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Stopped.", L"");
    g_stoppedEvent = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
    if (!g_stopEvent || !g_readyEvent || !g_stoppedEvent) {
        closeHandles();
        return FALSE;
    }
    HANDLE thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    if (!thread) {
        closeHandles();
        return FALSE;
    }
    CloseHandle(thread);
    return TRUE;
}
