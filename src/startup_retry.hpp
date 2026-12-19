// 启动失败自动重试的共享策略（纯函数，便于单测）。
#pragma once
#include <algorithm>
#include <cctype>
#include <string>

namespace hub {

struct StartupRetryPolicy {
    int max_attempts = 3;     // 总尝试次数（首次 + 最多 2 次自动重试）
    int base_delay_ms = 1000; // 第 1 次失败后等待
    int max_delay_ms = 4000;  // 退避上限
};

// failed_attempt 为 1-based（第几次尝试失败后要等待多久）
inline int startup_retry_delay_ms(int failed_attempt, const StartupRetryPolicy& p = {}) {
    if (failed_attempt < 1) failed_attempt = 1;
    int delay = (std::max)(1, p.base_delay_ms);
    for (int i = 1; i < failed_attempt && delay < p.max_delay_ms; ++i)
        delay = (std::min)(delay * 2, p.max_delay_ms);
    return (std::min)(delay, p.max_delay_ms);
}

// 明确的配置/身份/权限类错误重试也不会好，直接返回；其余（崩溃、ADB 离线、
// 超时等）视为瞬态，交给重试机制处理。
inline bool startup_error_permanent(const std::string& err) {
    std::string s;
    s.reserve(err.size());
    for (unsigned char c : err) s += (char)std::tolower(c);
    static const char* keys[] = {
        "operation in progress", "identity changed", "identity mismatch",
        "belongs to another", "different process", "core restart cooldown",
        "invalid", "unsupported", "not installed", "no local core", "not found",
        "cannot query adb port", "adapter", "未找到", "未检测到", "未部署",
        "不存在", "正在进行", "正在执行其他操作", "无效", "不支持", "无法指定",
        "未安装", "身份"
    };
    for (const char* k : keys) if (s.find(k) != std::string::npos) return true;
    return false;
}

} // namespace hub
