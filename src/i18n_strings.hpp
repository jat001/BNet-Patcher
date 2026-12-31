#pragma once

#include "i18n.hpp"

#include <array>
#include <string_view>

// Internal declarations for per-language string tables. Each supported UI language lives in its own
// .cpp file (one file per language) and defines one array in exact StrId order.
namespace bnp::i18n_strings {

inline constexpr std::size_t kCount = static_cast<std::size_t>(StrId::Count);

struct Entry {
    StrId id;
    std::wstring_view text;
};

constexpr bool validateEntries(const std::array<Entry, kCount>& entries) {
    for (std::size_t i = 0; i < kCount; ++i) {
        if (entries[i].id != static_cast<StrId>(i)) return false;
        if (i > 0 && entries[i].text.empty()) return false;
    }
    return true;
}

extern const std::array<Entry, kCount> kZhCN;
extern const std::array<Entry, kCount> kEnUS;

} // namespace bnp::i18n_strings
