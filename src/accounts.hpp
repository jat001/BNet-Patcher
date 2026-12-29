#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bnp {

// Public account state for snapshots and UI. Never carries a full login name or token bytes.
struct AccountItemStatus {
    std::string id;
    std::string maskedLogin;
    std::string alias;
    bool savedInConfig = false;
    bool isPrimary = false;
    bool hasSnapshot = false;
    bool tokenPresentNow = false;
    std::string updatedAt;
};

struct AccountSnapshotState {
    std::vector<AccountItemStatus> accounts;
    bool busy = false;
    std::string statusText = "在战网登录并勾选“保持登录”后可保存当前账号凭据；切换账号将重启战网客户端，不读取密码。";
    std::string lastResultKind; // "" | "success" | "warning" | "error"
    std::string lastResultTime;
};

struct AccountOpResult {
    bool ok = false;
    std::string code;
    std::string message; // Short user-facing text; may only contain masked logins or aliases, never full emails.
};

struct AccountPaths {
    std::filesystem::path battleNetConfig;      // %APPDATA%\Battle.net\Battle.net.config
    std::filesystem::path localCookieDir;       // %LOCALAPPDATA%\Battle.net\BrowserCaches\common\Network
    std::filesystem::path stateDir;             // <exeDir>\state\accounts
    std::filesystem::path backupDir;            // <exeDir>\backups
    std::filesystem::path battleNetExeOverride; // Optional explicit Battle.net.exe path (tests / portable override)

    static AccountPaths fromExecutableDirectory(const std::filesystem::path& exeDirectory);
};

// Opaque byte storage for UnifiedAuth REG_BINARY slots.
// Production uses HKCU registry; tests inject an in-memory map and never touch real registry.
class AccountTokenVault {
public:
    virtual ~AccountTokenVault() = default;
    // Existence + REG_BINARY + size-bound check without reading value bytes.
    virtual bool contains(const std::wstring& valueName) const = 0;
    virtual std::optional<std::vector<std::uint8_t>> read(const std::wstring& valueName) const = 0;
    virtual bool write(const std::wstring& valueName, const std::vector<std::uint8_t>& data) = 0;
};

struct AccountProcessHooks {
    std::function<bool()> hasRunningGame;
    std::function<std::vector<std::uint32_t>()> findBattleNetPids;
    std::function<void(const std::vector<std::uint32_t>&)> requestClose;
    std::function<bool(const std::vector<std::uint32_t>&, unsigned timeoutMs)> waitExit;
    std::function<void(const std::vector<std::uint32_t>&)> forceKill;
    std::function<bool(const std::filesystem::path&)> launch;
};

struct AccountDeps {
    AccountPaths paths;
    AccountTokenVault* vault = nullptr; // Non-owning; nullptr falls back to registry vault.
    AccountProcessHooks processes;      // Empty functions fall back to production Win32 hooks.

    static AccountDeps createDefault(const std::filesystem::path& exeDirectory);
};

AccountProcessHooks defaultAccountProcessHooks();

// Pure helpers (unit-tested directly).
std::uint32_t murmurHash2Seed0(std::string_view data);
std::string canonicalAccountLogin(std::string_view login);
std::string unifiedAuthValueNameForLogin(std::string_view login); // 8 uppercase hex chars, or "" if invalid.
std::string accountIdForLogin(std::string_view login);             // First 16 hex chars of sha256(canonical), or "".
std::string maskAccountLogin(std::string_view login);

// Read-only merged view of profiles + Battle.net.config SavedAccountNames + slot existence.
AccountSnapshotState queryAccountState(const AccountDeps& deps);

// Capture the currently stored UnifiedAuth slot of the account identified by accountId.
// Never closes Battle.net; empty alias keeps the existing alias of an already captured profile.
AccountOpResult captureAccountSnapshot(const AccountDeps& deps,
    const std::string& accountId, const std::string& alias = "");

// Capture the current primary account (first entry of Client.SavedAccountNames).
AccountOpResult capturePrimaryAccountSnapshot(const AccountDeps& deps);

// Full account switch: game-running guard -> load target snapshot -> close Battle.net ->
// auto-refresh outgoing snapshot -> verified config backup -> write config + target UnifiedAuth slots ->
// delete whitelisted public Cookies cache files (without reading) -> launch Battle.net.
// Runs synchronously; Controller executes it on its worker thread.
AccountOpResult switchAccount(const AccountDeps& deps, const std::string& accountId);

} // namespace bnp
