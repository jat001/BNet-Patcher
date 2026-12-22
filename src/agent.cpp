#include "agent.hpp"

#include "utility.hpp"

#include <frida-core.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <mutex>

namespace bnp {

struct AgentSession::Impl {
    FridaDeviceManager* manager = nullptr;
    FridaDevice* device = nullptr;
    FridaSession* session = nullptr;
    FridaScriptOptions* options = nullptr;
    FridaScript* script = nullptr;
    std::uint32_t processId = 0;
    bool loaded = false;
    EventCallback callback;
    bool stopping = false;
    std::mutex callbackMutex;

    static void onDetached(FridaSession*, FridaSessionDetachReason, FridaCrash*, gpointer userData) {
        auto* self = static_cast<Impl*>(userData);
        {
            std::lock_guard lock(self->callbackMutex);
            if (self->stopping) return;
        }
        onMessage(nullptr, R"({"type":"send","payload":{"kind":"detached"}})", nullptr, userData);
    }

    static void onMessage(FridaScript*, const gchar* message, GBytes*, gpointer userData) {
        auto* self = static_cast<Impl*>(userData);
        AgentEvent event;
        try {
            const auto root = nlohmann::json::parse(message);
            if (root.value("type", "") == "error") {
                event.type = AgentEventType::ScriptError;
                event.code = redactPaths(root.value("description", "script_error")).substr(0, 256);
            } else if (root.value("type", "") == "send" && root.contains("payload")) {
                const auto& payload = root["payload"];
                const auto kind = payload.value("kind", "");
                event.uid = payload.value("uid", "");
                event.layer = payload.value("layer", "");
                event.code = redactPaths(payload.value("code", "")).substr(0, 256);
                event.unchanged = payload.value("unchanged", false);
                if (kind == "ready") event.type = AgentEventType::Ready;
                else if (kind == "product-protected") {
                    event.type = AgentEventType::Protected;
                    if (payload.contains("locales") && payload["locales"].is_array()) {
                        for (const auto& locale : payload["locales"]) {
                            const auto code = locale.value("locale", "");
                            const auto mask = locale.value("mask", 0U);
                            if (!code.empty() && mask >= 1 && mask <= 3) {
                                event.locales = mergeLocale(std::move(event.locales), code, mask);
                            }
                        }
                    }
                } else if (kind == "product-error") event.type = AgentEventType::ProductError;
                else if (kind == "detached") {
                    event.type = AgentEventType::Detached;
                    event.code = "agent_session_detached";
                }
                else return;
            } else return;
        } catch (const nlohmann::json::exception&) {
            event.type = AgentEventType::ScriptError;
            event.code = "invalid_script_message";
        }
        std::lock_guard lock(self->callbackMutex);
        if (self->callback) self->callback(event);
    }
};

namespace {

std::string consumeError(GError* error, std::string_view fallback) {
    if (!error) return std::string(fallback);
    const std::string result = redactPaths(error->message).substr(0, 256);
    g_error_free(error);
    return result;
}

} // namespace

AgentSession::AgentSession() : impl_(new Impl) {}
AgentSession::~AgentSession() { stop(); delete impl_; }

bool AgentSession::start(std::uint32_t pid, const AgentAdapter& adapter,
    const std::vector<ScriptProduct>& products, EventCallback callback, std::string& error) {
    stop();
    impl_->processId = pid;
    {
        std::lock_guard lock(impl_->callbackMutex);
        impl_->callback = std::move(callback);
        impl_->stopping = false;
    }
    GError* fridaError = nullptr;
    impl_->manager = frida_device_manager_new();
    impl_->device = frida_device_manager_get_device_by_type_sync(
        impl_->manager, FRIDA_DEVICE_TYPE_LOCAL, 3000, nullptr, &fridaError);
    if (!impl_->device) {
        error = consumeError(fridaError, "frida_local_device_unavailable");
        stop();
        return false;
    }
    FridaSessionOptions* attachOptions = frida_session_options_new();
    frida_session_options_set_realm(attachOptions, FRIDA_REALM_NATIVE);
    impl_->session = frida_device_attach_sync(impl_->device, pid, attachOptions, nullptr, &fridaError);
    g_object_unref(attachOptions);
    if (!impl_->session) {
        error = consumeError(fridaError, "agent_attach_failed");
        stop();
        return false;
    }
    g_signal_connect(impl_->session, "detached", G_CALLBACK(Impl::onDetached), impl_);
    const auto source = buildAgentScript(adapter, products);
    impl_->options = frida_script_options_new();
    frida_script_options_set_name(impl_->options, "bnet-patcher");
    frida_script_options_set_runtime(impl_->options, FRIDA_SCRIPT_RUNTIME_QJS);
    impl_->script = frida_session_create_script_sync(
        impl_->session, source.c_str(), impl_->options, nullptr, &fridaError);
    if (!impl_->script) {
        error = consumeError(fridaError, "agent_script_create_failed");
        stop();
        return false;
    }
    g_signal_connect(impl_->script, "message", G_CALLBACK(Impl::onMessage), impl_);
    frida_script_load_sync(impl_->script, nullptr, &fridaError);
    if (fridaError) {
        error = consumeError(fridaError, "agent_script_load_failed");
        stop();
        return false;
    }
    impl_->loaded = true;
    return true;
}

void AgentSession::stop() {
    {
        std::lock_guard lock(impl_->callbackMutex);
        impl_->stopping = true;
        impl_->callback = {};
    }
    if (impl_->script) {
        if (impl_->loaded) frida_script_unload_sync(impl_->script, nullptr, nullptr);
        frida_unref(impl_->script);
        impl_->script = nullptr;
    }
    if (impl_->options) {
        g_object_unref(impl_->options);
        impl_->options = nullptr;
    }
    if (impl_->session) {
        frida_session_detach_sync(impl_->session, nullptr, nullptr);
        frida_unref(impl_->session);
        impl_->session = nullptr;
    }
    if (impl_->device) {
        frida_unref(impl_->device);
        impl_->device = nullptr;
    }
    if (impl_->manager) {
        frida_device_manager_close_sync(impl_->manager, nullptr, nullptr);
        frida_unref(impl_->manager);
        impl_->manager = nullptr;
    }
    impl_->loaded = false;
    impl_->processId = 0;
}

bool AgentSession::active() const { return impl_->loaded; }
std::uint32_t AgentSession::pid() const { return impl_->processId; }

} // namespace bnp
