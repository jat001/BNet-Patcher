#pragma once

#include "accounts.hpp"
#include "product.hpp"
#include "settings.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

namespace bnp {

enum class OverallStatus { Green, Yellow, Red, Gray };
struct ProductRuntimeStatus {
    ProductSnapshot product;
    std::string status;
    std::string error;
    LocaleList target;
};
struct AppSnapshot {
    std::string agentStatus = "not_running";
    std::string agentVersion;
    std::string agentSha256;
    std::uint32_t agentPid = 0;
    std::string lastRefresh;
    std::string error;
    bool paused = false;
    bool exiting = false;
    OverallStatus overall = OverallStatus::Yellow;
    std::vector<ProductRuntimeStatus> products;
    AccountSnapshotState accounts;
};

class Controller {
public:
    Controller(std::filesystem::path executableDirectory, Settings settings);
    ~Controller();
    Controller(const Controller&) = delete;
    Controller& operator=(const Controller&) = delete;

    void start();
    void stop();
    void requestRescan();
    void setPaused(bool paused);
    bool paused() const;
    AppSnapshot snapshot() const;
    const std::filesystem::path& executableDirectory() const;

    // Account switching operations (UI thread safe; switch runs on Controller worker thread).
    bool requestAccountSwitch(const std::string& accountId);
    AccountOpResult captureAccountByLogin(const std::string& loginName, const std::string& alias,
        const std::string& battleTag, std::uint64_t accountLo);
    AccountOpResult capturePrimaryAccount();
    AccountOpResult deleteAccountSnapshot(const std::string& accountId);
    BattleTagSuggestion suggestBattleTag(const std::string& loginName);

private:
    void run();
    AccountOpResult runAccountCapture(const std::function<AccountOpResult()>& action,
        bool primaryOnly, const std::string& knownLogId);

    std::filesystem::path executableDirectory_;
    Settings settings_;
    AccountDeps accountDeps_;
    std::atomic<bool> accountSwitchBusy_ = false;
    std::mutex accountOpMutex_;
    std::mutex accountRequestMutex_;
    std::string pendingSwitchAccountId_;
    std::atomic<bool> stopping_ = false;
    std::atomic<bool> paused_ = false;
    std::atomic<bool> rescan_ = true;
    std::thread worker_;
    mutable std::mutex snapshotMutex_;
    AppSnapshot snapshot_;
    mutable std::mutex eventMutex_;
    std::vector<struct AgentEvent> pendingEvents_;
};

nlohmann::json productDiagnosticJson(const ProductSnapshot& product);
nlohmann::json readOnlyScan(const Settings& settings);
std::string overallStatusName(OverallStatus status);

} // namespace bnp
