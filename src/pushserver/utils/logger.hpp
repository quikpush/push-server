// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <atomic>
#include <cstdint>
#include <format>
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

    template <typename... Args>
    void Trace(std::format_string<Args...> format, Args&&... args)
    {
        LogFormatted(LogLevel::Trace, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void Debug(std::format_string<Args...> format, Args&&... args)
    {
        LogFormatted(LogLevel::Debug, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void Info(std::format_string<Args...> format, Args&&... args)
    {
        LogFormatted(LogLevel::Info, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void Warn(std::format_string<Args...> format, Args&&... args)
    {
        LogFormatted(LogLevel::Warning, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void Error(std::format_string<Args...> format, Args&&... args)
    {
        LogFormatted(LogLevel::Error, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void Fatal(std::format_string<Args...> format, Args&&... args)
    {
        LogFormatted(LogLevel::Fatal, format, std::forward<Args>(args)...);
    }

private:
    [[nodiscard]] bool IsEnabled(LogLevel level) const;

    template <typename... Args>
    void LogFormatted(LogLevel level, std::format_string<Args...> format, Args&&... args)
    {
        if (IsEnabled(level))
        {
            Log(level, std::format(format, std::forward<Args>(args)...));
        }
    }

    std::atomic<LogLevel> m_Level;
    std::mutex m_OutputLock; // keeps lines from different threads apart
};

} // namespace QuikPush
