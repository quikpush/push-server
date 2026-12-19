// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/kratos/kratosyamlconfig.hpp>

#include <yaml-cpp/yaml.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <sstream>
#include <string>

namespace
{

constexpr int64_t NANOSECONDS_PER_MICROSECOND = 1000;
constexpr int64_t NANOSECONDS_PER_MILLISECOND = 1000 * NANOSECONDS_PER_MICROSECOND;
constexpr int64_t NANOSECONDS_PER_SECOND = 1000 * NANOSECONDS_PER_MILLISECOND;
constexpr int64_t NANOSECONDS_PER_MINUTE = 60 * NANOSECONDS_PER_SECOND;
constexpr int64_t NANOSECONDS_PER_HOUR = 60 * NANOSECONDS_PER_MINUTE;

/** @brief Largest fraction scale kept while parsing; later digits are dropped, as in Go. */
constexpr int64_t MAX_FRACTION_SCALE = 1000000000000000000;

bool IsDigit(char c)
{
    return c >= '0' && c <= '9';
}

/**
 * @brief Maps a Go duration unit to its length in nanoseconds.
 * @param unit Unit text (ns, us, the two UTF-8 spellings of micro-s, ms, s, m, h).
 * @return Nanoseconds per unit, or 0 if the unit is unknown.
 */
int64_t UnitToNanoseconds(const std::string& unit)
{
    if (unit == "ns")
    {
        return 1;
    }

    // "us", U+00B5 MICRO SIGN + s, U+03BC GREEK SMALL LETTER MU + s
    if (unit == "us" || unit == "\xC2\xB5s" || unit == "\xCE\xBCs")
    {
        return NANOSECONDS_PER_MICROSECOND;
    }

    if (unit == "ms")
    {
        return NANOSECONDS_PER_MILLISECOND;
    }

    if (unit == "s")
    {
        return NANOSECONDS_PER_SECOND;
    }

    if (unit == "m")
    {
        return NANOSECONDS_PER_MINUTE;
    }

    if (unit == "h")
    {
        return NANOSECONDS_PER_HOUR;
    }

    return 0;
}

/**
 * @brief Parses a duration in Go time.ParseDuration syntax, e.g. "24h", "1h30m", "1.5s".
 *
 * Kratos reads its durations with this syntax. Negative durations are rejected because session
 * timings cannot be negative.
 *
 * @param text Duration text.
 * @param value Receives the parsed duration on success.
 * @return true if the whole text is a valid, non-negative duration that fits in 64-bit nanoseconds.
 */
bool ParseGoDuration(const std::string& text, std::chrono::nanoseconds& value)
{
    size_t pos = 0;
    if (pos < text.size() && text[pos] == '+')
    {
        ++pos;
    }

    if (text.substr(pos) == "0")
    {
        value = std::chrono::nanoseconds(0);
        return true;
    }

    if (pos >= text.size())
    {
        return false;
    }

    int64_t total = 0;
    while (pos < text.size())
    {
        int64_t whole = 0;
        const size_t wholeStart = pos;
        while (pos < text.size() && IsDigit(text[pos]))
        {
            const int64_t digit = text[pos] - '0';
            if (whole > (std::numeric_limits<int64_t>::max() - digit) / 10)
            {
                return false;
            }

            whole = whole * 10 + digit;
            ++pos;
        }

        const bool hasWhole = pos > wholeStart;

        int64_t fraction = 0;
        int64_t fractionScale = 1;
        bool hasFraction = false;
        if (pos < text.size() && text[pos] == '.')
        {
            ++pos;
            const size_t fractionStart = pos;
            while (pos < text.size() && IsDigit(text[pos]))
            {
                if (fractionScale < MAX_FRACTION_SCALE)
                {
                    fraction = fraction * 10 + (text[pos] - '0');
                    fractionScale *= 10;
                }

                ++pos;
            }

            hasFraction = pos > fractionStart;
        }

        if (!hasWhole && !hasFraction)
        {
            return false;
        }

        const size_t unitStart = pos;
        while (pos < text.size() && !IsDigit(text[pos]) && text[pos] != '.')
        {
            ++pos;
        }

        const int64_t unitNanoseconds = UnitToNanoseconds(text.substr(unitStart, pos - unitStart));
        if (unitNanoseconds == 0)
        {
            return false;
        }

        if (whole > std::numeric_limits<int64_t>::max() / unitNanoseconds)
        {
            return false;
        }

        int64_t part = whole * unitNanoseconds;
        if (fraction > 0)
        {
            const long double scaled = static_cast<long double>(fraction) * static_cast<long double>(unitNanoseconds) / static_cast<long double>(fractionScale);
            const int64_t fractionNanoseconds = static_cast<int64_t>(scaled);
            if (part > std::numeric_limits<int64_t>::max() - fractionNanoseconds)
            {
                return false;
            }

            part += fractionNanoseconds;
        }

        if (total > std::numeric_limits<int64_t>::max() - part)
        {
            return false;
        }

        total += part;
    }

    value = std::chrono::nanoseconds(total);
    return true;
}

/**
 * @brief Reads an optional duration scalar from a YAML mapping.
 * @param parent Mapping that may contain the key.
 * @param key Key to read.
 * @param present Set to true if the key exists and is not null.
 * @param value Receives the duration, truncated to seconds, when present.
 * @return false if the key exists but is not a valid duration scalar.
 */
bool ReadDuration(const YAML::Node& parent, const std::string& key, bool& present, std::chrono::seconds& value)
{
    present = false;

    const YAML::Node node = parent[key];
    if (!node.IsDefined() || node.IsNull())
    {
        return true;
    }

    if (!node.IsScalar())
    {
        return false;
    }

    std::chrono::nanoseconds parsed{ 0 };
    if (!ParseGoDuration(node.Scalar(), parsed))
    {
        return false;
    }

    value = std::chrono::duration_cast<std::chrono::seconds>(parsed);
    present = true;
    return true;
}

} // namespace

namespace QuikPush
{

bool KratosYamlConfig::LoadFromFile(const std::filesystem::path& path)
{
    const std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return false;
    }

    std::ostringstream contents;
    contents << file.rdbuf();
    if (file.bad())
    {
        return false;
    }

    return LoadFromString(contents.str());
}

bool KratosYamlConfig::LoadFromString(const std::string& yaml)
{
    YAML::Node root;
    try
    {
        root = YAML::Load(yaml);
    }
    catch (const YAML::Exception&)
    {
        return false;
    }

    std::chrono::seconds lifespan = DEFAULT_SESSION_LIFESPAN;
    std::chrono::seconds earliestPossibleExtend = DEFAULT_SESSION_LIFESPAN;
    bool hasEarliestPossibleExtend = false;

    if (!root.IsNull())
    {
        if (!root.IsMap())
        {
            return false;
        }

        const YAML::Node session = root["session"];
        if (session.IsDefined() && !session.IsNull())
        {
            if (!session.IsMap())
            {
                return false;
            }

            bool hasLifespan = false;
            if (!ReadDuration(session, "lifespan", hasLifespan, lifespan))
            {
                return false;
            }

            if (!ReadDuration(session, "earliest_possible_extend", hasEarliestPossibleExtend, earliestPossibleExtend))
            {
                return false;
            }
        }
    }

    // Kratos falls back to the effective session lifespan when earliest_possible_extend is unset.
    if (!hasEarliestPossibleExtend)
    {
        earliestPossibleExtend = lifespan;
    }

    m_SessionLifespan = lifespan;
    m_SessionEarliestPossibleExtend = earliestPossibleExtend;
    return true;
}

std::chrono::seconds KratosYamlConfig::GetSessionLifespan() const
{
    return m_SessionLifespan;
}

std::chrono::seconds KratosYamlConfig::GetSessionEarliestPossibleExtend() const
{
    return m_SessionEarliestPossibleExtend;
}

} // namespace QuikPush
