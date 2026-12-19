// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/utils/logger.hpp>

#include <pushserver/utils/hash.hpp>

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace QuikPush
{

namespace
{

std::string_view LevelName(LogLevel level)
{
    switch (level)
    {
    case LogLevel::Trace:
        return "TRACE";
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Warning:
        return "WARN";
    case LogLevel::Error:
        return "ERROR";
    case LogLevel::Fatal:
        return "FATAL";
    }

    return "UNKNOWN";
}

} // namespace

std::optional<LogLevel> ParseLogLevel(std::string_view name)
{
    constexpr std::pair<std::string_view, LogLevel> levels[] = {
        { "trace", LogLevel::Trace },
        { "debug", LogLevel::Debug },
        { "info", LogLevel::Info },
        { "warning", LogLevel::Warning },
        { "error", LogLevel::Error },
        { "fatal", LogLevel::Fatal },
    };

    for (const auto& [levelName, level] : levels)
    {
        if (levelName == name)
        {
            return level;
        }
    }

    return std::nullopt;
}

Logger::Logger(LogLevel level) noexcept
    : m_Level(level)
{
}

void Logger::SetLevel(LogLevel level)
{
    m_Level = level;
}

void Logger::Log(LogLevel level, std::string_view message)
{
    Log(level, "", message);
}

void Logger::Log(LogLevel level, std::string_view category, std::string_view message)
{
    if (!IsEnabled(level))
    {
        return;
    }

    const std::string formatted = FormatMessage(level, category, message);

    const std::scoped_lock lock(m_OutputLock);
    std::ostream& output = level >= LogLevel::Warning ? std::cerr : std::cout;
    output << formatted << std::endl; // NOLINT(performance-avoid-endl)
}

bool Logger::IsEnabled(LogLevel level) const
{
    return level >= m_Level.load();
}

std::string Logger::FormatMessage(LogLevel level, std::string_view category, std::string_view message) const
{
    std::string result;

    if (m_Timestamps)
    {
        const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
        const std::time_t time = std::chrono::system_clock::to_time_t(now);
        const std::chrono::milliseconds ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;

        std::tm tm{};
#ifdef _WIN32
        const bool converted = localtime_s(&tm, &time) == 0;
#else
        const bool converted = localtime_r(&time, &tm) != nullptr;
#endif

        if (converted)
        {
            result = fmt::format("{:04d}-{:02d}-{:02d} {:02d}:{:02d}:{:02d}.{:03d} ",
                                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                                 tm.tm_hour, tm.tm_min, tm.tm_sec,
                                 static_cast<int>(ms.count()));
        }
    }

    result += '[';
    result += LevelToString(level);
    result += "] ";

    if (!category.empty())
    {
        result += '[';
        result += category;
        result += "] ";
    }

    result += message;

    return result;
}

std::string_view Logger::LevelToString(LogLevel level)
{
    switch (level)
    {
#ifdef _DEBUG
    case LogLevel::Trace:
        return "TRACE";
    case LogLevel::Debug:
        return "DEBUG";
#endif // _DEBUG
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Warning:
        return "WARN";
    case LogLevel::Error:
        return "ERROR";
    case LogLevel::Fatal:
        return "FATAL";
    default:
        return "UNKNOWN";
    }
}

LogLevel Logger::StringToLevel(std::string_view str)
{
    std::string lower(str);
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);

    switch (Fnv1a32(lower))
    {
#ifdef _DEBUG
    case Fnv1a32("trace"):
        return LogLevel::Trace;

    case Fnv1a32("debug"):
        return LogLevel::Debug;
#endif // _DEBUG

    case Fnv1a32("info"):
        return LogLevel::Info;

    case Fnv1a32("warn"):
    case Fnv1a32("warning"):
        return LogLevel::Warning;

    case Fnv1a32("error"):
        return LogLevel::Error;

    case Fnv1a32("fatal"):
        return LogLevel::Fatal;

    default:
        return LogLevel::Info;
    }

    return LogLevel::Info;
}

} // namespace QuikPush
