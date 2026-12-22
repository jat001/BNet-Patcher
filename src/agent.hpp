#pragma once

#include "adapter.hpp"
#include "agent_script.hpp"
#include "product.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace bnp {

enum class AgentEventType { Ready, Protected, ProductError, ScriptError, Detached };
struct AgentEvent {
    AgentEventType type = AgentEventType::ScriptError;
    std::string uid;
    std::string layer;
    std::string code;
    LocaleList locales;
    bool unchanged = false;
};

class AgentSession {
public:
    using EventCallback = std::function<void(const AgentEvent&)>;

    AgentSession();
    ~AgentSession();
    AgentSession(const AgentSession&) = delete;
    AgentSession& operator=(const AgentSession&) = delete;

    bool start(std::uint32_t pid, const AgentAdapter& adapter,
        const std::vector<ScriptProduct>& products, EventCallback callback, std::string& error);
    void stop();
    bool active() const;
    std::uint32_t pid() const;

private:
    struct Impl;
    Impl* impl_;
};

} // namespace bnp
