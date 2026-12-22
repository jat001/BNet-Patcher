#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace bnp {

struct Locale {
    std::string code;
    std::uint32_t mask = 0;
    friend bool operator==(const Locale&, const Locale&) = default;
};
using LocaleList = std::vector<Locale>;

enum class Region { CN, Global, Unknown };
enum class ProductKind {
    Retail, Classic, Era, Anniversary, Forever, Titan, PTR, Beta, Unknown
};
enum class PolicyAction { Patch, SkipGlobal, SkipReadOnly, SkipUnknown, Error };

struct BuildRecord {
    std::string branch;
    std::string buildKey;
    std::string cdnHosts;
    std::string tags;
    std::string version;
    std::string product;
};

struct AgentProductRecord {
    std::string uid;
    std::string buildProduct;
    std::filesystem::path installDirectory;
    std::string region;
    LocaleList installedLocales;
};

struct ProductConfiguration {
    std::string product;
    LocaleList supported;
    LocaleList display;
    LocaleList cnDisplay;
    std::vector<std::string> cnExtraTags;
    std::string cacheHash;
    std::filesystem::file_time_type modified{};
};

struct ProductSnapshot {
    std::string uid;
    std::string product;
    std::string version;
    std::string buildKey;
    std::string branch;
    std::string configHash;
    std::filesystem::path installDirectory;
    Region region = Region::Unknown;
    ProductKind kind = ProductKind::Unknown;
    LocaleList installed;
    LocaleList supported;
    LocaleList display;
    LocaleList effectiveDisplay;
    std::vector<std::string> cnExtraTags;
    std::string diagnostic;
};

struct PolicyDecision {
    PolicyAction action = PolicyAction::SkipUnknown;
    LocaleList target;
    std::string reason;
};

const LocaleList& titanLocales();
LocaleList mergeLocale(LocaleList values, std::string code, std::uint32_t mask);
bool sameLocales(const LocaleList& left, const LocaleList& right);

BuildRecord parseBuildInfo(std::string_view text);
Region classifyRegion(const BuildRecord& build);
ProductKind identifyProduct(std::string_view uid, std::string_view product, std::string_view branch = {});
std::string canonicalProduct(std::string_view uid, std::string_view buildProduct = {});
std::string productDisplayName(ProductKind kind, std::string_view product);
std::string regionName(Region region);
std::string productKindName(ProductKind kind);

std::vector<AgentProductRecord> parseAgentProductDatabase(
    const std::vector<std::uint8_t>& bytes);
std::vector<AgentProductRecord> readAgentProductDatabase(const std::filesystem::path& path);
std::optional<BuildRecord> readBuildInfo(const std::filesystem::path& installDirectory);
std::optional<ProductConfiguration> parseProductConfiguration(
    std::string_view jsonText, std::string cacheHash = {});
std::vector<ProductConfiguration> readProductConfigurations(
    const std::filesystem::path& cacheDirectory);
std::vector<ProductSnapshot> discoverProducts(
    const std::filesystem::path& productDatabase,
    const std::filesystem::path& cacheDirectory);
PolicyDecision evaluatePolicy(const ProductSnapshot& product);

} // namespace bnp
