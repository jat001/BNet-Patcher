#include "adapter.hpp"
#include "i18n.hpp"
#include "native_injector.hpp"
#include "native_protocol.hpp"
#include "logger.hpp"
#include "product.hpp"
#include "settings.hpp"
#include "status_text.hpp"
#include "utility.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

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

void varint(std::string& output, std::uint64_t value) {
    do {
        std::uint8_t byte = value & 0x7fU;
        value >>= 7U;
        if (value) byte |= 0x80U;
        output.push_back(static_cast<char>(byte));
    } while (value);
}

void field(std::string& output, std::uint32_t number, std::string_view value) {
    varint(output, (number << 3U) | 2U);
    varint(output, value.size());
    output += value;
}

void field(std::string& output, std::uint32_t number, std::uint64_t value) {
    varint(output, number << 3U);
    varint(output, value);
}

std::string productDatabaseEntry(std::string_view uid, std::string_view product,
    std::string_view path, std::string_view region) {
    std::string install;
    field(install, 1, path);
    field(install, 2, region);
    for (const auto* locale : {"enUS", "zhCN", "zhTW"}) {
        std::string value;
        field(value, 1, std::string_view(locale));
        field(value, 2, 3);
        field(install, 8, value);
    }
    std::string entry;
    field(entry, 1, uid);
    field(entry, 2, product);
    field(entry, 3, install);
    std::string database;
    field(database, 1, entry);
    return database;
}

std::string buildInfo(std::string_view product, std::string_view branch,
    std::string_view tags, std::string_view build = "0123456789abcdef0123456789abcdef") {
    std::vector<std::string> columns(15);
    columns[0] = branch;
    columns[1] = "1";
    columns[2] = build;
    columns[7] = branch == "cn" ? "cdn.example.netease.com" : "level3.blizzard.com";
    columns[9] = tags;
    columns[12] = "1.2.3.45678";
    columns[14] = product;
    std::string row;
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (i) row += '|';
        row += columns[i];
    }
    return "Branch!STRING:0|Active!DEC:1|Build Key!HEX:16|CDN Key!HEX:16|Install Key!HEX:16|IM Size!DEC:4|CDN Path!STRING:0|CDN Hosts!STRING:0|CDN Servers!STRING:0|Tags!STRING:0|Armadillo!STRING:0|Last Activated!STRING:0|Version!STRING:0|KeyRing!HEX:16|Product!STRING:0\n"
        + row + "\n";
}

std::string config(std::string_view product, const std::vector<std::string>& locales,
    bool cnOverride = false, bool masks = false) {
    nlohmann::json all{{"product", product}, {"supported_locales", locales}, {"display_locales", locales}};
    if (masks) {
        all["supported_locales"] = {"enUS"};
        all["display_locales"] = {"enUS"};
        all["supported_text_locales"] = {"deDE", "frFR"};
        all["supported_speech_locales"] = {"frFR", "koKR"};
        all["display_text_locales"] = {"deDE", "frFR"};
        all["display_speech_locales"] = {"frFR", "koKR"};
    }
    nlohmann::json root{{"all", {{"config", all}}}};
    if (cnOverride) root["cn"] = {{"config", {{"display_locales", {"zhCN"}}, {"extra_tags", {"Alternate"}}}}};
    return root.dump();
}

std::string normalized(const std::filesystem::path& path) {
    return bnp::narrow(path.generic_wstring());
}

void testBuildInfoAndRegions() {
    const auto cn = bnp::parseBuildInfo(buildInfo("wow", "cn",
        "Windows x86_64 CN? acct-CHN? geoip-CN? enUS speech?:Windows x86_64 CN? zhCN text?"));
    expectEq(cn.product, "wow", "active build product");
    expectEq(static_cast<int>(bnp::classifyRegion(cn)), static_cast<int>(bnp::Region::CN), "CN tag classification");
    const auto global = bnp::parseBuildInfo(buildInfo("wow_classic", "kr",
        "Windows x86_64 KR? acct-CHN? geoip-CN? zhCN text?"));
    expectEq(static_cast<int>(bnp::classifyRegion(global)), static_cast<int>(bnp::Region::Global),
        "account tags do not make a CN install");
    const auto conflicting = bnp::parseBuildInfo(buildInfo("wow", "cn", "Windows x86_64 CN? KR? zhCN text?"));
    expectEq(static_cast<int>(bnp::classifyRegion(conflicting)), static_cast<int>(bnp::Region::Unknown),
        "conflicting regions fail closed");
    const auto accountOnly = bnp::parseBuildInfo(buildInfo("wow", "kr", "acct-CHN? geoip-CN?"));
    expectEq(static_cast<int>(bnp::classifyRegion(accountOnly)), static_cast<int>(bnp::Region::Unknown),
        "missing regional tag is unknown");
    const auto mixedBranch = bnp::parseBuildInfo(buildInfo("wow", "kr", "Windows x86_64 CN?"));
    expectEq(static_cast<int>(bnp::classifyRegion(mixedBranch)), static_cast<int>(bnp::Region::Unknown),
        "branch and tag conflict is unknown");
    check(bnp::parseBuildInfo("not build info").product.empty(), "malformed build info rejected");
}

void testProductsAndPolicies() {
    bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);
    expectEq(bnp::canonicalProduct("wow_classic_anniversary", "wow_anniversary"), "wow_anniversary", "anniversary alias");
    expectEq(static_cast<int>(bnp::identifyProduct("wow_classic_era_ptr", "wow_classic_era_ptr")),
        static_cast<int>(bnp::ProductKind::PTR), "PTR kind");
    expectEq(static_cast<int>(bnp::identifyProduct("wow_beta", "wow_beta")),
        static_cast<int>(bnp::ProductKind::Beta), "Beta kind");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Retail, "WoW"), "魔兽世界", "Retail official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Classic, "WoWClassic"), "魔兽世界（经典怀旧服）", "Classic official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Era, "wow_classic_era"), "旧世经典服务器", "Era official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Anniversary, "wow_anniversary"), "“燃烧的远征”周年纪念", "Anniversary official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Forever, "WoWF"), "《魔兽世界》：“无限”", "Forever official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Titan, "WoWClassicTitan"), "泰坦重铸", "Titan official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::PTR, "WoW PTR"), "公开测试服", "PTR official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Beta, "WoW Beta"), "Beta测试", "Beta official zhCN name");
    expectEq(bnp::productDisplayName(bnp::ProductKind::Unknown, "custom_uid"), "custom_uid", "Unknown keeps product label");
    expectEq(bnp::productKindName(bnp::ProductKind::Retail), "正式", "Retail official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::Classic), "经典怀旧服", "Classic official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::Era), "经典怀旧服", "Era official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::Anniversary), "经典怀旧服", "Anniversary official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::Forever), "“无限”", "Forever official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::Titan), "经典怀旧服", "Titan official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::PTR), "公开测试服", "PTR official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::Beta), "Beta测试", "Beta official zhCN kind");
    expectEq(bnp::productKindName(bnp::ProductKind::Unknown), "未知", "Unknown official zhCN kind");
    expectEq(static_cast<int>(bnp::identifyProduct("wow_future", "WoW")),
        static_cast<int>(bnp::ProductKind::Unknown), "unknown UID never borrows a known product policy");
    expectEq(bnp::titanLocales().size(), 10U, "Titan fixed size");
    check(std::none_of(bnp::titanLocales().begin(), bnp::titanLocales().end(), [](const auto& locale) {
        return locale.code == "itIT" || locale.mask != 3;
    }), "Titan masks and itIT exclusion");
    bnp::ProductSnapshot global;
    global.product = "WoW";
    global.kind = bnp::ProductKind::Retail;
    global.region = bnp::Region::Global;
    global.supported = {{"enUS", 3}, {"zhCN", 3}};
    expectEq(static_cast<int>(bnp::evaluatePolicy(global).action), static_cast<int>(bnp::PolicyAction::SkipGlobal), "global skip");
    global.region = bnp::Region::CN;
    auto restore = bnp::evaluatePolicy(global);
    expectEq(static_cast<int>(restore.action), static_cast<int>(bnp::PolicyAction::Patch), "non Titan CN patch");
    check(bnp::sameLocales(restore.target, global.supported), "restore own locales");
    global.kind = bnp::ProductKind::PTR;
    expectEq(static_cast<int>(bnp::evaluatePolicy(global).action), static_cast<int>(bnp::PolicyAction::SkipReadOnly), "PTR read only");
    global.kind = bnp::ProductKind::Unknown;
    expectEq(static_cast<int>(bnp::evaluatePolicy(global).action), static_cast<int>(bnp::PolicyAction::SkipUnknown), "unknown never patch");
    auto merged = bnp::mergeLocale({}, "frFR", 1);
    merged = bnp::mergeLocale(std::move(merged), "frFR", 2);
    expectEq(merged.size(), 1U, "locale merging does not duplicate");
    expectEq(merged.front().mask, 3U, "locale masks use bitwise OR");
}

void testProtobufAndJson() {
    const auto database = productDatabaseEntry("wow_classic_anniversary", "wow_anniversary",
        "Z:/WoW/anniversary", "kr");
    const auto products = bnp::parseAgentProductDatabase({database.begin(), database.end()});
    expectEq(products.size(), 1U, "product DB entry");
    expectEq(products.at(0).uid, "wow_classic_anniversary", "product DB UID");
    expectEq(products.at(0).buildProduct, "wow_anniversary", "product DB build product");
    expectEq(products.at(0).installedLocales.size(), 3U, "product DB installed locales");
    expectEq(products.at(0).installedLocales.at(0).mask, 3U, "product DB installed masks");
    check(bnp::parseAgentProductDatabase({0x0a, 0xff, 0xff, 0xff}).empty(), "truncated DB rejected");
    const auto masked = bnp::parseProductConfiguration(config("wow_classic", {}, false, true));
    check(masked.has_value(), "split text and speech config accepted");
    expectEq(masked->supported.size(), 4U, "split masks merge correct language count");
    const auto fr = std::find_if(masked->supported.begin(), masked->supported.end(), [](const auto& locale) {
        return locale.code == "frFR";
    });
    check(fr != masked->supported.end() && fr->mask == 3, "existing split masks retained and merged");
    const auto de = std::find_if(masked->supported.begin(), masked->supported.end(), [](const auto& locale) {
        return locale.code == "deDE";
    });
    check(de != masked->supported.end() && de->mask == 1, "text only mask retained");
    const auto retail = bnp::parseProductConfiguration(config("WoW",
        {"enUS", "esMX", "ptBR", "deDE", "esES", "frFR", "itIT", "ruRU", "koKR", "zhTW", "zhCN"}, true));
    check(retail.has_value(), "retail config accepted");
    expectEq(retail->cnDisplay.size(), 1U, "CN display parsed independently");
    expectEq(retail->cnExtraTags.at(0), "Alternate", "unrelated CN tags retained");
    const nlohmann::json mismatched = {{"all", {{"config", {{"product", "WoW"},
        {"supported_locales", {"enUS", "zhCN"}}, {"display_locales", {"zhCN"}}}}}}};
    check(!bnp::parseProductConfiguration(mismatched.dump()).has_value(), "display/support mismatch rejected");
    const nlohmann::json invalidLocales = {{"all", {{"config", {{"product", "WoW"},
        {"supported_locales", "zhCN"}}}}}};
    check(!bnp::parseProductConfiguration(invalidLocales.dump()).has_value(), "malformed locale field rejected");
    check(!bnp::parseProductConfiguration("{broken").has_value(), "invalid JSON rejected");
}

void testDiscovery() {
    TemporaryDirectory temporary("discovery");
    const auto root = temporary.path();
    const auto cache = root / "cache";
    std::string database;
    struct Fixture { std::string uid, product, directory, region, tags; };
    const std::vector<Fixture> fixtures{
        {"wow", "wow", "retail", "cn", "Windows x86_64 CN?"},
        {"wow_classic_titan", "wow_classic_titan", "titan", "cn", "Windows x86_64 CN?"},
        {"wow_classic", "wow_classic", "classic", "kr", "Windows x86_64 KR? acct-CHN?"},
        {"wow_classic_anniversary", "wow_anniversary", "anniversary", "kr", "Windows x86_64 KR?"},
        {"wowt", "wowt", "ptr", "cn", "Windows x86_64 CN?"},
    };
    for (const auto& fixture : fixtures) {
        const auto install = root / fixture.directory;
        database += productDatabaseEntry(fixture.uid, fixture.product, normalized(install), fixture.region);
        check(bnp::writeTextAtomic(install / ".build.info", buildInfo(fixture.product, fixture.region, fixture.tags)), "fixture build info");
    }
    check(bnp::writeTextAtomic(root / "product.db", database), "fixture product DB");
    const std::map<std::string, std::string> configs{
        {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", config("WoW", {"enUS", "itIT", "zhCN"}, true)},
        {"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", config("wow_classic_titan", {"zhCN"})},
        {"cccccccccccccccccccccccccccccccc", config("wow_classic", {"enUS", "zhCN"}, true)},
        {"dddddddddddddddddddddddddddddddd", config("wow_anniversary", {"enUS", "zhCN"})},
        {"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", config("WoWT", {"enUS", "itIT", "zhCN"}, true)},
    };
    for (const auto& [hash, content] : configs) {
        check(bnp::writeTextAtomic(cache / hash.substr(0, 2) / hash.substr(2, 2) / hash, content), "fixture config");
    }
    const auto products = bnp::discoverProducts(root / "product.db", cache);
    expectEq(products.size(), 5U, "discover all WoW products");
    for (const auto& product : products) {
        const auto decision = bnp::evaluatePolicy(product);
        if (product.uid == "wow" || product.uid == "wow_classic_titan") {
            expectEq(static_cast<int>(product.region), static_cast<int>(bnp::Region::CN), "fixture CN install");
            expectEq(static_cast<int>(decision.action), static_cast<int>(bnp::PolicyAction::Patch), "fixture CN policy");
            if (product.uid == "wow_classic_titan") check(bnp::sameLocales(decision.target, bnp::titanLocales()), "Titan fixed target in discovery");
            else expectEq(decision.target.size(), 3U, "Retail keeps own official set");
        } else if (product.uid == "wowt") {
            expectEq(static_cast<int>(decision.action), static_cast<int>(bnp::PolicyAction::SkipReadOnly), "CN PTR read only");
            check(decision.target.empty(), "PTR has no mutation target");
        } else {
            expectEq(static_cast<int>(product.region), static_cast<int>(bnp::Region::Global), "fixture global install");
            expectEq(static_cast<int>(decision.action), static_cast<int>(bnp::PolicyAction::SkipGlobal), "global skip in discovery");
        }
        expectEq(product.installed.size(), 3U, "discovery does not change installed locales");
    }
    const auto corrupted = buildInfo("wow_classic", "cn", "Windows x86_64 CN?");
    check(bnp::writeTextAtomic(root / "classic" / ".build.info", corrupted), "fixture conflicting identity");
    const auto afterConflict = bnp::discoverProducts(root / "product.db", cache);
    const auto classic = std::find_if(afterConflict.begin(), afterConflict.end(), [](const auto& item) { return item.uid == "wow_classic"; });
    check(classic != afterConflict.end() && classic->region == bnp::Region::Unknown &&
        bnp::evaluatePolicy(*classic).action != bnp::PolicyAction::Patch, "identity conflict skips modification");
}

void testSettingsAndLogging() {
    TemporaryDirectory temporary("settings");
    const auto root = temporary.path();
    auto loaded = bnp::loadSettings(root);
    check(loaded.error.empty(), "default settings created");
    loaded.settings.protectionEnabled = false;
    loaded.settings.launchAtLogin = true;
    loaded.settings.uiLanguage = "en-US";
    check(bnp::saveSettings(root, loaded.settings), "settings saved");
    auto roundtrip = bnp::loadSettings(root);
    check(roundtrip.settings.launchAtLogin && !roundtrip.settings.protectionEnabled, "settings roundtrip");
    expectEq(roundtrip.settings.uiLanguage, std::string("en-US"), "ui_language roundtrip");
    expectEq(bnp::normalizeUiLanguagePreference("ZH-cn"), std::string("zh-CN"), "ui_language canonical zh-CN");
    expectEq(bnp::normalizeUiLanguagePreference("unknown"), std::string("auto"), "ui_language unknown -> auto");
    expectEq(bnp::resolveUiLanguage("en-US"), bnp::UiLanguage::EnUS, "explicit en-US resolution");
    expectEq(bnp::resolveUiLanguage("zh-CN"), bnp::UiLanguage::ZhCN, "explicit zh-CN resolution");
    const nlohmann::json legacy{{"protection_enabled", true}, {"launch_at_login", false}};
    check(bnp::writeTextAtomic(root / "settings.json", legacy.dump()), "legacy settings fixture");
    auto migrated = bnp::loadSettings(root);
    check(migrated.error.empty() && migrated.settings.schemaVersion == 1, "legacy settings migrated");
    check(std::filesystem::exists(root / "settings.schema-v0.backup.json"), "legacy settings backed up");
    const nlohmann::json invalid{{"schema_version", 1}, {"product_database_override", "relative/path"}};
    check(bnp::writeTextAtomic(root / "settings.json", invalid.dump()), "invalid settings fixture");
    check(bnp::loadSettings(root).error == "settings_override_not_absolute", "relative override rejected");

    bnp::Logger logger(root / "logs", 16384, 3);
    for (int i = 0; i < 220; ++i) {
        logger.log("privacy_test", {{"message", "C:\\Users\\Example\\secret\\file.txt"},
            {"authorization", "Bearer should-not-be-written"}, {"index", i}});
    }
    std::string all;
    for (const auto& path : {root / "logs" / "bnet-patcher.log", root / "logs" / "bnet-patcher.1.log"}) {
        const auto content = bnp::readTextFile(path);
        if (content) all += *content;
    }
    check(all.find("should-not-be-written") == std::string::npos, "authorization is never logged");
    check(all.find("Example") == std::string::npos, "paths are redacted");
    check(std::filesystem::exists(root / "logs" / "bnet-patcher.1.log"), "logs rotate by size");
}

void testUiLocalization() {
    // Every declared StrId (except None) must have non-empty text in both per-language tables,
    // and en-US must not accidentally contain Chinese ideographs.
    const auto priorLanguage = bnp::activeUiLanguage();
    for (int i = 1; i < static_cast<int>(bnp::StrId::Count); ++i) {
        const auto id = static_cast<bnp::StrId>(i);
        bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);
        const auto zh = bnp::trView(id);
        check(!zh.empty(), "zh-CN table entry non-empty for every StrId");
        bnp::setActiveUiLanguage(bnp::UiLanguage::EnUS);
        const auto en = bnp::trView(id);
        check(!en.empty(), "en-US table entry non-empty for every StrId");
        bool hasCjk = false;
        for (const wchar_t ch : en) {
            if (ch >= 0x4E00 && ch <= 0x9FFF) { hasCjk = true; break; }
        }
        check(!hasCjk, "en-US table entry contains no Chinese ideographs");
    }
    bnp::setActiveUiLanguage(priorLanguage);

    expectEq(bnp::productDisplayName(bnp::ProductKind::Retail, "WoW"), std::string("魔兽世界"),
        "JSON productDisplayName stays official zhCN");
    expectEq(bnp::productKindName(bnp::ProductKind::Retail), std::string("正式"),
        "JSON productKindName stays official zhCN");

    bnp::setActiveUiLanguage(bnp::UiLanguage::EnUS);
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Retail, "WoW"), std::wstring(L"World of Warcraft"), "en Retail name");
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Classic, "WoWClassic"), std::wstring(L"World of Warcraft Classic"), "en Classic name");
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Era, "wow_classic_era"), std::wstring(L"Classic Era"), "en Era name");
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Anniversary, "wow_anniversary"), std::wstring(L"Burning Crusade Anniversary"), "en Anniversary name");
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Forever, "WoWF"), std::wstring(L"WoW: Forever"), "en Forever name");
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Titan, "WoWClassicTitan"), std::wstring(L"Titan Reforged Classic"), "en Titan name");
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::PTR, "WoWT"), std::wstring(L"PTR"), "en PTR name");
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Beta, "WoW Beta"), std::wstring(L"Beta"), "en Beta name");
    expectEq(bnp::productKindNameUi(bnp::ProductKind::Retail), std::wstring(L"LIVE"), "en Retail kind");
    expectEq(bnp::productKindNameUi(bnp::ProductKind::Titan), std::wstring(L"Classic"), "en Titan kind");
    expectEq(bnp::productKindNameUi(bnp::ProductKind::Forever), std::wstring(L"Forever"), "en Forever kind");
    expectEq(bnp::agentStatusLabel("attached"), std::wstring(L"Attached"), "en agent attached label");
    expectEq(bnp::overallStatusLabel(bnp::OverallStatus::Green), std::wstring(L"Healthy"), "en overall green label");
    expectEq(bnp::localizedErrorDisplay("unsupported_agent_hash"), std::wstring(L"Unsupported Agent version"), "en mapped error code");
    expectEq(bnp::localizedErrorDisplay("brand_new_code_123"), std::wstring(L"brand_new_code_123"), "unknown error code passes through raw");
    expectEq(bnp::trFormat(bnp::StrId::ProductSummaryProtected, { L"2", L"6" }), std::wstring(L"Protected 2 / 6"), "en placeholder format");

    bnp::setActiveUiLanguage(bnp::UiLanguage::ZhCN);
    expectEq(bnp::productDisplayNameUi(bnp::ProductKind::Retail, "WoW"), std::wstring(L"魔兽世界"), "zh UI Retail name");
    expectEq(bnp::localizedErrorDisplay("unsupported_agent_hash"), std::wstring(L"Agent 版本不受支持"), "zh mapped error code");
    expectEq(bnp::trFormat(bnp::StrId::ProductSummaryProtected, { L"2", L"6" }), std::wstring(L"已保护 2 / 6"), "zh placeholder format");
}

void testNativeProtocolAndExports() {
    bnp::native::SharedBlock block{};
    block.abiVersion = bnp::native::ABI_VERSION;
    block.size = sizeof(block);
    block.productCount = 2;
    expectEq(block.size, sizeof(bnp::native::SharedBlock), "native protocol size is stable");
    check(sizeof(block) < 128 * 1024, "native shared mapping remains bounded");
    check(offsetof(bnp::native::SharedBlock, readIndex) >
        offsetof(bnp::native::SharedBlock, products), "native queue follows product configuration");
    expectEq(bnp::native::EVENT_CAPACITY, 64U, "native event queue capacity");
    expectEq(sizeof(bnp::native::Locale), 20U, "native locale wire layout");
    const auto kernel = std::filesystem::path(L"C:\\Windows\\SysWOW64\\kernel32.dll");
    const auto bytes = bnp::readFileBytes(kernel, 64 * 1024 * 1024);
    if (bytes) {
        check(bnp::native::validX86DllFile(kernel), "x86 DLL characteristics resolve at the correct COFF offset");
        const auto exportRva = bnp::native::peExportRva(*bytes, "LoadLibraryW");
        check(exportRva && *exportRva != 0, "x86 LoadLibraryW export resolves");
        check(!bnp::native::peExportRva(*bytes, "BNetPatcherMissingExport").has_value(),
            "missing PE export rejected");
        const std::vector<std::uint8_t> truncated(bytes->begin(), bytes->begin() + 128);
        check(!bnp::native::peExportRva(truncated, "LoadLibraryW").has_value(),
            "truncated PE export data rejected");
    }
}

void testAgentAdapter(const std::filesystem::path& signatures, const std::filesystem::path& agent) {
    if (agent.empty()) return;
    const auto result = bnp::verifyAgentAdapter(agent, signatures);
    check(result.adapter.has_value(), "known Agent 9922 signature and layout");
    if (!result.adapter) {
        std::cerr << "Adapter error: " << result.error << '\n';
        return;
    }
    expectEq(result.adapter->version, "2.42.2.9922", "known Agent version");
    expectEq(result.adapter->functions.at("json_root"), 0x5a375U, "dynamic root RVA");
    expectEq(result.adapter->appendRva, 0x5329fU, "relative append resolution");
    TemporaryDirectory temporary("adapter");
    auto originalPack = nlohmann::json::parse(bnp::readTextFile(signatures / "agent-9922.json").value());
    auto badStringPack = originalPack;
    badStringPack["string_references"][0]["value"] = "not_product";
    check(bnp::writeTextAtomic(temporary.path() / "signatures" / "bad-string.json", badStringPack.dump()), "bad string signature fixture");
    check(bnp::verifyAgentAdapter(agent, temporary.path() / "signatures").error == "string_reference_mismatch",
        "key field string mismatch rejected");
    auto badLayoutPack = originalPack;
    badLayoutPack["product_configuration_size"] = 0;
    check(bnp::writeTextAtomic(temporary.path() / "signatures" / "bad-layout.json", badLayoutPack.dump()), "bad layout signature fixture");
    check(bnp::verifyAgentAdapter(agent, temporary.path() / "signatures").error == "invalid_locale_layout",
        "configuration size mismatch rejected");
    const auto copy = temporary.path() / "Agent-mutated.exe";
    const auto bytes = bnp::readFileBytes(agent, 64 * 1024 * 1024);
    check(bytes.has_value(), "Agent sample read");
    if (bytes) {
        auto changed = *bytes;
        changed[0x1000] ^= 1U;
        std::ofstream stream(copy, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char*>(changed.data()), static_cast<std::streamsize>(changed.size()));
        stream.close();
        const auto rejected = bnp::verifyAgentAdapter(copy, signatures);
        check(!rejected.adapter && rejected.error == "unsupported_agent_hash", "one byte mutation rejected");
        auto pack = nlohmann::json::parse(bnp::readTextFile(signatures / "agent-9922.json").value());
        pack["sha256"] = bnp::sha256File(copy).value();
        pack["functions"]["json_root"]["rva"] = 1;
        check(bnp::writeTextAtomic(temporary.path() / "signatures" / "mutated.json", pack.dump()), "mutated signature fixture");
        const auto signatureRejected = bnp::verifyAgentAdapter(copy, temporary.path() / "signatures");
        check(!signatureRejected.adapter && signatureRejected.error.starts_with("signature_not_unique"),
            "matching hash cannot bypass signature verification");
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::filesystem::path signatures = argc > 1 ? argv[1] : "signatures";
    const std::filesystem::path agent = argc > 2 ? argv[2] : "";
    testBuildInfoAndRegions();
    testProductsAndPolicies();
    testUiLocalization();
    testProtobufAndJson();
    testDiscovery();
    testSettingsAndLogging();
    testNativeProtocolAndExports();
    testAgentAdapter(signatures, agent);
    if (failures) std::cerr << failures << " test(s) failed\n";
    else std::cout << "All tests passed\n";
    return failures ? 1 : 0;
}
