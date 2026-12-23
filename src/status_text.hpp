#pragma once

#include "controller.hpp"
#include "utility.hpp"

#include <map>
#include <string>
#include <string_view>

namespace bnp {

inline std::wstring agentStatusLabel(std::string_view status) {
    static const std::map<std::string_view, std::wstring> labels{
        {"not_running", L"未运行"}, {"attaching", L"正在接管"}, {"attached", L"已接管"},
        {"unsupported", L"不受支持"}, {"error", L"错误"}, {"paused", L"已暂停"},
        {"not_required", L"无需处理"},
    };
    const auto it = labels.find(status);
    return it == labels.end() ? L"未知" : it->second;
}

inline std::wstring productStatusLabel(std::string_view status) {
    static const std::map<std::string_view, std::wstring> labels{
        {"skipped_global", L"全球版，跳过"}, {"read_only", L"PTR/Beta，只读"},
        {"skipped_unknown", L"身份未确认，跳过"}, {"error", L"错误"},
        {"protected", L"已保护"}, {"waiting", L"已接管，等待产品状态读取"},
        {"pending_agent", L"等待 Agent"}, {"unprotected", L"未保护"},
        {"paused", L"保护已暂停"},
    };
    const auto it = labels.find(status);
    return it == labels.end() ? L"未知" : it->second;
}

inline std::wstring overallStatusLabel(OverallStatus status) {
    switch (status) {
    case OverallStatus::Green: return L"正常";
    case OverallStatus::Yellow: return L"等待或警告";
    case OverallStatus::Red: return L"未保护或错误";
    case OverallStatus::Gray: return L"保护已暂停";
    }
    return L"未知";
}

} // namespace bnp
