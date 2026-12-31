#pragma once

#include "i18n.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bnp {

// Optional BattleTag + region hint shown in picker dropdowns (public game nickname, not a credential).
struct AccountBattleTagOption {
    std::string battleTag;
    std::string region;
    std::uint64_t accountLo = 0;
};

// Profile item displayed in the switcher list. Contains ONLY captured profiles in
// AccountSnapshotState::accounts; `login` is the full unmasked login email for local UI display.
struct AccountItemStatus {
    std::string id;
    std::string login;
    std::string battleTag;
    std::string region;
    std::string alias;
    bool hasSnapshot = true;
    bool isPrimary = false;     // Matches Battle.net current SavedAccountNames[0].
    bool savedInConfig = false; // Present in Battle.net SavedAccountNames.
    bool tokenPresentNow = false;
    std::string updatedAt;
};

struct AccountSnapshotState {
    // Only profiles with a saved credential snapshot. Empty until the user saves at least one.
    std::vector<AccountItemStatus> accounts;
    // Client.SavedAccountNames from Battle.net.config (Battle.net's own remembered login emails).
    std::vector<std::string> rememberedLogins;
    // Distinct BattleTags readable from Battle.net's local login_cache (for the capture picker).
    std::vector<AccountBattleTagOption> availableBattleTags;
    // Read-only info about Battle.net's current default login (SavedAccountNames[0]).
    // primaryBattleTag is only set when primaryLogin still has a UnifiedAuth token slot present,
    // so a stale SavedAccountNames[0] after a failed login is never paired with another account's tag.
    std::string primaryLogin;
    std::string primaryBattleTag;
    std::string primaryRegion;
    bool busy = false;
    StrId statusTextId = StrId::AccountStatusEmpty;
    std::string statusTextArg0;
    std::string statusTextArg1;
    std::string statusText = trUtf8(StrId::AccountStatusEmpty);
    std::string lastResultKind;
    std::string lastResultTime;
};

struct AccountOpResult {
    bool ok = false;
    std::string code;
    std::string message; // Localized at creation for compatibility; never written to logs.
    StrId messageId = StrId::None;
    std::string messageArg0;
    std::string messageArg1;
};

// Formats an account status/op message in the currently active UI language (re-localizable after language switch).
std::wstring formatAccountMessage(StrId id, const std::string& arg0, const std::string& arg1);
std::string formatAccountMessageUtf8(StrId id, const std::string& arg0, const std::string& arg1);
AccountOpResult makeAccountOpResult(bool ok, std::string code, StrId id,
    std::string arg0 = {}, std::string arg1 = {});

// One row of Battle.net's CachedData.db login_cache table (metadata only).
struct BattleTagRecord {
    std::uint64_t accountLo = 0;
    std::string battleTag;
    std::string environment;
};

struct BattleTagSuggestion {
    std::string battleTag;
    std::string region;
    std::uint64_t accountLo = 0;
};

struct CaptureOptions {
    std::string alias;           // Empty keeps the existing alias on recapture.
    std::string battleTag;       // Used when explicitBattleTag is true.
    std::uint64_t accountLo = 0; // Optional login_cache account_id_lo binding (validated against tag).
    bool explicitBattleTag = false; // False during silent refresh: preserve stored tag/accountLo.
};

struct AccountPaths {
    std::filesystem::path battleNetConfig;      // %APPDATA%\Battle.net\Battle.net.config
    std::filesystem::path localCookieDir;       // %LOCALAPPDATA%\Battle.net\BrowserCaches\common\Network
    std::filesystem::path stateDir;             // <exeDir>\state\accounts
    std::filesystem::path backupDir;            // <exeDir>\backups
    std::filesystem::path battleNetExeOverride; // Optional explicit Battle.net.exe path (tests / portable override)
    std::filesystem::path battleNetCacheDb;     // %LOCALAPPDATA%\Battle.net\CachedData.db
    std::filesystem::path battleNetRoamingDir;  // %APPDATA%\Battle.net (<hex(accountLo)>.config files)
    std::filesystem::path battleNetLocalDir;    // %LOCALAPPDATA%\Battle.net (Account/<lo>/account.db files)

    static AccountPaths fromExecutableDirectory(const std::filesystem::path& exeDirectory);
};

// Opaque byte storage for UnifiedAuth REG_BINARY slots.
// Production uses HKCU registry; tests inject an in-memory map and never touch real registry.
class AccountTokenVault {
public:
    virtual ~AccountTokenVault() = default;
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
    // Optional override for reading login_cache rows (tests inject fake records).
    // Production default reads paths.battleNetCacheDb via Windows inbox winsqlite3.dll read-only.
    std::function<std::vector<BattleTagRecord>()> queryBattleTags;

    static AccountDeps createDefault(const std::filesystem::path& exeDirectory);
};

AccountProcessHooks defaultAccountProcessHooks();

// Pure helpers (unit-tested directly).
std::uint32_t murmurHash2Seed0(std::string_view data);
std::string canonicalAccountLogin(std::string_view login);
std::string unifiedAuthValueNameForLogin(std::string_view login); // 8 uppercase hex chars, or "" if invalid.
std::string accountIdForLogin(std::string_view login);             // First 16 hex chars of sha256(canonical), or "".
std::string accountRegionFromEnvironment(std::string_view environment); // e.g. cn.actual... -> "CN".
// Login environment host (Services.LastLoginAddress) and Tassadar host for a region code ("CN" -> CN portal).
std::string accountEnvironmentForRegion(std::string_view region);
std::string accountTassadarForRegion(std::string_view region);
std::string accountDisplayLabel(const AccountItemStatus& item);   // Full login + optional tag/alias.

// Pure selection: given (accountLo, latestActivityTicks) pairs, return the unique account within
// windowTicks of the global maximum, or nullopt when ambiguous or empty.
std::optional<std::uint64_t> selectUniqueActiveAccount(
    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& loToTicks, std::uint64_t windowTicks);

// Read-only state for UI. `accounts` contains only profiles with saved snapshots.
AccountSnapshotState queryAccountState(const AccountDeps& deps);

// Infer the uniquely most recently active account_id_lo from <hex(lo)>.config and Account/<lo>/account.db mtimes.
std::optional<std::uint64_t> inferActiveAccountId(const AccountDeps& deps);

// Suggest BattleTag for the capture dialog (existing profile tag first, else unique active account inference).
BattleTagSuggestion suggestBattleTagForLogin(const AccountDeps& deps, const std::string& loginName);

// Capture credential snapshot for the account identified by an existing/saved/config account id.
AccountOpResult captureAccountSnapshot(const AccountDeps& deps,
    const std::string& accountId, const std::string& alias = "");

// Capture credential snapshot by explicit login name (supports typed email in the capture dialog).
AccountOpResult captureAccountByLogin(const AccountDeps& deps,
    const std::string& loginName, const CaptureOptions& options);

AccountOpResult capturePrimaryAccountSnapshot(const AccountDeps& deps);

// Delete only our locally saved credential snapshot (<profileId>.dat and its accounts.json entry).
// Never reads/writes/deletes registry UnifiedAuth values, never touches Battle.net.config, backups,
// cookies, BattleTag caches or Battle.net processes.
AccountOpResult deleteAccountSnapshot(const AccountDeps& deps, const std::string& accountId);

// Full account switch on Controller worker thread. Only captured profiles can be switched to.
AccountOpResult switchAccount(const AccountDeps& deps, const std::string& accountId);

} // namespace bnp
