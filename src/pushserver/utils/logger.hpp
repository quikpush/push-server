// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <fmt/core.h>
#include <fmt/format.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace QuikPush
{

/**
 * @brief How serious a log line is, in ascending order.
 */
enum class LogLevel : uint8_t
{
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warning = 3,
    Error = 4,
    Fatal = 5
};

/**
 * @brief Parses a level name from the configuration file.
 * @param name One of trace, debug, info, warning, error and fatal, in lower case.
 */
[[nodiscard]] std::optional<LogLevel> ParseLogLevel(std::string_view name);

/**
 * @brief Writes log lines to the console: warnings and above to stderr, the rest to stdout. Thread-safe.
 *
 * Callers never pass it a session token, an API key, a device token (see HashDeviceToken) or message data.
 */
class Logger final
{
public:
    explicit Logger(LogLevel level) noexcept;

    void SetLevel(LogLevel level);

    void Log(LogLevel level, std::string_view message);
    void Log(LogLevel level, std::string_view category, std::string_view message);

    template <typename... Args>
    void Trace(fmt::format_string<Args...> fmt, Args&&... args)
    {
#ifdef _DEBUG
        Log(LogLevel::Trace, fmt::format(fmt, std::forward<Args>(args)...));
#endif // _DEBUG
    }

    template <typename... Args>
    void Debug(fmt::format_string<Args...> fmt, Args&&... args)
    {
#ifdef _DEBUG
        Log(LogLevel::Debug, fmt::format(fmt, std::forward<Args>(args)...));
#endif // _DEBUG
    }

    template <typename... Args>
    void Info(fmt::format_string<Args...> fmt, Args&&... args)
    {
        Log(LogLevel::Info, fmt::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void Warn(fmt::format_string<Args...> fmt, Args&&... args)
    {
        Log(LogLevel::Warning, fmt::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void Error(fmt::format_string<Args...> fmt, Args&&... args)
    {
        Log(LogLevel::Error, fmt::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void Fatal(fmt::format_string<Args...> fmt, Args&&... args)
    {
        Log(LogLevel::Fatal, fmt::format(fmt, std::forward<Args>(args)...));
    }

    static std::string_view LevelToString(LogLevel level);
    static LogLevel StringToLevel(std::string_view str);

private:
    [[nodiscard]] bool IsEnabled(LogLevel level) const;

    std::string FormatMessage(LogLevel level, std::string_view category, std::string_view message) const;

    std::atomic<LogLevel> m_Level;
    std::mutex m_OutputLock; // keeps lines from different threads apart

    bool m_Timestamps = true;
};

} // namespace QuikPush
