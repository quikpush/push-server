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
class FailureHolder final
{
public:
    FailureHolder() = default;

    FailureHolder(const FailureHolder&) = delete;
    FailureHolder& operator=(const FailureHolder&) = delete;

    void Fail(const std::string& message)
    {
        if (!m_Error.has_value())
        {
            m_Error = Error{ message };
        }
    }

    [[nodiscard]] const std::optional<Error>& FirstError() const { return m_Error; }

private:
    std::optional<Error> m_Error;
};

template <typename T>
bool ReadTomlInteger(const toml::table& table, const std::string& variable, const std::string& section, FailureHolder& holder)
{
    if (table.find(variable) == table.end())
    {
        return false;
    }

    const toml::value& entry = const_cast<toml::table&>(table)[variable];

    constexpr T minimum = std::numeric_limits<T>::min();
    constexpr T maximum = std::numeric_limits<T>::max();

    if (!entry.is_integer() || std::cmp_less(entry.as_integer(), minimum) || std::cmp_greater(entry.as_integer(), maximum))
    {
        holder.Fail(section + "." + variable + " must be an integer from " + std::to_string(minimum) + " to " + std::to_string(maximum));
        return false;
    }

    return true;
}

template <typename T>
bool ReadTomlValue(const toml::table& table, const std::string& variable, T& value, const std::string& section, FailureHolder& holder)
{
    if (table.find(variable) != table.end())
    {
        if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, std::filesystem::path>)
        {
            const toml::value* const entry = table.contains(variable) ? &table.at(variable) : nullptr;
            if (entry == nullptr)
            {
                return false;
            }

            if (!entry->is_string())
            {
                holder.Fail(section + "." + variable + " must be a string");
                return false;
            }

            value = const_cast<toml::table&>(table)[variable].as_string();
            return true;
        }
        else if constexpr (std::is_same_v<T, int>)
        {
            if (ReadTomlInteger<T>(table, variable, section, holder))
            {
                value = static_cast<int>(table[variable].as_integer());
                return true;
            }
            return false;
        }
        else if constexpr (std::is_same_v<T, uint32_t>)
        {
            if (ReadTomlInteger<T>(table, variable, section, holder))
            {
                const int64_t jsonValue = const_cast<toml::table&>(table)[variable].as_integer();
                value = static_cast<uint32_t>(jsonValue);
                return true;
            }
            return false;
        }
        else if constexpr (std::is_same_v<T, uint16_t>)
        {
            if (ReadTomlInteger<T>(table, variable, section, holder))
            {
                const int64_t jsonValue = const_cast<toml::table&>(table)[variable].as_integer();
                value = static_cast<uint16_t>(jsonValue);
                return true;
            }
            return false;
        }
        else if constexpr (std::is_same_v<T, size_t>)
        {
            if (ReadTomlInteger<T>(table, variable, section, holder)) // Not sure this is necessary
            {
                const int64_t jsonValue = const_cast<toml::table&>(table)[variable].as_integer();
                value = static_cast<size_t>(jsonValue);
                return true;
            }
            return false;
        }
        else if constexpr (std::is_same_v<T, int64_t>)
        {
            value = table[variable].as_integer();
            return true;
        }
        else if constexpr (std::is_same_v<T, bool>)
        {
            value = table[variable].as_boolean();
            return true;
        }
        else if constexpr (std::is_same_v<T, std::chrono::seconds>)
        {
            value = T(table[variable].as_integer());
            return true;
        }
        else if constexpr (std::is_same_v<T, std::vector<std::string>>)
        {
            std::vector<toml::value>& tomlArray = table[variable].as_array();
            value.reserve(tomlArray.size());
            for (toml::value& tomlValue : tomlArray)
            {
                value.emplace_back(std::move(tomlValue.as_string()));
            }
            return true;
        }
        else if constexpr (std::is_same_v<T, std::chrono::days>)
        {
            value = std::chrono::days(table[variable].as_integer());
            return true;
        }
        else
        {
            static_assert(!std::is_same_v<T, T>, "Unsupported type for TOML value.");
        }
    }

    return false;
}

bool IsProjectIdCharacter(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '-';
}

void ReadServerOptions(const toml::value& data, Options::ServerConfig& options, FailureHolder& holder)
{
    constexpr const char* Category = "server";
    if (data.contains(Category) && data.at(Category).is<toml::table>())
    {
        const toml::table& server = toml::find<toml::table>(data, Category);

        ReadTomlValue(server, "bind_address", options.BindAddress, Category, holder);
        ReadTomlValue(server, "port", options.Port, Category, holder);
        ReadTomlValue(server, "threads", options.Threads, Category, holder);
        ReadTomlValue(server, "max_pending_sends", options.MaxPendingSends, Category, holder);
        ReadTomlValue(server, "api_key", options.ApiKey, Category, holder);
    }

    if (options.ApiKey.size() < MIN_API_KEY_LENGTH)
    {
        holder.Fail("server.api_key must have at least " + std::to_string(MIN_API_KEY_LENGTH) + " characters");
    }
}

void ReadKratosOptions(const toml::value& data, Options::KratosConfig& options, FailureHolder& holder)
{
    constexpr const char* Category = "kratos";
    if (data.contains(Category) && data.at(Category).is<toml::table>())
    {
        const toml::table& kratos = toml::find<toml::table>(data, Category);

        ReadTomlValue(kratos, "admin_url", options.AdminUrl, Category, holder);
        ReadTomlValue(kratos, "public_url", options.PublicUrl, Category, holder);
        ReadTomlValue(kratos, "config", options.ConfigFile, Category, holder);
    }

    if (options.PublicUrl.empty())
    {
        holder.Fail("kratos.public_url must have a value");
    }

    const std::expected<Url, Error> url = ParseUrl(options.PublicUrl);
    if (!url.has_value())
    {
        holder.Fail("kratos.public_url " + url.error().Message);
    }
}

void ReadPushOptions(const toml::value& data, Options::PushConfig& options, FailureHolder& holder)
{
    constexpr const char* Category = "push";
    if (data.contains(Category) && data.at(Category).is<toml::table>())
    {
        const toml::table& push = toml::find<toml::table>(data, Category);

        ReadTomlValue(push, "project_id", options.ProjectId, Category, holder);
        ReadTomlValue(push, "client_email", options.ClientEmail, Category, holder);
        ReadTomlValue(push, "fcm_private_key", options.FcmPrivateKeyPath, Category, holder);
        ReadTomlValue(push, "device_expiry_days", options.DeviceExpiryDays, Category, holder);
    }

    // The project id becomes part of a URL path
    if (!std::ranges::all_of(options.ProjectId, &IsProjectIdCharacter))
    {
        holder.Fail("push.project_id may contain only lower-case letters, digits and hyphens");
    }

    if (options.DeviceExpiryDays < 1 || options.DeviceExpiryDays > MAX_DEVICE_EXPIRY_DAYS)
    {
        holder.Fail(fmt::format("{}.device_expiry_days must be an integer from {} to {}", Category, 1, std::to_string(MAX_DEVICE_EXPIRY_DAYS)));
    }
}

void ReadDatabaseOptions(const toml::value& data, Options::DatabaseConfig& options, [[maybe_unused]] FailureHolder& holder)
{
    constexpr const char* Category = "database";
    if (data.contains(Category) && data.at(Category).is<toml::table>())
    {
        const toml::table& server = toml::find<toml::table>(data, Category);

        ReadTomlValue(server, "host", options.Host, Category, holder);
        ReadTomlValue(server, "port", options.Port, Category, holder);
        ReadTomlValue(server, "username", options.Username, Category, holder);
        ReadTomlValue(server, "password", options.Password, Category, holder);
        ReadTomlValue(server, "name", options.Name, Category, holder);
        ReadTomlValue(server, "connections", options.Connections, Category, holder);
    }
}

void ReadLogOptions(const toml::value& data, Options::LogConfig& options, FailureHolder& holder)
{
    constexpr const char* Category = "logging";
    if (data.contains(Category) && data.at(Category).is<toml::table>())
    {
        const toml::table& logging = toml::find<toml::table>(data, Category);

        std::string levelName = "info";
        ReadTomlValue(logging, "level", levelName, Category, holder);

        const std::optional<LogLevel> level = ParseLogLevel(levelName);
        if (!level.has_value())
        {
            holder.Fail("logging.level must be trace, debug, info, warning, error or fatal");
            return;
        }

        options.Level = *level;
    }
}

} // namespace

std::expected<Options, Error> ParseOptions(const std::string& text)
{
    const toml::result<toml::value, std::vector<toml::error_info>> document = toml::try_parse_str(text);
    if (toml::try_parse_str(text).is_err())
    {
        // toml11's message quotes the source line, which may hold a password, so it is not passed on
        return std::unexpected(Error{ "the configuration is not valid TOML" });
    }

    const toml::value& data = document.as_ok();

    Options options;
    FailureHolder holder;
    ReadServerOptions(data, options.Server, holder);
    ReadKratosOptions(data, options.Kratos, holder);
    ReadPushOptions(data, options.Push, holder);
    ReadDatabaseOptions(data, options.Database, holder);
    ReadLogOptions(data, options.Log, holder);

    if (holder.FirstError().has_value())
    {
        return std::unexpected(*holder.FirstError());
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
