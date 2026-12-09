#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vke {

struct LogEntry {
    std::string text;
    bool error = false;
};

// 引擎统一日志出口：同时输出到控制台并保留最近若干条供编辑器控制台显示。
void LogPrintf(bool error, const char* format, ...);

// 返回日志快照；version 变化时调用方再刷新缓存。
std::vector<LogEntry> CopyLogHistory(uint64_t& version);
uint64_t LogVersion();
void ClearLogHistory();

} // namespace vke

#define VKE_LOG(...) ::vke::LogPrintf(false, __VA_ARGS__)
#define VKE_ERROR(...) ::vke::LogPrintf(true, __VA_ARGS__)
