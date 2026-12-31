#include "accounts.hpp"

#include "i18n.hpp"
#include "utility.hpp"

#include <Windows.h>
#include <Shellapi.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <wincrypt.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <set>

namespace bnp {
namespace {

using nlohmann::ordered_json;

constexpr wchar_t UNIFIED_AUTH_KEY[] = L"SOFTWARE\\Blizzard Entertainment\\Battle.net\\UnifiedAuth";
constexpr std::size_t MAX_TOKEN_BYTES = 8192;
constexpr std::size_t MAX_SNAPSHOT_FILE_BYTES = 128 * 1024;
constexpr std::size_t MAX_INDEX_FILE_BYTES = 256 * 1024;
constexpr char DPAPI_ENTROPY[] = "BNet-Patcher.AccountContainer.v1";
constexpr std::uint64_t ACTIVE_WINDOW_TICKS = 5ULL * 10000000ULL; // 5 seconds in 100 ns FILETIME units.

const wchar_t* const COOKIE_WHITELIST[] = {
    L"Cookies", L"Cookies-journal", L"Cookies-wal", L"Cookies-shm",
};

bool isLowerHex16(std::string_view value) {
    if (value.size() != 16) return false;
    for (char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool isUpperHex8(std::string_view value) {
    if (value.size() != 8) return false;
    for (char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

std::string readStringField(const nlohmann::json& object, const char* key) {
    if (!object.is_object() || !object.contains(key) || !object[key].is_string()) return {};
    return object[key].get<std::string>();
}

std::string trimAscii(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n\f\v");
    if (first == std::string_view::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n\f\v");
    return std::string(value.substr(first, last - first + 1));
}

std::string sanitizeUtf8Text(std::string_view value, std::size_t maxWideUnits) {
    const auto trimmed = trimAscii(value);
    std::string cleaned;
    cleaned.reserve(trimmed.size());
    for (const unsigned char c : trimmed) {
        if (c < 0x20U || c == 0x7fU) continue;
        cleaned.push_back(static_cast<char>(c));
    }
    auto wide = widen(cleaned);
    if (wide.empty() && !cleaned.empty()) return {};
    if (wide.size() > maxWideUnits) wide.resize(maxWideUnits);
    return narrow(wide);
}

std::string hexOf(const std::uint8_t* data, std::size_t size, bool upper) {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out(size * 2, '0');
    for (std::size_t i = 0; i < size; ++i) {
        out[i * 2] = digits[data[i] >> 4U];
        out[i * 2 + 1] = digits[data[i] & 15U];
    }
    return out;
}

std::string formatHashHex8(std::uint32_t hash) {
    std::array<std::uint8_t, 4> bytes{
        static_cast<std::uint8_t>((hash >> 24U) & 0xffU),
        static_cast<std::uint8_t>((hash >> 16U) & 0xffU),
        static_cast<std::uint8_t>((hash >> 8U) & 0xffU),
        static_cast<std::uint8_t>(hash & 0xffU),
    };
    return hexOf(bytes.data(), bytes.size(), true);
}

std::string formatHexLower(std::uint64_t value) {
    std::array<char, 32> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, 16);
    if (result.ec != std::errc{}) return {};
    return std::string(buffer.data(), result.ptr);
}

std::string sha256HexString(std::string_view text) {
    std::array<std::uint8_t, 32> hash{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    const auto status = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()),
        hash.data(), static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) return {};
    return hexOf(hash.data(), hash.size(), false);
}

std::wstring narrowAsciiToWide(std::string_view value) {
    return std::wstring(value.begin(), value.end());
}

std::string narrowAscii(const std::wstring& value) {
    std::string out;
    out.reserve(value.size());
    for (wchar_t ch : value) out.push_back(static_cast<char>(ch & 0x7f));
    return out;
}

std::vector<std::wstring> candidateValueNamesForLogin(std::string_view login) {
    const auto canonical = canonicalAccountLogin(login);
    if (canonical.empty()) return {};
    std::vector<std::wstring> result{narrowAsciiToWide(formatHashHex8(murmurHash2Seed0(canonical)))};
    const auto trimmed = trimAscii(login);
    if (trimmed != canonical) {
        result.push_back(narrowAsciiToWide(formatHashHex8(murmurHash2Seed0(trimmed))));
    }
    return result;
}

std::string base64Encode(const std::vector<std::uint8_t>& data) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = i + 1 < data.size() ? data[i + 1] : 0U;
        const std::uint32_t b2 = i + 2 < data.size() ? data[i + 2] : 0U;
        const std::uint32_t triple = (b0 << 16U) | (b1 << 8U) | b2;
        out.push_back(table[(triple >> 18U) & 63U]);
        out.push_back(table[(triple >> 12U) & 63U]);
        out.push_back(i + 1 < data.size() ? table[(triple >> 6U) & 63U] : '=');
        out.push_back(i + 2 < data.size() ? table[triple & 63U] : '=');
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> base64Decode(std::string_view text) {
    if (text.empty() || text.size() % 4 != 0) return std::nullopt;
    std::array<int, 256> reverse{};
    reverse.fill(-1);
    const std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (std::size_t i = 0; i < alphabet.size(); ++i) {
        reverse[static_cast<std::uint8_t>(alphabet[i])] = static_cast<int>(i);
    }
    std::vector<std::uint8_t> out;
    out.reserve((text.size() / 4) * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        const bool lastGroup = i + 4 == text.size();
        const unsigned char c0 = static_cast<unsigned char>(text[i]);
        const unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
        const unsigned char c2 = static_cast<unsigned char>(text[i + 2]);
        const unsigned char c3 = static_cast<unsigned char>(text[i + 3]);
        if (c0 == '=' || c1 == '=' || reverse[c0] < 0 || reverse[c1] < 0) return std::nullopt;
        if (c2 == '=') {
            if (!lastGroup || c3 != '=') return std::nullopt;
            const std::uint32_t triple = (static_cast<std::uint32_t>(reverse[c0]) << 18U) |
                (static_cast<std::uint32_t>(reverse[c1]) << 12U);
            out.push_back(static_cast<std::uint8_t>((triple >> 16U) & 0xffU));
            continue;
        }
        if (reverse[c2] < 0) return std::nullopt;
        if (c3 == '=') {
            if (!lastGroup) return std::nullopt;
            const std::uint32_t triple = (static_cast<std::uint32_t>(reverse[c0]) << 18U) |
                (static_cast<std::uint32_t>(reverse[c1]) << 12U) |
                (static_cast<std::uint32_t>(reverse[c2]) << 6U);
            out.push_back(static_cast<std::uint8_t>((triple >> 16U) & 0xffU));
            out.push_back(static_cast<std::uint8_t>((triple >> 8U) & 0xffU));
            continue;
        }
        if (reverse[c3] < 0) return std::nullopt;
        const std::uint32_t triple = (static_cast<std::uint32_t>(reverse[c0]) << 18U) |
            (static_cast<std::uint32_t>(reverse[c1]) << 12U) |
            (static_cast<std::uint32_t>(reverse[c2]) << 6U) |
            static_cast<std::uint32_t>(reverse[c3]);
        out.push_back(static_cast<std::uint8_t>((triple >> 16U) & 0xffU));
        out.push_back(static_cast<std::uint8_t>((triple >> 8U) & 0xffU));
        out.push_back(static_cast<std::uint8_t>(triple & 0xffU));
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> protectContainer(const std::vector<std::uint8_t>& plain) {
    if (plain.empty()) return std::nullopt;
    DATA_BLOB input{static_cast<DWORD>(plain.size()), const_cast<BYTE*>(plain.data())};
    DATA_BLOB entropy{static_cast<DWORD>(sizeof(DPAPI_ENTROPY) - 1),
        reinterpret_cast<BYTE*>(const_cast<char*>(DPAPI_ENTROPY))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> result;
    if (output.pbData && output.cbData > 0) {
        result.assign(output.pbData, output.pbData + output.cbData);
    }
    if (output.pbData) LocalFree(output.pbData);
    if (result.empty()) return std::nullopt;
    return result;
}

std::optional<std::vector<std::uint8_t>> unprotectContainer(const std::vector<std::uint8_t>& cipher) {
    if (cipher.empty()) return std::nullopt;
    DATA_BLOB input{static_cast<DWORD>(cipher.size()), const_cast<BYTE*>(cipher.data())};
    DATA_BLOB entropy{static_cast<DWORD>(sizeof(DPAPI_ENTROPY) - 1),
        reinterpret_cast<BYTE*>(const_cast<char*>(DPAPI_ENTROPY))};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> result;
    if (output.pbData && output.cbData > 0) {
        result.assign(output.pbData, output.pbData + output.cbData);
    }
    if (output.pbData) LocalFree(output.pbData);
    return result;
}

bool writeBytesAtomic(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;
    auto temp = path;
    temp += L".tmp";
    const HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1024U * 1024U));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + offset, chunk, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        offset += written;
    }
    if (ok && !FlushFileBuffers(file)) ok = false;
    CloseHandle(file);
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

std::filesystem::path profileFilePath(const AccountDeps& deps, const std::string& id) {
    return deps.paths.stateDir / (narrowAsciiToWide(id) + L".dat");
}

std::filesystem::path indexFilePath(const AccountDeps& deps) {
    return deps.paths.stateDir / L"accounts.json";
}

struct IndexEntry {
    std::string id;
    std::string alias;
    std::vector<std::string> valueNames;
    bool hasSnapshot = false;
    std::string updatedAt;
};

bool loadIndex(const AccountDeps& deps, std::vector<IndexEntry>& out) {
    out.clear();
    if (!std::filesystem::exists(indexFilePath(deps))) return true;
    const auto text = readTextFile(indexFilePath(deps), MAX_INDEX_FILE_BYTES);
    if (!text) return false;
    try {
        const auto json = nlohmann::json::parse(*text);
        if (!json.is_object() || !json.contains("schema_version") ||
            !json["schema_version"].is_number_integer() || json["schema_version"].get<int>() != 1 ||
            !json.contains("profiles") || !json["profiles"].is_array()) {
            return false;
        }
        for (const auto& item : json["profiles"]) {
            if (!item.is_object() || !item.contains("id") || !item["id"].is_string()) continue;
            IndexEntry entry;
            entry.id = item["id"].get<std::string>();
            if (!isLowerHex16(entry.id)) continue;
            entry.alias = sanitizeUtf8Text(readStringField(item, "alias"), 48);
            entry.updatedAt = readStringField(item, "updated_at");
            if (item.contains("has_snapshot") && item["has_snapshot"].is_boolean()) {
                entry.hasSnapshot = item["has_snapshot"].get<bool>();
            }
            if (item.contains("value_names") && item["value_names"].is_array()) {
                for (const auto& name : item["value_names"]) {
                    if (name.is_string() && isUpperHex8(name.get<std::string>())) {
                        entry.valueNames.push_back(name.get<std::string>());
                    }
                }
            }
            out.push_back(std::move(entry));
        }
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

bool saveIndex(const AccountDeps& deps, const std::vector<IndexEntry>& entries) {
    ordered_json root = ordered_json::object();
    root["schema_version"] = 1;
    root["profiles"] = ordered_json::array();
    for (const auto& entry : entries) {
        ordered_json item = ordered_json::object();
        item["id"] = entry.id;
        item["alias"] = entry.alias;
        item["has_snapshot"] = entry.hasSnapshot;
        item["updated_at"] = entry.updatedAt;
        item["value_names"] = entry.valueNames;
        root["profiles"].push_back(std::move(item));
    }
    return writeTextAtomic(indexFilePath(deps), root.dump(2) + "\n");
}

bool isValidLowerHost(std::string_view s) {
    if (s.size() < 4 || s.size() > 64) return false;
    if (s.find('.') == std::string_view::npos) return false;
    if (s.front() == '.' || s.back() == '.' || s.front() == '-' || s.back() == '-') return false;
    if (s.find("..") != std::string_view::npos) return false;
    for (const char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    }
    return true;
}

std::string normalizeLoginEnvironment(std::string_view host) {
    const auto lower = lowerAscii(trimAscii(host));
    if (!isValidLowerHost(lower)) return {};
    if (accountRegionFromEnvironment(lower).empty()) return {};
    return lower;
}

std::string normalizeTassadarHost(std::string_view host) {
    const auto lower = lowerAscii(trimAscii(host));
    return isValidLowerHost(lower) ? lower : std::string{};
}

std::string orderedStringField(const ordered_json& obj, const char* key) {
    if (!obj.is_object() || !obj.contains(key) || !obj[key].is_string()) return {};
    return obj[key].get<std::string>();
}

struct SnapshotValue {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

struct LoadedSnapshot {
    std::string loginName;
    std::string battleTag;
    std::string region;
    std::string loginEnvironment; // Exact login environment host where this token belongs (optional on legacy files).
    std::string loginTassadar;    // Matching Services.LastLoginTassadar host.
    std::uint64_t accountLo = 0;
    std::vector<SnapshotValue> values;
};

bool loadProfileSnapshot(const AccountDeps& deps, const std::string& id, LoadedSnapshot& out) {
    if (!isLowerHex16(id)) return false;
    const auto cipher = readFileBytes(profileFilePath(deps, id), MAX_SNAPSHOT_FILE_BYTES);
    if (!cipher) return false;
    const auto plain = unprotectContainer(*cipher);
    if (!plain || plain->empty()) return false;
    try {
        const auto text = std::string(reinterpret_cast<const char*>(plain->data()), plain->size());
        const auto json = nlohmann::json::parse(text);
        if (!json.is_object() || !json.contains("schema_version") ||
            !json["schema_version"].is_number_integer() || json["schema_version"].get<int>() != 1 ||
            !json.contains("values") || !json["values"].is_array()) {
            return false;
        }
        const auto loginName = trimAscii(readStringField(json, "login_name"));
        const auto canonical = canonicalAccountLogin(loginName);
        const auto digest = sha256HexString(canonical);
        if (canonical.empty() || digest.empty() || readStringField(json, "login_hash") != digest ||
            accountIdForLogin(loginName) != id) {
            return false;
        }
        const auto items = json["values"];
        if (items.empty() || items.size() > 8) return false;
        std::set<std::wstring> allowed;
        for (const auto& candidate : candidateValueNamesForLogin(loginName)) allowed.insert(candidate);
        LoadedSnapshot loaded;
        loaded.loginName = loginName;
        loaded.battleTag = sanitizeUtf8Text(readStringField(json, "battle_tag"), 64);
        loaded.region = sanitizeUtf8Text(readStringField(json, "region"), 8);
        loaded.loginEnvironment = normalizeLoginEnvironment(readStringField(json, "login_environment"));
        loaded.loginTassadar = normalizeTassadarHost(readStringField(json, "login_tassadar"));
        if (json.contains("account_lo") && json["account_lo"].is_number_integer()) {
            const auto rawLo = json["account_lo"].get<std::int64_t>();
            if (rawLo > 0) loaded.accountLo = static_cast<std::uint64_t>(rawLo);
        }
        for (const auto& item : items) {
            if (!item.is_object()) return false;
            const auto name = readStringField(item, "name");
            if (!isUpperHex8(name)) return false;
            if (!allowed.contains(narrowAsciiToWide(name))) return false; // Never allow cross-account slot injection.
            const auto bytes = base64Decode(readStringField(item, "data_b64"));
            if (!bytes || bytes->empty() || bytes->size() > MAX_TOKEN_BYTES) return false;
            loaded.values.push_back({name, *bytes});
        }
        out = std::move(loaded);
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

bool readBattleNetConfigRaw(const AccountPaths& paths, std::string& raw, ordered_json& json) {
    const auto bytes = readFileBytes(paths.battleNetConfig, 8 * 1024 * 1024);
    if (!bytes || bytes->empty()) return false;
    raw.assign(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    try {
        json = ordered_json::parse(raw);
    } catch (const nlohmann::json::exception&) {
        return false;
    }
    return json.is_object();
}

std::vector<std::string> savedAccountNamesFromConfig(const ordered_json& json) {
    std::vector<std::string> result;
    if (!json.is_object() || !json.contains("Client") || !json["Client"].is_object()) return result;
    const auto& client = json["Client"];
    if (!client.contains("SavedAccountNames") || !client["SavedAccountNames"].is_string()) return result;
    for (const auto& part : split(client["SavedAccountNames"].get<std::string>(), ',')) {
        const auto trimmed = trimAscii(part);
        if (!canonicalAccountLogin(trimmed).empty()) result.push_back(trimmed);
    }
    return result;
}

std::string accountLabel(const std::string& alias, const std::string& loginName) {
    if (!alias.empty()) return alias + " (" + loginName + ")";
    return loginName;
}

// Windows 10+ inbox winsqlite3.dll reader for login_cache (opened read-only; never creates -wal/-shm).
std::vector<BattleTagRecord> queryBattleTagsFromSqlite(const std::filesystem::path& dbPath) {
    std::vector<BattleTagRecord> rows;
    std::error_code ec;
    if (dbPath.empty() || !std::filesystem::is_regular_file(dbPath, ec) || ec) return rows;

    struct SqliteApi {
        HMODULE module = nullptr;
        int(__cdecl* openV2)(const char*, void**, int, const char*) = nullptr;
        int(__cdecl* prepareV2)(void*, const char*, int, void**, const char**) = nullptr;
        int(__cdecl* step)(void*) = nullptr;
        const unsigned char*(__cdecl* columnText)(void*, int) = nullptr;
        long long(__cdecl* columnInt64)(void*, int) = nullptr;
        int(__cdecl* finalize)(void*) = nullptr;
        int(__cdecl* close)(void*) = nullptr;
        int(__cdecl* busyTimeout)(void*, int) = nullptr;
        bool valid() const {
            return module && openV2 && prepareV2 && step && columnText && columnInt64 &&
                finalize && close && busyTimeout;
        }
    };
    static const SqliteApi api = []() {
        SqliteApi a;
        a.module = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!a.module) return a;
        a.openV2 = reinterpret_cast<int(__cdecl*)(const char*, void**, int, const char*)>(
            GetProcAddress(a.module, "sqlite3_open_v2"));
        a.prepareV2 = reinterpret_cast<int(__cdecl*)(void*, const char*, int, void**, const char**)>(
            GetProcAddress(a.module, "sqlite3_prepare_v2"));
        a.step = reinterpret_cast<int(__cdecl*)(void*)>(GetProcAddress(a.module, "sqlite3_step"));
        a.columnText = reinterpret_cast<const unsigned char*(__cdecl*)(void*, int)>(
            GetProcAddress(a.module, "sqlite3_column_text"));
        a.columnInt64 = reinterpret_cast<long long(__cdecl*)(void*, int)>(
            GetProcAddress(a.module, "sqlite3_column_int64"));
        a.finalize = reinterpret_cast<int(__cdecl*)(void*)>(GetProcAddress(a.module, "sqlite3_finalize"));
        a.close = reinterpret_cast<int(__cdecl*)(void*)>(GetProcAddress(a.module, "sqlite3_close"));
        a.busyTimeout = reinterpret_cast<int(__cdecl*)(void*, int)>(GetProcAddress(a.module, "sqlite3_busy_timeout"));
        return a;
    }();
    if (!api.valid()) return rows;

    void* db = nullptr;
    const std::string fileName = narrow(dbPath.wstring());
    if (fileName.empty() || api.openV2(fileName.c_str(), &db, 0x00000001 /* SQLITE_OPEN_READONLY */, nullptr) != 0 || !db) {
        if (db) api.close(db);
        return rows;
    }
    struct DbGuard {
        const SqliteApi* api;
        void* db;
        ~DbGuard() { if (db) api->close(db); }
    } dbGuard{&api, db};
    api.busyTimeout(db, 300);

    void* stmt = nullptr;
    if (api.prepareV2(db, "SELECT account_id_lo, battle_tag, environment FROM login_cache", -1, &stmt, nullptr) != 0 || !stmt) {
        if (stmt) api.finalize(stmt);
        return rows;
    }
    struct StmtGuard {
        const SqliteApi* api;
        void* stmt;
        ~StmtGuard() { if (stmt) api->finalize(stmt); }
    } stmtGuard{&api, stmt};

    constexpr int kSqliteRow = 100;
    constexpr std::size_t kMaxRows = 2000;
    while (rows.size() < kMaxRows && api.step(stmt) == kSqliteRow) {
        const long long rawLo = api.columnInt64(stmt, 0);
        const unsigned char* tagText = api.columnText(stmt, 1);
        const unsigned char* envText = api.columnText(stmt, 2);
        if (rawLo <= 0 || !tagText) continue;
        BattleTagRecord record;
        record.accountLo = static_cast<std::uint64_t>(rawLo);
        record.battleTag = reinterpret_cast<const char*>(tagText);
        if (envText) record.environment = reinterpret_cast<const char*>(envText);
        record.battleTag = sanitizeUtf8Text(record.battleTag, 64);
        if (!record.battleTag.empty() && !widen(record.battleTag).empty()) {
            rows.push_back(std::move(record));
        }
    }
    return rows;
}

std::vector<BattleTagRecord> runQueryBattleTags(const AccountDeps& deps) {
    if (deps.queryBattleTags) {
        try {
            return deps.queryBattleTags();
        } catch (...) {
            return {};
        }
    }
    return queryBattleTagsFromSqlite(deps.paths.battleNetCacheDb);
}

std::uint64_t fileLastWriteTicks(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return 0;
    ULARGE_INTEGER u{};
    u.LowPart = data.ftLastWriteTime.dwLowDateTime;
    u.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return u.QuadPart;
}

std::uint64_t latestActivityTicksForAccount(const AccountPaths& paths, std::uint64_t accountLo) {
    if (accountLo == 0) return 0;
    const auto configPath = paths.battleNetRoamingDir / narrowAsciiToWide(formatHexLower(accountLo) + ".config");
    const auto dbPath = paths.battleNetLocalDir / L"Account" / narrowAsciiToWide(std::to_string(accountLo)) / L"account.db";
    return std::max(fileLastWriteTicks(configPath), fileLastWriteTicks(dbPath));
}

std::optional<std::uint64_t> inferActiveFromRecords(const AccountPaths& paths,
    const std::vector<BattleTagRecord>& records) {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
    std::set<std::uint64_t> seen;
    for (const auto& rec : records) {
        if (rec.accountLo == 0 || !seen.insert(rec.accountLo).second) continue;
        pairs.emplace_back(rec.accountLo, latestActivityTicksForAccount(paths, rec.accountLo));
    }
    return selectUniqueActiveAccount(pairs, ACTIVE_WINDOW_TICKS);
}

const BattleTagRecord* findRecordByLo(const std::vector<BattleTagRecord>& records, std::uint64_t lo) {
    if (lo == 0) return nullptr;
    for (const auto& rec : records) if (rec.accountLo == lo) return &rec;
    return nullptr;
}

AccountTokenVault* effectiveVault(const AccountDeps& deps);

// Battle.net stores login environment routing in a top-level product-config section's Services object
// (e.g. "5a61123b37cafce1".Services on this client family). Locate that Services object without hardcoding keys.
const ordered_json* findServicesObject(const ordered_json& cfg) {
    if (!cfg.is_object()) return nullptr;
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& item : cfg.items()) {
            if (!item.value().is_object()) continue;
            if (!item.value().contains("Services") || !item.value()["Services"].is_object()) continue;
            const auto& s = item.value()["Services"];
            if (pass == 0) {
                if (s.contains("LastLoginAddress") || s.contains("LastLoginRegion") ||
                    s.contains("LastLoginTassadar")) {
                    return &s;
                }
            } else {
                return &s;
            }
        }
    }
    if (cfg.contains("Services") && cfg["Services"].is_object()) return &cfg["Services"];
    return nullptr;
}

ordered_json* findMutableServicesObject(ordered_json& cfg, bool createIfMissing) {
    if (!cfg.is_object()) return nullptr;
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& item : cfg.items()) {
            if (!item.value().is_object()) continue;
            if (!item.value().contains("Services") || !item.value()["Services"].is_object()) continue;
            auto& s = item.value()["Services"];
            if (pass == 0) {
                if (s.contains("LastLoginAddress") || s.contains("LastLoginRegion") ||
                    s.contains("LastLoginTassadar")) {
                    return &s;
                }
            } else {
                return &s;
            }
        }
    }
    if (cfg.contains("Services") && cfg["Services"].is_object()) return &cfg["Services"];
    if (!createIfMissing) return nullptr;
    if (!cfg.contains("5a61123b37cafce1") || !cfg["5a61123b37cafce1"].is_object()) {
        cfg["5a61123b37cafce1"] = ordered_json::object();
    }
    if (!cfg["5a61123b37cafce1"].contains("Services") || !cfg["5a61123b37cafce1"]["Services"].is_object()) {
        cfg["5a61123b37cafce1"]["Services"] = ordered_json::object();
    }
    return &cfg["5a61123b37cafce1"]["Services"];
}

bool readConfigLoginEndpoint(const ordered_json& cfg, std::string& address, std::string& tassadar) {
    address.clear();
    tassadar.clear();
    const auto* s = findServicesObject(cfg);
    if (!s) return false;
    address = normalizeLoginEnvironment(orderedStringField(*s, "LastLoginAddress"));
    tassadar = normalizeTassadarHost(orderedStringField(*s, "LastLoginTassadar"));
    return !address.empty();
}

std::string tassadarForEnvironment(std::string_view environment,
                                   std::string_view configAddress, std::string_view configTassadar) {
    const auto env = normalizeLoginEnvironment(environment);
    const auto cfgAddr = normalizeLoginEnvironment(configAddress);
    const auto cfgTass = normalizeTassadarHost(configTassadar);
    if (!env.empty() && !cfgAddr.empty() && env == cfgAddr && !cfgTass.empty()) return cfgTass;
    return accountTassadarForRegion(accountRegionFromEnvironment(env));
}

std::string resolveSnapshotLoginEnvironment(const LoadedSnapshot& snap,
                                             const std::vector<BattleTagRecord>& records) {
    if (const auto env = normalizeLoginEnvironment(snap.loginEnvironment); !env.empty()) return env;
    if (snap.accountLo != 0) {
        if (const auto* rec = findRecordByLo(records, snap.accountLo); rec && !rec->environment.empty()) {
            if (const auto env = normalizeLoginEnvironment(rec->environment); !env.empty()) return env;
        }
    }
    return normalizeLoginEnvironment(accountEnvironmentForRegion(snap.region));
}

bool hasTokenSlotForLogin(const AccountDeps& deps, const std::string& login) {
    const auto canonical = canonicalAccountLogin(login);
    if (canonical.empty()) return false;
    const auto* vault = effectiveVault(deps);
    for (const auto& name : candidateValueNamesForLogin(canonical)) {
        if (vault->contains(name)) return true;
    }
    return false;
}

AccountOpResult storeSnapshotForLogin(const AccountDeps& deps, const std::string& loginName,
    const std::string& valueName, const std::vector<std::uint8_t>& bytes, const CaptureOptions& options) {
    const auto id = accountIdForLogin(loginName);
    const auto canonical = canonicalAccountLogin(loginName);
    if (id.empty() || canonical.empty() || bytes.empty() || bytes.size() > MAX_TOKEN_BYTES ||
        !isUpperHex8(valueName)) {
        return makeAccountOpResult(false, "invalid_snapshot_input", StrId::AccountMsgInvalidSnapshotInput);
    }
    std::vector<IndexEntry> index;
    if (!loadIndex(deps, index)) {
        return makeAccountOpResult(false, "account_index_invalid", StrId::AccountMsgIndexReadCapture);
    }
    LoadedSnapshot existing;
    const bool hasExisting = loadProfileSnapshot(deps, id, existing);

    std::string finalAlias = sanitizeUtf8Text(options.alias, 48);
    if (finalAlias.empty()) {
        for (const auto& entry : index) {
            if (entry.id == id) {
                finalAlias = entry.alias;
                break;
            }
        }
    }

    const auto records = runQueryBattleTags(deps);
    std::string finalTag;
    std::string finalRegion;
    std::uint64_t finalAccountLo = 0;
    if (options.explicitBattleTag) {
        finalTag = sanitizeUtf8Text(options.battleTag, 64);
        if (!finalTag.empty()) {
            bool bound = false;
            if (options.accountLo != 0) {
                const auto* rec = findRecordByLo(records, options.accountLo);
                if (rec && rec->battleTag == finalTag) {
                    finalAccountLo = options.accountLo;
                    finalRegion = accountRegionFromEnvironment(rec->environment);
                    bound = true;
                }
            }
            if (!bound) {
                std::vector<const BattleTagRecord*> tagMatches;
                for (const auto& rec : records) if (rec.battleTag == finalTag) tagMatches.push_back(&rec);
                if (tagMatches.size() == 1) {
                    finalAccountLo = tagMatches.front()->accountLo;
                    finalRegion = accountRegionFromEnvironment(tagMatches.front()->environment);
                } else if (hasExisting && finalTag == existing.battleTag) {
                    finalRegion = existing.region;
                }
            }
        }
    } else if (hasExisting) {
        finalTag = existing.battleTag;
        finalRegion = existing.region;
        finalAccountLo = existing.accountLo;
        if (finalAccountLo != 0) {
            if (const auto* rec = findRecordByLo(records, finalAccountLo)) {
                finalTag = rec->battleTag;
                finalRegion = accountRegionFromEnvironment(rec->environment);
            }
        }
    }

    // Record the exact login environment that issued this token so cross-region switches (CN <-> KR/global)
    // can restore Services.LastLoginAddress/Region/Tassadar consistently with the token itself.
    std::string configEnv, configTassadar;
    std::string cfgRaw;
    ordered_json cfgJson;
    if (readBattleNetConfigRaw(deps.paths, cfgRaw, cfgJson)) {
        (void)readConfigLoginEndpoint(cfgJson, configEnv, configTassadar);
    }
    std::string boundEnv;
    if (finalAccountLo != 0) {
        if (const auto* rec = findRecordByLo(records, finalAccountLo); rec && !rec->environment.empty()) {
            boundEnv = normalizeLoginEnvironment(rec->environment);
        }
    }
    std::string finalLoginEnv;
    std::string finalLoginTassadar;
    if (!options.explicitBattleTag && hasExisting && !existing.loginEnvironment.empty()) {
        // Silent/auto-refresh: a Battle.net account belongs to one login environment; never re-tag its
        // token with a transient Services state left over from another environment.
        finalLoginEnv = existing.loginEnvironment;
        finalLoginTassadar = existing.loginTassadar;
    } else {
        if (!boundEnv.empty()) finalLoginEnv = boundEnv;
        else if (!configEnv.empty()) finalLoginEnv = configEnv;
        else if (hasExisting) finalLoginEnv = existing.loginEnvironment;
        if (!finalLoginEnv.empty()) {
            finalLoginTassadar = tassadarForEnvironment(finalLoginEnv, configEnv, configTassadar);
            if (finalLoginTassadar.empty() && hasExisting && existing.loginEnvironment == finalLoginEnv) {
                finalLoginTassadar = existing.loginTassadar;
            }
        }
    }
    const auto timestamp = utcNow();
    ordered_json root = ordered_json::object();
    root["schema_version"] = 1;
    root["login_name"] = trimAscii(loginName);
    root["login_hash"] = sha256HexString(canonical);
    root["battle_tag"] = finalTag;
    root["region"] = finalRegion;
    root["login_environment"] = finalLoginEnv;
    root["login_tassadar"] = finalLoginTassadar;
    root["account_lo"] = finalAccountLo;
    root["captured_at"] = timestamp;
    root["values"] = ordered_json::array();
    ordered_json value = ordered_json::object();
    value["name"] = valueName;
    value["data_b64"] = base64Encode(bytes);
    root["values"].push_back(std::move(value));

    const auto dumped = root.dump();
    const std::vector<std::uint8_t> plainBytes(dumped.begin(), dumped.end());
    const auto encrypted = protectContainer(plainBytes);
    if (!encrypted || !writeBytesAtomic(profileFilePath(deps, id), *encrypted)) {
        return makeAccountOpResult(false, "snapshot_write_failed", StrId::AccountMsgSnapshotWriteFailed);
    }

    LoadedSnapshot verify;
    if (!loadProfileSnapshot(deps, id, verify) || verify.values.size() != 1 ||
        verify.values[0].name != valueName || verify.values[0].bytes != bytes) {
        std::error_code ec;
        std::filesystem::remove(profileFilePath(deps, id), ec);
        return makeAccountOpResult(false, "snapshot_verify_failed", StrId::AccountMsgSnapshotVerifyFailed);
    }

    bool found = false;
    for (auto& entry : index) {
        if (entry.id == id) {
            entry.alias = finalAlias;
            entry.valueNames = {valueName};
            entry.hasSnapshot = true;
            entry.updatedAt = timestamp;
            found = true;
            break;
        }
    }
    if (!found) index.push_back({id, finalAlias, {valueName}, true, timestamp});
    if (!saveIndex(deps, index)) {
        return makeAccountOpResult(false, "account_index_write_failed", StrId::AccountMsgIndexWriteCapture);
    }
    return makeAccountOpResult(true, "captured", StrId::AccountMsgCaptured,
        accountLabel(finalAlias, trimAscii(loginName)));
}

AccountOpResult captureForLogin(const AccountDeps& deps, const std::string& loginName, const CaptureOptions& options) {
    if (canonicalAccountLogin(loginName).empty()) {
        return makeAccountOpResult(false, "invalid_account_name", StrId::AccountMsgInvalidAccountName);
    }
    const auto candidates = candidateValueNamesForLogin(loginName);
    const auto* vault = effectiveVault(deps);
    for (const auto& name : candidates) {
        const auto data = vault->read(name);
        if (data && !data->empty() && data->size() <= MAX_TOKEN_BYTES) {
            return storeSnapshotForLogin(deps, loginName, narrowAscii(name), *data, options);
        }
    }
    return makeAccountOpResult(false, "account_token_not_found", StrId::AccountMsgTokenNotFound, trimAscii(loginName));
}

bool resolveLoginForAccountId(const AccountDeps& deps, const std::string& accountId, std::string& loginOut) {
    if (!isLowerHex16(accountId)) return false;
    LoadedSnapshot existing;
    if (loadProfileSnapshot(deps, accountId, existing)) {
        loginOut = existing.loginName;
        return true;
    }
    std::string raw;
    ordered_json json;
    if (readBattleNetConfigRaw(deps.paths, raw, json)) {
        for (const auto& name : savedAccountNamesFromConfig(json)) {
            if (accountIdForLogin(name) == accountId) {
                loginOut = name;
                return true;
            }
        }
    }
    return false;
}

std::filesystem::path resolveBattleNetExecutable(const AccountPaths& paths, const ordered_json& configJson) {
    if (!paths.battleNetExeOverride.empty()) return paths.battleNetExeOverride;
    std::vector<std::filesystem::path> candidates;
    if (configJson.is_object()) {
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& item : configJson.items()) {
                if (!item.value().is_object() || !item.value().contains("Path") ||
                    !item.value()["Path"].is_string()) continue;
                if (pass == 0 && !item.value().contains("Services") && !item.value().contains("Client")) continue;
                const auto dir = std::filesystem::path(widen(item.value()["Path"].get<std::string>()));
                candidates.push_back(dir / L"Battle.net.exe");
                candidates.push_back(dir / L"Battle.net Launcher.exe");
            }
        }
    }
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec) && !ec) return candidate;
    }
    wchar_t envBuffer[MAX_PATH]{};
    const auto len = GetEnvironmentVariableW(L"ProgramFiles(x86)", envBuffer, MAX_PATH);
    std::filesystem::path baseDir = (len > 0 && len < MAX_PATH)
        ? std::filesystem::path(std::wstring(envBuffer, len))
        : std::filesystem::path(L"C:\\Program Files (x86)");
    baseDir /= L"Battle.net";
    std::error_code ec;
    const auto exe = baseDir / L"Battle.net.exe";
    const auto launcher = baseDir / L"Battle.net Launcher.exe";
    if (std::filesystem::is_regular_file(exe, ec) && !ec) return exe;
    if (std::filesystem::is_regular_file(launcher, ec) && !ec) return launcher;
    return exe;
}

class RegistryTokenVault final : public AccountTokenVault {
public:
    bool contains(const std::wstring& valueName) const override {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, UNIFIED_AUTH_KEY, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
        DWORD type = 0;
        DWORD size = 0;
        const auto status = RegQueryValueExW(key, valueName.c_str(), nullptr, &type, nullptr, &size);
        RegCloseKey(key);
        return status == ERROR_SUCCESS && type == REG_BINARY && size > 0 && size <= MAX_TOKEN_BYTES;
    }

    std::optional<std::vector<std::uint8_t>> read(const std::wstring& valueName) const override {
        if (valueName.size() != 8) return std::nullopt;
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, UNIFIED_AUTH_KEY, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
            return std::nullopt;
        }
        DWORD type = 0;
        DWORD size = 0;
        if (RegQueryValueExW(key, valueName.c_str(), nullptr, &type, nullptr, &size) != ERROR_SUCCESS ||
            type != REG_BINARY || size == 0 || size > MAX_TOKEN_BYTES) {
            RegCloseKey(key);
            return std::nullopt;
        }
        std::vector<std::uint8_t> data(size);
        const auto status = RegQueryValueExW(key, valueName.c_str(), nullptr, &type, data.data(), &size);
        RegCloseKey(key);
        if (status != ERROR_SUCCESS || type != REG_BINARY || size == 0 || size > MAX_TOKEN_BYTES) return std::nullopt;
        data.resize(size);
        return data;
    }

    bool write(const std::wstring& valueName, const std::vector<std::uint8_t>& data) override {
        if (valueName.size() != 8 || data.empty() || data.size() > MAX_TOKEN_BYTES) return false;
        HKEY key = nullptr;
        DWORD disposition = 0;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, UNIFIED_AUTH_KEY, 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE, nullptr, &key, &disposition) != ERROR_SUCCESS) {
            return false;
        }
        const auto status = RegSetValueExW(key, valueName.c_str(), 0, REG_BINARY,
            data.data(), static_cast<DWORD>(data.size()));
        RegCloseKey(key);
        return status == ERROR_SUCCESS;
    }
};

RegistryTokenVault g_registryVault;

struct WindowEnumContext {
    const std::vector<std::uint32_t>* pids = nullptr;
    std::vector<HWND>* windows = nullptr;
};

BOOL CALLBACK collectPidWindows(HWND hwnd, LPARAM param) {
    auto* ctx = reinterpret_cast<WindowEnumContext*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (ctx && ctx->pids && ctx->windows &&
        std::find(ctx->pids->begin(), ctx->pids->end(), pid) != ctx->pids->end()) {
        ctx->windows->push_back(hwnd);
    }
    return TRUE;
}

bool pidAlive(std::uint32_t pid) {
    const HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!handle) return GetLastError() == ERROR_ACCESS_DENIED;
    const auto status = WaitForSingleObject(handle, 0);
    CloseHandle(handle);
    return status != WAIT_OBJECT_0;
}

bool hasRunningGameImpl() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return true; // Fail closed: do not switch if process state unknown.
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            std::wstring lower = entry.szExeFile;
            for (auto& ch : lower) {
                if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
            }
            if (lower == L"wow.exe" || lower == L"wowt.exe" || lower == L"wowb.exe") {
                found = true;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

std::vector<std::uint32_t> findBattleNetPidsImpl() {
    std::vector<std::uint32_t> pids;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"Battle.net.exe") == 0 && entry.th32ProcessID != GetCurrentProcessId()) {
                pids.push_back(entry.th32ProcessID);
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pids;
}

void requestCloseImpl(const std::vector<std::uint32_t>& pids) {
    std::vector<HWND> windows;
    WindowEnumContext ctx{&pids, &windows};
    EnumWindows(collectPidWindows, reinterpret_cast<LPARAM>(&ctx));
    for (const auto hwnd : windows) PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

bool waitExitImpl(const std::vector<std::uint32_t>& pids, unsigned timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (true) {
        bool anyAlive = false;
        for (const auto pid : pids) {
            if (pidAlive(pid)) {
                anyAlive = true;
                break;
            }
        }
        if (!anyAlive) return true;
        if (GetTickCount64() >= deadline) return false;
        Sleep(100);
    }
}

void forceKillImpl(const std::vector<std::uint32_t>& pids) {
    for (const auto pid : pids) {
        const HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
        if (!handle) continue;
        std::wstring imagePath(1024, L'\0');
        DWORD length = static_cast<DWORD>(imagePath.size());
        bool verified = false;
        if (QueryFullProcessImageNameW(handle, 0, imagePath.data(), &length) && length > 0) {
            imagePath.resize(length);
            const auto slash = imagePath.find_last_of(L"\\/");
            const auto fileName = slash == std::wstring::npos ? imagePath : imagePath.substr(slash + 1);
            verified = _wcsicmp(fileName.c_str(), L"Battle.net.exe") == 0;
        }
        if (verified) TerminateProcess(handle, 1);
        CloseHandle(handle);
    }
}

bool launchBattleNetImpl(const std::filesystem::path& exePath) {
    if (exePath.empty()) return false;
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", exePath.c_str(),
        nullptr, exePath.parent_path().c_str(), SW_SHOWNORMAL));
    return result > 32;
}

AccountProcessHooks completeHooks(AccountProcessHooks hooks) {
    const auto defaults = defaultAccountProcessHooks();
    if (!hooks.hasRunningGame) hooks.hasRunningGame = defaults.hasRunningGame;
    if (!hooks.findBattleNetPids) hooks.findBattleNetPids = defaults.findBattleNetPids;
    if (!hooks.requestClose) hooks.requestClose = defaults.requestClose;
    if (!hooks.waitExit) hooks.waitExit = defaults.waitExit;
    if (!hooks.forceKill) hooks.forceKill = defaults.forceKill;
    if (!hooks.launch) hooks.launch = defaults.launch;
    return hooks;
}

AccountTokenVault* effectiveVault(const AccountDeps& deps) {
    return deps.vault ? deps.vault : &g_registryVault;
}

bool closeBattleNetIfRunning(const AccountProcessHooks& hooks, bool& wasRunning) {
    auto pids = hooks.findBattleNetPids();
    wasRunning = !pids.empty();
    if (pids.empty()) return true;
    hooks.requestClose(pids);
    if (hooks.waitExit(pids, 10000)) return true;
    std::vector<std::uint32_t> alive;
    for (const auto pid : pids) {
        if (!hooks.waitExit(std::vector<std::uint32_t>{pid}, 0)) alive.push_back(pid);
    }
    if (alive.empty()) return true;
    hooks.requestClose(alive);
    if (hooks.waitExit(alive, 5000)) return true;
    hooks.forceKill(alive);
    return hooks.waitExit(alive, 3000);
}

int deletePublicLoginCookies(const std::filesystem::path& directory) {
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec) || ec) return 0;
    int failures = 0;
    for (const wchar_t* name : COOKIE_WHITELIST) {
        const auto file = directory / name;
        const DWORD attributes = GetFileAttributesW(file.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND) ++failures;
            continue;
        }
        if ((attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
            ++failures;
            continue;
        }
        if (!DeleteFileW(file.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) ++failures;
    }
    return failures;
}

} // namespace

std::wstring formatAccountMessage(StrId id, const std::string& arg0, const std::string& arg1) {
    if (id == StrId::None) return {};
    std::wstring w0 = widen(arg0);
    std::wstring w1 = widen(arg1);
    if (id == StrId::AccountMsgDeleted && arg0.empty()) {
        w0 = tr(StrId::ThisAccount);
    }
    if (id == StrId::AccountMsgSwitchLaunchFailed || id == StrId::AccountMsgSwitchedCookieWarning ||
        id == StrId::AccountMsgSwitched) {
        // arg1 carries the raw region code so the environment label also re-localizes on language switch.
        if (activeUiLanguage() == UiLanguage::ZhCN) {
            w1 = arg1 == "CN" ? L"国服环境" : (L"国际服 " + widen(arg1) + L" 环境");
        } else {
            w1 = widen(arg1);
        }
    }
    return trFormat(id, {w0, w1});
}

std::string formatAccountMessageUtf8(StrId id, const std::string& arg0, const std::string& arg1) {
    return narrow(formatAccountMessage(id, arg0, arg1));
}

AccountOpResult makeAccountOpResult(bool ok, std::string code, StrId id, std::string arg0, std::string arg1) {
    AccountOpResult result;
    result.ok = ok;
    result.code = std::move(code);
    result.messageId = id;
    result.messageArg0 = std::move(arg0);
    result.messageArg1 = std::move(arg1);
    result.message = formatAccountMessageUtf8(id, result.messageArg0, result.messageArg1);
    return result;
}

AccountPaths AccountPaths::fromExecutableDirectory(const std::filesystem::path& exeDirectory) {
    AccountPaths paths;
    wchar_t buffer[MAX_PATH]{};
    const auto appdataLen = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    std::filesystem::path roaming = (appdataLen > 0 && appdataLen < MAX_PATH)
        ? std::filesystem::path(std::wstring(buffer, appdataLen)) : std::filesystem::path{};
    paths.battleNetConfig = roaming.empty() ? std::filesystem::path(L"Battle.net.config")
        : roaming / L"Battle.net" / L"Battle.net.config";
    paths.battleNetRoamingDir = roaming.empty() ? std::filesystem::path(L".")
        : roaming / L"Battle.net";
    const auto localLen = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    std::filesystem::path local = (localLen > 0 && localLen < MAX_PATH)
        ? std::filesystem::path(std::wstring(buffer, localLen)) : std::filesystem::path{};
    paths.localCookieDir = local.empty() ? std::filesystem::path(L"BrowserCaches\\common\\Network")
        : local / L"Battle.net" / L"BrowserCaches" / L"common" / L"Network";
    paths.battleNetCacheDb = local.empty() ? std::filesystem::path(L"CachedData.db")
        : local / L"Battle.net" / L"CachedData.db";
    paths.battleNetLocalDir = local.empty() ? std::filesystem::path(L".")
        : local / L"Battle.net";
    paths.stateDir = exeDirectory / L"state" / L"accounts";
    paths.backupDir = exeDirectory / L"backups";
    return paths;
}

AccountDeps AccountDeps::createDefault(const std::filesystem::path& exeDirectory) {
    AccountDeps deps;
    deps.paths = AccountPaths::fromExecutableDirectory(exeDirectory);
    deps.vault = &g_registryVault;
    deps.processes = defaultAccountProcessHooks();
    return deps;
}

AccountProcessHooks defaultAccountProcessHooks() {
    AccountProcessHooks hooks;
    hooks.hasRunningGame = hasRunningGameImpl;
    hooks.findBattleNetPids = findBattleNetPidsImpl;
    hooks.requestClose = requestCloseImpl;
    hooks.waitExit = waitExitImpl;
    hooks.forceKill = forceKillImpl;
    hooks.launch = launchBattleNetImpl;
    return hooks;
}

std::uint32_t murmurHash2Seed0(std::string_view data) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
    constexpr std::uint32_t m = 0x5bd1e995U;
    std::uint32_t h = static_cast<std::uint32_t>(data.size() & 0xffffffffULL);
    const std::size_t blocks = data.size() / 4;
    for (std::size_t i = 0; i < blocks; ++i) {
        std::uint32_t k = static_cast<std::uint32_t>(bytes[i * 4]) |
            (static_cast<std::uint32_t>(bytes[i * 4 + 1]) << 8U) |
            (static_cast<std::uint32_t>(bytes[i * 4 + 2]) << 16U) |
            (static_cast<std::uint32_t>(bytes[i * 4 + 3]) << 24U);
        k *= m;
        k ^= (k >> 24U);
        k *= m;
        h *= m;
        h ^= k;
    }
    const unsigned char* tail = bytes + blocks * 4;
    switch (data.size() & 3U) {
    case 3: h ^= static_cast<std::uint32_t>(tail[2]) << 16U; [[fallthrough]];
    case 2: h ^= static_cast<std::uint32_t>(tail[1]) << 8U; [[fallthrough]];
    case 1: h ^= static_cast<std::uint32_t>(tail[0]); h *= m; break;
    default: break;
    }
    h ^= (h >> 13U);
    h *= m;
    h ^= (h >> 15U);
    return h;
}

std::string canonicalAccountLogin(std::string_view login) {
    const auto trimmed = trimAscii(login);
    if (trimmed.size() < 3 || trimmed.size() > 254) return {};
    for (const unsigned char c : trimmed) {
        if (c < 0x20U || c == 0x7fU || c == ',') return {};
    }
    if (widen(trimmed).empty()) return {}; // Reject invalid UTF-8 sequences.
    return lowerAscii(trimmed);
}

std::string unifiedAuthValueNameForLogin(std::string_view login) {
    const auto canonical = canonicalAccountLogin(login);
    if (canonical.empty()) return {};
    return formatHashHex8(murmurHash2Seed0(canonical));
}

std::string accountIdForLogin(std::string_view login) {
    const auto canonical = canonicalAccountLogin(login);
    if (canonical.empty()) return {};
    const auto digest = sha256HexString(canonical);
    return digest.empty() ? std::string{} : digest.substr(0, 16);
}

std::string accountRegionFromEnvironment(std::string_view environment) {
    const auto lower = lowerAscii(trimAscii(environment));
    if (lower.empty()) return {};
    if (lower.rfind("cn.", 0) == 0 || lower.find(".battlenet.com.cn") != std::string::npos) return "CN";
    const auto dot = lower.find('.');
    const auto prefix = dot == std::string::npos ? lower : lower.substr(0, dot);
    if (prefix.size() == 2) {
        std::string upper = prefix;
        for (auto& c : upper) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return upper;
    }
    return {};
}

std::string accountEnvironmentForRegion(std::string_view region) {
    const auto lower = lowerAscii(trimAscii(region));
    if (lower == "cn") return "cn.actual.battlenet.com.cn";
    if (lower.size() == 2 && lower[0] >= 'a' && lower[0] <= 'z' && lower[1] >= 'a' && lower[1] <= 'z') {
        return lower + ".actual.battle.net";
    }
    return {};
}

std::string accountTassadarForRegion(std::string_view region) {
    const auto lower = lowerAscii(trimAscii(region));
    if (lower == "cn") return "account.battlenet.com.cn";
    if (lower.size() == 2 && lower[0] >= 'a' && lower[0] <= 'z' && lower[1] >= 'a' && lower[1] <= 'z') {
        return "account.battle.net";
    }
    return {};
}

std::string accountDisplayLabel(const AccountItemStatus& item) {
    std::string label = item.login;
    std::string tagPart = item.battleTag;
    if (!tagPart.empty() && !item.region.empty()) tagPart += " " + item.region;
    if (!tagPart.empty()) label += " [" + tagPart + "]";
    if (!item.alias.empty()) label += " - " + item.alias;
    return label;
}

std::optional<std::uint64_t> selectUniqueActiveAccount(
    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& loToTicks, std::uint64_t windowTicks) {
    std::uint64_t maxTicks = 0;
    for (const auto& entry : loToTicks) {
        if (entry.first != 0) maxTicks = std::max(maxTicks, entry.second);
    }
    if (maxTicks == 0) return std::nullopt;
    std::optional<std::uint64_t> found;
    int count = 0;
    for (const auto& entry : loToTicks) {
        if (entry.first == 0 || entry.second == 0 || entry.second > maxTicks) continue;
        if (maxTicks - entry.second <= windowTicks) {
            found = entry.first;
            ++count;
        }
    }
    return count == 1 ? found : std::nullopt;
}

AccountSnapshotState queryAccountState(const AccountDeps& deps) {
    AccountSnapshotState state;
    std::vector<IndexEntry> index;
    if (!loadIndex(deps, index)) index.clear();

    std::string raw;
    ordered_json configJson;
    if (readBattleNetConfigRaw(deps.paths, raw, configJson)) {
        state.rememberedLogins = savedAccountNamesFromConfig(configJson);
    }
    if (!state.rememberedLogins.empty()) state.primaryLogin = state.rememberedLogins.front();
    const std::string primaryCanonical = canonicalAccountLogin(state.primaryLogin);

    const auto records = runQueryBattleTags(deps);
    std::map<std::uint64_t, const BattleTagRecord*> byLo;
    for (const auto& rec : records) {
        if (rec.accountLo != 0 && !byLo.contains(rec.accountLo)) byLo[rec.accountLo] = &rec;
        state.availableBattleTags.push_back({rec.battleTag, accountRegionFromEnvironment(rec.environment), rec.accountLo});
    }
    std::sort(state.availableBattleTags.begin(), state.availableBattleTags.end(),
        [](const AccountBattleTagOption& left, const AccountBattleTagOption& right) {
            if (left.region != right.region) return left.region < right.region;
            if (left.battleTag != right.battleTag) return left.battleTag < right.battleTag;
            return left.accountLo < right.accountLo;
        });
    state.availableBattleTags.erase(std::unique(state.availableBattleTags.begin(), state.availableBattleTags.end(),
        [](const AccountBattleTagOption& left, const AccountBattleTagOption& right) {
            return left.battleTag == right.battleTag && left.region == right.region && left.accountLo == right.accountLo;
        }), state.availableBattleTags.end());

    if (!state.primaryLogin.empty() && hasTokenSlotForLogin(deps, state.primaryLogin)) {
        if (const auto activeLo = inferActiveFromRecords(deps.paths, records)) {
            if (const auto it = byLo.find(*activeLo); it != byLo.end()) {
                state.primaryBattleTag = it->second->battleTag;
                state.primaryRegion = accountRegionFromEnvironment(it->second->environment);
            }
        }
    }

    const auto* vault = effectiveVault(deps);
    std::vector<AccountItemStatus> items;
    for (const auto& entry : index) {
        if (!entry.hasSnapshot) continue;
        LoadedSnapshot snap;
        if (!loadProfileSnapshot(deps, entry.id, snap)) continue; // Only valid snapshots are listed.

        AccountItemStatus item;
        item.id = entry.id;
        item.login = snap.loginName;
        item.alias = entry.alias;
        item.hasSnapshot = true;
        item.updatedAt = entry.updatedAt;
        const auto canonical = canonicalAccountLogin(item.login);
        item.isPrimary = !primaryCanonical.empty() && canonical == primaryCanonical;
        for (const auto& remembered : state.rememberedLogins) {
            if (canonicalAccountLogin(remembered) == canonical) {
                item.savedInConfig = true;
                break;
            }
        }
        if (snap.accountLo != 0) {
            if (const auto it = byLo.find(snap.accountLo); it != byLo.end()) {
                item.battleTag = it->second->battleTag;
                item.region = accountRegionFromEnvironment(it->second->environment);
            } else {
                item.battleTag = snap.battleTag;
                item.region = snap.region;
            }
        } else {
            item.battleTag = snap.battleTag;
            item.region = snap.region;
        }
        for (const auto& value : snap.values) {
            if (vault->contains(narrowAsciiToWide(value.name))) {
                item.tokenPresentNow = true;
                break;
            }
        }
        items.push_back(std::move(item));
    }
    std::stable_sort(items.begin(), items.end(), [](const AccountItemStatus& left, const AccountItemStatus& right) {
        const auto lc = canonicalAccountLogin(left.login);
        const auto rc = canonicalAccountLogin(right.login);
        if (lc != rc) return lc < rc;
        return left.id < right.id;
    });
    state.accounts = std::move(items);
    state.statusTextId = state.accounts.empty() ? StrId::AccountStatusEmpty : StrId::AccountStatusSavedCount;
    state.statusTextArg0 = state.accounts.empty() ? std::string{} : std::to_string(state.accounts.size());
    state.statusTextArg1.clear();
    state.statusText = formatAccountMessageUtf8(state.statusTextId, state.statusTextArg0, state.statusTextArg1);
    return state;
}

std::optional<std::uint64_t> inferActiveAccountId(const AccountDeps& deps) {
    const auto records = runQueryBattleTags(deps);
    return inferActiveFromRecords(deps.paths, records);
}

BattleTagSuggestion suggestBattleTagForLogin(const AccountDeps& deps, const std::string& loginName) {
    const auto records = runQueryBattleTags(deps);
    std::map<std::uint64_t, const BattleTagRecord*> byLo;
    for (const auto& rec : records) if (!byLo.contains(rec.accountLo)) byLo[rec.accountLo] = &rec;

    const auto id = accountIdForLogin(loginName);
    LoadedSnapshot existing;
    if (!id.empty() && loadProfileSnapshot(deps, id, existing) && !existing.battleTag.empty()) {
        BattleTagSuggestion result{existing.battleTag, existing.region, existing.accountLo};
        if (existing.accountLo != 0) {
            if (const auto it = byLo.find(existing.accountLo); it != byLo.end()) {
                result.battleTag = it->second->battleTag;
                result.region = accountRegionFromEnvironment(it->second->environment);
            }
        }
        return result;
    }

    // Only infer the active account's tag when this login actually holds a UnifiedAuth token slot;
    // otherwise an email left over in SavedAccountNames from a failed login gets someone else's tag.
    if (hasTokenSlotForLogin(deps, loginName)) {
        if (const auto activeLo = inferActiveFromRecords(deps.paths, records)) {
            if (const auto it = byLo.find(*activeLo); it != byLo.end()) {
                return {it->second->battleTag, accountRegionFromEnvironment(it->second->environment), *activeLo};
            }
        }
    }
    return {};
}

AccountOpResult captureAccountSnapshot(const AccountDeps& deps,
    const std::string& accountId, const std::string& alias) {
    std::string loginName;
    if (!resolveLoginForAccountId(deps, accountId, loginName)) {
        return makeAccountOpResult(false, "account_not_found", StrId::AccountMsgAccountNotFound);
    }
    return captureForLogin(deps, loginName, CaptureOptions{alias, "", 0, false});
}

AccountOpResult captureAccountByLogin(const AccountDeps& deps,
    const std::string& loginName, const CaptureOptions& options) {
    return captureForLogin(deps, loginName, options);
}

AccountOpResult capturePrimaryAccountSnapshot(const AccountDeps& deps) {
    std::string raw;
    ordered_json json;
    if (!readBattleNetConfigRaw(deps.paths, raw, json)) {
        return makeAccountOpResult(false, "config_not_found", StrId::AccountMsgConfigNotFoundCapture);
    }
    const auto names = savedAccountNamesFromConfig(json);
    if (names.empty()) {
        return makeAccountOpResult(false, "no_saved_accounts", StrId::AccountMsgNoSavedAccounts);
    }
    CaptureOptions options;
    const auto suggestion = suggestBattleTagForLogin(deps, names.front());
    if (!suggestion.battleTag.empty()) {
        options.explicitBattleTag = true;
        options.battleTag = suggestion.battleTag;
        options.accountLo = suggestion.accountLo;
    }
    return captureForLogin(deps, names.front(), options);
}

AccountOpResult deleteAccountSnapshot(const AccountDeps& deps, const std::string& accountId) {
    if (!isLowerHex16(accountId)) {
        return makeAccountOpResult(false, "invalid_account_id", StrId::AccountMsgInvalidAccountId);
    }
    std::vector<IndexEntry> index;
    if (!loadIndex(deps, index)) {
        return makeAccountOpResult(false, "account_index_invalid", StrId::AccountMsgIndexReadDelete);
    }
    auto it = std::find_if(index.begin(), index.end(), [&accountId](const IndexEntry& entry) {
        return entry.id == accountId;
    });

    const auto datPath = profileFilePath(deps, accountId);
    std::error_code ec;
    const bool datExists = std::filesystem::exists(datPath, ec) && !ec;
    if (it == index.end() && !datExists) {
        return makeAccountOpResult(false, "snapshot_not_found", StrId::AccountMsgSnapshotNotFound);
    }

    std::string label; // Empty selects the localized "this account" fallback in formatAccountMessage.
    if (it != index.end()) {
        // Read display label BEFORE removing the .dat file; loading after removal always fails.
        LoadedSnapshot snap;
        if (loadProfileSnapshot(deps, accountId, snap) && !snap.loginName.empty()) {
            label = accountLabel(it->alias, snap.loginName);
        }
    }

    // Only ever remove state/accounts/<16 lowercase hex>.dat; never touch registry UnifiedAuth slots.
    if (datExists) {
        ec.clear();
        if (!std::filesystem::remove(datPath, ec) || ec || std::filesystem::exists(datPath, ec)) {
            return makeAccountOpResult(false, "snapshot_delete_failed", StrId::AccountMsgSnapshotDeleteFailed);
        }
    }

    if (it != index.end()) {
        index.erase(it);
        if (!saveIndex(deps, index)) {
            // queryAccountState skips index rows whose .dat is missing, so the item stays unlisted.
            return makeAccountOpResult(false, "account_index_write_failed", StrId::AccountMsgIndexWriteDelete);
        }
    }
    return makeAccountOpResult(true, "deleted", StrId::AccountMsgDeleted, label);
}

AccountOpResult switchAccount(const AccountDeps& deps, const std::string& accountId) {
    const auto hooks = completeHooks(deps.processes);
    auto* vault = effectiveVault(deps);

    if (hooks.hasRunningGame()) {
        return makeAccountOpResult(false, "game_running", StrId::AccountMsgGameRunning);
    }

    LoadedSnapshot targetSnapshot;
    if (!loadProfileSnapshot(deps, accountId, targetSnapshot)) {
        return makeAccountOpResult(false, "snapshot_missing", StrId::AccountMsgSnapshotMissing);
    }

    std::string configBeforeRaw;
    ordered_json configBefore;
    if (!readBattleNetConfigRaw(deps.paths, configBeforeRaw, configBefore)) {
        return makeAccountOpResult(false, "config_not_found", StrId::AccountMsgConfigNotFoundSwitch);
    }

    // Resolve the token's owning login environment BEFORE closing Battle.net or touching anything.
    // Switching a CN account while LastLoginAddress points at kr.actual.battle.net (or vice versa)
    // makes Battle.net reject/delete the token (observed BLZBNTBGS80000023 -> DeleteToken).
    const auto switchTagRecords = runQueryBattleTags(deps);
    const std::string targetEnv = resolveSnapshotLoginEnvironment(targetSnapshot, switchTagRecords);
    const std::string targetRegion = accountRegionFromEnvironment(targetEnv);
    const std::string targetTassadar = tassadarForEnvironment(targetEnv,
        targetSnapshot.loginEnvironment, targetSnapshot.loginTassadar);
    if (targetEnv.empty() || targetRegion.empty() || targetTassadar.empty()) {
        return makeAccountOpResult(false, "target_region_unknown", StrId::AccountMsgTargetRegionUnknown);
    }

    bool battleNetWasRunning = false;
    if (!closeBattleNetIfRunning(hooks, battleNetWasRunning)) {
        return makeAccountOpResult(false, "battlenet_close_failed", StrId::AccountMsgBattleNetCloseFailed);
    }

    auto restoreRunningClient = [&]() {
        if (battleNetWasRunning) hooks.launch(resolveBattleNetExecutable(deps.paths, configBefore));
    };

    // Auto-refresh outgoing account snapshot ONLY when that account already has a saved snapshot in our
    // index. Never auto-create a snapshot for an unsaved (or user-deleted) SavedAccountNames[0]: credential
    // capture ownership must be confirmed by the user, and a deleted snapshot must stay deleted on switch.
    const auto outgoingNames = savedAccountNamesFromConfig(configBefore);
    if (!outgoingNames.empty() && accountIdForLogin(outgoingNames.front()) != accountId) {
        const std::string outgoingId = accountIdForLogin(outgoingNames.front());
        bool alreadySaved = false;
        std::vector<IndexEntry> currentIndex;
        if (!outgoingId.empty() && loadIndex(deps, currentIndex)) {
            for (const auto& entry : currentIndex) {
                if (entry.id == outgoingId && entry.hasSnapshot) { alreadySaved = true; break; }
            }
        }
        LoadedSnapshot existingOutgoing;
        if (alreadySaved && loadProfileSnapshot(deps, outgoingId, existingOutgoing)) {
            (void)captureForLogin(deps, outgoingNames.front(), CaptureOptions{});
        }
    }

    // Verified backup before any config or registry write.
    std::error_code ec;
    std::filesystem::create_directories(deps.paths.backupDir, ec);
    std::string stamp = utcNow();
    for (auto& ch : stamp) if (ch == '-' || ch == ':') ch = '_';
    const auto backupPath = deps.paths.backupDir / ("Battle.net.config." + stamp + "." + accountId.substr(0, 8) + ".bak");
    const bool backupWritten = writeTextAtomic(backupPath, configBeforeRaw);
    const auto backupReadBack = backupWritten ? readTextFile(backupPath) : std::nullopt;
    if (!backupWritten || !backupReadBack || *backupReadBack != configBeforeRaw) {
        restoreRunningClient();
        return makeAccountOpResult(false, "config_backup_failed", StrId::AccountMsgConfigBackupFailed);
    }

    ordered_json configOut = configBefore;
    if (!configOut.contains("Client") || !configOut["Client"].is_object()) {
        configOut["Client"] = ordered_json::object();
    }
    const auto targetLogin = trimAscii(targetSnapshot.loginName);
    std::string joinedNames = targetLogin;
    const auto targetCanonical = canonicalAccountLogin(targetLogin);
    for (const auto& name : outgoingNames) {
        if (canonicalAccountLogin(name) != targetCanonical) joinedNames += "," + name;
    }
    configOut["Client"]["SavedAccountNames"] = joinedNames;
    configOut["Client"]["AutoLogin"] = std::string("true");
    if (ordered_json* services = findMutableServicesObject(configOut, true)) {
        (*services)["LastLoginAddress"] = targetEnv;
        (*services)["LastLoginRegion"] = targetRegion;
        (*services)["LastLoginTassadar"] = targetTassadar;
    }

    if (!writeTextAtomic(deps.paths.battleNetConfig, configOut.dump(4) + "\n")) {
        (void)writeTextAtomic(deps.paths.battleNetConfig, configBeforeRaw);
        restoreRunningClient();
        return makeAccountOpResult(false, "config_write_failed", StrId::AccountMsgConfigWriteFailed);
    }

    bool registryOk = true;
    for (const auto& value : targetSnapshot.values) {
        if (!vault->write(narrowAsciiToWide(value.name), value.bytes)) {
            registryOk = false;
            break;
        }
    }
    if (!registryOk) {
        (void)writeTextAtomic(deps.paths.battleNetConfig, configBeforeRaw);
        restoreRunningClient();
        return makeAccountOpResult(false, "registry_write_failed", StrId::AccountMsgRegistryWriteFailed);
    }

    const int cookieFailures = deletePublicLoginCookies(deps.paths.localCookieDir);
    const auto launchPath = resolveBattleNetExecutable(deps.paths, configBefore);
    const bool launched = hooks.launch(launchPath);
    std::string label = targetLogin;
    std::vector<IndexEntry> index;
    if (loadIndex(deps, index)) {
        for (const auto& entry : index) if (entry.id == accountId) label = accountLabel(entry.alias, targetLogin);
    }

    if (!launched) {
        return makeAccountOpResult(false, "battlenet_launch_failed", StrId::AccountMsgSwitchLaunchFailed,
            label, targetRegion);
    }
    if (cookieFailures > 0) {
        return makeAccountOpResult(true, "switched_cookie_warning", StrId::AccountMsgSwitchedCookieWarning,
            label, targetRegion);
    }
    return makeAccountOpResult(true, "switched", StrId::AccountMsgSwitched, label, targetRegion);
}

} // namespace bnp
