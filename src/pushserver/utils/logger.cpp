// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/utils/logger.hpp>

#include <chrono>
#include <iostream>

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
    if (!IsEnabled(level))
    {
        return;
    }

    const std::chrono::sys_time<std::chrono::milliseconds> now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    const std::string line = std::format("{:%F %T}Z [{}] {}\n", now, LevelName(level), message);

    const std::scoped_lock lock(m_OutputLock);
    std::ostream& output = level >= LogLevel::Warning ? std::cerr : std::cout;
    output << line << std::flush;
}

bool Logger::IsEnabled(LogLevel level) const
{
    return level >= m_Level.load();
}

} // namespace QuikPush
