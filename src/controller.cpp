#include "controller.hpp"

#include "agent.hpp"
#include "i18n.hpp"
#include "logger.hpp"
#include "process.hpp"
#include "utility.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <sstream>

namespace bnp {
namespace {

nlohmann::json localeJson(const LocaleList& locales) {
    nlohmann::json result = nlohmann::json::array();
    for (const auto& locale : locales) result.push_back({{"locale", locale.code}, {"mask", locale.mask}});
    return result;
}

std::string policyActionName(PolicyAction action) {
    switch (action) {
    case PolicyAction::Patch: return "PATCH";
    case PolicyAction::SkipGlobal: return "SKIP_GLOBAL";
    case PolicyAction::SkipReadOnly: return "SKIP_READ_ONLY";
    case PolicyAction::SkipUnknown: return "SKIP_UNKNOWN";
    case PolicyAction::Error: return "ERROR";
    }
    return "SKIP_UNKNOWN";
}

std::string targetFingerprint(const std::vector<AgentProductTarget>& products) {
    std::string result;
    for (const auto& product : products) {
        result += product.uid + "|" + product.product + "|" + (product.titan ? "titan" : "other") + ";";
    }
    return result;
}

bool needsTarget(const ProductSnapshot& product) {
    return evaluatePolicy(product).action == PolicyAction::Patch;
}

bool isLoggableProfileId(const std::string& value) {
    if (value.size() != 16) return false;
    for (const char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

} // namespace

Controller::Controller(std::filesystem::path executableDirectory, Settings settings)
    : executableDirectory_(std::move(executableDirectory)), settings_(std::move(settings)),
      paused_(!settings_.protectionEnabled) {
    accountDeps_ = AccountDeps::createDefault(executableDirectory_);
    snapshot_.paused = paused_.load();
}

Controller::~Controller() { stop(); }

void Controller::start() {
    if (worker_.joinable()) return;
    worker_ = std::thread(&Controller::run, this);
}

void Controller::stop() {
    if (stopping_.exchange(true)) {
        if (worker_.joinable() && std::this_thread::get_id() != worker_.get_id()) worker_.join();
        return;
    }
    {
        std::lock_guard lock(snapshotMutex_);
        snapshot_.exiting = true;
        snapshot_.overall = OverallStatus::Gray;
    }
    if (worker_.joinable() && std::this_thread::get_id() != worker_.get_id()) worker_.join();
}

void Controller::requestRescan() { rescan_ = true; }
void Controller::setPaused(bool paused) {
    paused_ = paused;
    rescan_ = true;
}
bool Controller::paused() const { return paused_.load(); }
AppSnapshot Controller::snapshot() const {
    std::lock_guard lock(snapshotMutex_);
    return snapshot_;
}
const std::filesystem::path& Controller::executableDirectory() const { return executableDirectory_; }

bool Controller::requestAccountSwitch(const std::string& accountId) {
    if (accountId.size() != 16) return false;
    if (accountSwitchBusy_.load()) return false;
    {
        std::lock_guard reqLock(accountRequestMutex_);
        if (!pendingSwitchAccountId_.empty() || accountSwitchBusy_.load()) return false;
        pendingSwitchAccountId_ = accountId;
        accountSwitchBusy_.store(true);
    }
    {
        std::lock_guard snapLock(snapshotMutex_);
        snapshot_.accounts.busy = true;
        snapshot_.accounts.statusTextId = StrId::AccountStatusSwitching;
        snapshot_.accounts.statusTextArg0.clear();
        snapshot_.accounts.statusTextArg1.clear();
        snapshot_.accounts.statusText = trUtf8(StrId::AccountStatusSwitching);
        snapshot_.accounts.lastResultKind.clear();
    }
    rescan_ = true; // Wakes the worker loop within one 25 ms sleep step.
    return true;
}

AccountOpResult Controller::captureAccountByLogin(const std::string& loginName, const std::string& alias,
    const std::string& battleTag, std::uint64_t accountLo) {
    return runAccountCapture([this, loginName, alias, battleTag, accountLo] {
        CaptureOptions options;
        options.alias = alias;
        options.battleTag = battleTag;
        options.accountLo = accountLo;
        options.explicitBattleTag = true;
        return bnp::captureAccountByLogin(accountDeps_, loginName, options);
    }, false, accountIdForLogin(loginName));
}

AccountOpResult Controller::capturePrimaryAccount() {
    const std::string primaryLogin = snapshot().accounts.primaryLogin;
    return runAccountCapture([this] {
        return bnp::capturePrimaryAccountSnapshot(accountDeps_);
    }, true, accountIdForLogin(primaryLogin));
}

AccountOpResult Controller::deleteAccountSnapshot(const std::string& accountId) {
    if (accountSwitchBusy_.load()) {
        return makeAccountOpResult(false, "account_switch_busy", StrId::AccountMsgSwitchBusy);
    }
    std::lock_guard opLock(accountOpMutex_);
    if (accountSwitchBusy_.load()) {
        return makeAccountOpResult(false, "account_switch_busy", StrId::AccountMsgSwitchBusy);
    }
    const auto result = bnp::deleteAccountSnapshot(accountDeps_, accountId);
    auto fresh = queryAccountState(accountDeps_);
    Logger logger(executableDirectory_ / L"logs", settings_.logMaximumBytes, settings_.logRetainedFiles);
    nlohmann::json logDetails{{"result_code", result.code}, {"ok", result.ok}};
    if (isLoggableProfileId(accountId)) logDetails["profile_id"] = accountId;
    logger.log("account_delete_finished", logDetails);
    {
        std::lock_guard snapLock(snapshotMutex_);
        fresh.busy = accountSwitchBusy_.load();
        fresh.statusTextId = result.messageId;
        fresh.statusTextArg0 = result.messageArg0;
        fresh.statusTextArg1 = result.messageArg1;
        fresh.statusText = result.message;
        fresh.lastResultKind = result.ok ? "success"
            : (result.code == "snapshot_not_found" ? "warning" : "error");
        fresh.lastResultTime = utcNow();
        snapshot_.accounts = std::move(fresh);
    }
    return result;
}

BattleTagSuggestion Controller::suggestBattleTag(const std::string& loginName) {
    return bnp::suggestBattleTagForLogin(accountDeps_, loginName);
}

AccountOpResult Controller::runAccountCapture(const std::function<AccountOpResult()>& action,
    bool primaryOnly, const std::string& knownLogId) {
    if (accountSwitchBusy_.load()) {
        return makeAccountOpResult(false, "account_switch_busy", StrId::AccountMsgSwitchBusy);
    }
    std::lock_guard opLock(accountOpMutex_);
    if (accountSwitchBusy_.load()) {
        return makeAccountOpResult(false, "account_switch_busy", StrId::AccountMsgSwitchBusy);
    }
    const auto result = action();
    auto fresh = queryAccountState(accountDeps_);
    Logger logger(executableDirectory_ / L"logs", settings_.logMaximumBytes, settings_.logRetainedFiles);
    nlohmann::json logDetails{{"result_code", result.code}, {"ok", result.ok}};
    if (!knownLogId.empty()) logDetails["profile_id"] = knownLogId;
    logger.log("account_capture_finished", logDetails);
    (void)primaryOnly;
    {
        std::lock_guard snapLock(snapshotMutex_);
        fresh.busy = accountSwitchBusy_.load();
        fresh.statusTextId = result.messageId;
        fresh.statusTextArg0 = result.messageArg0;
        fresh.statusTextArg1 = result.messageArg1;
        fresh.statusText = result.message;
        fresh.lastResultKind = result.ok ? "success" : "error";
        fresh.lastResultTime = utcNow();
        snapshot_.accounts = std::move(fresh);
    }
    return result;
}

void Controller::run() {
    Logger logger(executableDirectory_ / L"logs", settings_.logMaximumBytes, settings_.logRetainedFiles);
    ProcessWatcher watcher;
    AgentSession session;
    std::vector<ProductSnapshot> discovered;
    std::map<std::string, std::string> productErrors;
    std::set<std::string> protectedProducts;
    std::optional<AgentAdapter> adapter;
    std::uint32_t adapterPid = 0;
    std::uint32_t currentPid = 0;
    std::string currentFingerprint;
    std::string lastRefresh;
    std::string agentStatus = "not_running";
    std::string agentVersion;
    std::string agentSha;
    std::string agentError;
    bool ready = false;
    auto nextAttempt = std::chrono::steady_clock::time_point::min();
    auto lastDiscovery = std::chrono::steady_clock::time_point::min();
    std::string lastLoggedState;

    auto drainEvents = [&]() {
        std::vector<AgentEvent> events;
        {
            std::lock_guard lock(eventMutex_);
            events.swap(pendingEvents_);
        }
        bool fatalSessionError = false;
        for (const auto& event : events) {
            switch (event.type) {
            case AgentEventType::Ready:
                ready = true;
                agentStatus = "attached";
                logger.log("agent_attached", {{"pid", currentPid}, {"agent_version", agentVersion}});
                break;
            case AgentEventType::Protected:
                protectedProducts.insert(event.uid);
                productErrors.erase(event.uid);
                lastRefresh = utcNow();
                logger.log("product_protected", {{"uid", event.uid}, {"layer", event.layer},
                    {"locales", localeJson(event.locales)}, {"unchanged", event.unchanged}});
                break;
            case AgentEventType::ProductError:
                productErrors[event.uid] = event.code.empty() ? "product_hook_failed" : event.code;
                protectedProducts.erase(event.uid);
                logger.log("product_hook_error", {{"uid", event.uid}, {"layer", event.layer}, {"code", event.code}});
                break;
            case AgentEventType::Detached:
                agentError = event.code.empty() ? "agent_session_detached" : event.code;
                agentStatus = "error";
                ready = false;
                protectedProducts.clear();
                fatalSessionError = true;
                nextAttempt = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                logger.log("agent_session_detached", {{"pid", currentPid}});
                break;
            case AgentEventType::SessionError:
                agentError = event.code.empty() ? "agent_session_error" : event.code;
                agentStatus = "error";
                ready = false;
                fatalSessionError = true;
                nextAttempt = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                logger.log("agent_session_error", {{"code", agentError}});
                break;
            }
        }
        if (fatalSessionError) session.stop();
    };

    {
        std::lock_guard lock(snapshotMutex_);
        snapshot_.accounts = queryAccountState(accountDeps_);
    }

    logger.log("controller_started", {{"protection_enabled", settings_.protectionEnabled}});
    while (!stopping_.load()) {
        const auto now = std::chrono::steady_clock::now();
        drainEvents();

        std::string pendingSwitch;
        {
            std::lock_guard reqLock(accountRequestMutex_);
            pendingSwitch.swap(pendingSwitchAccountId_);
        }
        if (!pendingSwitch.empty() && !stopping_.load()) {
            logger.log("account_switch_started", {{"profile_id", pendingSwitch}});
            if (session.active()) session.stop();
            ready = false;
            protectedProducts.clear();
            nextAttempt = std::chrono::steady_clock::time_point::min();
            AccountOpResult switchResult;
            {
                std::lock_guard opLock(accountOpMutex_);
                switchResult = switchAccount(accountDeps_, pendingSwitch);
            }
            accountSwitchBusy_.store(false);
            logger.log("account_switch_finished", {{"profile_id", pendingSwitch},
                {"result_code", switchResult.code}, {"ok", switchResult.ok}});
            auto freshAccounts = queryAccountState(accountDeps_);
            {
                std::lock_guard snapLock(snapshotMutex_);
                freshAccounts.busy = false;
                freshAccounts.statusTextId = switchResult.messageId;
                freshAccounts.statusTextArg0 = switchResult.messageArg0;
                freshAccounts.statusTextArg1 = switchResult.messageArg1;
                freshAccounts.statusText = switchResult.message;
                freshAccounts.lastResultKind = switchResult.ok
                    ? (switchResult.code == "switched" ? "success" : "warning") : "error";
                freshAccounts.lastResultTime = utcNow();
                snapshot_.accounts = std::move(freshAccounts);
            }
            nextAttempt = std::chrono::steady_clock::time_point::min();
            rescan_ = true;
        }

        const bool forceDiscovery = rescan_.exchange(false);
        if (forceDiscovery || now - lastDiscovery >= std::chrono::seconds(10)) {
            discovered = discoverProducts(settings_.productDatabase, settings_.configurationCache);
            lastDiscovery = now;
            logger.log("products_discovered", {{"count", discovered.size()}});
        }
        std::vector<AgentProductTarget> targets;
        for (const auto& product : discovered) {
            const auto decision = evaluatePolicy(product);
            if (decision.action == PolicyAction::Patch) {
                targets.push_back({product.uid, product.product, product.kind == ProductKind::Titan});
            }
        }
        const auto fingerprint = targetFingerprint(targets);
        auto scan = watcher.scan();
        if (!scan.error.empty() && scan.agents.empty()) {
            if (session.active()) session.stop();
            ready = false;
            protectedProducts.clear();
            agentStatus = paused_.load() ? "paused" : "error";
            agentError = scan.error;
        }

        if (scan.agents.empty()) {
            if (session.active()) session.stop();
            if (currentPid != 0) {
                logger.log("agent_not_running", {{"pid", currentPid}});
                lastRefresh.clear();
            }
            currentPid = 0;
            adapterPid = 0;
            adapter.reset();
            ready = false;
            protectedProducts.clear();
            productErrors.clear();
            currentFingerprint.clear();
            if (!paused_.load()) {
                agentStatus = scan.error.empty() ? "not_running" : "error";
                if (scan.error.empty()) agentError.clear();
            } else {
                agentStatus = "paused";
            }
            agentVersion.clear();
            agentSha.clear();
        } else {
            const auto& process = scan.agents.front();
            if (currentPid != process.pid) {
                session.stop();
                currentPid = process.pid;
                adapterPid = 0;
                adapter.reset();
                ready = false;
                protectedProducts.clear();
                productErrors.clear();
                currentFingerprint.clear();
                lastRefresh.clear();
                agentError.clear();
                nextAttempt = std::chrono::steady_clock::time_point::min();
            }
            if (paused_.load()) {
                session.stop();
                ready = false;
                protectedProducts.clear();
                agentStatus = "paused";
                agentError = "protection_paused_warning";
            } else if (targets.empty()) {
                session.stop();
                ready = false;
                agentStatus = "not_required";
                agentError.clear();
            } else {
                if (adapterPid != process.pid) {
                    auto verified = verifyAgentAdapter(process.path, executableDirectory_ / L"signatures");
                    agentSha = verified.sha256;
                    if (verified.adapter) {
                        adapter = std::move(verified.adapter);
                        adapterPid = process.pid;
                        agentVersion = adapter->version;
                        agentError.clear();
                    } else {
                        adapter.reset();
                        adapterPid = process.pid;
                        agentVersion = process.build;
                        agentStatus = "unsupported";
                        agentError = verified.error;
                        ready = false;
                        session.stop();
                        logger.log("agent_unsupported", {{"pid", process.pid},
                            {"agent_version", process.build}, {"sha256", verified.sha256}, {"code", verified.error}});
                    }
                }
                if (adapter && currentFingerprint != fingerprint) {
                    session.stop();
                    ready = false;
                    protectedProducts.clear();
                    productErrors.clear();
                    currentFingerprint = fingerprint;
                    nextAttempt = std::chrono::steady_clock::time_point::min();
                }
                if (adapter && !session.active() && now >= nextAttempt) {
                    agentStatus = "attaching";
                    agentError.clear();
                    std::string error;
                    const bool started = session.start(process.pid, *adapter, targets,
                        process.path, executableDirectory_ / L"agent-hook-x86.dll",
                        [this](const AgentEvent& event) {
                            std::lock_guard lock(eventMutex_);
                            pendingEvents_.push_back(event);
                        }, error);
                    if (!started) {
                        agentStatus = error.find("mismatch") != std::string::npos ? "unsupported" : "error";
                        agentError = error;
                        ready = false;
                        protectedProducts.clear();
                        nextAttempt = now + std::chrono::seconds(30);
                        logger.log("agent_attach_error", {{"pid", process.pid}, {"code", error}});
                    } else {
                        agentStatus = "attached";
                        agentVersion = adapter->version;
                    }
                } else if (adapter && session.active() && !ready) {
                    agentStatus = "attached";
                } else if (!adapter && agentStatus != "unsupported") {
                    agentStatus = "unsupported";
                }
            }
        }
        drainEvents();

        AppSnapshot next;
        next.agentStatus = agentStatus;
        next.agentVersion = agentVersion;
        next.agentSha256 = agentSha;
        next.agentPid = currentPid;
        next.lastRefresh = lastRefresh;
        next.error = agentError;
        next.paused = paused_.load();
        next.exiting = stopping_.load();
        bool red = false;
        bool yellow = false;
        for (const auto& product : discovered) {
            const auto decision = evaluatePolicy(product);
            ProductRuntimeStatus status;
            status.product = product;
            status.target = decision.target;
            switch (decision.action) {
            case PolicyAction::SkipGlobal:
                status.status = "skipped_global";
                break;
            case PolicyAction::SkipReadOnly:
                status.status = "read_only";
                break;
            case PolicyAction::SkipUnknown:
                status.status = "skipped_unknown";
                status.error = product.diagnostic.empty() ? decision.reason : product.diagnostic;
                yellow = true;
                break;
            case PolicyAction::Error:
                status.status = "error";
                status.error = decision.reason;
                red = true;
                break;
            case PolicyAction::Patch:
                if (next.paused) {
                    status.status = "paused";
                } else if (productErrors.contains(product.uid)) {
                    status.status = "error";
                    status.error = productErrors[product.uid];
                    red = true;
                } else if (protectedProducts.contains(product.uid)) {
                    status.status = "protected";
                } else if (agentStatus == "unsupported" || agentStatus == "error") {
                    status.status = "unprotected";
                    status.error = agentError;
                    red = true;
                } else if (ready && session.active()) {
                    status.status = "waiting";
                    yellow = true;
                } else {
                    status.status = "pending_agent";
                    yellow = true;
                }
                break;
            }
            next.products.push_back(std::move(status));
        }
        if (!next.paused && (agentStatus == "unsupported" || agentStatus == "error")) red = true;
        if (agentStatus == "attaching") yellow = true;
        if (next.paused || next.exiting) next.overall = OverallStatus::Gray;
        else if (red) next.overall = OverallStatus::Red;
        else if (yellow) next.overall = OverallStatus::Yellow;
        else next.overall = OverallStatus::Green;
        // Account switching never affects language protection OverallStatus or tray icon color.
        if (!accountSwitchBusy_.load()) {
            auto freshAccounts = queryAccountState(accountDeps_);
            {
                std::lock_guard lock(snapshotMutex_);
                // Preserve operation feedback text/results, but let idle hint track actual saved count
                // (previously the hardcoded "尚未保存可切换账号" string persisted even with saved profiles).
                if (!snapshot_.accounts.lastResultKind.empty() || !snapshot_.accounts.lastResultTime.empty()) {
                    freshAccounts.statusTextId = snapshot_.accounts.statusTextId;
                    freshAccounts.statusTextArg0 = snapshot_.accounts.statusTextArg0;
                    freshAccounts.statusTextArg1 = snapshot_.accounts.statusTextArg1;
                    freshAccounts.statusText = snapshot_.accounts.statusText;
                    freshAccounts.lastResultKind = snapshot_.accounts.lastResultKind;
                    freshAccounts.lastResultTime = snapshot_.accounts.lastResultTime;
                }
            }
            freshAccounts.busy = false;
            next.accounts = std::move(freshAccounts);
        } else {
            std::lock_guard lock(snapshotMutex_);
            next.accounts = snapshot_.accounts;
            next.accounts.busy = true;
        }
        {
            std::lock_guard lock(snapshotMutex_);
            snapshot_ = next;
        }

        const auto nativeDiagnostics = session.diagnostics();
        nlohmann::json state{
            {"schema_version", 1}, {"updated", utcNow()}, {"paused", next.paused},
            {"overall", overallStatusName(next.overall)},
            {"agent", {{"status", next.agentStatus}, {"version", next.agentVersion},
                {"pid", next.agentPid}, {"sha256", next.agentSha256},
                {"native", {{"root_calls", nativeDiagnostics.rootCalls},
                    {"overlay_calls", nativeDiagnostics.overlayCalls},
                    {"effective_calls", nativeDiagnostics.effectiveCalls},
                    {"root_target_calls", nativeDiagnostics.rootTargetCalls},
                    {"overlay_target_calls", nativeDiagnostics.overlayTargetCalls},
                    {"effective_target_calls", nativeDiagnostics.effectiveTargetCalls},
                    {"queue_drops", nativeDiagnostics.queueDrops}}}}},
            {"last_successful_refresh", next.lastRefresh}, {"error", next.error},
            {"products", nlohmann::json::array()},
        };
        std::string stateSignature = next.agentStatus + next.error;
        for (const auto& item : next.products) {
            auto product = productDiagnosticJson(item.product);
            product["status"] = item.status;
            product["error"] = item.error;
            product["target_locales"] = localeJson(item.target);
            state["products"].push_back(std::move(product));
            stateSignature += item.product.uid + item.status + item.error;
        }
        writeTextAtomic(executableDirectory_ / L"state" / L"state.json", state.dump(2) + "\n");
        if (stateSignature != lastLoggedState) {
            logger.log("state_changed", {{"agent_status", next.agentStatus}, {"overall", overallStatusName(next.overall)}});
            lastLoggedState = std::move(stateSignature);
        }

        for (unsigned elapsed = 0; elapsed < settings_.scanIntervalMs && !stopping_.load() && !rescan_.load();) {
            const auto step = std::min(25U, settings_.scanIntervalMs - elapsed);
            std::this_thread::sleep_for(std::chrono::milliseconds(step));
            elapsed += step;
        }
    }
    session.stop();
    logger.log("controller_stopped");
}

nlohmann::json productDiagnosticJson(const ProductSnapshot& product) {
    return {
        {"uid", product.uid}, {"product", product.product},
        {"display_name", productDisplayName(product.kind, product.product)},
        {"kind", productKindName(product.kind)}, {"region", regionName(product.region)},
        {"version", product.version}, {"build_key", product.buildKey},
        {"product_config", product.configHash}, {"installed_locales", localeJson(product.installed)},
        {"supported_locales", localeJson(product.supported)},
        {"display_locales", localeJson(product.display)},
        {"effective_display_locales", localeJson(product.effectiveDisplay)},
        {"cn_extra_tags", product.cnExtraTags}, {"diagnostic", product.diagnostic},
    };
}

nlohmann::json readOnlyScan(const Settings& settings) {
    const auto products = discoverProducts(settings.productDatabase, settings.configurationCache);
    nlohmann::json result{{"read_only", true}, {"products", nlohmann::json::array()}};
    for (const auto& product : products) {
        auto item = productDiagnosticJson(product);
        const auto decision = evaluatePolicy(product);
        item["policy"] = policyActionName(decision.action);
        item["policy_reason"] = decision.reason;
        item["target_locales"] = localeJson(decision.target);
        result["products"].push_back(std::move(item));
    }
    return result;
}

std::string overallStatusName(OverallStatus status) {
    switch (status) {
    case OverallStatus::Green: return "green";
    case OverallStatus::Yellow: return "yellow";
    case OverallStatus::Red: return "red";
    case OverallStatus::Gray: return "gray";
    }
    return "gray";
}

} // namespace bnp
