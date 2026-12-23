#include "agent.hpp"

#include "native_injector.hpp"
#include "native_protocol.hpp"
#include "utility.hpp"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace bnp {
namespace {

void objectName(wchar_t* output, std::size_t capacity, const wchar_t* prefix, std::uint32_t pid) {
    swprintf_s(output, capacity, L"%ls%lu", prefix, static_cast<unsigned long>(pid));
}

bool validPayload(const std::filesystem::path& path) {
    return native::validX86DllFile(path);
}

} // namespace

struct AgentSession::Impl {
    std::uint32_t processId = 0;
    HANDLE process = nullptr;
    HANDLE mapping = nullptr;
    HANDLE stopEvent = nullptr;
    HANDLE readyEvent = nullptr;
    HANDLE stoppedEvent = nullptr;
    native::SharedBlock* shared = nullptr;
    std::atomic<bool> loaded = false;
    std::atomic<bool> stopping = false;
    bool unusable = false;
    std::thread monitor;
    EventCallback callback;
    std::mutex callbackMutex;

    void emit(const AgentEvent& event) {
        std::lock_guard lock(callbackMutex);
        if (callback) callback(event);
    }

    void drainEvents() {
        if (!shared) return;
        while (shared->readIndex != shared->writeIndex) {
            const auto pending = shared->writeIndex - shared->readIndex;
            if (!pending || pending > native::EVENT_CAPACITY) {
                AgentEvent event;
                event.type = AgentEventType::SessionError;
                event.code = "native_event_queue_corrupt";
                loaded = false;
                emit(event);
                return;
            }
            const auto& source = shared->events[shared->readIndex % native::EVENT_CAPACITY];
            AgentEvent event;
            event.uid = std::string(source.uid, strnlen_s(source.uid, sizeof(source.uid)));
            event.layer = std::string(source.layer, strnlen_s(source.layer, sizeof(source.layer)));
            event.code = std::string(source.code, strnlen_s(source.code, sizeof(source.code)));
            event.unchanged = source.unchanged != 0;
            if (source.kind == native::EventProtected) {
                event.type = AgentEventType::Protected;
                if (source.localeCount > native::MAX_LOCALES) {
                    event.type = AgentEventType::SessionError;
                    event.code = "native_event_locale_count_invalid";
                }
                for (std::uint32_t i = 0; i < source.localeCount && i < native::MAX_LOCALES; ++i) {
                    const auto code = std::string(source.locales[i].code,
                        strnlen_s(source.locales[i].code, sizeof(source.locales[i].code)));
                    if (!code.empty() && source.locales[i].mask >= 1 && source.locales[i].mask <= 3) {
                        event.locales = mergeLocale(std::move(event.locales), code, source.locales[i].mask);
                    }
                }
            } else if (source.kind == native::EventProductError) {
                event.type = AgentEventType::ProductError;
            } else {
                event.type = AgentEventType::SessionError;
                event.code = "native_event_kind_invalid";
            }
            MemoryBarrier();
            ++shared->readIndex;
            emit(event);
            if (event.type == AgentEventType::SessionError) {
                loaded = false;
                return;
            }
        }
    }

    void run() {
        AgentEvent ready;
        ready.type = AgentEventType::Ready;
        emit(ready);
        while (!stopping.load()) {
            drainEvents();
            if (!loaded.load()) return;
            if (!process || WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
                loaded = false;
                AgentEvent event;
                event.type = AgentEventType::Detached;
                event.code = "agent_session_detached";
                emit(event);
                return;
            }
            if (shared && shared->state == native::StateError) {
                loaded = false;
                AgentEvent event;
                event.type = AgentEventType::SessionError;
                event.code = std::string(shared->error, strnlen_s(shared->error, sizeof(shared->error)));
                if (event.code.empty()) event.code = "native_plugin_error";
                emit(event);
                return;
            }
            if (shared && shared->state == native::StateStopped) {
                loaded = false;
                AgentEvent event;
                event.type = AgentEventType::SessionError;
                event.code = "native_plugin_stopped_unexpectedly";
                emit(event);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    void closeHandles() {
        if (shared) UnmapViewOfFile(shared);
        if (mapping) CloseHandle(mapping);
        if (stopEvent) CloseHandle(stopEvent);
        if (readyEvent) CloseHandle(readyEvent);
        if (stoppedEvent) CloseHandle(stoppedEvent);
        if (process) CloseHandle(process);
        shared = nullptr;
        mapping = stopEvent = readyEvent = stoppedEvent = process = nullptr;
    }
};

AgentSession::AgentSession() : impl_(new Impl) {}
AgentSession::~AgentSession() { stop(); delete impl_; }

bool AgentSession::start(std::uint32_t pid, const AgentAdapter& adapter,
    const std::vector<AgentProductTarget>& products,
    const std::filesystem::path& agentPath, const std::filesystem::path& payloadPath,
    EventCallback callback, std::string& error) {
    stop();
    if (impl_->unusable) {
        error = "native_session_unusable_after_detach_failure";
        return false;
    }
    if (products.empty() || products.size() > native::MAX_PRODUCTS || !validPayload(payloadPath)) {
        error = "native_payload_or_target_config_invalid";
        return false;
    }
    impl_->processId = pid;
    {
        std::lock_guard lock(impl_->callbackMutex);
        impl_->callback = std::move(callback);
    }
    impl_->stopping = false;
    impl_->process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
        PROCESS_VM_WRITE | PROCESS_VM_OPERATION | SYNCHRONIZE, FALSE, pid);
    if (!impl_->process) {
        error = "native_agent_open_failed:" + std::to_string(GetLastError());
        stop();
        return false;
    }
    USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN, nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
    if (!IsWow64Process2(impl_->process, &processMachine, &nativeMachine) || processMachine != IMAGE_FILE_MACHINE_I386) {
        error = "native_agent_not_x86";
        stop();
        return false;
    }
    std::uint32_t agentBase = 0, loadLibrary = 0;
    if (!native::resolveAgentAddresses(pid, agentPath, agentBase, loadLibrary, error)) {
        stop();
        return false;
    }
    wchar_t name[96];
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Shared.", pid);
    impl_->mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
        sizeof(native::SharedBlock), name);
    if (!impl_->mapping || GetLastError() == ERROR_ALREADY_EXISTS) {
        error = "native_shared_mapping_create_failed:" + std::to_string(GetLastError());
        stop();
        return false;
    }
    impl_->shared = static_cast<native::SharedBlock*>(MapViewOfFile(
        impl_->mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(native::SharedBlock)));
    if (!impl_->shared) {
        error = "native_shared_mapping_view_failed:" + std::to_string(GetLastError());
        stop();
        return false;
    }
    std::memset(impl_->shared, 0, sizeof(native::SharedBlock));
    auto& shared = *impl_->shared;
    shared.abiVersion = native::ABI_VERSION;
    shared.size = sizeof(native::SharedBlock);
    shared.hostPid = GetCurrentProcessId();
    shared.agentPid = pid;
    shared.agentBase = agentBase;
    shared.rootRva = adapter.functions.at("json_root");
    shared.overlayRva = adapter.functions.at("json_overlay");
    shared.effectiveRva = adapter.functions.at("effective_display");
    shared.appendRva = adapter.appendRva;
    shared.assignRva = adapter.vectorAssignRva;
    shared.supportedOffset = adapter.supportedOffset;
    shared.displayOffset = adapter.displayOffset;
    shared.elementSize = adapter.elementSize;
    shared.maskOffset = adapter.maskOffset;
    shared.productCount = static_cast<std::uint32_t>(products.size());
    for (std::size_t i = 0; i < products.size(); ++i) {
        strncpy_s(shared.products[i].uid, products[i].uid.c_str(), _TRUNCATE);
        strncpy_s(shared.products[i].product, products[i].product.c_str(), _TRUNCATE);
        shared.products[i].kind = products[i].titan ? native::ProductTitan : native::ProductOther;
    }
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Stop.", pid);
    impl_->stopEvent = CreateEventW(nullptr, TRUE, FALSE, name);
    const auto stopEventError = GetLastError();
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Ready.", pid);
    impl_->readyEvent = CreateEventW(nullptr, TRUE, FALSE, name);
    const auto readyEventError = GetLastError();
    objectName(name, 96, L"Local\\BNet-Patcher.Native.Stopped.", pid);
    impl_->stoppedEvent = CreateEventW(nullptr, TRUE, FALSE, name);
    const auto stoppedEventError = GetLastError();
    if (!impl_->stopEvent || !impl_->readyEvent || !impl_->stoppedEvent ||
        stopEventError == ERROR_ALREADY_EXISTS || readyEventError == ERROR_ALREADY_EXISTS ||
        stoppedEventError == ERROR_ALREADY_EXISTS) {
        error = "native_event_create_failed:" + std::to_string(GetLastError());
        stop();
        return false;
    }
    MemoryBarrier();
    shared.state = native::StateConfigReady;
    std::uint32_t payloadBase = 0;
    if (!native::injectX86Dll(impl_->process, payloadPath, loadLibrary, payloadBase, error)) {
        SetEvent(impl_->stopEvent);
        stop();
        return false;
    }
    HANDLE waits[]{impl_->readyEvent, impl_->process};
    const auto wait = WaitForMultipleObjects(2, waits, FALSE, 6000);
    if (wait != WAIT_OBJECT_0 || shared.state != native::StateReady) {
        error = std::string(shared.error, strnlen_s(shared.error, sizeof(shared.error)));
        if (error.empty()) error = wait == WAIT_TIMEOUT ? "native_plugin_ready_timeout" : "native_plugin_ready_failed";
        SetEvent(impl_->stopEvent);
        stop();
        return false;
    }
    impl_->loaded = true;
    impl_->monitor = std::thread([this]() { impl_->run(); });
    return true;
}

void AgentSession::stop() {
    impl_->stopping = true;
    impl_->loaded = false;
    {
        std::lock_guard lock(impl_->callbackMutex);
        impl_->callback = {};
    }
    if (impl_->stopEvent) SetEvent(impl_->stopEvent);
    const bool waitForPlugin = impl_->shared &&
        (impl_->shared->state == native::StateAttaching || impl_->shared->state == native::StateReady);
    if (impl_->stoppedEvent && waitForPlugin && impl_->process &&
        WaitForSingleObject(impl_->process, 0) != WAIT_OBJECT_0) {
        const auto wait = WaitForSingleObject(impl_->stoppedEvent, 5000);
        if (wait != WAIT_OBJECT_0 || impl_->shared->state == native::StateError) impl_->unusable = true;
    }
    if (impl_->monitor.joinable()) {
        if (std::this_thread::get_id() == impl_->monitor.get_id()) impl_->monitor.detach();
        else impl_->monitor.join();
    }
    impl_->closeHandles();
    impl_->processId = 0;
}

bool AgentSession::active() const { return impl_->loaded.load(); }
std::uint32_t AgentSession::pid() const { return impl_->processId; }
NativeSessionDiagnostics AgentSession::diagnostics() const {
    NativeSessionDiagnostics result;
    if (!impl_->shared) return result;
    result.rootCalls = impl_->shared->rootCalls;
    result.overlayCalls = impl_->shared->overlayCalls;
    result.effectiveCalls = impl_->shared->effectiveCalls;
    result.rootTargetCalls = impl_->shared->rootTargetCalls;
    result.overlayTargetCalls = impl_->shared->overlayTargetCalls;
    result.effectiveTargetCalls = impl_->shared->effectiveTargetCalls;
    result.queueDrops = impl_->shared->queueDrops;
    return result;
}

} // namespace bnp
