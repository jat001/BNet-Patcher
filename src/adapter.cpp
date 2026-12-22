#include "adapter.hpp"

#include "utility.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace bnp {
namespace {

struct Section {
    std::uint32_t rva = 0;
    std::uint32_t rawOffset = 0;
    std::uint32_t rawSize = 0;
    bool executable = false;
};

struct PeImage {
    const std::vector<std::uint8_t>& bytes;
    std::uint32_t imageBase = 0;
    std::vector<Section> sections;

    std::optional<std::size_t> offset(std::uint32_t rva, std::size_t length = 1) const {
        for (const auto& section : sections) {
            if (rva < section.rva) continue;
            const std::uint64_t relative = static_cast<std::uint64_t>(rva) - section.rva;
            if (relative + length > section.rawSize) continue;
            const std::uint64_t result = static_cast<std::uint64_t>(section.rawOffset) + relative;
            if (result + length > bytes.size()) return std::nullopt;
            return static_cast<std::size_t>(result);
        }
        return std::nullopt;
    }

    bool bytesEqual(std::uint32_t rva, const std::vector<std::uint8_t>& expected) const {
        const auto position = offset(rva, expected.size());
        return position && std::equal(expected.begin(), expected.end(), bytes.begin() + *position);
    }

    bool pushedString(std::uint32_t instructionRva, std::uint32_t stringRva,
        std::string_view expected) const {
        const auto instruction = offset(instructionRva, 5);
        const auto string = offset(stringRva, expected.size() + 1);
        if (!instruction || !string || bytes[*instruction] != 0x68) return false;
        const auto immediate = static_cast<std::uint32_t>(bytes[*instruction + 1]) |
            (static_cast<std::uint32_t>(bytes[*instruction + 2]) << 8U) |
            (static_cast<std::uint32_t>(bytes[*instruction + 3]) << 16U) |
            (static_cast<std::uint32_t>(bytes[*instruction + 4]) << 24U);
        if (immediate != static_cast<std::uint64_t>(imageBase) + stringRva) return false;
        return std::memcmp(bytes.data() + *string, expected.data(), expected.size()) == 0 &&
            bytes[*string + expected.size()] == 0;
    }

    bool directCall(std::uint32_t callRva, std::uint32_t targetRva) const {
        const auto position = offset(callRva, 5);
        if (!position || bytes[*position] != 0xe8) return false;
        const auto displacement = static_cast<std::int32_t>(
            static_cast<std::uint32_t>(bytes[*position + 1]) |
            (static_cast<std::uint32_t>(bytes[*position + 2]) << 8U) |
            (static_cast<std::uint32_t>(bytes[*position + 3]) << 16U) |
            (static_cast<std::uint32_t>(bytes[*position + 4]) << 24U));
        const auto next = static_cast<std::int64_t>(callRva) + 5;
        return next + displacement == targetRva;
    }
};

std::uint16_t u16(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset]) |
        static_cast<std::uint16_t>(bytes[offset + 1] << 8U);
}

std::uint32_t u32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
}

std::optional<PeImage> parsePe(const std::vector<std::uint8_t>& bytes, bool requireX86) {
    if (bytes.size() < 0x100 || bytes[0] != 'M' || bytes[1] != 'Z') return std::nullopt;
    const auto pe = static_cast<std::size_t>(u32(bytes, 0x3c));
    if (pe > bytes.size() || bytes.size() - pe < 24 ||
        std::memcmp(bytes.data() + pe, "PE\0\0", 4) != 0) return std::nullopt;
    const auto machine = u16(bytes, pe + 4);
    if ((requireX86 && machine != 0x14c) || (!requireX86 && machine == 0)) return std::nullopt;
    const auto count = static_cast<std::size_t>(u16(bytes, pe + 6));
    const auto optionalSize = static_cast<std::size_t>(u16(bytes, pe + 20));
    if (count == 0 || count > 96 || optionalSize < 2 ||
        pe + 24 > bytes.size() || bytes.size() - (pe + 24) < optionalSize) return std::nullopt;
    if (requireX86 && (optionalSize < 32 || u16(bytes, pe + 24) != 0x10b)) return std::nullopt;
    const auto table = pe + 24 + optionalSize;
    if (table > bytes.size() || bytes.size() - table < count * 40) return std::nullopt;
    PeImage image{bytes, 0, {}};
    image.imageBase = u32(bytes, pe + 24 + 28);
    for (std::size_t i = 0; i < count; ++i) {
        const auto entry = table + i * 40;
        Section section;
        section.rva = u32(bytes, entry + 12);
        section.rawSize = u32(bytes, entry + 16);
        section.rawOffset = u32(bytes, entry + 20);
        section.executable = (u32(bytes, entry + 36) & 0x20000000U) != 0;
        if (section.rawSize == 0) continue;
        if (section.rawOffset > bytes.size() || section.rawSize > bytes.size() - section.rawOffset) {
            return std::nullopt;
        }
        image.sections.push_back(section);
    }
    return image;
}

struct PatternByte {
    std::uint8_t value = 0;
    bool wildcard = false;
};

std::optional<std::vector<PatternByte>> parsePattern(std::string_view text) {
    std::vector<PatternByte> result;
    for (const auto& token : split(text, ' ')) {
        if (token.empty()) continue;
        if (token == "??" || token == "?") {
            result.push_back({0, true});
            continue;
        }
        if (token.size() != 2 || !std::all_of(token.begin(), token.end(), [](unsigned char c) {
            return std::isxdigit(c) != 0;
        })) return std::nullopt;
        result.push_back({static_cast<std::uint8_t>(std::stoul(token, nullptr, 16)), false});
    }
    if (result.empty() || result.size() > 256) return std::nullopt;
    return result;
}

std::optional<std::vector<std::uint8_t>> parseExactBytes(std::string_view text) {
    const auto pattern = parsePattern(text);
    if (!pattern) return std::nullopt;
    std::vector<std::uint8_t> result;
    for (const auto& byte : *pattern) {
        if (byte.wildcard) return std::nullopt;
        result.push_back(byte.value);
    }
    return result;
}

std::vector<std::uint32_t> findPattern(const PeImage& image, const std::vector<PatternByte>& pattern) {
    std::vector<std::uint32_t> matches;
    for (const auto& section : image.sections) {
        if (!section.executable || section.rawSize < pattern.size()) continue;
        const auto begin = image.bytes.begin() + section.rawOffset;
        const auto end = begin + section.rawSize - pattern.size() + 1;
        for (auto candidate = begin; candidate != end; ++candidate) {
            bool match = true;
            for (std::size_t i = 0; i < pattern.size(); ++i) {
                if (!pattern[i].wildcard && candidate[i] != pattern[i].value) {
                    match = false;
                    break;
                }
            }
            if (match) {
                matches.push_back(section.rva + static_cast<std::uint32_t>(candidate - begin));
                if (matches.size() > 1) return matches;
            }
        }
    }
    return matches;
}

std::optional<std::uint32_t> jsonU32(const nlohmann::json& object, std::string_view key) {
    const auto it = object.find(std::string(key));
    if (it == object.end() || !it->is_number_unsigned()) return std::nullopt;
    const auto value = it->get<std::uint64_t>();
    if (value > std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    return static_cast<std::uint32_t>(value);
}

bool verifyCallers(const PeImage& image, const nlohmann::json& pack,
    std::string_view key, std::uint32_t target) {
    const auto it = pack.find(std::string(key));
    if (it == pack.end() || !it->is_array() || it->empty()) return false;
    for (const auto& value : *it) {
        if (!value.is_number_unsigned()) return false;
        const auto caller = value.get<std::uint64_t>();
        if (caller > std::numeric_limits<std::uint32_t>::max() ||
            !image.directCall(static_cast<std::uint32_t>(caller), target)) return false;
    }
    return true;
}

bool verifyStringReferences(const PeImage& image, const nlohmann::json& pack,
    const std::map<std::string, std::uint32_t>& functions);

AdapterResult validatePack(const std::vector<std::uint8_t>& bytes,
    const nlohmann::json& pack, std::string digest) {
    AdapterResult result;
    result.sha256 = std::move(digest);
    try {
        if (pack.value("schema_version", 0) != 1 || pack.value("architecture", "") != "x86") {
            result.error = "unsupported_signature_schema";
            return result;
        }
        const auto image = parsePe(bytes, true);
        if (!image) {
            result.error = "invalid_agent_pe";
            return result;
        }
        AgentAdapter adapter;
        adapter.version = pack.at("agent_version").get<std::string>();
        adapter.sha256 = pack.at("sha256").get<std::string>();
        adapter.architecture = "x86";
        const auto assignValue = [&](std::string_view key, std::uint32_t& target) {
            const auto value = jsonU32(pack, key);
            if (value) target = *value;
            return value.has_value();
        };
        const auto configurationSize = jsonU32(pack, "product_configuration_size");
        if (!configurationSize || *configurationSize != 920 ||
            !assignValue("supported_offset", adapter.supportedOffset) ||
            !assignValue("display_offset", adapter.displayOffset) ||
            !assignValue("locale_element_size", adapter.elementSize) ||
            !assignValue("locale_mask_offset", adapter.maskOffset) ||
            adapter.elementSize != 28 || adapter.maskOffset != 24 ||
            adapter.displayOffset != adapter.supportedOffset + 28 ||
            adapter.displayOffset + 12 > *configurationSize) {
            result.error = "invalid_locale_layout";
            return result;
        }
        static const std::array<std::string_view, 5> names{
            "json_root", "json_overlay", "locale_merge", "effective_display", "installed_validation"
        };
        const auto& functions = pack.at("functions");
        for (const auto name : names) {
            const auto& function = functions.at(std::string(name));
            const auto rva = jsonU32(function, "rva");
            const auto signatureText = function.at("signature").get<std::string>();
            const auto pattern = parsePattern(signatureText);
            if (!rva || !pattern) {
                result.error = "invalid_signature_pack";
                return result;
            }
            const auto matches = findPattern(*image, *pattern);
            if (matches.size() != 1 || matches.front() != *rva) {
                result.error = "signature_not_unique:" + std::string(name);
                return result;
            }
            adapter.functions.emplace(name, *rva);
        }
        const auto& append = pack.at("append");
        const auto appendRva = jsonU32(append, "rva");
        const auto callOffset = jsonU32(append, "merge_call_offset");
        const auto appendBytes = parseExactBytes(append.at("prologue").get<std::string>());
        if (!appendRva || !callOffset || !appendBytes ||
            !image->directCall(adapter.functions["locale_merge"] + *callOffset, *appendRva) ||
            !image->bytesEqual(*appendRva, *appendBytes)) {
            result.error = "append_layout_mismatch";
            return result;
        }
        adapter.appendRva = *appendRva;
        const auto assignRva = jsonU32(pack.at("vector_assign"), "rva");
        const auto assignBytes = parseExactBytes(pack.at("vector_assign").at("prologue").get<std::string>());
        if (!assignRva || !assignBytes || !image->bytesEqual(*assignRva, *assignBytes)) {
            result.error = "vector_assign_layout_mismatch";
            return result;
        }
        adapter.vectorAssignRva = *assignRva;
        if (!verifyCallers(*image, pack, "merge_callers", adapter.functions["locale_merge"]) ||
            !verifyCallers(*image, pack, "effective_callers", adapter.functions["effective_display"]) ||
            !verifyCallers(*image, pack, "root_callers", adapter.functions["json_root"])) {
            result.error = "call_relationship_mismatch";
            return result;
        }
        if (!verifyStringReferences(*image, pack, adapter.functions)) {
            result.error = "string_reference_mismatch";
            return result;
        }
        if (pack.value("allow_controlled_reconnect", true)) {
            result.error = "unapproved_reconnect_fallback";
            return result;
        }
        result.adapter = std::move(adapter);
        return result;
    } catch (const nlohmann::json::exception&) {
        result.error = "invalid_signature_pack";
        return result;
    }
}

bool verifyStringReferences(const PeImage& image, const nlohmann::json& pack,
    const std::map<std::string, std::uint32_t>& functions) {
    const auto it = pack.find("string_references");
    if (it == pack.end() || !it->is_array() || it->empty()) return false;
    for (const auto& reference : *it) {
        const auto function = reference.value("function", "");
        const auto offset = jsonU32(reference, "offset");
        const auto stringRva = jsonU32(reference, "string_rva");
        const auto target = functions.find(function);
        if (!offset || !stringRva || target == functions.end() ||
            !reference.contains("value") || !reference["value"].is_string()) return false;
        if (target->second > std::numeric_limits<std::uint32_t>::max() - *offset ||
            !image.pushedString(target->second + *offset, *stringRva,
                reference["value"].get<std::string>())) return false;
    }
    return true;
}

} // namespace

std::optional<std::string> sha256File(const std::filesystem::path& path) {
    const auto bytes = readFileBytes(path, 64 * 1024 * 1024);
    if (!bytes) return std::nullopt;
    std::array<std::uint8_t, 32> hash{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    auto status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (status < 0) return std::nullopt;
    status = BCryptHash(algorithm, nullptr, 0,
        const_cast<PUCHAR>(bytes->data()), static_cast<ULONG>(bytes->size()), hash.data(),
        static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) return std::nullopt;
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(64, '0');
    for (std::size_t i = 0; i < hash.size(); ++i) {
        result[i * 2] = digits[hash[i] >> 4U];
        result[i * 2 + 1] = digits[hash[i] & 15U];
    }
    return result;
}

AdapterResult verifyAgentAdapter(
    const std::filesystem::path& agentPath,
    const std::filesystem::path& signaturesDirectory) {
    AdapterResult result;
    const auto bytes = readFileBytes(agentPath, 64 * 1024 * 1024);
    const auto digest = sha256File(agentPath);
    if (!bytes || !digest) {
        result.error = "agent_file_unreadable";
        return result;
    }
    result.sha256 = *digest;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(signaturesDirectory, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec) || ec || it->path().extension() != L".json") continue;
        const auto text = readTextFile(it->path(), 1024 * 1024);
        if (!text) continue;
        try {
            const auto pack = nlohmann::json::parse(*text);
            if (!pack.is_object() || !pack.contains("sha256") || !pack["sha256"].is_string()) continue;
            if (!iequals(pack["sha256"].get<std::string>(), *digest)) continue;
            return validatePack(*bytes, pack, *digest);
        } catch (const nlohmann::json::exception&) {
            continue;
        }
    }
    result.error = "unsupported_agent_hash";
    return result;
}

} // namespace bnp
