#include "accounts.hpp"
#include "utility.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string_view name) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << name << '\n';
}

template<typename A, typename B>
void expectEq(const A& actual, const B& expected, std::string_view name) {
    if (actual == expected) return;
    ++failures;
    std::cerr << "FAIL: " << name << '\n';
}

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(std::string_view name) {
        path_ = std::filesystem::current_path() / "test-output" / std::string(name);
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_);
    }
    ~TemporaryDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    const std::filesystem::path& path() const { return path_; }
private:
    std::filesystem::path path_;
};

class FakeTokenVault final : public bnp::AccountTokenVault {
public:
    std::map<std::wstring, std::vector<std::uint8_t>> values;
    mutable std::vector<std::wstring> readNames;
    mutable std::vector<std::wstring> containsNames;
    std::vector<std::wstring> writeNames;
    bool failWrites = false;

    bool contains(const std::wstring& valueName) const override {
        containsNames.push_back(valueName);
        const auto it = values.find(valueName);
        return it != values.end() && !it->second.empty();
    }

    std::optional<std::vector<std::uint8_t>> read(const std::wstring& valueName) const override {
        readNames.push_back(valueName);
        const auto it = values.find(valueName);
        if (it == values.end()) return std::nullopt;
        return it->second;
    }

    bool write(const std::wstring& valueName, const std::vector<std::uint8_t>& data) override {
        writeNames.push_back(valueName);
        if (failWrites) return false;
        values[valueName] = data;
        return true;
    }

    void clearReadLog() const { readNames.clear(); }
};

bool containsSubsequence(const std::vector<std::uint8_t>& haystack, const std::vector<std::uint8_t>& needle) {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end()) != haystack.end();
}

bool containsText(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

std::vector<std::uint8_t> toBytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::wstring wideOfAscii(std::string_view value) {
    return std::wstring(value.begin(), value.end());
}

struct Harness;
void vaultPut(Harness& h, const std::string& login, const std::vector<std::uint8_t>& bytes);
void addConfigLogin(Harness& h, const std::string& login);
void removeConfigLogin(Harness& h, const std::string& login);
std::string sha256HexTest(std::string_view text);

// Craft an outer DPAPI container with arbitrary JSON (used only to test binding rejection).
std::vector<std::uint8_t> craftDpapiEnvelope(const nlohmann::json& json) {
    const auto dumped = json.dump();
    std::vector<std::uint8_t> plain(dumped.begin(), dumped.end());
    const char entropyText[] = "BNet-Patcher.AccountContainer.v1";
    DATA_BLOB input{static_cast<DWORD>(plain.size()), plain.data()};
    DATA_BLOB entropy{static_cast<DWORD>(sizeof(entropyText) - 1),
        reinterpret_cast<BYTE*>(const_cast<char*>(entropyText))};
    DATA_BLOB output{};
    std::vector<std::uint8_t> result;
    if (CryptProtectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        if (output.pbData) result.assign(output.pbData, output.pbData + output.cbData);
        if (output.pbData) LocalFree(output.pbData);
    }
    return result;
}

struct Harness {
    TemporaryDirectory temp;
    bnp::AccountDeps deps;
    FakeTokenVault vault;

    bool gameRunning = false;
    bool battleNetRunning = true;
    bool gracefulCloseWorks = true;
    bool launchWorks = true;
    std::vector<std::string> events;
    std::vector<std::filesystem::path> launchedPaths;

    const std::string loginA = "alice@example.com";
    const std::string loginB = "bob@example.com";
    const std::string loginC = "carol@example.com";
    std::vector<std::uint8_t> tokenAOld{0xA1, 0x01, 0x02, 0x03, 0xDE, 0xAD, 0xBE, 0xEF, 0x11};
    std::vector<std::uint8_t> tokenANew{0xA2, 0x09, 0x08, 0x07, 0xCA, 0xFE, 0xBA, 0xBE, 0x22};
    std::vector<std::uint8_t> tokenB{0xB1, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC};

    std::string idA;
    std::string idB;
    std::string idC;

    Harness(std::string_view name) : temp(name) {
        idA = bnp::accountIdForLogin(loginA);
        idB = bnp::accountIdForLogin(loginB);
        idC = bnp::accountIdForLogin(loginC);

        const auto root = temp.path();
        deps = bnp::AccountDeps{};
        deps.paths.battleNetConfig = root / "Battle.net" / "Battle.net.config";
        deps.paths.localCookieDir = root / "BrowserCaches" / "common" / "Network";
        deps.paths.stateDir = root / "app" / "state" / "accounts";
        deps.paths.backupDir = root / "app" / "backups";
        deps.paths.battleNetExeOverride = root / "Battle.net" / "Battle.net.exe";
        deps.vault = &vault;

        nlohmann::json cfg = nlohmann::json::object();
        nlohmann::json client = nlohmann::json::object();
        client["AutoLogin"] = "false";
        client["SavedAccountNames"] = loginA + "," + loginB;
        client["Language"] = "zhCN";
        cfg["Client"] = client;
        nlohmann::json install = nlohmann::json::object();
        install["DefaultInstallPath"] = "D:/Games";
        cfg["Install"] = install;
        nlohmann::json clientSection = nlohmann::json::object();
        clientSection["Path"] = root.generic_string() + "/Battle.net";
        nlohmann::json services = nlohmann::json::object();
        services["LastLoginRegion"] = "CN";
        clientSection["Services"] = services;
        cfg["5a61123b37cafce1"] = clientSection;
        (void)bnp::writeTextAtomic(deps.paths.battleNetConfig, cfg.dump(2) + "\n");

        vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(loginA))] = tokenAOld;
        vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(loginB))] = tokenB;
        vault.values[wideOfAscii("DEADBEEF")] = {0x99, 0x88, 0x77};

        deps.processes.hasRunningGame = [this] { return gameRunning; };
        deps.processes.findBattleNetPids = [this] {
            return battleNetRunning ? std::vector<std::uint32_t>{1234} : std::vector<std::uint32_t>{};
        };
        deps.processes.requestClose = [this](const std::vector<std::uint32_t>&) {
            events.push_back("close");
            if (gracefulCloseWorks) battleNetRunning = false;
        };
        deps.processes.waitExit = [this](const std::vector<std::uint32_t>&, unsigned) {
            return !battleNetRunning;
        };
        deps.processes.forceKill = [this](const std::vector<std::uint32_t>&) {
            events.push_back("forcekill");
        };
        deps.processes.launch = [this](const std::filesystem::path& path) {
            events.push_back("launch");
            launchedPaths.push_back(path);
            if (launchWorks) battleNetRunning = true;
            return launchWorks;
        };
    }

    std::string configRaw() const {
        return bnp::readTextFile(deps.paths.battleNetConfig).value_or("");
    }

    void setupCookies() {
        (void)bnp::writeTextAtomic(deps.paths.localCookieDir / L"Cookies", "COOKIE_SECRET_SHOULD_NEVER_BE_READ");
        (void)bnp::writeTextAtomic(deps.paths.localCookieDir / L"Cookies-wal", "COOKIE_WAL_SECRET_NEVER_READ");
        (void)bnp::writeTextAtomic(deps.paths.localCookieDir / L"Cookies-shm", "");
        (void)bnp::writeTextAtomic(deps.paths.localCookieDir / L"TransportSecurity", "KEEP_TRANSPORT_SECURITY");
        (void)bnp::writeTextAtomic(deps.paths.localCookieDir / L"Reporting and NEL", "KEEP_REPORTING");
    }
};

void testPureHelpers() {
    expectEq(bnp::murmurHash2Seed0(""), 0x00000000U, "murmur empty");
    expectEq(bnp::murmurHash2Seed0("a"), 0x92685F5EU, "murmur 1 byte");
    expectEq(bnp::murmurHash2Seed0("ab"), 0x1AA14063U, "murmur 2 bytes");
    expectEq(bnp::murmurHash2Seed0("abc"), 0x13577C9BU, "murmur 3 bytes");
    expectEq(bnp::murmurHash2Seed0("abcd"), 0x26873021U, "murmur 4 bytes");
    expectEq(bnp::murmurHash2Seed0("abcde"), 0x5F09A8DEU, "murmur 5 bytes");
    expectEq(bnp::murmurHash2Seed0("alice@example.com"), 0x1F02E614U, "murmur email reference vector");
    expectEq(bnp::unifiedAuthValueNameForLogin("  Alice@Example.COM "), std::string("1F02E614"),
        "UnifiedAuth value name canonical case and trim");
    expectEq(bnp::canonicalAccountLogin("a,b@example.com"), std::string{}, "comma rejected in login");
    expectEq(bnp::canonicalAccountLogin("alice@example.com\n"), std::string("alice@example.com"), "trailing newline trimmed");
    expectEq(bnp::canonicalAccountLogin("a\nb@example.com"), std::string{}, "embedded newline rejected");
    expectEq(bnp::canonicalAccountLogin("ab"), std::string{}, "too short login rejected");
    expectEq(bnp::accountIdForLogin("Alice@Example.com"), bnp::accountIdForLogin("alice@example.com"),
        "account id is case insensitive");
    expectEq(bnp::accountIdForLogin("alice@example.com").size(), 16U, "account id length");

    expectEq(bnp::maskAccountLogin("alice@example.com"), std::string("al***e@example.com"), "email mask format");
    expectEq(bnp::maskAccountLogin("bob@example.com"), std::string("bo***@example.com"), "short local email mask");
    expectEq(bnp::maskAccountLogin("a@example.com"), std::string("***@example.com"), "single char local email mask");
    expectEq(bnp::maskAccountLogin("13812345678"), std::string("138****78"), "phone mask format");
    expectEq(bnp::maskAccountLogin("abc"), std::string("***"), "short non-email mask");
}

void testCaptureAndPrivacy() {
    Harness h("accounts_capture");
    auto listed = bnp::queryAccountState(h.deps);
    expectEq(listed.accounts.size(), 2U, "two config accounts listed");
    check(listed.accounts[0].isPrimary && listed.accounts[0].id == h.idA, "primary config account first");
    check(listed.accounts[0].tokenPresentNow && listed.accounts[1].tokenPresentNow, "token presence reported");
    check(h.vault.readNames.empty(), "listing reads zero token slot bytes");
    check(!containsText(listed.accounts[0].maskedLogin, h.loginA), "listed login is masked");

    const auto capturedA = bnp::captureAccountSnapshot(h.deps, h.idA, "主号");
    check(capturedA.ok, "capture A succeeds");
    expectEq(h.vault.readNames.size(), 1U, "capture A reads exactly one value");
    expectEq(h.vault.readNames[0], wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA)),
        "capture A reads only A's hashed slot name");
    check(std::find(h.vault.readNames.begin(), h.vault.readNames.end(), wideOfAscii("DEADBEEF")) == h.vault.readNames.end(),
        "unrelated slot never read");

    const auto indexText = bnp::readTextFile(h.deps.paths.stateDir / L"accounts.json").value_or("");
    check(!containsText(indexText, h.loginA), "index file has no full email plaintext");
    check(containsText(indexText, "al***e@example.com") && containsText(indexText, "主号"), "index stores mask and alias");

    const auto snapshotPath = h.deps.paths.stateDir / (std::wstring(h.idA.begin(), h.idA.end()) + L".dat");
    const auto snapshotBytes = bnp::readFileBytes(snapshotPath).value_or(std::vector<std::uint8_t>{});
    check(!snapshotBytes.empty(), "snapshot file written");
    check(!containsSubsequence(snapshotBytes, toBytes(h.loginA)), "encrypted snapshot hides full email");
    check(!containsSubsequence(snapshotBytes, h.tokenAOld), "encrypted snapshot hides raw UnifiedAuth blob bytes");

    // Empty alias on recapture keeps the user note.
    h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))] = h.tokenANew;
    const auto refreshed = bnp::captureAccountSnapshot(h.deps, h.idA, "");
    check(refreshed.ok, "recapture A succeeds");
    const auto listed2 = bnp::queryAccountState(h.deps);
    check(!listed2.accounts.empty() && listed2.accounts[0].alias == "主号", "empty alias preserves existing alias");

    // Missing token slot must fail without deleting the existing snapshot.
    h.vault.values.erase(wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA)));
    const auto missing = bnp::captureAccountSnapshot(h.deps, h.idA, "");
    expectEq(missing.code, std::string("account_token_not_found"), "missing slot returns explicit code");
    check(std::filesystem::exists(snapshotPath), "missing capture keeps previous snapshot");
    h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))] = h.tokenANew;

    // Capture D (not in config) and verify listing keeps captured profiles outside config list.
    vaultPut(h, "dave@example.com", {0xD0, 0x01, 0x02});
    const auto idD = bnp::accountIdForLogin("dave@example.com");
    check(!bnp::captureAccountSnapshot(h.deps, idD).ok, "capture profile not in config is rejected when unresolved");
    // Direct capture helper only resolves known logins from config or existing snapshot; seed via config temporarily.
    addConfigLogin(h, "dave@example.com");
    check(bnp::captureAccountSnapshot(h.deps, idD, "外服").ok, "capture D succeeds after appearing in config");
    removeConfigLogin(h, "dave@example.com");
    const auto listed3 = bnp::queryAccountState(h.deps);
    bool foundD = false;
    for (const auto& item : listed3.accounts) {
        if (item.id == idD) {
            foundD = true;
            check(!item.savedInConfig && item.hasSnapshot, "captured D retained even when absent from config");
        }
    }
    check(foundD, "captured D present in merged list");
}

void testSwitchFlow() {
    {
        Harness h("accounts_game_guard");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        bnp::captureAccountSnapshot(h.deps, h.idB);
        h.gameRunning = true;
        h.setupCookies();
        const auto before = h.configRaw();
        const auto result = bnp::switchAccount(h.deps, h.idB);
        expectEq(result.code, std::string("game_running"), "game running blocks switch");
        check(!result.ok && h.battleNetRunning, "battle.net untouched when game running");
        expectEq(h.configRaw(), before, "config unchanged when game running");
        check(std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies"), "cookies untouched when game running");
        check(h.events.empty(), "no process close or launch hooks fired when game running");
    }
    {
        Harness h("accounts_missing_snapshot");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        const auto before = h.configRaw();
        const auto result = bnp::switchAccount(h.deps, h.idB);
        expectEq(result.code, std::string("snapshot_missing"), "uncaptured target rejected");
        expectEq(h.configRaw(), before, "config unchanged for uncaptured target");
        check(h.events.empty(), "no process operations for uncaptured target");
    }
    {
        Harness h("accounts_happy_switch");
        bnp::captureAccountSnapshot(h.deps, h.idA, "主号A");
        bnp::captureAccountSnapshot(h.deps, h.idB, "小号B");
        h.setupCookies();
        // Rotate A's live token after snapshot, before switching away from A.
        h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))] = h.tokenANew;
        h.vault.clearReadLog();
        const auto originalConfig = h.configRaw();

        const auto result = bnp::switchAccount(h.deps, h.idB);
        check(result.ok && result.code == "switched", "A to B switch succeeds");
        check(h.battleNetRunning && !h.launchedPaths.empty(), "battle.net relaunched");
        expectEq(h.launchedPaths.back(), h.deps.paths.battleNetExeOverride, "launches resolved Battle.net.exe");

        // Outgoing A snapshot was auto-refreshed to rotated tokenANew.
        const auto nameA = wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA));
        const auto nameB = wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginB));
        check(std::find(h.vault.readNames.begin(), h.vault.readNames.end(), nameA) != h.vault.readNames.end(),
            "outgoing A slot read for auto-refresh");

        const auto afterRaw = h.configRaw();
        check(afterRaw.compare(0, 3, "\xef\xbb\xbf") != 0, "rewritten config has no UTF-8 BOM");
        const auto afterJson = nlohmann::json::parse(afterRaw);
        expectEq(afterJson["Client"]["SavedAccountNames"].get<std::string>(), h.loginB + "," + h.loginA,
            "target moved to first SavedAccountNames and other preserved");
        expectEq(afterJson["Client"]["AutoLogin"].get<std::string>(), std::string("true"), "AutoLogin string true");
        expectEq(afterJson["Install"]["DefaultInstallPath"].get<std::string>(), std::string("D:/Games"),
            "unrelated config settings preserved");

        // Vault has B's snapshot restored in B's slot and A's slot not overwritten with B's bytes.
        expectEq(h.vault.values.at(nameB), h.tokenB, "B slot holds B snapshot bytes");
        expectEq(h.vault.values.at(nameA), h.tokenANew, "A slot untouched by B restoration");
        expectEq(h.vault.values.at(wideOfAscii("DEADBEEF")), std::vector<std::uint8_t>({0x99, 0x88, 0x77}),
            "unrelated vault value untouched");

        // Whitelist cookie deletion without touching non-cookie files.
        check(!std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies"), "Cookies file deleted");
        check(!std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies-wal"), "Cookies-wal deleted");
        expectEq(bnp::readTextFile(h.deps.paths.localCookieDir / L"TransportSecurity").value_or(""),
            std::string("KEEP_TRANSPORT_SECURITY"), "non-whitelist file content preserved");
        expectEq(bnp::readTextFile(h.deps.paths.localCookieDir / L"Reporting and NEL").value_or(""),
            std::string("KEEP_REPORTING"), "non-whitelist Reporting file preserved");

        // Backup exists and equals original config.
        std::vector<std::filesystem::path> backups;
        for (const auto& entry : std::filesystem::directory_iterator(h.deps.paths.backupDir)) {
            if (entry.path().extension() == ".bak") backups.push_back(entry.path());
        }
        expectEq(backups.size(), 1U, "one config backup created");
        expectEq(bnp::readTextFile(backups.front()).value_or(""), originalConfig, "backup matches original config bytes");

        // Switch back B to A must restore rotated tokenANew even if live A slot vanished while on B.
        h.vault.values.erase(nameA);
        const auto back = bnp::switchAccount(h.deps, h.idA);
        check(back.ok, "switch back to A succeeds");
        expectEq(h.vault.values.at(nameA), h.tokenANew, "switch back restores auto-refreshed outgoing A token");
        const auto backNames = nlohmann::json::parse(h.configRaw())["Client"]["SavedAccountNames"].get<std::string>();
        expectEq(backNames, h.loginA + "," + h.loginB, "switch back SavedAccountNames has A first and B kept once");

        // Scan all files under state/accounts for secrets/cookie contents/full emails.
        std::string allStateText;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(h.deps.paths.stateDir)) {
            if (!entry.is_regular_file()) continue;
            const auto bytes = bnp::readFileBytes(entry.path()).value_or(std::vector<std::uint8_t>{});
            const std::string raw(bytes.begin(), bytes.end());
            allStateText += raw;
            check(!containsText(raw, "COOKIE_SECRET_SHOULD_NEVER_BE_READ"), "cookie content never written to state");
            check(!containsSubsequence(bytes, h.tokenB), "token B raw bytes not in plaintext on disk");
        }
        check(!containsText(allStateText, h.loginA) && !containsText(allStateText, h.loginB),
            "state directory contains no full email plaintext");
    }
    {
        Harness h("accounts_backup_fail");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        bnp::captureAccountSnapshot(h.deps, h.idB);
        h.setupCookies();
        // Make backupDir path collide with an existing regular file so directory creation fails.
        const auto blocker = h.temp.path() / "backup-blocker-file";
        (void)bnp::writeTextAtomic(blocker, "blocker");
        h.deps.paths.backupDir = blocker;
        const auto before = h.configRaw();
        const auto result = bnp::switchAccount(h.deps, h.idB);
        expectEq(result.code, std::string("config_backup_failed"), "backup failure aborts switch");
        expectEq(h.configRaw(), before, "original config retained on backup failure");
        check(h.battleNetRunning, "battle.net relaunched to restore session on backup failure");
        check(std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies"), "cookies not deleted on backup failure");
    }
    {
        Harness h("accounts_close_fail");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        bnp::captureAccountSnapshot(h.deps, h.idB);
        h.gracefulCloseWorks = false;
        const auto before = h.configRaw();
        const auto result = bnp::switchAccount(h.deps, h.idB);
        expectEq(result.code, std::string("battlenet_close_failed"), "unkillable Battle.net aborts switch");
        expectEq(h.configRaw(), before, "config unchanged when Battle.net fails to close");
        check(std::find(h.events.begin(), h.events.end(), "forcekill") != h.events.end(),
            "forceKill attempted only after graceful close timeout");
    }
    {
        Harness h("accounts_registry_fail");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        bnp::captureAccountSnapshot(h.deps, h.idB);
        const auto before = h.configRaw();
        h.vault.failWrites = true;
        const auto result = bnp::switchAccount(h.deps, h.idB);
        expectEq(result.code, std::string("registry_write_failed"), "registry slot write failure reported");
        expectEq(h.configRaw(), before, "config rolled back byte-for-byte on registry failure");
        check(h.battleNetRunning, "battle.net relaunched after registry rollback");
    }
}

void testBindingAndTamperResistance() {
    Harness h("accounts_binding_guard");
    bnp::captureAccountSnapshot(h.deps, h.idB);
    const auto idB = h.idB;
    const auto snapshotB = h.deps.paths.stateDir / (std::wstring(idB.begin(), idB.end()) + L".dat");
    // Flip a byte in DPAPI ciphertext: must fail closed.
    auto raw = bnp::readFileBytes(snapshotB).value_or(std::vector<std::uint8_t>{});
    check(raw.size() > 32, "snapshot sufficiently large for tamper test");
    raw[raw.size() / 2] ^= 0x40U;
    {
        const HANDLE f = CreateFileW(snapshotB.c_str(), GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(f, raw.data(), static_cast<DWORD>(raw.size()), &written, nullptr);
            CloseHandle(f);
        }
    }
    const auto tampered = bnp::switchAccount(h.deps, h.idB);
    expectEq(tampered.code, std::string("snapshot_missing"), "tampered DPAPI snapshot rejected");
    check(h.events.empty(), "tampered snapshot triggers no process or config changes");

    // Craft valid DPAPI envelope but with A's value name under B's login: must be rejected as cross-account slot.
    nlohmann::json forged = {
        {"schema_version", 1},
        {"login_name", h.loginB},
        {"values", nlohmann::json::array({
            nlohmann::json{{"name", bnp::unifiedAuthValueNameForLogin(h.loginA)}, {"data_b64", "QUJD"}}
        })}
    };
    forged["login_hash"] = sha256HexTest(h.loginB);
    const auto crafted = craftDpapiEnvelope(forged);
    const HANDLE f = CreateFileW(snapshotB.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(f, crafted.data(), static_cast<DWORD>(crafted.size()), &written, nullptr);
        CloseHandle(f);
    }
    const auto crossSlot = bnp::switchAccount(h.deps, h.idB);
    expectEq(crossSlot.code, std::string("snapshot_missing"), "snapshot referencing another account slot rejected");
}

std::string sha256HexTest(std::string_view text) {
    std::array<std::uint8_t, 32> hash{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())),
        static_cast<ULONG>(text.size()), hash.data(), 32);
    BCryptCloseAlgorithmProvider(alg, 0);
    const char* digits = "0123456789abcdef";
    std::string out(64, '0');
    for (std::size_t i = 0; i < 32; ++i) {
        out[i * 2] = digits[hash[i] >> 4U];
        out[i * 2 + 1] = digits[hash[i] & 15U];
    }
    return out;
}

void vaultPut(Harness& h, const std::string& login, const std::vector<std::uint8_t>& bytes) {
    h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(login))] = bytes;
}

void addConfigLogin(Harness& h, const std::string& login) {
    auto json = nlohmann::json::parse(h.configRaw());
    json["Client"]["SavedAccountNames"] = json["Client"]["SavedAccountNames"].get<std::string>() + "," + login;
    (void)bnp::writeTextAtomic(h.deps.paths.battleNetConfig, json.dump(2) + "\n");
}

void removeConfigLogin(Harness& h, const std::string& login) {
    auto json = nlohmann::json::parse(h.configRaw());
    auto names = json["Client"]["SavedAccountNames"].get<std::string>();
    const auto pos = names.find("," + login);
    if (pos != std::string::npos) names.erase(pos, login.size() + 1);
    json["Client"]["SavedAccountNames"] = names;
    (void)bnp::writeTextAtomic(h.deps.paths.battleNetConfig, json.dump(2) + "\n");
}

} // namespace

int main() {
    testPureHelpers();
    testCaptureAndPrivacy();
    testSwitchFlow();
    testBindingAndTamperResistance();
    if (failures) std::cerr << failures << " account test(s) failed\n";
    else std::cout << "All account switching core tests passed\n";
    return failures ? 1 : 0;
}
