#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace smartp {

enum class LogLevel : uint8_t {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4
};

const char* LogLevelToString(LogLevel level) noexcept;

struct LogEntry {
    uint64_t seq = 0;
    uint64_t timestampMs = 0;
    uint32_t threadId = 0;
    LogLevel level = LogLevel::Info;
    std::string category;
    std::string message;
};

struct LoggerConfig {
    std::wstring filePath;  // Empty => %LOCALAPPDATA%\SmartP\smartp.log
    bool enableFile = true;
    bool enableStderr = false;
    bool enableMemorySink = true;
    size_t ringCapacity = 1024;
    LogLevel minLevel = LogLevel::Info;
    size_t maxFileBytes = 4u * 1024u * 1024u;
};

class Logger {
public:
    Logger() = default;
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    static Logger& Global();

    bool Configure(const LoggerConfig& config);
    void Shutdown();

    void SetMinLevel(LogLevel level) noexcept;
    LogLevel GetMinLevel() const noexcept;

    void Log(LogLevel level, const char* category, const std::string& message);
    void LogFmt(LogLevel level, const char* category, const char* fmt, ...);

    void Flush();

    std::vector<LogEntry> SnapshotRing() const;
    void ClearRing();
    std::wstring ActiveFilePath() const;

private:
    bool OpenLogFileLocked();
    void RotateIfNeededLocked(size_t incomingBytes);
    static std::string FormatFileLine(const LogEntry& entry);

    mutable std::mutex mutex_;
    LoggerConfig config_{};
    bool configured_ = false;
    void* fileHandle_ = nullptr;  // Win32 HANDLE
    size_t currentFileBytes_ = 0;
    std::wstring activeFilePath_;

    std::vector<LogEntry> ring_;
    size_t ringHead_ = 0;
    size_t ringCount_ = 0;
    uint64_t nextSeq_ = 1;
    std::atomic<uint8_t> minLevel_{static_cast<uint8_t>(LogLevel::Info)};
};

// Decision log formatting helpers.
struct DecisionLogFields {
    int round = 0;
    const char* mode = "WinRate";
    int slotId = 0;
    int personalityId = 0;
    const char* action = "Native";
    int skillId = 0;
    int targetSlotId = -1;
    double pWin = -1.0;
    const char* ruleId = nullptr;
    const char* reason = nullptr;
};

std::string FormatDecisionLine(const DecisionLogFields& fields);

std::string FormatTurnSummaryLine(int round,
                                  const char* mode,
                                  size_t totalSlots,
                                  size_t overriddenSlots,
                                  size_t ruleHits,
                                  size_t nativeFallbacks,
                                  double elapsedMs);

// Convenience helpers targeting Logger::Global().
inline void LogDebug(const char* category, const std::string& message) {
    Logger::Global().Log(LogLevel::Debug, category, message);
}

inline void LogInfo(const char* category, const std::string& message) {
    Logger::Global().Log(LogLevel::Info, category, message);
}

inline void LogWarn(const char* category, const std::string& message) {
    Logger::Global().Log(LogLevel::Warn, category, message);
}

inline void LogError(const char* category, const std::string& message) {
    Logger::Global().Log(LogLevel::Error, category, message);
}

}  // namespace smartp
