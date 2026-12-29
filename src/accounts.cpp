#include "accounts.hpp"

#include "utility.hpp"

#include <Windows.h>
#include <Shellapi.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <wincrypt.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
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

std::string trimAscii(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n\f\v");
    if (first == std::string_view::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n\f\v");
    return std::string(value.substr(first, last - first + 1));
}

std::string sanitizeAlias(std::string_view alias) {
    const auto trimmed = trimAscii(alias);
    std::string cleaned;
    cleaned.reserve(trimmed.size());
    for (const unsigned char c : trimmed) {
        if (c < 0x20U || c == 0x7fU) continue;
        cleaned.push_back(static_cast<char>(c));
    }
    auto wide = widen(cleaned);
    if (wide.empty() && !cleaned.empty()) return {};
    if (wide.size() > 48) wide.resize(48);
    return narrow(wide);
}

std::string readStringField(const nlohmann::json& object, const char* key) {
    if (!object.is_object() || !object.contains(key) || !object[key].is_string()) return {};
    return object[key].get<std::string>();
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
    std::string maskedLogin;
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
            entry.maskedLogin = readStringField(item, "masked_login");
            entry.alias = readStringField(item, "alias");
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
        item["masked_login"] = entry.maskedLogin;
        item["alias"] = entry.alias;
        item["has_snapshot"] = entry.hasSnapshot;
        item["updated_at"] = entry.updatedAt;
        item["value_names"] = entry.valueNames;
        root["profiles"].push_back(std::move(item));
    }
    return writeTextAtomic(indexFilePath(deps), root.dump(2) + "\n");
}

struct SnapshotValue {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

struct LoadedSnapshot {
    std::string loginName;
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
    if (!alias.empty()) return alias;
    return maskAccountLogin(loginName);
}

AccountTokenVault* effectiveVault(const AccountDeps& deps);

AccountOpResult storeSnapshotForLogin(const AccountDeps& deps, const std::string& loginName,
    const std::string& valueName, const std::vector<std::uint8_t>& bytes, const std::string& alias) {
    const auto id = accountIdForLogin(loginName);
    const auto canonical = canonicalAccountLogin(loginName);
    if (id.empty() || canonical.empty() || bytes.empty() || bytes.size() > MAX_TOKEN_BYTES ||
        !isUpperHex8(valueName)) {
        return {false, "invalid_snapshot_input", "账号或凭据槽位参数无效，未写入快照。"};
    }
    std::vector<IndexEntry> index;
    if (!loadIndex(deps, index)) {
        return {false, "account_index_invalid", "账号索引文件读取失败，未写入快照。"};
    }
    std::string finalAlias = sanitizeAlias(alias);
    if (finalAlias.empty()) {
        for (const auto& entry : index) {
            if (entry.id == id) {
                finalAlias = sanitizeAlias(entry.alias);
                break;
            }
        }
    }

    const auto timestamp = utcNow();
    ordered_json root = ordered_json::object();
    root["schema_version"] = 1;
    root["login_name"] = trimAscii(loginName);
    root["login_hash"] = sha256HexString(canonical);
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
        return {false, "snapshot_write_failed", "凭据快照写入失败，请确认程序目录可写。"};
    }

    LoadedSnapshot verify;
    if (!loadProfileSnapshot(deps, id, verify) || verify.values.size() != 1 ||
        verify.values[0].name != valueName || verify.values[0].bytes != bytes) {
        std::error_code ec;
        std::filesystem::remove(profileFilePath(deps, id), ec);
        return {false, "snapshot_verify_failed", "凭据快照写入后校验失败，已删除无效快照。"};
    }

    bool found = false;
    for (auto& entry : index) {
        if (entry.id == id) {
            entry.maskedLogin = maskAccountLogin(loginName);
            entry.alias = finalAlias;
            entry.valueNames = {valueName};
            entry.hasSnapshot = true;
            entry.updatedAt = timestamp;
            found = true;
            break;
        }
    }
    if (!found) index.push_back({id, maskAccountLogin(loginName), finalAlias, {valueName}, true, timestamp});
    if (!saveIndex(deps, index)) {
        return {false, "account_index_write_failed", "凭据快照已保存，但账号索引写入失败，请重试保存。"};
    }
    return {true, "captured", "已保存账号 " + accountLabel(finalAlias, loginName) + " 的登录凭据（未读取密码）。"};
}

AccountOpResult captureForLogin(const AccountDeps& deps, const std::string& loginName, const std::string& alias) {
    if (canonicalAccountLogin(loginName).empty()) return {false, "invalid_account_name", "账号名无效，无法保存凭据。"};
    const auto candidates = candidateValueNamesForLogin(loginName);
    const auto* vault = effectiveVault(deps);
    for (const auto& name : candidates) {
        const auto data = vault->read(name);
        if (data && !data->empty() && data->size() <= MAX_TOKEN_BYTES) {
            return storeSnapshotForLogin(deps, loginName, narrowAscii(name), *data, alias);
        }
    }
    return {false, "account_token_not_found",
        "战网当前没有该账号（" + maskAccountLogin(loginName) +
        "）的已保存登录凭据。请先在战网登录该账号并勾选“保持登录”，再保存。"};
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

AccountPaths AccountPaths::fromExecutableDirectory(const std::filesystem::path& exeDirectory) {
    AccountPaths paths;
    wchar_t buffer[MAX_PATH]{};
    const auto appdataLen = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    std::filesystem::path roaming = (appdataLen > 0 && appdataLen < MAX_PATH)
        ? std::filesystem::path(std::wstring(buffer, appdataLen)) : std::filesystem::path{};
    paths.battleNetConfig = roaming.empty() ? std::filesystem::path(L"Battle.net.config")
        : roaming / L"Battle.net" / L"Battle.net.config";
    const auto localLen = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    std::filesystem::path local = (localLen > 0 && localLen < MAX_PATH)
        ? std::filesystem::path(std::wstring(buffer, localLen)) : std::filesystem::path{};
    paths.localCookieDir = local.empty() ? std::filesystem::path(L"BrowserCaches\\common\\Network")
        : local / L"Battle.net" / L"BrowserCaches" / L"common" / L"Network";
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

std::string maskAccountLogin(std::string_view login) {
    const auto trimmed = trimAscii(login);
    const auto at = trimmed.rfind('@');
    if (at != std::string::npos && at > 0 && at + 1 < trimmed.size()) {
        const auto local = trimmed.substr(0, at);
        std::string prefix;
        for (char c : local) {
            if (prefix.size() >= 2) break;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) prefix.push_back(c);
            else break;
        }
        const std::string domain = trimmed.substr(at + 1);
        if (local.size() >= 4 && !prefix.empty()) {
            const char last = local.back();
            std::string tail = (last >= 'a' && last <= 'z') || (last >= 'A' && last <= 'Z') || (last >= '0' && last <= '9')
                ? std::string(1, last) : std::string{};
            return prefix + "***" + tail + "@" + domain;
        }
        if (local.size() == 3 && !prefix.empty()) return prefix + "***@" + domain;
        return "***@" + domain;
    }
    bool allDigits = !trimmed.empty();
    for (char c : trimmed) if (c < '0' || c > '9') allDigits = false;
    if (allDigits && trimmed.size() >= 7) {
        return trimmed.substr(0, 3) + "****" + trimmed.substr(trimmed.size() - 2);
    }
    return "***";
}

AccountSnapshotState queryAccountState(const AccountDeps& deps) {
    AccountSnapshotState state;
    std::vector<IndexEntry> index;
    if (!loadIndex(deps, index)) index.clear();

    std::vector<std::string> configNames;
    std::string raw;
    ordered_json configJson;
    if (readBattleNetConfigRaw(deps.paths, raw, configJson)) {
        configNames = savedAccountNamesFromConfig(configJson);
    }

    struct MergedItem {
        AccountItemStatus item;
        std::vector<std::string> valueNames;
        int configOrder = 1000000;
    };
    std::vector<MergedItem> merged;
    std::map<std::string, std::size_t> positionById;

    for (std::size_t i = 0; i < configNames.size(); ++i) {
        const auto& name = configNames[i];
        const auto id = accountIdForLogin(name);
        if (id.empty() || positionById.contains(id)) continue;
        MergedItem item;
        item.item.id = id;
        item.item.maskedLogin = maskAccountLogin(name);
        item.item.savedInConfig = true;
        item.item.isPrimary = i == 0;
        item.configOrder = static_cast<int>(i);
        item.valueNames.push_back(unifiedAuthValueNameForLogin(name));
        positionById[id] = merged.size();
        merged.push_back(std::move(item));
    }

    const auto* vault = effectiveVault(deps);
    for (const auto& entry : index) {
        if (!entry.hasSnapshot) continue;
        auto it = positionById.find(entry.id);
        if (it == positionById.end()) {
            MergedItem item;
            item.item.id = entry.id;
            item.item.maskedLogin = entry.maskedLogin.empty() ? std::string("***") : entry.maskedLogin;
            item.item.alias = entry.alias;
            item.item.hasSnapshot = true;
            item.item.updatedAt = entry.updatedAt;
            item.item.savedInConfig = false;
            item.valueNames = entry.valueNames;
            positionById[entry.id] = merged.size();
            merged.push_back(std::move(item));
        } else {
            auto& item = merged[it->second];
            item.item.alias = entry.alias;
            item.item.hasSnapshot = true;
            item.item.updatedAt = entry.updatedAt;
            if (!entry.valueNames.empty()) item.valueNames = entry.valueNames;
        }
    }

    for (auto& entry : merged) {
        for (const auto& valueName : entry.valueNames) {
            if (valueName.size() == 8 && vault->contains(narrowAsciiToWide(valueName))) {
                entry.item.tokenPresentNow = true;
                break;
            }
        }
    }
    std::stable_sort(merged.begin(), merged.end(), [](const MergedItem& left, const MergedItem& right) {
        if (left.item.isPrimary != right.item.isPrimary) return left.item.isPrimary > right.item.isPrimary;
        if (left.configOrder != right.configOrder) return left.configOrder < right.configOrder;
        if (left.item.hasSnapshot != right.item.hasSnapshot) return left.item.hasSnapshot > right.item.hasSnapshot;
        return left.item.id < right.item.id;
    });
    for (auto& entry : merged) state.accounts.push_back(std::move(entry.item));
    return state;
}

AccountOpResult captureAccountSnapshot(const AccountDeps& deps,
    const std::string& accountId, const std::string& alias) {
    std::string loginName;
    if (!resolveLoginForAccountId(deps, accountId, loginName)) {
        return {false, "account_not_found", "未找到该账号的登录名，请确认它在战网已保存账号列表中或重新扫描。"};
    }
    return captureForLogin(deps, loginName, alias);
}

AccountOpResult capturePrimaryAccountSnapshot(const AccountDeps& deps) {
    std::string raw;
    ordered_json json;
    if (!readBattleNetConfigRaw(deps.paths, raw, json)) {
        return {false, "config_not_found", "未找到战网客户端配置文件，请确认已安装并运行过战网。"};
    }
    const auto names = savedAccountNamesFromConfig(json);
    if (names.empty()) {
        return {false, "no_saved_accounts", "战网当前没有已保存的登录账号名。请先在战网登录并勾选记住账号。"};
    }
    return captureForLogin(deps, names.front(), "");
}

AccountOpResult switchAccount(const AccountDeps& deps, const std::string& accountId) {
    const auto hooks = completeHooks(deps.processes);
    auto* vault = effectiveVault(deps);

    if (hooks.hasRunningGame()) {
        return {false, "game_running", "检测到游戏进程正在运行，请先退出游戏再切换战网账号。"};
    }

    LoadedSnapshot targetSnapshot;
    if (!loadProfileSnapshot(deps, accountId, targetSnapshot)) {
        return {false, "snapshot_missing",
            "该账号尚未收录有效的登录凭据快照，请先在战网登录该账号并点击“保存当前账号”。"};
    }

    std::string configBeforeRaw;
    ordered_json configBefore;
    if (!readBattleNetConfigRaw(deps.paths, configBeforeRaw, configBefore)) {
        return {false, "config_not_found", "未找到可读取的 Battle.net.config，已取消切换，未做任何修改。"};
    }

    bool battleNetWasRunning = false;
    if (!closeBattleNetIfRunning(hooks, battleNetWasRunning)) {
        return {false, "battlenet_close_failed",
            "战网客户端未能在限定时间内退出，已取消切换，未修改账号配置或凭据。"};
    }

    auto restoreRunningClient = [&]() {
        if (battleNetWasRunning) hooks.launch(resolveBattleNetExecutable(deps.paths, configBefore));
    };

    // Auto-refresh outgoing account snapshot from its own UnifiedAuth slot (never overwrite with empty).
    const auto outgoingNames = savedAccountNamesFromConfig(configBefore);
    if (!outgoingNames.empty() && accountIdForLogin(outgoingNames.front()) != accountId) {
        (void)captureForLogin(deps, outgoingNames.front(), "");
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
        return {false, "config_backup_failed", "战网配置备份失败，已取消切换并保留原配置。"};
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

    if (!writeTextAtomic(deps.paths.battleNetConfig, configOut.dump(4) + "\n")) {
        (void)writeTextAtomic(deps.paths.battleNetConfig, configBeforeRaw);
        restoreRunningClient();
        return {false, "config_write_failed", "战网配置写入失败，已恢复原配置并取消切换。"};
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
        return {false, "registry_write_failed",
            "写入战网登录凭据注册表槽位失败，已回滚原配置并取消切换。"};
    }

    const int cookieFailures = deletePublicLoginCookies(deps.paths.localCookieDir);
    const auto launchPath = resolveBattleNetExecutable(deps.paths, configBefore);
    const bool launched = hooks.launch(launchPath);
    const auto label = [&]() {
        std::vector<IndexEntry> index;
        if (loadIndex(deps, index)) {
            for (const auto& entry : index) if (entry.id == accountId) return accountLabel(entry.alias, targetLogin);
        }
        return maskAccountLogin(targetLogin);
    }();

    if (!launched) {
        return {false, "battlenet_launch_failed",
            "已切换到账号 " + label + " 的配置与凭据，但战网启动失败，请手动启动战网客户端。"};
    }
    if (cookieFailures > 0) {
        return {true, "switched_cookie_warning",
            "已切换到账号 " + label + "，但部分旧会话缓存未清理；若战网未自动登录新账号，请在战网窗口确认。"};
    }
    return {true, "switched", "已切换到账号 " + label + "，战网正在重启并登录。"};
}

} // namespace bnp
