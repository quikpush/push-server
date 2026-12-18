// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/options.hpp>

#include <pushserver/net/url.hpp>

#include <toml.hpp>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>

namespace QuikPush
{

namespace
{

constexpr size_t MIN_API_KEY_LENGTH = 32;
constexpr uint16_t MAX_THREADS = 1024;
constexpr uint32_t MAX_PENDING_SENDS_LIMIT = 100000;
constexpr uint32_t MAX_DEVICE_EXPIRY_DAYS = 3650;
constexpr uint16_t MAX_DATABASE_CONNECTIONS = 100;

/**
 * @brief Reads typed values from a TOML document and keeps the first error.
 */
class OptionReader final
{
public:
    explicit OptionReader(toml::value root)
        : m_Root(std::move(root))
    {
    }

    /**
     * @brief Reads a string; a missing key leaves the value unchanged.
     */
    void ReadString(const std::string& section, const std::string& key, std::string& value)
    {
        const toml::value* const entry = Find(section, key);
        if (entry == nullptr)
        {
            return;
        }

        if (!entry->is_string())
        {
            Fail(section + "." + key + " must be a string");
            return;
        }

        value = entry->as_string();
    }

    /**
     * @brief Reads a string that must not end up empty.
     */
    void ReadRequiredString(const std::string& section, const std::string& key, std::string& value)
    {
        ReadString(section, key, value);
        if (value.empty())
        {
            Fail(section + "." + key + " is required");
        }
    }

    /**
     * @brief Reads an integer within [minimum, maximum]; a missing key leaves the value unchanged.
     */
    template <std::unsigned_integral T>
    void ReadInteger(const std::string& section, const std::string& key, T minimum, T maximum, T& value)
    {
        const toml::value* const entry = Find(section, key);
        if (entry == nullptr)
        {
            return;
        }

        if (!entry->is_integer() || std::cmp_less(entry->as_integer(), minimum) || std::cmp_greater(entry->as_integer(), maximum))
        {
            Fail(section + "." + key + " must be an integer from " + std::to_string(minimum) + " to " + std::to_string(maximum));
            return;
        }

        value = static_cast<T>(entry->as_integer());
    }

    void Fail(const std::string& message)
    {
        if (!m_Error.has_value())
        {
            m_Error = Error{ message };
        }
    }

    [[nodiscard]] const std::optional<Error>& FirstError() const { return m_Error; }

private:
    [[nodiscard]] const toml::value* Find(const std::string& section, const std::string& key)
    {
        if (!m_Root.contains(section))
        {
            return nullptr;
        }

        const toml::value& table = m_Root.at(section);
        if (!table.is_table())
        {
            Fail(section + " must be a table");
            return nullptr;
        }

        return table.contains(key) ? &table.at(key) : nullptr;
    }

    toml::value m_Root;
    std::optional<Error> m_Error;
};

bool IsProjectIdCharacter(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '-';
}

void ReadServerOptions(OptionReader& reader, Options::ServerConfig& options)
{
    reader.ReadRequiredString("server", "bind_address", options.BindAddress);
    reader.ReadInteger<uint16_t>("server", "port", 1, std::numeric_limits<uint16_t>::max(), options.Port);
    reader.ReadInteger<uint16_t>("server", "threads", 0, MAX_THREADS, options.Threads);
    reader.ReadInteger<uint32_t>("server", "max_pending_sends", 1, MAX_PENDING_SENDS_LIMIT, options.MaxPendingSends);

    reader.ReadRequiredString("server", "api_key", options.ApiKey);
    if (options.ApiKey.size() < MIN_API_KEY_LENGTH)
    {
        reader.Fail("server.api_key must have at least " + std::to_string(MIN_API_KEY_LENGTH) + " characters");
    }
}

void ReadAuthOptions(OptionReader& reader, Options::AuthConfig& options)
{
    reader.ReadRequiredString("auth", "url", options.Url);

    const std::expected<Url, Error> url = ParseUrl(options.Url);
    if (!url.has_value())
    {
        reader.Fail("auth.url " + url.error().Message);
    }
}

void ReadPushOptions(OptionReader& reader, Options::PushConfig& options)
{
    std::string fcmPrivateKeyPath;
    reader.ReadRequiredString("push", "project_id", options.ProjectId);
    reader.ReadRequiredString("push", "client_email", options.ClientEmail);
    reader.ReadRequiredString("push", "fcm_private_key", fcmPrivateKeyPath);
    reader.ReadInteger<uint32_t>("push", "device_expiry_days", 1, MAX_DEVICE_EXPIRY_DAYS, options.DeviceExpiryDays);
    options.FcmPrivateKeyPath = fcmPrivateKeyPath;

    // The project id becomes part of a URL path
    if (!std::ranges::all_of(options.ProjectId, &IsProjectIdCharacter))
    {
        reader.Fail("push.project_id may contain only lower-case letters, digits and hyphens");
    }
}

void ReadDatabaseOptions(OptionReader& reader, Options::DatabaseConfig& options)
{
    reader.ReadRequiredString("database", "host", options.Host);
    reader.ReadInteger<uint16_t>("database", "port", 1, std::numeric_limits<uint16_t>::max(), options.Port);
    reader.ReadRequiredString("database", "username", options.Username);
    reader.ReadString("database", "password", options.Password);
    reader.ReadRequiredString("database", "name", options.Name);
    reader.ReadInteger<uint16_t>("database", "connections", 1, MAX_DATABASE_CONNECTIONS, options.Connections);
}

void ReadLogOptions(OptionReader& reader, Options::LogConfig& options)
{
    std::string levelName = "info";
    reader.ReadString("logging", "level", levelName);

    const std::optional<LogLevel> level = ParseLogLevel(levelName);
    if (!level.has_value())
    {
        reader.Fail("logging.level must be trace, debug, info, warning, error or fatal");
        return;
    }

    options.Level = *level;
}

} // namespace

std::expected<Options, Error> ParseOptions(const std::string& text)
{
    const toml::result<toml::value, std::vector<toml::error_info>> document = toml::try_parse_str(text);
    if (document.is_err())
    {
        // toml11's message quotes the source line, which may hold a password, so it is not passed on
        return std::unexpected(Error{ "the configuration is not valid TOML" });
    }

    Options options;
    OptionReader reader(document.unwrap());
    ReadServerOptions(reader, options.Server);
    ReadAuthOptions(reader, options.Auth);
    ReadPushOptions(reader, options.Push);
    ReadDatabaseOptions(reader, options.Database);
    ReadLogOptions(reader, options.Log);

    if (reader.FirstError().has_value())
    {
        return std::unexpected(*reader.FirstError());
    }

    return options;
}

std::expected<Options, Error> LoadOptions(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return std::unexpected(Error{ "could not open " + path.string() });
    }

    const std::string text{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
    std::expected<Options, Error> options = ParseOptions(text);
    if (!options.has_value())
    {
        return std::unexpected(Error{ path.string() + ": " + options.error().Message });
    }

    return options;
}

} // namespace QuikPush
