#include "product.hpp"

#include "utility.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <set>
#include <string_view>

namespace bnp {
namespace {

using Bytes = std::vector<std::uint8_t>;

struct ProtoField {
    std::uint32_t number = 0;
    std::uint32_t wire = 0;
    std::uint64_t integer = 0;
    std::string_view bytes;
};

bool readVarint(std::string_view input, std::size_t& position, std::uint64_t& value) {
    value = 0;
    for (unsigned shift = 0; shift < 64 && position < input.size(); shift += 7) {
        const auto byte = static_cast<std::uint8_t>(input[position++]);
        if (shift == 63 && byte > 1) return false;
        value |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
        if ((byte & 0x80U) == 0) return true;
    }
    return false;
}

bool nextField(std::string_view input, std::size_t& position, ProtoField& field) {
    if (position >= input.size()) return false;
    std::uint64_t key = 0;
    if (!readVarint(input, position, key) || key == 0) {
        position = input.size();
        return false;
    }
    field.number = static_cast<std::uint32_t>(key >> 3U);
    field.wire = static_cast<std::uint32_t>(key & 7U);
    if (field.number == 0) return false;
    switch (field.wire) {
    case 0:
        return readVarint(input, position, field.integer);
    case 1:
        if (input.size() - position < 8) return false;
        position += 8;
        return true;
    case 2: {
        std::uint64_t size = 0;
        if (!readVarint(input, position, size) || size > input.size() - position) return false;
        field.bytes = input.substr(position, static_cast<std::size_t>(size));
        position += static_cast<std::size_t>(size);
        return true;
    }
    case 5:
        if (input.size() - position < 4) return false;
        position += 4;
        return true;
    default:
        return false;
    }
}

std::optional<std::vector<ProtoField>> parseFields(std::string_view input) {
    std::vector<ProtoField> result;
    std::size_t position = 0;
    while (position < input.size()) {
        ProtoField field;
        if (!nextField(input, position, field)) return std::nullopt;
        result.push_back(field);
        if (result.size() > 256) return std::nullopt;
    }
    return result;
}

std::string firstString(const std::vector<ProtoField>& fields, std::uint32_t number) {
    for (const auto& field : fields) {
        if (field.number == number && field.wire == 2) return std::string(field.bytes);
    }
    return {};
}

bool isWowUid(std::string_view uid) {
    return lowerAscii(uid).starts_with("wow");
}

bool isHexHash(std::string_view value) {
    return value.size() == 32 && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return std::isxdigit(c) != 0;
    });
}

std::vector<std::string> sortedLocaleKeys(const LocaleList& locales) {
    std::vector<std::string> keys;
    keys.reserve(locales.size());
    for (const auto& locale : locales) {
        keys.push_back(locale.code + ":" + std::to_string(locale.mask));
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

bool sameLocaleSet(const LocaleList& left, const LocaleList& right) {
    return sortedLocaleKeys(left) == sortedLocaleKeys(right);
}

std::optional<LocaleList> readConfigLocales(const nlohmann::json& config, std::string_view prefix) {
    LocaleList result;
    const std::string base(prefix);
    const std::array<std::pair<std::string, std::uint32_t>, 3> sources{{
        {base + "_locales", 3},
        {base + "_speech_locales", 2},
        {base + "_text_locales", 1},
    }};
    for (const auto& [key, mask] : sources) {
        const auto it = config.find(key);
        if (it == config.end() || it->is_null()) continue;
        if (!it->is_array()) return std::nullopt;
        for (const auto& item : *it) {
            if (!item.is_string()) return std::nullopt;
            const auto code = item.get<std::string>();
            if (code.empty() || code.size() > 16) return std::nullopt;
            result = mergeLocale(std::move(result), code, mask);
        }
    }
    return result;
}

std::string knownCanonicalProduct(std::string_view value) {
    const auto key = lowerAscii(value);
    static const std::map<std::string, std::string> aliases{
        {"wow", "WoW"},
        {"wowt", "WoWT"},
        {"wowxptr", "wowxptr"},
        {"wow_classic", "wow_classic"},
        {"wow_classic_era", "wow_classic_era"},
        {"wow_classic_anniversary", "wow_anniversary"},
        {"wow_anniversary", "wow_anniversary"},
        {"wow_classic_titan", "wow_classic_titan"},
        {"wowf", "wowf"},
        {"wow_classic_ptr", "wow_classic_ptr"},
        {"wow_classic_era_ptr", "wow_classic_era_ptr"},
    };
    const auto it = aliases.find(key);
    return it == aliases.end() ? std::string{} : it->second;
}

} // namespace

const LocaleList& titanLocales() {
    static const LocaleList locales{
        {"enUS", 3}, {"esMX", 3}, {"ptBR", 3}, {"deDE", 3}, {"esES", 3},
        {"frFR", 3}, {"ruRU", 3}, {"koKR", 3}, {"zhTW", 3}, {"zhCN", 3},
    };
    return locales;
}

LocaleList mergeLocale(LocaleList values, std::string code, std::uint32_t mask) {
    if (code.empty() || code.size() > 16 || mask == 0 || mask > 3) return values;
    const auto existing = std::find_if(values.begin(), values.end(), [&](const Locale& value) {
        return value.code == code;
    });
    if (existing != values.end()) {
        existing->mask |= mask;
    } else {
        values.push_back({std::move(code), mask});
    }
    return values;
}

bool sameLocales(const LocaleList& left, const LocaleList& right) {
    return left == right;
}

BuildRecord parseBuildInfo(std::string_view text) {
    auto lines = split(text, '\n');
    if (lines.size() < 2) return {};
    auto headers = split(lines[0], '|');
    for (auto& header : headers) {
        const auto marker = header.find('!');
        if (marker != std::string::npos) header.resize(marker);
    }
    for (const auto& rawLine : lines) {
        auto line = rawLine;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        const auto values = split(line, '|');
        if (values.size() != headers.size()) continue;
        std::map<std::string, std::string> row;
        for (std::size_t i = 0; i < headers.size(); ++i) row[headers[i]] = values[i];
        if (row["Active"] != "1") continue;
        return {row["Branch"], row["Build Key"], row["CDN Hosts"],
            row["Tags"], row["Version"], row["Product"]};
    }
    return {};
}

Region classifyRegion(const BuildRecord& build) {
    if (build.branch.empty() || build.tags.empty()) return Region::Unknown;
    bool cn = false;
    std::set<std::string> otherRegions;
    static const std::set<std::string> regions{"US", "EU", "KR", "TW", "SG", "XX"};
    for (const auto& segment : split(build.tags, ':')) {
        for (const auto& token : split(segment, ' ')) {
            if (token == "CN?") cn = true;
            if (token.size() == 3 && token.back() == '?' && regions.contains(token.substr(0, 2))) {
                otherRegions.insert(token.substr(0, 2));
            }
        }
    }
    const auto branch = lowerAscii(build.branch);
    if (cn) {
        if (!otherRegions.empty() || branch != "cn") return Region::Unknown;
        const auto hosts = lowerAscii(build.cdnHosts);
        if (!hosts.empty() && hosts.find("netease") == std::string::npos &&
            hosts.find("battlenet.com.cn") == std::string::npos) {
            return Region::Unknown;
        }
        return Region::CN;
    }
    if (branch == "cn") return Region::Unknown;
    return otherRegions.empty() ? Region::Unknown : Region::Global;
}

ProductKind identifyProduct(std::string_view uid, std::string_view product, std::string_view branch) {
    const auto id = lowerAscii(uid);
    const auto name = lowerAscii(product);
    const auto branchName = lowerAscii(branch);
    if (id.find("beta") != std::string::npos || name.find("beta") != std::string::npos ||
        branchName.find("beta") != std::string::npos) return ProductKind::Beta;
    if (id.find("ptr") != std::string::npos || name.find("ptr") != std::string::npos ||
        branchName.find("ptr") != std::string::npos || id == "wowt" || name == "wowt" ||
        name == "wowxptr") return ProductKind::PTR;
    const auto uidKey = knownCanonicalProduct(uid);
    const auto productKey = knownCanonicalProduct(product);
    if (uidKey.empty() && (productKey.empty() || !iequals(uid, product))) return ProductKind::Unknown;
    const auto canonical = lowerAscii(uidKey.empty() ? productKey : uidKey);
    if (canonical == "wow") return ProductKind::Retail;
    if (canonical == "wow_classic_titan") return ProductKind::Titan;
    if (canonical == "wow_classic_era") return ProductKind::Era;
    if (canonical == "wow_anniversary" || id == "wow_classic_anniversary") return ProductKind::Anniversary;
    if (canonical == "wow_classic") return ProductKind::Classic;
    if (canonical == "wowf") return ProductKind::Forever;
    return ProductKind::Unknown;
}

std::string canonicalProduct(std::string_view uid, std::string_view buildProduct) {
    auto result = knownCanonicalProduct(uid);
    if (!result.empty()) return result;
    result = knownCanonicalProduct(buildProduct);
    if (!result.empty()) return result;
    if (isWowUid(uid)) return std::string(uid);
    if (lowerAscii(buildProduct).starts_with("wow")) return std::string(buildProduct);
    return {};
}

std::string productDisplayName(ProductKind kind, std::string_view product) {
    // Official Battle.net zhCN product catalog strings (world_of_warcraft fragment, strings['zhCN']):
    //   WOW_NAME, WOW_CLASSIC_NAME, WOW_HUB_PLAY_SELECTOR_DISPLAY_NAME_CLASSIC_ERA
    //   (also WOW_GAME_MODE_CLASSIC_ERA_BASE), WOW_CLASSIC_BC_ANNIVERSARY_NAME,
    //   WOW_FOREVER_NAME, WOW_CLASSIC_TITAN_DISPLAY_NAME, WOW_PTR_VERSION_TYPE_NAME.
    // default#TYPES_BETA_NAME comes from the Battle.net 'default' fragment zhCN strings.
    // Stable official strings are preferred over stage-specific names (such as the current
    // MoP Classic title for wow_classic) so names do not go stale when Classic advances.
    switch (kind) {
    case ProductKind::Retail: return "魔兽世界";                    // WOW_NAME
    case ProductKind::Classic: return "魔兽世界（经典怀旧服）";       // WOW_CLASSIC_NAME
    case ProductKind::Era: return "旧世经典服务器";                  // WOW_HUB_PLAY_SELECTOR_DISPLAY_NAME_CLASSIC_ERA
    case ProductKind::Anniversary: return "“燃烧的远征”周年纪念";    // WOW_CLASSIC_BC_ANNIVERSARY_NAME
    case ProductKind::Forever: return "《魔兽世界》：“无限”";        // WOW_FOREVER_NAME
    case ProductKind::Titan: return "泰坦重铸";                      // WOW_CLASSIC_TITAN_DISPLAY_NAME
    case ProductKind::PTR: return "公开测试服";                      // WOW_PTR_VERSION_TYPE_NAME
    case ProductKind::Beta: return "Beta测试";                       // default#TYPES_BETA_NAME
    case ProductKind::Unknown: break;
    }
    return product.empty() ? "未知 WoW 产品" : std::string(product);
}

std::string regionName(Region region) {
    switch (region) {
    case Region::CN: return "CN";
    case Region::Global: return "Global";
    case Region::Unknown: return "Unknown";
    }
    return "Unknown";
}

std::string productKindName(ProductKind kind) {
    // Official zhCN category / type terms from Battle.net catalog:
    // CATEGORIES_LIVE_NAME ("正式"), TYPES_WOW_CLASSIC ("经典怀旧服"),
    // WOW_HUB_TAB_TITLE_FOREVER ("“无限”"), WOW_PTR_VERSION_TYPE_NAME ("公开测试服"),
    // default#TYPES_BETA_NAME ("Beta测试"), CATEGORIES_UNKNOWN_NAME ("未知").
    switch (kind) {
    case ProductKind::Retail: return "正式";                         // CATEGORIES_LIVE_NAME
    case ProductKind::Classic: return "经典怀旧服";                   // TYPES_WOW_CLASSIC
    case ProductKind::Era: return "经典怀旧服";                       // TYPES_WOW_CLASSIC
    case ProductKind::Anniversary: return "经典怀旧服";               // TYPES_WOW_CLASSIC
    case ProductKind::Forever: return "“无限”";                       // WOW_HUB_TAB_TITLE_FOREVER
    case ProductKind::Titan: return "经典怀旧服";                     // TYPES_WOW_CLASSIC
    case ProductKind::PTR: return "公开测试服";                       // WOW_PTR_VERSION_TYPE_NAME
    case ProductKind::Beta: return "Beta测试";                        // default#TYPES_BETA_NAME
    case ProductKind::Unknown: return "未知";                         // CATEGORIES_UNKNOWN_NAME
    }
    return "未知";
}

std::vector<AgentProductRecord> parseAgentProductDatabase(const Bytes& bytes) {
    std::vector<AgentProductRecord> result;
    const std::string_view input(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::size_t position = 0;
    while (position < input.size() && result.size() < 128) {
        ProtoField top;
        if (!nextField(input, position, top)) break;
        if (top.number != 1 || top.wire != 2) continue;
        const auto fields = parseFields(top.bytes);
        if (!fields) continue;
        const auto uid = firstString(*fields, 1);
        if (!isWowUid(uid)) continue;
        AgentProductRecord record;
        record.uid = uid;
        record.buildProduct = firstString(*fields, 2);
        for (const auto& field : *fields) {
            if (field.number != 3 || field.wire != 2) continue;
            const auto install = parseFields(field.bytes);
            if (!install) continue;
            const auto path = firstString(*install, 1);
            if (path.empty() || path.size() > 1024) continue;
            record.installDirectory = std::filesystem::path(widen(path));
            record.region = firstString(*install, 2);
            for (const auto& installField : *install) {
                if (installField.number != 8 || installField.wire != 2) continue;
                const auto localeFields = parseFields(installField.bytes);
                if (!localeFields) continue;
                const auto code = firstString(*localeFields, 1);
                std::uint32_t mask = 0;
                for (const auto& localeField : *localeFields) {
                    if (localeField.number == 2 && localeField.wire == 0) {
                        mask = static_cast<std::uint32_t>(localeField.integer);
                    }
                }
                if (!code.empty() && mask >= 1 && mask <= 3) {
                    record.installedLocales = mergeLocale(
                        std::move(record.installedLocales), code, mask);
                }
            }
        }
        if (!record.installDirectory.empty()) result.push_back(std::move(record));
    }
    return result;
}

std::vector<AgentProductRecord> readAgentProductDatabase(const std::filesystem::path& path) {
    const auto bytes = readFileBytes(path, 4 * 1024 * 1024);
    return bytes ? parseAgentProductDatabase(*bytes) : std::vector<AgentProductRecord>{};
}

std::optional<BuildRecord> readBuildInfo(const std::filesystem::path& installDirectory) {
    const auto text = readTextFile(installDirectory / L".build.info", 1024 * 1024);
    if (!text) return std::nullopt;
    auto build = parseBuildInfo(*text);
    if (build.buildKey.empty() || build.product.empty()) return std::nullopt;
    return build;
}

std::optional<ProductConfiguration> parseProductConfiguration(
    std::string_view jsonText, std::string cacheHash) {
    try {
        const auto root = nlohmann::json::parse(jsonText);
        if (!root.is_object() || !root.contains("all") || !root["all"].is_object() ||
            !root["all"].contains("config") || !root["all"]["config"].is_object()) {
            return std::nullopt;
        }
        const auto& all = root["all"]["config"];
        if (!all.contains("product") || !all["product"].is_string()) return std::nullopt;
        ProductConfiguration result;
        result.product = all["product"].get<std::string>();
        result.cacheHash = std::move(cacheHash);
        auto supported = readConfigLocales(all, "supported");
        auto display = readConfigLocales(all, "display");
        if (!supported || !display || supported->empty()) return std::nullopt;
        result.supported = std::move(*supported);
        result.display = std::move(*display);
        if (!result.display.empty() && !sameLocaleSet(result.supported, result.display)) {
            return std::nullopt;
        }
        if (root.contains("cn")) {
            if (!root["cn"].is_object() || !root["cn"].contains("config") ||
                !root["cn"]["config"].is_object()) return std::nullopt;
            const auto& cn = root["cn"]["config"];
            auto cnDisplay = readConfigLocales(cn, "display");
            if (!cnDisplay) return std::nullopt;
            result.cnDisplay = std::move(*cnDisplay);
            if (cn.contains("extra_tags")) {
                if (!cn["extra_tags"].is_array()) return std::nullopt;
                for (const auto& tag : cn["extra_tags"]) {
                    if (!tag.is_string()) return std::nullopt;
                    result.cnExtraTags.push_back(tag.get<std::string>());
                }
            }
        }
        return result;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::vector<ProductConfiguration> readProductConfigurations(
    const std::filesystem::path& cacheDirectory) {
    std::vector<ProductConfiguration> result;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator iterator(cacheDirectory, ec), end;
    if (ec) return result;
    for (; iterator != end && result.size() < 512; iterator.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (!iterator->is_regular_file(ec) || ec) continue;
        const auto path = iterator->path();
        const auto hash = narrow(path.filename().wstring());
        if (!isHexHash(hash)) continue;
        const auto modified = std::filesystem::last_write_time(path, ec);
        if (ec) { ec.clear(); continue; }
        const auto text = readTextFile(path, 4 * 1024 * 1024);
        if (!text) continue;
        auto config = parseProductConfiguration(*text, hash);
        if (config) {
            config->modified = modified;
            result.push_back(std::move(*config));
        }
    }
    return result;
}

std::vector<ProductSnapshot> discoverProducts(
    const std::filesystem::path& productDatabase,
    const std::filesystem::path& cacheDirectory) {
    const auto records = readAgentProductDatabase(productDatabase);
    const auto configurations = readProductConfigurations(cacheDirectory);
    std::vector<ProductSnapshot> result;
    for (const auto& record : records) {
        ProductSnapshot product;
        product.uid = record.uid;
        product.installDirectory = record.installDirectory;
        product.installed = record.installedLocales;
        const auto uidProduct = knownCanonicalProduct(record.uid);
        const auto databaseProduct = knownCanonicalProduct(record.buildProduct);
        product.product = canonicalProduct(record.uid, record.buildProduct);
        const auto build = readBuildInfo(record.installDirectory);
        bool identityConflict = false;
        if (!uidProduct.empty() && !databaseProduct.empty() && !iequals(uidProduct, databaseProduct)) {
            identityConflict = true;
        }
        if (build) {
            product.version = build->version;
            product.buildKey = build->buildKey;
            product.branch = build->branch;
            const auto diskProduct = knownCanonicalProduct(build->product);
            if (product.product.empty()) product.product = canonicalProduct(build->product, build->product);
            if ((!uidProduct.empty() && !diskProduct.empty() && !iequals(uidProduct, diskProduct)) ||
                (!databaseProduct.empty() && !diskProduct.empty() && !iequals(databaseProduct, diskProduct))) {
                identityConflict = true;
            }
            product.region = classifyRegion(*build);
            const auto databaseRegion = lowerAscii(record.region);
            if ((product.region == Region::CN && databaseRegion != "cn") ||
                (product.region == Region::Global && databaseRegion == "cn")) {
                identityConflict = true;
            }
        } else {
            product.diagnostic = "missing_or_invalid_build_info";
        }
        product.kind = identifyProduct(record.uid, product.product, product.branch);
        if (identityConflict) {
            product.region = Region::Unknown;
            product.diagnostic = "product_identity_conflict";
        }
        const ProductConfiguration* newest = nullptr;
        for (const auto& config : configurations) {
            if (!iequals(config.product, product.product)) continue;
            if (!newest || config.modified > newest->modified) newest = &config;
        }
        if (newest) {
            product.configHash = newest->cacheHash;
            product.supported = newest->supported;
            product.display = newest->display;
            product.cnExtraTags = newest->cnExtraTags;
            product.effectiveDisplay = product.region == Region::CN && !newest->cnDisplay.empty()
                ? newest->cnDisplay
                : (!newest->display.empty() ? newest->display : newest->supported);
        }
        result.push_back(std::move(product));
    }
    std::sort(result.begin(), result.end(), [](const ProductSnapshot& left, const ProductSnapshot& right) {
        return std::pair{left.product, left.uid} < std::pair{right.product, right.uid};
    });
    return result;
}

PolicyDecision evaluatePolicy(const ProductSnapshot& product) {
    if (product.kind == ProductKind::PTR || product.kind == ProductKind::Beta) {
        return {PolicyAction::SkipReadOnly, {}, "ptr_beta_read_only"};
    }
    if (product.kind == ProductKind::Unknown || product.product.empty()) {
        return {PolicyAction::SkipUnknown, {}, "unknown_product"};
    }
    if (product.region == Region::Global) {
        return {PolicyAction::SkipGlobal, {}, "global_installation"};
    }
    if (product.region != Region::CN) {
        return {PolicyAction::SkipUnknown, {}, "region_not_confirmed"};
    }
    if (product.kind == ProductKind::Titan) {
        return {PolicyAction::Patch, titanLocales(), "titan_fixed_locales"};
    }
    if (product.supported.empty()) {
        return {PolicyAction::Error, {}, "official_locale_set_unavailable"};
    }
    if (!product.display.empty() && !sameLocaleSet(product.supported, product.display)) {
        return {PolicyAction::Error, {}, "official_locale_set_mismatch"};
    }
    return {PolicyAction::Patch, product.supported, "restore_product_locales"};
}

} // namespace bnp
