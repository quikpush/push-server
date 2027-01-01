// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/pushdevicerepository.hpp>

#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <drogon/orm/DbClient.h>
#include <drogon/orm/Exception.h>
#include <drogon/orm/Result.h>
#include <drogon/orm/Row.h>
#include <drogon/utils/coroutine.h>
#include <fmt/format.h>
#include <stduuid/uuid.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush
{

namespace
{

// The server cancels a statement first, so a call that reports a failure has not changed the table behind our back
constexpr uint32_t STATEMENT_TIMEOUT_MILLISECONDS = 5000;
static_assert(STATEMENT_TIMEOUT_MILLISECONDS < QUERY_TIMEOUT_SECONDS * 1000);

// libpq reads a value in single quotes literally, except for backslash and the quote itself
std::string QuoteConnectionValue(std::string_view value)
{
    std::string quoted = "'";
    for (const char character : value)
    {
        if (character == '\\' || character == '\'')
        {
            quoted.push_back('\\');
        }
        quoted.push_back(character);
    }
    quoted.push_back('\'');
    return quoted;
}

// A row with only some of the columns set cannot be sent to, so it counts as having no subscription
std::optional<WebPushSubscription> ReadSubscription(const drogon::orm::Row& row)
{
    const drogon::orm::Field endpoint = row["web_push_endpoint"];
    const drogon::orm::Field p256dh = row["web_push_p256dh"];
    const drogon::orm::Field auth = row["web_push_auth"];
    if (endpoint.isNull() || p256dh.isNull() || auth.isNull())
    {
        return std::nullopt;
    }

    return WebPushSubscription{ .Endpoint = endpoint.as<std::string>(), .P256dh = p256dh.as<std::string>(), .Auth = auth.as<std::string>() };
}

} // namespace

std::string BuildConnectionString(const Options::DatabaseConfig& options)
{
    const std::string address = fmt::format("host={} port={}", QuoteConnectionValue(options.Host), options.Port);
    const std::string login = fmt::format("user={} password={} dbname={}", QuoteConnectionValue(options.Username), QuoteConnectionValue(options.Password), QuoteConnectionValue(options.Name));
    return fmt::format("{} {} connect_timeout=5 options='-c statement_timeout={} -c client_min_messages=warning'", address, login, STATEMENT_TIMEOUT_MILLISECONDS);
}

PushDeviceRepository::PushDeviceRepository(const Options::DatabaseConfig& options, Logger& logger)
    : m_Client(drogon::orm::DbClient::newPgClient(BuildConnectionString(options), options.Connections))
    , m_Logger(logger)
{
    m_Client->setTimeout(QUERY_TIMEOUT_SECONDS);
}

PushDeviceRepository::~PushDeviceRepository()
{
    // A finished call resumes its coroutine from inside the client's callback, so the client may still be in use on
    // its own thread here. If that thread dropped the last reference, the client would destroy the event loop it is
    // running on. closeAll() waits for every connection's loop, which leaves the last reference to this thread.
    m_Client->closeAll();
}

std::expected<void, Error> PushDeviceRepository::CreateTable()
{
    const std::string createSql =
        "CREATE TABLE IF NOT EXISTS push_devices ("
        "identity_id UUID NOT NULL, "
        "device_token TEXT NOT NULL, "
        "platform TEXT NOT NULL, "
        "last_seen TIMESTAMPTZ NOT NULL, "
        "device_name TEXT NOT NULL DEFAULT 'Unknown', "
        "PRIMARY KEY (identity_id, device_token))";

    // Added after the table, so a table from an older version has to get them too
    const std::string addColumnsSql =
        "ALTER TABLE push_devices "
        "ADD COLUMN IF NOT EXISTS web_push_endpoint TEXT, "
        "ADD COLUMN IF NOT EXISTS web_push_p256dh TEXT, "
        "ADD COLUMN IF NOT EXISTS web_push_auth TEXT";

    try
    {
        static_cast<void>(m_Client->execSqlSync(createSql));
        static_cast<void>(m_Client->execSqlSync(addColumnsSql));
        return {};
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        return std::unexpected(Error{ fmt::format("could not create or update the push_devices table: {}", e.base().what()) });
    }
}

drogon::Task<PushDeviceUpsertResult> PushDeviceRepository::UpsertDevice(std::string_view deviceName, uuids::uuid userId, PushDevice device)
{
    const std::string identity = uuids::to_string(userId);

    // last_seen goes over as microseconds since the epoch, so no time zone or text format is involved
    const std::string lastSeenMicros = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(device.LastSeen.time_since_epoch()).count());

    // Null when there is none, so registering again without a subscription clears the stored one
    std::optional<std::string> endpoint;
    std::optional<std::string> p256dh;
    std::optional<std::string> auth;
    if (device.Subscription.has_value())
    {
        endpoint = device.Subscription->Endpoint;
        p256dh = device.Subscription->P256dh;
        auth = device.Subscription->Auth;
    }

    // xmax is 0 only on a row this statement inserted, not on one it updated
    const std::string upsertSql =
        "INSERT INTO push_devices (device_name, identity_id, device_token, platform, last_seen, web_push_endpoint, web_push_p256dh, web_push_auth) "
        "VALUES ($1, $2::uuid, $3, $4, 'epoch'::timestamptz + $5::bigint * INTERVAL '1 microsecond', $6, $7, $8) "
        "ON CONFLICT (identity_id, device_token) DO UPDATE SET device_name = EXCLUDED.device_name, platform = EXCLUDED.platform, last_seen = EXCLUDED.last_seen, "
        "web_push_endpoint = EXCLUDED.web_push_endpoint, web_push_p256dh = EXCLUDED.web_push_p256dh, web_push_auth = EXCLUDED.web_push_auth "
        "RETURNING (xmax = 0) AS inserted";

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(upsertSql, deviceName, identity, device.DeviceToken, device.Platform, lastSeenMicros, endpoint, p256dh, auth);
        if (!result.empty())
        {
            co_return result[0]["inserted"].as<bool>() ? PushDeviceUpsertResult::Inserted : PushDeviceUpsertResult::Updated;
        }
        m_Logger.Error("[push] Storing a device for {} returned no row", identity);
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[push] Failed to store a device for {}: {}", identity, e.base().what());
    }

    co_return PushDeviceUpsertResult::Failed;
}

drogon::Task<PushDeviceRemoveResult> PushDeviceRepository::RemoveDevice(uuids::uuid userId, std::string deviceToken)
{
    const std::string identity = uuids::to_string(userId);
    const std::string deleteSql = "DELETE FROM push_devices WHERE identity_id = $1::uuid AND device_token = $2";

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(deleteSql, identity, deviceToken);
        co_return result.affectedRows() > 0 ? PushDeviceRemoveResult::Removed : PushDeviceRemoveResult::NotFound;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[push] Failed to remove a device for {}: {}", identity, e.base().what());
    }

    co_return PushDeviceRemoveResult::Failed;
}

drogon::Task<std::optional<std::vector<PushDevice>>> PushDeviceRepository::FindDevices(uuids::uuid userId)
{
    const std::string identity = uuids::to_string(userId);
    const std::string selectSql =
        "SELECT device_name, device_token, platform, (EXTRACT(EPOCH FROM last_seen) * 1000000)::bigint AS last_seen_micros, "
        "web_push_endpoint, web_push_p256dh, web_push_auth "
        "FROM push_devices WHERE identity_id = $1::uuid ORDER BY device_token";

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(selectSql, identity);

        std::vector<PushDevice> devices;
        devices.reserve(result.size());
        for (const drogon::orm::Row& row : result)
        {
            const std::chrono::microseconds lastSeen(row["last_seen_micros"].as<int64_t>());
            const std::chrono::system_clock::time_point lastSeenTime(std::chrono::duration_cast<std::chrono::system_clock::duration>(lastSeen));
            devices.push_back(PushDevice{ .DeviceName = row["device_name"].as<std::string>(), .DeviceToken = row["device_token"].as<std::string>(), .Platform = row["platform"].as<std::string>(), .LastSeen = lastSeenTime, .Subscription = ReadSubscription(row) });
        }
        co_return devices;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[push] Failed to read the devices of {}: {}", identity, e.base().what());
    }

    co_return std::nullopt;
}

} // namespace QuikPush
