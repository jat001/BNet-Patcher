#pragma once

#include "adapter.hpp"
#include "product.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace bnp {

struct AgentProductTarget {
    std::string uid;
    std::string product;
    bool titan = false;
};

enum class AgentEventType { Ready, Protected, ProductError, SessionError, Detached };
struct AgentEvent {
    AgentEventType type = AgentEventType::SessionError;
    std::string uid;
    std::string layer;
    std::string code;
    LocaleList locales;
    bool unchanged = false;
};

struct NativeSessionDiagnostics {
    std::uint32_t rootCalls = 0;
    std::uint32_t overlayCalls = 0;
    std::uint32_t effectiveCalls = 0;
    std::uint32_t rootTargetCalls = 0;
    std::uint32_t overlayTargetCalls = 0;
    std::uint32_t effectiveTargetCalls = 0;
    std::uint32_t queueDrops = 0;
};

class AgentSession {
public:
    using EventCallback = std::function<void(const AgentEvent&)>;

    AgentSession();
    ~AgentSession();
    AgentSession(const AgentSession&) = delete;
    AgentSession& operator=(const AgentSession&) = delete;

    bool start(std::uint32_t pid, const AgentAdapter& adapter,
        const std::vector<AgentProductTarget>& products,
        const std::filesystem::path& agentPath, const std::filesystem::path& payloadPath,
        EventCallback callback, std::string& error);
    void stop();
    bool active() const;
    std::uint32_t pid() const;
    NativeSessionDiagnostics diagnostics() const;

private:
    struct Impl;
    Impl* impl_;
};

} // namespace bnp
