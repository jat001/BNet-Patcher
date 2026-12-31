#pragma once

#include "controller.hpp"
#include "i18n.hpp"
#include "utility.hpp"

#include <string>
#include <string_view>

namespace bnp {

inline std::wstring agentStatusLabel(std::string_view status) {
    if (status == "not_running") return tr(StrId::AgentStatusNotRunning);
    if (status == "attaching") return tr(StrId::AgentStatusAttaching);
    if (status == "attached") return tr(StrId::AgentStatusAttached);
    if (status == "unsupported") return tr(StrId::AgentStatusUnsupported);
    if (status == "error") return tr(StrId::LabelError);
    if (status == "paused") return tr(StrId::AgentStatusPaused);
    if (status == "not_required") return tr(StrId::AgentStatusNotRequired);
    return tr(StrId::StatusUnknown);
}

inline std::wstring productStatusLabel(std::string_view status) {
    if (status == "skipped_global") return tr(StrId::ProductStatusSkippedGlobal);
    if (status == "read_only") return tr(StrId::ProductStatusReadOnly);
    if (status == "skipped_unknown") return tr(StrId::ProductStatusSkippedUnknown);
    if (status == "error") return tr(StrId::LabelError);
    if (status == "protected") return tr(StrId::ProductStatusProtected);
    if (status == "waiting") return tr(StrId::ProductStatusWaiting);
    if (status == "pending_agent") return tr(StrId::ProductStatusPendingAgent);
    if (status == "unprotected") return tr(StrId::ProductStatusUnprotected);
    if (status == "paused") return tr(StrId::ProductStatusPaused);
    return tr(StrId::StatusUnknown);
}

inline std::wstring overallStatusLabel(OverallStatus status) {
    switch (status) {
    case OverallStatus::Green: return tr(StrId::OverallLabelGreen);
    case OverallStatus::Yellow: return tr(StrId::OverallLabelYellow);
    case OverallStatus::Red: return tr(StrId::OverallLabelRed);
    case OverallStatus::Gray: return tr(StrId::OverallLabelGray);
    }
    return tr(StrId::StatusUnknown);
}

// Localized product name for UI columns. Official zhCN values match strings.zhCN; official en-US
// values match Battle.net catalog strings.default (enUS fallback). JSON keeps productDisplayName.
inline std::wstring productDisplayNameUi(ProductKind kind, std::string_view product) {
    switch (kind) {
    case ProductKind::Retail: return tr(StrId::NameRetail);               // WOW_NAME
    case ProductKind::Classic: return tr(StrId::NameClassic);             // WOW_CLASSIC_NAME
    case ProductKind::Era: return tr(StrId::NameEra);                     // WOW_HUB_PLAY_SELECTOR_DISPLAY_NAME_CLASSIC_ERA
    case ProductKind::Anniversary: return tr(StrId::NameAnniversary);     // WOW_CLASSIC_BC_ANNIVERSARY_NAME
    case ProductKind::Forever: return tr(StrId::NameForever);             // WOW_FOREVER_NAME
    case ProductKind::Titan: return tr(StrId::NameTitan);                 // WOW_CLASSIC_TITAN_DISPLAY_NAME
    case ProductKind::PTR: return tr(StrId::NamePTR);                     // WOW_PTR_VERSION_TYPE_NAME
    case ProductKind::Beta: return tr(StrId::NameBeta);                   // default#TYPES_BETA_NAME
    case ProductKind::Unknown: break;
    }
    return product.empty() ? tr(StrId::ProductNameUnknown) : widen(product);
}

// Localized kind label for UI columns. en-US uses strings.default (CATEGORIES_LIVE_NAME=LIVE,
// TYPES_WOW_CLASSIC=Classic, WOW_HUB_TAB_TITLE_FOREVER=Forever, PTR, Beta, CATEGORIES_UNKNOWN_NAME=UNKNOWN).
inline std::wstring productKindNameUi(ProductKind kind) {
    switch (kind) {
    case ProductKind::Retail: return tr(StrId::KindLive);
    case ProductKind::Classic:
    case ProductKind::Era:
    case ProductKind::Anniversary:
    case ProductKind::Titan: return tr(StrId::KindClassic);
    case ProductKind::Forever: return tr(StrId::KindForever);
    case ProductKind::PTR: return tr(StrId::KindPTR);
    case ProductKind::Beta: return tr(StrId::KindBeta);
    case ProductKind::Unknown: return tr(StrId::KindUnknown);
    }
    return tr(StrId::KindUnknown);
}

// Maps known snake_case error/diagnostic codes to concise localized text for UI; unknown codes pass through
// verbatim so new diagnostic details are never hidden. Logs and state.json keep the raw codes.
inline std::wstring localizedErrorDisplay(std::string_view raw) {
    struct ErrorMapping { std::string_view code; StrId id; };
    static constexpr ErrorMapping kMap[] = {
        {"unsupported_agent_hash", StrId::ErrUnsupportedAgentHash},
        {"invalid_agent_pe", StrId::ErrInvalidAgentPe},
        {"agent_file_unreadable", StrId::ErrAgentFileUnreadable},
        {"unsupported_signature_schema", StrId::ErrUnsupportedSignatureSchema},
        {"invalid_signature_pack", StrId::ErrInvalidSignaturePack},
        {"signature_not_unique", StrId::ErrSignatureNotUnique},
        {"invalid_locale_layout", StrId::ErrLayoutMismatch},
        {"append_layout_mismatch", StrId::ErrLayoutMismatch},
        {"vector_assign_layout_mismatch", StrId::ErrLayoutMismatch},
        {"call_relationship_mismatch", StrId::ErrLayoutMismatch},
        {"string_reference_mismatch", StrId::ErrStringReferenceMismatch},
        {"unapproved_reconnect_fallback", StrId::ErrUnapprovedReconnectFallback},
        {"missing_or_invalid_build_info", StrId::ErrMissingBuildInfo},
        {"product_identity_conflict", StrId::ErrIdentityConflict},
        {"region_not_confirmed", StrId::ErrRegionNotConfirmed},
        {"unknown_product", StrId::ErrUnknownProduct},
        {"official_locale_set_unavailable", StrId::ErrLocaleSetUnavailable},
        {"official_locale_set_mismatch", StrId::ErrLocaleSetMismatch},
        {"process_watcher_unavailable", StrId::ErrProcessWatcherUnavailable},
        {"process_query_failed", StrId::ErrProcessQueryFailed},
        {"process_enumeration_failed", StrId::ErrProcessEnumerationFailed},
        {"agent_process_access_denied", StrId::ErrAgentAccessDenied},
        {"product_hook_failed", StrId::ErrProductHookFailed},
        {"agent_session_detached", StrId::ErrAgentSessionDetached},
        {"agent_session_error", StrId::ErrAgentSessionError},
        {"native_plugin_error", StrId::ErrNativePluginError},
        {"native_plugin_stopped_unexpectedly", StrId::ErrNativePluginError},
        {"native_plugin_ready_timeout", StrId::ErrNativePluginReadyTimeout},
        {"native_plugin_ready_failed", StrId::ErrNativePluginReadyFailed},
        {"native_agent_open_failed", StrId::ErrNativeAgentOpenFailed},
        {"native_agent_not_x86", StrId::ErrNativeAgentNotX86},
        {"target_validation_failed", StrId::ErrTargetValidationFailed},
        {"invalid_source_vector", StrId::ErrProtectedSetInvalid},
        {"display_vector_invalid", StrId::ErrProtectedSetInvalid},
        {"supported_vector_invalid", StrId::ErrProtectedSetInvalid},
        {"supported_vector_empty", StrId::ErrSupportedVectorEmpty},
        {"empty_product_configuration", StrId::ErrEmptyProductConfiguration},
        {"unexpected_product_display_source", StrId::ErrUnexpectedProductDisplaySource},
        {"unexpected_titan_source", StrId::ErrUnexpectedProductDisplaySource},
        {"native_config_invalid", StrId::ErrNativeConfigInvalid},
        {"native_runtime_prologue_mismatch", StrId::ErrRuntimePrologueMismatch},
        {"native_detour_detach_failed", StrId::ErrHookDetachFailed},
        {"native_active_hook_drain_timeout", StrId::ErrHookDrainTimeout},
        {"native_session_unusable_after_detach_failure", StrId::ErrHookDetachFailed},
    };
    const std::string_view key = raw.substr(0, raw.find(':'));
    for (const auto& entry : kMap) {
        if (entry.code == key) return tr(entry.id);
    }
    return widen(raw);
}

} // namespace bnp
