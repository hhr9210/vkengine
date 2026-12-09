#include "core/Log.h"

#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>

namespace vke {
namespace {

constexpr size_t kMaxEntries = 1000;

std::mutex g_logMutex;
std::deque<LogEntry> g_entries;
uint64_t g_version = 1;

} // namespace

void LogPrintf(bool error, const char* format, ...) {
    char stackBuffer[1024];

    va_list args;
    va_start(args, format);
    va_list argsCopy;
    va_copy(argsCopy, args);
    const int length = std::vsnprintf(stackBuffer, sizeof(stackBuffer), format, args);
    va_end(args);
    if (length < 0) {
        va_end(argsCopy);
        return;
    }

    std::string message;
    if (static_cast<size_t>(length) < sizeof(stackBuffer)) {
        message.assign(stackBuffer, static_cast<size_t>(length));
    } else {
        message.resize(static_cast<size_t>(length) + 1);
        std::vsnprintf(message.data(), message.size(), format, argsCopy);
        message.resize(static_cast<size_t>(length));
    }
    va_end(argsCopy);

    std::printf("[vkengine]%s %s\n", error ? "[error]" : "", message.c_str());

    std::lock_guard<std::mutex> lock(g_logMutex);
    g_entries.push_back(LogEntry{std::move(message), error});
    if (g_entries.size() > kMaxEntries) {
        g_entries.pop_front();
    }
    ++g_version;
}

std::vector<LogEntry> CopyLogHistory(uint64_t& version) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    version = g_version;
    return std::vector<LogEntry>(g_entries.begin(), g_entries.end());
}

uint64_t LogVersion() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    return g_version;
}

void ClearLogHistory() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_entries.clear();
    ++g_version;
}

} // namespace vke
