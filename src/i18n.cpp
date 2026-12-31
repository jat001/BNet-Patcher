#include "i18n.hpp"

#include "i18n_strings.hpp"
#include "utility.hpp"

#include <Windows.h>

#include <atomic>
#include <vector>

namespace bnp {
namespace {

UiLanguage detectSystemLanguage() {
    const LANGID uiLang = GetUserDefaultUILanguage();
    return PRIMARYLANGID(uiLang) == LANG_CHINESE ? UiLanguage::ZhCN : UiLanguage::EnUS;
}

std::atomic<int> g_activeLanguage{static_cast<int>(detectSystemLanguage())};

std::wstring formatPattern(std::wstring_view pattern, const std::vector<std::wstring>& values) {
    std::wstring out;
    out.reserve(pattern.size() + 32);
    for (std::size_t i = 0; i < pattern.size();) {
        if (pattern[i] != L'{') {
            out.push_back(pattern[i++]);
            continue;
        }
        std::size_t j = i + 1;
        std::size_t index = 0;
        bool hasDigit = false;
        while (j < pattern.size() && pattern[j] >= L'0' && pattern[j] <= L'9') {
            hasDigit = true;
            index = index * 10 + static_cast<std::size_t>(pattern[j] - L'0');
            ++j;
        }
        if (hasDigit && j < pattern.size() && pattern[j] == L'}' && index < values.size()) {
            out.append(values[index]);
            i = j + 1;
        } else {
            out.push_back(pattern[i++]);
        }
    }
    return out;
}

} // namespace

std::string normalizeUiLanguagePreference(std::string_view preference) {
    if (iequals(preference, "zh-CN") || iequals(preference, "zh")) return "zh-CN";
    if (iequals(preference, "en-US") || iequals(preference, "en")) return "en-US";
    return "auto";
}

UiLanguage resolveUiLanguage(std::string_view preference) {
    const std::string normalized = normalizeUiLanguagePreference(preference);
    if (normalized == "zh-CN") return UiLanguage::ZhCN;
    if (normalized == "en-US") return UiLanguage::EnUS;

    wchar_t envBuffer[32]{};
    const DWORD envLen = GetEnvironmentVariableW(L"BNP_UI_LANGUAGE", envBuffer,
        static_cast<DWORD>(std::size(envBuffer)));
    if (envLen > 0 && envLen < std::size(envBuffer)) {
        const std::string envPref = normalizeUiLanguagePreference(narrow(std::wstring_view(envBuffer, envLen)));
        if (envPref == "zh-CN") return UiLanguage::ZhCN;
        if (envPref == "en-US") return UiLanguage::EnUS;
    }

    return detectSystemLanguage();
}

UiLanguage activeUiLanguage() {
    return static_cast<UiLanguage>(g_activeLanguage.load(std::memory_order_relaxed));
}

void setActiveUiLanguage(UiLanguage language) {
    g_activeLanguage.store(static_cast<int>(language), std::memory_order_relaxed);
}

std::wstring_view trView(StrId id) {
    const auto index = static_cast<std::size_t>(id);
    if (index >= i18n_strings::kCount) return L"";
    return activeUiLanguage() == UiLanguage::ZhCN ? i18n_strings::kZhCN[index].text : i18n_strings::kEnUS[index].text;
}

std::wstring tr(StrId id) {
    return std::wstring(trView(id));
}

std::wstring trFormat(StrId id, std::initializer_list<std::wstring> args) {
    return formatPattern(trView(id), std::vector<std::wstring>(args.begin(), args.end()));
}

std::string trUtf8(StrId id) {
    return narrow(trView(id));
}

std::string trFormatUtf8(StrId id, std::initializer_list<std::string> args) {
    std::vector<std::wstring> wideArgs;
    wideArgs.reserve(args.size());
    for (const auto& arg : args) wideArgs.push_back(widen(arg));
    return narrow(formatPattern(trView(id), wideArgs));
}

} // namespace bnp
