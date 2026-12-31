#include "accounts.hpp"
#include "utility.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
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

std::string hexLowerOf(uint64_t value) {
    char buf[32]{};
    auto r = std::to_chars(buf, buf + sizeof(buf), value, 16);
    return std::string(buf, r.ptr);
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

// Craft an outer DPAPI container with arbitrary JSON (only to test binding rejection).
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

void setFileMtimeOffsetSec(const std::filesystem::path& path, int offsetSecondsFromNow) {
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER u{};
    u.LowPart = now.dwLowDateTime;
    u.HighPart = now.dwHighDateTime;
    const long long delta = static_cast<long long>(offsetSecondsFromNow) * 10000000LL;
    u.QuadPart = static_cast<unsigned long long>(static_cast<long long>(u.QuadPart) + delta);
    FILETIME ft{};
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}

void writeProfileConfigFile(const bnp::AccountPaths& paths, uint64_t lo, int mtimeOffsetSec) {
    const auto p = paths.battleNetRoamingDir / wideOfAscii(hexLowerOf(lo) + ".config");
    (void)bnp::writeTextAtomic(p, "{}");
    setFileMtimeOffsetSec(p, mtimeOffsetSec);
}

// Create a real temporary SQLite DB via Windows inbox winsqlite3.dll to test production reader.
bool createTempLoginCacheDb(const std::filesystem::path& dbPath) {
    std::error_code ec;
    std::filesystem::create_directories(dbPath.parent_path(), ec);
    if (ec) return false;
    HMODULE mod = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mod) return false;
    using OpenFn = int(__cdecl*)(const char*, void**);
    using ExecFn = int(__cdecl*)(void*, const char*, void*, void*, char**);
    using CloseFn = int(__cdecl*)(void*);
    using FreeFn = void(__cdecl*)(void*);
    const auto openFn = reinterpret_cast<OpenFn>(GetProcAddress(mod, "sqlite3_open"));
    const auto execFn = reinterpret_cast<ExecFn>(GetProcAddress(mod, "sqlite3_exec"));
    const auto closeFn = reinterpret_cast<CloseFn>(GetProcAddress(mod, "sqlite3_close"));
    const auto freeFn = reinterpret_cast<FreeFn>(GetProcAddress(mod, "sqlite3_free"));
    if (!openFn || !execFn || !closeFn || !freeFn) return false;

    void* db = nullptr;
    const auto narrowPath = bnp::narrow(dbPath.wstring());
    bool ok = false;
    if (openFn(narrowPath.c_str(), &db) == 0 && db) {
        const std::string sql =
            "CREATE TABLE login_cache (name TEXT NOT NULL, environment TEXT NOT NULL, battle_tag TEXT NOT NULL, "
            "account_id_hi INT NOT NULL, account_id_lo INT NOT NULL, connected_environments TEXT NOT NULL DEFAULT '', "
            "UNIQUE(account_id_hi, account_id_lo, environment) ON CONFLICT REPLACE);"
            "INSERT INTO login_cache(name,environment,battle_tag,account_id_hi,account_id_lo) VALUES "
            "('n1','cn.actual.battlenet.com.cn','AlphaTag#1111',72057594037927936,111111),"
            "('n2','kr.actual.battle.net','BetaTag#2222',72057594037927936,222222);";
        char* err = nullptr;
        ok = execFn(db, sql.c_str(), nullptr, nullptr, &err) == 0;
        if (err) freeFn(err);
    }
    if (db) closeFn(db);
    return ok;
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

    std::vector<bnp::BattleTagRecord> fakeTags;
    bool useRealSqliteReader = false; // When true leave deps.queryBattleTags empty against temp DB.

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
        deps.paths.battleNetCacheDb = root / "LocalBattle.net" / "CachedData.db";
        deps.paths.battleNetRoamingDir = root / "Battle.net";
        deps.paths.battleNetLocalDir = root / "LocalBattle.net";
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
        services["LastLoginAddress"] = "cn.actual.battlenet.com.cn";
        services["LastLoginTassadar"] = "account.battlenet.com.cn";
        clientSection["Services"] = services;
        cfg["5a61123b37cafce1"] = clientSection;
        (void)bnp::writeTextAtomic(deps.paths.battleNetConfig, cfg.dump(2) + "\n");

        vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(loginA))] = tokenAOld;
        vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(loginB))] = tokenB;
        vault.values[wideOfAscii("DEADBEEF")] = {0x99, 0x88, 0x77};

        deps.queryBattleTags = [this]() -> std::vector<bnp::BattleTagRecord> {
            return fakeTags;
        };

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

    void enableRealSqliteReader() {
        deps.queryBattleTags = nullptr;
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

    expectEq(bnp::accountRegionFromEnvironment("cn.actual.battlenet.com.cn"), std::string("CN"), "CN env region");
    expectEq(bnp::accountRegionFromEnvironment("kr.actual.battle.net"), std::string("KR"), "KR env region");
    expectEq(bnp::accountRegionFromEnvironment("us.actual.battle.net"), std::string("US"), "US env region");
    expectEq(bnp::accountRegionFromEnvironment("weird.example"), std::string{}, "unknown env no region label");

    // Pure unique-active-account selector: 5 second window.
    const std::uint64_t win = 5ULL * 10000000ULL;
    const std::uint64_t base = 100000000000ULL;
    expectEq(bnp::selectUniqueActiveAccount({}, win), std::optional<std::uint64_t>{}, "empty active list is nullopt");
    expectEq(bnp::selectUniqueActiveAccount({{10, base}, {20, base - 2 * 10000000ULL}}, win),
        std::optional<std::uint64_t>{}, "two accounts within window is ambiguous");
    expectEq(bnp::selectUniqueActiveAccount({{10, base}, {20, base - 30 * 10000000ULL}}, win),
        std::optional<std::uint64_t>(10), "clear winner returned when second is far older");
}

void testOnlySavedListedAndUnmaskedLogin() {
    Harness h("accounts_list_semantics");
    auto listed = bnp::queryAccountState(h.deps);
    check(listed.accounts.empty(), "before saving, switcher accounts list is empty (no config emails)");
    expectEq(listed.rememberedLogins.size(), 2U, "rememberedLogins exposes Battle.net remembered emails");
    expectEq(listed.primaryLogin, h.loginA, "primaryLogin is SavedAccountNames[0] full email");
    check(h.vault.readNames.empty(), "listing reads zero token slot bytes");

    const auto capturedA = bnp::captureAccountSnapshot(h.deps, h.idA, "主号");
    check(capturedA.ok, "capture A succeeds");
    expectEq(h.vault.readNames.size(), 1U, "capture A reads exactly one value");
    expectEq(h.vault.readNames[0], wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA)),
        "capture A reads only A's hashed slot name");

    listed = bnp::queryAccountState(h.deps);
    expectEq(listed.accounts.size(), 1U, "after capturing A, list has only A (not uncaptured B)");
    expectEq(listed.accounts[0].login, h.loginA, "AccountItemStatus.login carries full unmasked email for UI");
    expectEq(listed.accounts[0].alias, std::string("主号"), "alias roundtrip");
    check(h.vault.readNames.empty() || h.vault.readNames.size() == 1U,
        "queryAccountState reads no additional token bytes after capture");
    // Clear and verify purely queryAccountState does not call read().
    h.vault.clearReadLog();
    (void)bnp::queryAccountState(h.deps);
    check(h.vault.readNames.empty(), "queryAccountState never calls vault.read()");

    const auto indexText = bnp::readTextFile(h.deps.paths.stateDir / L"accounts.json").value_or("");
    check(!containsText(indexText, h.loginA), "accounts.json index has no full email plaintext");
    check(containsText(indexText, "主号"), "index stores alias");

    const auto snapshotPath = h.deps.paths.stateDir / (std::wstring(h.idA.begin(), h.idA.end()) + L".dat");
    const auto snapshotBytes = bnp::readFileBytes(snapshotPath).value_or(std::vector<std::uint8_t>{});
    check(!containsSubsequence(snapshotBytes, toBytes(h.loginA)), "encrypted snapshot hides full email");
    check(!containsSubsequence(snapshotBytes, h.tokenAOld), "encrypted snapshot hides raw UnifiedAuth blob bytes");

    bnp::CaptureOptions optB;
    optB.alias = "小号";
    check(bnp::captureAccountByLogin(h.deps, h.loginB, optB).ok, "capture by explicit login works without prior list entry");
    const auto two = bnp::queryAccountState(h.deps);
    expectEq(two.accounts.size(), 2U, "after capturing B too, list has both A and B");

    bnp::CaptureOptions missingOpt;
    h.vault.values.erase(wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginC)));
    const auto missing = bnp::captureAccountByLogin(h.deps, h.loginC, missingOpt);
    expectEq(missing.code, std::string("account_token_not_found"), "unknown login without token returns not found");
    expectEq(bnp::queryAccountState(h.deps).accounts.size(), 2U, "failed capture does not add account to switcher list");
}

void testBattleTagReadingAndInference() {
    Harness h("accounts_battletag");
    h.fakeTags = {
        {111111, "PlayerA#1001", "cn.actual.battlenet.com.cn"},
        {222222, "PlayerB#2002", "cn.actual.battlenet.com.cn"},
        {333333, "PlayerA#1001", "kr.actual.battle.net"}, // Duplicate tag string in another region!
    };

    // No config files written yet -> no unique active -> no guessed tag.
    auto suggestion = bnp::suggestBattleTagForLogin(h.deps, h.loginA);
    check(suggestion.battleTag.empty(), "no suggestion without activity timestamp evidence");

    // Give lo 222222 recent activity (now), lo 111111 60s older -> unique active is 222222.
    writeProfileConfigFile(h.deps.paths, 222222, 0);
    writeProfileConfigFile(h.deps.paths, 111111, -60);
    expectEq(h.deps.queryBattleTags ? bnp::inferActiveAccountId(h.deps) : std::optional<std::uint64_t>{},
        std::optional<std::uint64_t>(222222), "inferActiveAccountId finds unique recent lo");

    auto listed = bnp::queryAccountState(h.deps);
    expectEq(listed.primaryBattleTag, std::string("PlayerB#2002"), "primaryBattleTag matches inferred active lo");
    expectEq(listed.primaryRegion, std::string("CN"), "primaryRegion derived from environment");

    suggestion = bnp::suggestBattleTagForLogin(h.deps, h.loginA);
    expectEq(suggestion.battleTag, std::string("PlayerB#2002"), "suggestBattleTagForLogin prefill for dialog");
    expectEq(suggestion.accountLo, 222222ULL, "suggestion carries accountLo");

    // Ambiguous timestamps (both within 5s) -> no inference, no guess.
    writeProfileConfigFile(h.deps.paths, 111111, -1);
    check(!bnp::inferActiveAccountId(h.deps).has_value(), "ambiguous timestamps yield no inference");
    suggestion = bnp::suggestBattleTagForLogin(h.deps, h.loginA);
    check(suggestion.battleTag.empty(), "ambiguous inference leaves BattleTag empty");

    // User explicitly confirms tagB + loB in capture options -> stored and live-refreshed via accountLo.
    bnp::CaptureOptions opt;
    opt.alias = "主号";
    opt.explicitBattleTag = true;
    opt.battleTag = "PlayerB#2002";
    opt.accountLo = 222222;
    check(bnp::captureAccountByLogin(h.deps, h.loginA, opt).ok, "capture with confirmed BattleTag succeeds");
    listed = bnp::queryAccountState(h.deps);
    expectEq(listed.accounts.size(), 1U, "captured A appears in switcher list");
    expectEq(listed.accounts[0].login, h.loginA, "full login email in item");
    expectEq(listed.accounts[0].battleTag, std::string("PlayerB#2002"), "confirmed BattleTag on item");
    expectEq(listed.accounts[0].region, std::string("CN"), "region on item");
    expectEq(bnp::accountDisplayLabel(listed.accounts[0]), std::string("alice@example.com [PlayerB#2002 CN] - 主号"),
        "display label includes full email and BattleTag");

    // Nickname changes in login_cache for account 222222 -> auto-reflected via accountLo binding.
    h.fakeTags[1].battleTag = "RenamedB#9999";
    listed = bnp::queryAccountState(h.deps);
    expectEq(listed.accounts[0].battleTag, std::string("RenamedB#9999"), "nickname change refreshes via accountLo");

    // Manual tag string shared by 2 different accounts must NOT bind accountLo to a wrong row.
    bnp::CaptureOptions dupOpt;
    dupOpt.explicitBattleTag = true;
    dupOpt.battleTag = "PlayerA#1001"; // exists for 111111 (CN) and 333333 (KR).
    check(bnp::captureAccountByLogin(h.deps, h.loginB, dupOpt).ok, "capture duplicate tag succeeds");
    // Clear timestamps so no active inference interferes, check B keeps typed string.
    writeProfileConfigFile(h.deps.paths, 222222, -500);
    writeProfileConfigFile(h.deps.paths, 111111, -500);
    const auto twoList = bnp::queryAccountState(h.deps);
    for (const auto& item : twoList.accounts) {
        if (item.id == h.idB) {
            expectEq(item.battleTag, std::string("PlayerA#1001"), "manual shared tag kept verbatim");
            expectEq(item.region, std::string{}, "ambiguous shared tag has no guessed region");
        }
    }

    // Mismatched accountLo vs tag is rejected and unbound (never cross-binds another row's tag).
    bnp::CaptureOptions mismatchOpt;
    mismatchOpt.explicitBattleTag = true;
    mismatchOpt.battleTag = "BetaTag#2222"; // Not matching lo 111111's tag.
    mismatchOpt.accountLo = 111111;
    check(bnp::captureAccountByLogin(h.deps, h.loginB, mismatchOpt).ok, "mismatch tag capture succeeds");
    const auto afterMismatch = bnp::queryAccountState(h.deps);
    for (const auto& item : afterMismatch.accounts) {
        if (item.id == h.idB) {
            expectEq(item.battleTag, std::string("BetaTag#2222"), "user tag kept, mismatched accountLo unbound");
        }
    }

    // Silent recapture (switch auto-refresh style) preserves stored tag/accountLo.
    check(bnp::captureAccountSnapshot(h.deps, h.idA, "").ok, "silent recapture works");
    const auto afterSilent = bnp::queryAccountState(h.deps);
    for (const auto& item : afterSilent.accounts) {
        if (item.id == h.idA) {
            expectEq(item.battleTag, std::string("RenamedB#9999"), "silent recapture preserves bound BattleTag");
        }
    }
}

void testProductionWinsqliteReaderOnTempDb() {
    Harness h("accounts_winsqlite_real");
    check(createTempLoginCacheDb(h.deps.paths.battleNetCacheDb), "created temp SQLite CachedData.db via winsqlite3");
    h.enableRealSqliteReader(); // Exercise production winsqlite3.dll reader, no callback injection.

    const auto dbBefore = bnp::readFileBytes(h.deps.paths.battleNetCacheDb).value_or(std::vector<std::uint8_t>{});
    const auto listed = bnp::queryAccountState(h.deps);
    expectEq(listed.availableBattleTags.size(), 2U, "production winsqlite3 reader read 2 BattleTags from temp DB");
    bool foundAlpha = false, foundBetaKr = false;
    for (const auto& opt : listed.availableBattleTags) {
        if (opt.battleTag == "AlphaTag#1111" && opt.region == "CN" && opt.accountLo == 111111) foundAlpha = true;
        if (opt.battleTag == "BetaTag#2222" && opt.region == "KR" && opt.accountLo == 222222) foundBetaKr = true;
    }
    check(foundAlpha && foundBetaKr, "production reader returns exact tags, regions and account ids");
    const auto dbAfter = bnp::readFileBytes(h.deps.paths.battleNetCacheDb).value_or(std::vector<std::uint8_t>{});
    expectEq(dbBefore, dbAfter, "read-only winsqlite3 open leaves temp DB bytes unchanged");

    // Also verify inference from real Account/<lo>/account.db mtime path.
    const auto accDb = h.deps.paths.battleNetLocalDir / L"Account" / L"111111" / L"account.db";
    (void)bnp::writeTextAtomic(accDb, "not-a-real-db-just-mtime-marker");
    setFileMtimeOffsetSec(accDb, 0);
    expectEq(bnp::inferActiveAccountId(h.deps), std::optional<std::uint64_t>(111111),
        "Account/<lo>/account.db mtime contributes to active inference");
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
        h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))] = h.tokenANew;
        h.vault.clearReadLog();
        const auto originalConfig = h.configRaw();

        const auto result = bnp::switchAccount(h.deps, h.idB);
        check(result.ok && result.code == "switched", "A to B switch succeeds");
        check(h.battleNetRunning && !h.launchedPaths.empty(), "battle.net relaunched");
        expectEq(h.launchedPaths.back(), h.deps.paths.battleNetExeOverride, "launches resolved Battle.net.exe");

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

        expectEq(h.vault.values.at(nameB), h.tokenB, "B slot holds B snapshot bytes");
        expectEq(h.vault.values.at(nameA), h.tokenANew, "A slot untouched by B restoration");
        expectEq(h.vault.values.at(wideOfAscii("DEADBEEF")), std::vector<std::uint8_t>({0x99, 0x88, 0x77}),
            "unrelated vault value untouched");

        check(!std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies"), "Cookies file deleted");
        check(!std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies-wal"), "Cookies-wal deleted");
        expectEq(bnp::readTextFile(h.deps.paths.localCookieDir / L"TransportSecurity").value_or(""),
            std::string("KEEP_TRANSPORT_SECURITY"), "non-whitelist file content preserved");
        expectEq(bnp::readTextFile(h.deps.paths.localCookieDir / L"Reporting and NEL").value_or(""),
            std::string("KEEP_REPORTING"), "non-whitelist Reporting file preserved");

        std::vector<std::filesystem::path> backups;
        for (const auto& entry : std::filesystem::directory_iterator(h.deps.paths.backupDir)) {
            if (entry.path().extension() == ".bak") backups.push_back(entry.path());
        }
        expectEq(backups.size(), 1U, "one config backup created");
        expectEq(bnp::readTextFile(backups.front()).value_or(""), originalConfig, "backup matches original config bytes");

        h.vault.values.erase(nameA);
        const auto back = bnp::switchAccount(h.deps, h.idA);
        check(back.ok, "switch back to A succeeds");
        expectEq(h.vault.values.at(nameA), h.tokenANew, "switch back restores auto-refreshed outgoing A token");
        const auto backNames = nlohmann::json::parse(h.configRaw())["Client"]["SavedAccountNames"].get<std::string>();
        expectEq(backNames, h.loginA + "," + h.loginB, "switch back SavedAccountNames has A first and B kept once");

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
    const auto snapshotB = h.deps.paths.stateDir / (std::wstring(h.idB.begin(), h.idB.end()) + L".dat");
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

std::string base64Test(const std::vector<std::uint8_t>& bytes) {
    DWORD size = 0;
    if (!CryptBinaryToStringA(bytes.data(), static_cast<DWORD>(bytes.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &size)) {
        return {};
    }
    std::string out(size, '\0');
    if (!CryptBinaryToStringA(bytes.data(), static_cast<DWORD>(bytes.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &size)) {
        return {};
    }
    out.resize(size);
    return out;
}

void writeRawFile(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
    const HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(f, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        CloseHandle(f);
    }
}

void setServicesEndpoint(bnp::AccountDeps& deps, const std::string& region,
                         const std::string& address, const std::string& tassadar,
                         const std::string& savedNames) {
    nlohmann::ordered_json j;
    const auto text = bnp::readTextFile(deps.paths.battleNetConfig).value_or("{}");
    j = nlohmann::ordered_json::parse(text);
    j["5a61123b37cafce1"]["Services"]["LastLoginRegion"] = region;
    j["5a61123b37cafce1"]["Services"]["LastLoginAddress"] = address;
    j["5a61123b37cafce1"]["Services"]["LastLoginTassadar"] = tassadar;
    j["5a61123b37cafce1"]["Services"]["CustomPreservedKey"] = "KEEP_ME";
    if (!savedNames.empty()) j["Client"]["SavedAccountNames"] = savedNames;
    (void)bnp::writeTextAtomic(deps.paths.battleNetConfig, j.dump(4) + "\n");
}

nlohmann::json readConfigJsonForTest(const bnp::AccountDeps& deps) {
    return nlohmann::json::parse(bnp::readTextFile(deps.paths.battleNetConfig).value_or("{}"));
}

void writeLegacySnapshotFile(const bnp::AccountDeps& deps, const std::string& login,
                             const std::string& tokenName, const std::vector<std::uint8_t>& tokenBytes,
                             const std::string& region, std::uint64_t accountLo) {
    nlohmann::json obj = {
        {"schema_version", 1},
        {"login_name", login},
        {"login_hash", sha256HexTest(bnp::canonicalAccountLogin(login))},
        {"battle_tag", ""},
        {"region", region},
        {"account_lo", accountLo},
        {"values", nlohmann::json::array({
            nlohmann::json{{"name", tokenName}, {"data_b64", base64Test(tokenBytes)}}
        })}
    };
    const auto id = bnp::accountIdForLogin(login);
    const auto path = deps.paths.stateDir / (std::wstring(id.begin(), id.end()) + L".dat");
    writeRawFile(path, craftDpapiEnvelope(obj));
}

void testCrossRegionSwitching() {
    // Pure helpers.
    expectEq(bnp::accountEnvironmentForRegion("CN"), std::string("cn.actual.battlenet.com.cn"), "CN env host");
    expectEq(bnp::accountEnvironmentForRegion("kr"), std::string("kr.actual.battle.net"), "lowercase kr region env");
    expectEq(bnp::accountEnvironmentForRegion("US"), std::string("us.actual.battle.net"), "US env host");
    expectEq(bnp::accountEnvironmentForRegion("UNKNOWN"), std::string{}, "non-2-letter region env empty");
    expectEq(bnp::accountTassadarForRegion("CN"), std::string("account.battlenet.com.cn"), "CN tassadar host");
    expectEq(bnp::accountTassadarForRegion("KR"), std::string("account.battle.net"), "KR tassadar host");
    expectEq(bnp::accountTassadarForRegion("bad"), std::string{}, "invalid tassadar region empty");

    // 1) CN -> KR and KR -> CN switching updates Services routing and preserves unrelated keys.
    {
        Harness h("accounts_cross_region_roundtrip");
        h.fakeTags = {
            {111111, "CnTag#1111", "cn.actual.battlenet.com.cn"},
            {333333, "KrTag#3333", "kr.actual.battle.net"},
        };
        setServicesEndpoint(h.deps, "CN", "cn.actual.battlenet.com.cn", "account.battlenet.com.cn", h.loginA + "," + h.loginB);

        bnp::CaptureOptions optA;
        optA.explicitBattleTag = true;
        optA.battleTag = "CnTag#1111";
        optA.accountLo = 111111;
        check(bnp::captureAccountByLogin(h.deps, h.loginA, optA).ok, "capture CN account A");

        // User logs KR account B in international environment (config Services now KR, B slot holds tokenB).
        setServicesEndpoint(h.deps, "KR", "kr.actual.battle.net", "account.battle.net", h.loginB + "," + h.loginA);
        bnp::CaptureOptions optB;
        optB.explicitBattleTag = true;
        optB.battleTag = "KrTag#3333";
        optB.accountLo = 333333;
        check(bnp::captureAccountByLogin(h.deps, h.loginB, optB).ok, "capture KR account B");

        // Switch KR (current) -> CN (target A). Must rewrite Services to CN, not leave kr.actual.battle.net!
        h.setupCookies();
        const auto toCn = bnp::switchAccount(h.deps, h.idA);
        check(toCn.ok && toCn.code == "switched", "cross-region KR -> CN switch succeeds");
        const auto cnJson = readConfigJsonForTest(h.deps);
        const auto& cnSvc = cnJson["5a61123b37cafce1"]["Services"];
        expectEq(cnSvc["LastLoginAddress"].get<std::string>(), std::string("cn.actual.battlenet.com.cn"),
            "Services.LastLoginAddress set to CN portal on KR -> CN switch");
        expectEq(cnSvc["LastLoginRegion"].get<std::string>(), std::string("CN"), "Services.LastLoginRegion = CN");
        expectEq(cnSvc["LastLoginTassadar"].get<std::string>(), std::string("account.battlenet.com.cn"),
            "Services.LastLoginTassadar = CN tassadar");
        expectEq(cnSvc["CustomPreservedKey"].get<std::string>(), std::string("KEEP_ME"), "other Services keys preserved");
        expectEq(cnJson["Install"]["DefaultInstallPath"].get<std::string>(), std::string("D:/Games"), "top-level Install preserved");
        expectEq(h.vault.values.at(wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))), h.tokenAOld,
            "CN token restored to CN slot");
        check(!std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies"), "session cookies cleared on cross-region switch");

        // Switch CN -> KR (target B): Services must move back to kr.actual.battle.net and restore KR token.
        const auto toKr = bnp::switchAccount(h.deps, h.idB);
        check(toKr.ok && toKr.code == "switched", "cross-region CN -> KR switch succeeds");
        const auto krJson = readConfigJsonForTest(h.deps);
        const auto& krSvc = krJson["5a61123b37cafce1"]["Services"];
        expectEq(krSvc["LastLoginAddress"].get<std::string>(), std::string("kr.actual.battle.net"),
            "Services.LastLoginAddress set to KR portal on CN -> KR switch");
        expectEq(krSvc["LastLoginRegion"].get<std::string>(), std::string("KR"), "Services.LastLoginRegion = KR");
        expectEq(krSvc["LastLoginTassadar"].get<std::string>(), std::string("account.battle.net"),
            "Services.LastLoginTassadar = global tassadar");
        expectEq(h.vault.values.at(wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginB))), h.tokenB,
            "KR token restored to KR slot");
    }

    // 2) Outgoing silent auto-refresh keeps the profile's own login environment even when config Services is transiently wrong.
    {
        Harness h("accounts_cross_region_autorefresh");
        h.fakeTags = {
            {111111, "CnTag#1111", "cn.actual.battlenet.com.cn"},
            {333333, "KrTag#3333", "kr.actual.battle.net"},
        };
        setServicesEndpoint(h.deps, "CN", "cn.actual.battlenet.com.cn", "account.battlenet.com.cn", h.loginA + "," + h.loginB);
        bnp::CaptureOptions optA;
        optA.explicitBattleTag = true;
        optA.battleTag = "CnTag#1111";
        optA.accountLo = 111111;
        (void)bnp::captureAccountByLogin(h.deps, h.loginA, optA);

        setServicesEndpoint(h.deps, "KR", "kr.actual.battle.net", "account.battle.net", h.loginB + "," + h.loginA);
        bnp::CaptureOptions optB;
        optB.explicitBattleTag = true;
        optB.battleTag = "KrTag#3333";
        optB.accountLo = 333333;
        (void)bnp::captureAccountByLogin(h.deps, h.loginB, optB);

        // Corrupt transient state: SavedAccountNames[0] = A (CN), but config Services = KR, and A slot holds tokenANew.
        setServicesEndpoint(h.deps, "KR", "kr.actual.battle.net", "account.battle.net", h.loginA + "," + h.loginB);
        h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))] = h.tokenANew;

        // Switch to B: outgoing A auto-refreshes token bytes (tokenANew) while config Services still says KR.
        check(bnp::switchAccount(h.deps, h.idB).ok, "switch to B with transient KR config succeeds");
        check(bnp::switchAccount(h.deps, h.idA).ok, "switch back to A afterwards succeeds");
        const auto j = readConfigJsonForTest(h.deps);
        expectEq(j["5a61123b37cafce1"]["Services"]["LastLoginAddress"].get<std::string>(),
            std::string("cn.actual.battlenet.com.cn"),
            "A snapshot kept CN login environment through silent refresh under KR config");
        expectEq(h.vault.values.at(wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))), h.tokenANew,
            "A snapshot auto-refreshed token bytes preserved");
    }

    // 3) Legacy snapshots (no login_environment field) resolve via accountLo in login_cache or region fallback.
    {
        Harness h("accounts_legacy_kr_by_lo");
        h.fakeTags = {{333333, "KrTag#3333", "kr.actual.battle.net"}};
        writeLegacySnapshotFile(h.deps, h.loginB, bnp::unifiedAuthValueNameForLogin(h.loginB), h.tokenB, "", 333333);
        const auto r = bnp::switchAccount(h.deps, h.idB);
        check(r.ok, "legacy snapshot without login_environment but with accountLo switches");
        const auto s = readConfigJsonForTest(h.deps)["5a61123b37cafce1"]["Services"];
        expectEq(s["LastLoginAddress"].get<std::string>(), std::string("kr.actual.battle.net"),
            "legacy snapshot resolves environment from login_cache accountLo");
        expectEq(s["LastLoginRegion"].get<std::string>(), std::string("KR"), "legacy LastLoginRegion KR");
    }
    {
        Harness h("accounts_legacy_cn_by_region");
        h.fakeTags = {}; // login_cache unavailable: region fallback must still produce CN triplet.
        writeLegacySnapshotFile(h.deps, h.loginB, bnp::unifiedAuthValueNameForLogin(h.loginB), h.tokenB, "CN", 0);
        setServicesEndpoint(h.deps, "KR", "kr.actual.battle.net", "account.battle.net", h.loginA + "," + h.loginB);
        const auto r = bnp::switchAccount(h.deps, h.idB);
        check(r.ok, "legacy snapshot resolves environment from stored region CN");
        const auto s = readConfigJsonForTest(h.deps)["5a61123b37cafce1"]["Services"];
        expectEq(s["LastLoginAddress"].get<std::string>(), std::string("cn.actual.battlenet.com.cn"),
            "legacy CN region maps to cn.actual.battlenet.com.cn");
        expectEq(s["LastLoginTassadar"].get<std::string>(), std::string("account.battlenet.com.cn"),
            "legacy CN region maps Tassadar to account.battlenet.com.cn");
    }

    // 4) Unknown endpoint fails closed BEFORE closing Battle.net, writing config/registry or deleting cookies.
    {
        Harness h("accounts_unknown_region_fail_closed");
        h.fakeTags = {};
        const auto nameC = bnp::unifiedAuthValueNameForLogin(h.loginC);
        writeLegacySnapshotFile(h.deps, h.loginC, nameC, h.tokenB, "", 0);
        setServicesEndpoint(h.deps, "KR", "kr.actual.battle.net", "account.battle.net", h.loginA + "," + h.loginC);
        h.setupCookies();
        const auto beforeCfg = h.configRaw();
        h.vault.writeNames.clear();
        h.events.clear();
        const auto r = bnp::switchAccount(h.deps, h.idC);
        expectEq(r.code, std::string("target_region_unknown"), "unknown region returns target_region_unknown");
        check(!r.ok, "unknown region switch returns failure");
        check(h.events.empty(), "unknown region does not close or launch Battle.net");
        check(h.battleNetRunning, "Battle.net stays running on unknown region refusal");
        expectEq(h.configRaw(), beforeCfg, "config byte-identical on unknown region refusal");
        check(h.vault.writeNames.empty(), "no registry token writes on unknown region refusal");
        check(std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies"), "cookies untouched on refusal");
        check(!std::filesystem::exists(h.deps.paths.backupDir), "no backup directory created on pre-close refusal");
    }

    // 5) Services lookup follows the section that owns Services rather than hardcoding one section key.
    {
        Harness h("accounts_custom_section_key");
        auto raw = bnp::readTextFile(h.deps.paths.battleNetConfig).value_or("{}");
        auto j = nlohmann::json::parse(raw);
        j["1111222233334444"] = j["5a61123b37cafce1"];
        j.erase("5a61123b37cafce1");
        (void)bnp::writeTextAtomic(h.deps.paths.battleNetConfig, j.dump(4) + "\n");
        h.fakeTags = {{333333, "KrTag#3333", "kr.actual.battle.net"}};
        bnp::CaptureOptions optB;
        optB.explicitBattleTag = true;
        optB.battleTag = "KrTag#3333";
        optB.accountLo = 333333;
        check(bnp::captureAccountByLogin(h.deps, h.loginB, optB).ok, "capture B under custom section key");
        // Also put services key inside custom section with LastLoginAddress KR so it resolves B's KR endpoint.
        check(bnp::switchAccount(h.deps, h.idB).ok, "switch B works with non-default section key");
        const auto out = readConfigJsonForTest(h.deps);
        check(!out.contains("5a61123b37cafce1"), "does not create extra 5a61123b37cafce1 section when another section owns Services");
        expectEq(out["1111222233334444"]["Services"]["LastLoginAddress"].get<std::string>(),
            std::string("kr.actual.battle.net"), "custom section Services updated with KR address");
    }

    // 6) primaryBattleTag and suggestBattleTag do not pair a tokenless stale primaryLogin with another account's tag.
    {
        Harness h("accounts_primary_tag_guard");
        h.fakeTags = {
            {111111, "PlayerA#1001", "cn.actual.battlenet.com.cn"},
            {222222, "PlayerB#2002", "kr.actual.battle.net"},
        };
        writeProfileConfigFile(h.deps.paths, 222222, 0);
        writeProfileConfigFile(h.deps.paths, 111111, -60);
        h.vault.clearReadLog();
        h.vault.values.erase(wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA)));

        const auto listed = bnp::queryAccountState(h.deps);
        expectEq(listed.primaryLogin, h.loginA, "primaryLogin still reports SavedAccountNames[0]");
        check(listed.primaryBattleTag.empty(), "primaryBattleTag not paired from another account when primary slot missing");
        check(listed.primaryRegion.empty(), "primaryRegion empty when primary token slot missing");
        const auto sugg = bnp::suggestBattleTagForLogin(h.deps, h.loginA);
        check(sugg.battleTag.empty(), "suggestBattleTagForLogin does not guess active tag for tokenless email");
        check(h.vault.readNames.empty(), "primary tag guard performs zero vault.read calls");

        // Control: restore A's slot -> inference shown again.
        h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))] = h.tokenAOld;
        const auto listed2 = bnp::queryAccountState(h.deps);
        expectEq(listed2.primaryBattleTag, std::string("PlayerB#2002"), "control: primaryBattleTag shown when slot present");
        check(h.vault.readNames.empty(), "control: still zero vault.read calls");
    }
}

void testDeleteSavedAccount() {
    auto datPathFor = [](const bnp::AccountDeps& deps, const std::string& id) {
        return deps.paths.stateDir / (std::wstring(id.begin(), id.end()) + L".dat");
    };
    auto indexRawFor = [](const bnp::AccountDeps& deps) {
        return bnp::readTextFile(deps.paths.stateDir / L"accounts.json").value_or("");
    };

    // 1) Deleting a saved profile removes only local <id>.dat + index entry; zero registry/config/process/cookie side effects.
    {
        Harness h("accounts_delete_basic");
        bnp::captureAccountSnapshot(h.deps, h.idA, "主号A");
        bnp::captureAccountSnapshot(h.deps, h.idB, "小号B");
        h.setupCookies();
        const auto bDatBefore = bnp::readFileBytes(datPathFor(h.deps, h.idB)).value_or(std::vector<std::uint8_t>{});
        const auto vaultBefore = h.vault.values;
        const auto configBefore = h.configRaw();
        const auto nameA = wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA));
        h.vault.clearReadLog();

        const auto result = bnp::deleteAccountSnapshot(h.deps, h.idA);
        check(result.ok && result.code == "deleted", "delete saved A succeeds");
        check(result.message.find(h.loginA) != std::string::npos && result.message.find("主号A") != std::string::npos,
            "delete success message names the deleted account label (read before removing .dat)");
        check(!std::filesystem::exists(datPathFor(h.deps, h.idA)), "A .dat file removed on delete");
        check(std::filesystem::exists(datPathFor(h.deps, h.idB)), "B .dat file kept on delete A");
        expectEq(bnp::readFileBytes(datPathFor(h.deps, h.idB)).value_or(std::vector<std::uint8_t>{}), bDatBefore,
            "B .dat bytes byte-identical after deleting A");

        check(h.vault.values == vaultBefore, "delete performs zero registry value content changes");
        check(h.vault.readNames.empty(), "delete performs zero vault.read calls");
        check(h.vault.writeNames.empty(), "delete performs zero vault.write calls");
        check(h.vault.containsNames.empty(), "delete performs zero vault.contains calls");

        const auto indexRaw = indexRawFor(h.deps);
        check(!indexRaw.empty() && !containsText(indexRaw, h.loginA) && !containsText(indexRaw, h.loginB),
            "accounts.json remains free of full email plaintext after delete");
        const auto idx = nlohmann::json::parse(indexRaw);
        check(idx["schema_version"].get<int>() == 1 && idx["profiles"].size() == 1 &&
            idx["profiles"][0]["id"].get<std::string>() == h.idB &&
            idx["profiles"][0]["alias"].get<std::string>() == "小号B",
            "accounts.json keeps only B entry with its alias");

        h.vault.containsNames.clear();
        const auto listed = bnp::queryAccountState(h.deps);
        check(listed.accounts.size() == 1 && listed.accounts[0].id == h.idB && listed.accounts[0].login == h.loginB,
            "queryAccountState lists only B after deleting A");
        expectEq(listed.primaryLogin, h.loginA, "primaryLogin still reports Battle.net SavedAccountNames[0] (not changed)");
        check(h.vault.readNames.empty() && h.vault.writeNames.empty(), "post-delete query still performs zero vault.read/write");
        check(h.vault.values.count(nameA) == 1 && h.vault.values.at(nameA) == vaultBefore.at(nameA),
            "A UnifiedAuth registry slot bytes remain untouched after deleting A snapshot");
        expectEq(h.configRaw(), configBefore, "Battle.net.config byte-identical after delete");
        check(std::filesystem::exists(h.deps.paths.localCookieDir / L"Cookies"), "cookies untouched by delete");
        check(h.events.empty(), "no process close/launch hooks fired on delete");
        check(!std::filesystem::exists(h.deps.paths.backupDir), "no config backup created by delete");

        // Deleted A cannot be switched to (snapshot_missing before touching Battle.net or config).
        const auto switchDeleted = bnp::switchAccount(h.deps, h.idA);
        expectEq(switchDeleted.code, std::string("snapshot_missing"), "switching to deleted A is rejected with snapshot_missing");
        check(!std::filesystem::exists(datPathFor(h.deps, h.idA)), "failed switch to deleted A does not recreate .dat");
        expectEq(h.configRaw(), configBefore, "failed switch to deleted A leaves config unchanged");

        // Deleting an already-deleted valid-format id returns snapshot_not_found and keeps B intact.
        const auto again = bnp::deleteAccountSnapshot(h.deps, h.idA);
        expectEq(again.code, std::string("snapshot_not_found"), "second delete of same id returns snapshot_not_found");
        const auto neverSaved = bnp::deleteAccountSnapshot(h.deps, h.idC);
        expectEq(neverSaved.code, std::string("snapshot_not_found"), "delete of never-saved id returns snapshot_not_found");
        expectEq(nlohmann::json::parse(indexRawFor(h.deps))["profiles"].size(), 1U, "not-found deletes leave index unchanged");

        // Invalid or non-canonical IDs are rejected before any filesystem work.
        for (const std::string& badId : {std::string(""), std::string("../evil"), std::string("ABCDEF0123456789"),
            std::string("0123456789abcde"), std::string("0123456789abcdef0")}) {
            const auto r = bnp::deleteAccountSnapshot(h.deps, badId);
            check(!r.ok && r.code == "invalid_account_id", "invalid profile id rejected on delete");
        }
        check(h.vault.values == vaultBefore, "registry unchanged after invalid/not-found deletes");
    }

    // 2) Deleting the current outgoing account must NOT be resurrected by switch-away auto-refresh,
    //    nor may an outgoing account's token bytes be read when it has no saved snapshot.
    {
        Harness h("accounts_delete_no_resurrect");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        bnp::captureAccountSnapshot(h.deps, h.idB);
        check(bnp::deleteAccountSnapshot(h.deps, h.idA).ok, "delete current primary A snapshot");

        const auto nameA = wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA));
        h.vault.values[nameA] = h.tokenANew; // Live token slot in registry (Battle.net still logged into A).
        const auto listed = bnp::queryAccountState(h.deps);
        expectEq(listed.primaryLogin, h.loginA, "Battle.net still logged into A after local snapshot delete");
        h.vault.clearReadLog();

        const auto toB = bnp::switchAccount(h.deps, h.idB);
        check(toB.ok, "switch from deleted-A current session to saved B succeeds");
        check(std::find(h.vault.readNames.begin(), h.vault.readNames.end(), nameA) == h.vault.readNames.end(),
            "switch-away auto-refresh does NOT read outgoing A token when A has no saved snapshot");
        check(!std::filesystem::exists(datPathFor(h.deps, h.idA)), "deleted A snapshot NOT recreated by switching away from A");
        const auto afterList = bnp::queryAccountState(h.deps);
        check(afterList.accounts.size() == 1 && afterList.accounts[0].id == h.idB,
            "deleted A stays absent from saved switcher list after switching to B");
    }

    // 3) Auto-refresh never silently captures a never-saved outgoing account during switch (user-confirmed ownership only).
    {
        Harness h("accounts_autorefresh_never_saves_unsaved");
        bnp::captureAccountSnapshot(h.deps, h.idB);
        const auto nameA = wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA));
        h.vault.clearReadLog();
        const auto toB = bnp::switchAccount(h.deps, h.idB);
        check(toB.ok, "switch to saved B with unsaved current A succeeds");
        check(std::find(h.vault.readNames.begin(), h.vault.readNames.end(), nameA) == h.vault.readNames.end(),
            "unsaved outgoing A token bytes are never read for auto-refresh");
        check(!std::filesystem::exists(datPathFor(h.deps, h.idA)), "never-saved outgoing A is not auto-captured on switch");
        check(bnp::queryAccountState(h.deps).accounts.size() == 1, "only explicitly saved B appears after switch");
    }

    // 4) Positive control: an existing saved outgoing account still gets its token auto-refreshed on switch-away.
    {
        Harness h("accounts_autorefresh_still_refreshes_saved");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        bnp::captureAccountSnapshot(h.deps, h.idB);
        h.vault.values[wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))] = h.tokenANew;
        h.vault.clearReadLog();
        check(bnp::switchAccount(h.deps, h.idB).ok, "switch saved A -> saved B succeeds");
        check(bnp::switchAccount(h.deps, h.idA).ok, "switch back to A restores auto-refreshed token");
        expectEq(h.vault.values.at(wideOfAscii(bnp::unifiedAuthValueNameForLogin(h.loginA))), h.tokenANew,
            "saved outgoing A still auto-refreshes to tokenANew and restores it");
    }

    // 5) Deleting the last remaining account leaves a valid empty index; re-capturing later works cleanly.
    {
        Harness h("accounts_delete_last_and_recapture");
        bnp::captureAccountSnapshot(h.deps, h.idA, "旧备注");
        check(bnp::queryAccountState(h.deps).statusText.find("已保存 1 个可切换账号") != std::string::npos,
            "idle statusText reports saved count when snapshots exist instead of saying none saved");
        check(bnp::deleteAccountSnapshot(h.deps, h.idA).ok, "delete sole saved account");
        const auto emptyState = bnp::queryAccountState(h.deps);
        check(emptyState.accounts.empty(), "accounts list empty after deleting sole account");
        check(emptyState.statusText.find("尚未保存可切换账号") != std::string::npos,
            "idle statusText guides capture when zero snapshots saved");
        const auto idx = nlohmann::json::parse(indexRawFor(h.deps));
        check(idx["profiles"].is_array() && idx["profiles"].empty(), "accounts.json keeps valid empty profiles array");

        check(bnp::captureAccountSnapshot(h.deps, h.idA, "重新收录").ok, "re-capture after delete succeeds");
        const auto relisted = bnp::queryAccountState(h.deps);
        check(relisted.accounts.size() == 1 && relisted.accounts[0].alias == "重新收录",
            "re-captured account listed with new alias after delete");
    }

    // 6) Corrupt accounts.json fails closed: never deletes .dat when index cannot be safely rewritten.
    {
        Harness h("accounts_delete_corrupt_index_guard");
        bnp::captureAccountSnapshot(h.deps, h.idA);
        (void)bnp::writeTextAtomic(h.deps.paths.stateDir / L"accounts.json", "{not valid json");
        const auto r = bnp::deleteAccountSnapshot(h.deps, h.idA);
        check(!r.ok && r.code == "account_index_invalid", "corrupt index blocks delete with account_index_invalid");
        check(std::filesystem::exists(datPathFor(h.deps, h.idA)), ".dat preserved when index is corrupt");
    }
}

void testAccountMessageLocalization() {
    const auto previous = bnp::activeUiLanguage();
    Harness h("accounts_i18n_messages");
    h.fakeTags.push_back({1001, "TagA#1111", "cn.actual.battlenet.com.cn"});

    bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);
    const auto capZh = bnp::captureAccountSnapshot(h.deps, h.idA, "主号");
    check(capZh.ok && capZh.message.find("已保存") != std::string::npos, "zh capture message in zh-CN");

    bnp::setActiveUiLanguage(bnp::UiLanguage::EnUS);
    const auto idleEn = bnp::queryAccountState(h.deps);
    check(idleEn.statusText.find("Saved accounts: 1") != std::string::npos,
        "idle statusText formatted in en-US");
    check(bnp::formatAccountMessage(capZh.messageId, capZh.messageArg0, capZh.messageArg1).find(L"Saved login credentials for") != std::wstring::npos,
        "stored op result re-localizes to en-US");
    check(bnp::formatAccountMessage(idleEn.statusTextId, idleEn.statusTextArg0, idleEn.statusTextArg1).find(L"Saved accounts: 1") != std::wstring::npos,
        "idle status re-localizes to en-US");

    const auto swEn = bnp::switchAccount(h.deps, h.idB);
    check(!swEn.ok && swEn.code == "snapshot_missing", "unsaved target still fails closed");
    (void)bnp::captureAccountSnapshot(h.deps, h.idB);
    const auto toBEn = bnp::switchAccount(h.deps, h.idB);
    check(toBEn.ok && toBEn.message.find("(CN)") != std::string::npos && toBEn.message.find("Switched to ") != std::string::npos,
        "switch success message localized in en-US");

    bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);
    check(bnp::formatAccountMessage(toBEn.messageId, toBEn.messageArg0, toBEn.messageArg1).find(L"国服环境") != std::wstring::npos,
        "switch environment label re-localizes back to zh-CN");
    check(bnp::queryAccountState(h.deps).statusText.find("已保存 2 个可切换账号") != std::string::npos,
        "idle statusText formatted in zh-CN");

    bnp::setActiveUiLanguage(previous);
}

} // namespace

int main() {
    bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);
    testPureHelpers();
    testOnlySavedListedAndUnmaskedLogin();
    testBattleTagReadingAndInference();
    testProductionWinsqliteReaderOnTempDb();
    testSwitchFlow();
    testBindingAndTamperResistance();
    testCrossRegionSwitching();
    testDeleteSavedAccount();
    testAccountMessageLocalization();
    if (failures) std::cerr << failures << " account test(s) failed\n";
    else std::cout << "All account switching core tests passed\n";
    return failures ? 1 : 0;
}
