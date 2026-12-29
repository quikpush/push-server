// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/usagerepository.hpp>

#include <pushserver/data/commitawaiter.hpp>
#include <pushserver/data/iusagestore.hpp>
#include <pushserver/data/pushdevicerepository.hpp>
#include <pushserver/limits/planlimits.hpp>
#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <drogon/orm/DbClient.h>
#include <drogon/orm/Exception.h>
#include <drogon/orm/Result.h>
#include <drogon/orm/Row.h>
#include <drogon/utils/coroutine.h>
#include <fmt/format.h>
#include <stduuid/uuid.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

// The two counting statements each check the limits and count in one step, so simultaneous calls cannot exceed a limit.
// No row returned means refused. Do not restructure them without repeating the parallel tests.
constexpr const char* COUNT_CALL_SQL = R"sql(
WITH consumed AS (
  INSERT INTO usage_limits AS u (owner, minute_start, minute_calls, day_start, day_messages, month_start, month_calls, month_messages)
  VALUES ($1::uuid, date_trunc('minute', now(), 'UTC'), 1, date_trunc('day', now(), 'UTC'), 0, date_trunc('month', now(), 'UTC'), 1, 0)
  ON CONFLICT (owner) DO UPDATE SET
    minute_calls = CASE WHEN u.minute_start >= EXCLUDED.minute_start THEN u.minute_calls + 1 ELSE 1 END,
    minute_start = GREATEST(u.minute_start, EXCLUDED.minute_start),
    day_messages = CASE WHEN u.day_start >= EXCLUDED.day_start THEN u.day_messages ELSE 0 END,
    day_start = GREATEST(u.day_start, EXCLUDED.day_start),
    month_calls = CASE WHEN u.month_start >= EXCLUDED.month_start THEN u.month_calls + 1 ELSE 1 END,
    month_messages = CASE WHEN u.month_start >= EXCLUDED.month_start THEN u.month_messages ELSE 0 END,
    month_start = GREATEST(u.month_start, EXCLUDED.month_start)
  WHERE (u.minute_start < EXCLUDED.minute_start OR u.minute_calls < $4::bigint)
    AND ($5::bigint IS NULL OR u.month_start < EXCLUDED.month_start OR u.month_calls < $5::bigint)
  RETURNING owner, minute_calls,
    GREATEST(CEIL(EXTRACT(EPOCH FROM (u.minute_start + INTERVAL '1 minute' - now()))), 1)::bigint AS minute_ends_in
), recorded AS (
  INSERT INTO usage_records AS r (owner, granularity, bucket_start, credential, route, calls, messages)
  SELECT c.owner, g, date_trunc(g, now(), 'UTC'), $2::text, $3::text, 1, 0
  FROM consumed c CROSS JOIN unnest(ARRAY['hour', 'day', 'month']) AS g
  ON CONFLICT (owner, granularity, bucket_start, credential, route) DO UPDATE SET calls = r.calls + 1
)
SELECT minute_calls, minute_ends_in FROM consumed
)sql";

constexpr const char* COUNT_MESSAGE_SQL = R"sql(
WITH consumed AS (
  UPDATE usage_limits AS u SET
    day_messages = CASE WHEN u.day_start >= date_trunc('day', now(), 'UTC') THEN u.day_messages + 1 ELSE 1 END,
    day_start = GREATEST(u.day_start, date_trunc('day', now(), 'UTC')),
    month_messages = CASE WHEN u.month_start >= date_trunc('month', now(), 'UTC') THEN u.month_messages + 1 ELSE 1 END,
    month_calls = CASE WHEN u.month_start >= date_trunc('month', now(), 'UTC') THEN u.month_calls ELSE 0 END,
    month_start = GREATEST(u.month_start, date_trunc('month', now(), 'UTC'))
  WHERE u.owner = $1::uuid
    AND ($4::bigint IS NULL OR u.day_start < date_trunc('day', now(), 'UTC') OR u.day_messages < $4::bigint)
    AND (u.month_start < date_trunc('month', now(), 'UTC') OR u.month_messages < $5::bigint)
  RETURNING owner, month_messages
), recorded AS (
  INSERT INTO usage_records AS r (owner, granularity, bucket_start, credential, route, calls, messages)
  SELECT c.owner, g, date_trunc(g, now(), 'UTC'), $2::text, $3::text, 0, 1
  FROM consumed c CROSS JOIN unnest(ARRAY['hour', 'day', 'month']) AS g
  ON CONFLICT (owner, granularity, bucket_start, credential, route) DO UPDATE SET messages = r.messages + 1
)
SELECT month_messages FROM consumed
)sql";

// Read after a refusal and for the usage report. A window that has ended counts 0 and stands for the current one. Days
// and months are added in UTC, because Postgres would otherwise add them in the time zone of the connection.
constexpr const char* FIND_COUNTERS_SQL = R"sql(
SELECT
  CASE WHEN minute_start >= date_trunc('minute', now(), 'UTC') THEN minute_calls ELSE 0 END AS minute_calls,
  CASE WHEN day_start >= date_trunc('day', now(), 'UTC') THEN day_messages ELSE 0 END AS day_messages,
  CASE WHEN month_start >= date_trunc('month', now(), 'UTC') THEN month_calls ELSE 0 END AS month_calls,
  CASE WHEN month_start >= date_trunc('month', now(), 'UTC') THEN month_messages ELSE 0 END AS month_messages,
  GREATEST(CEIL(EXTRACT(EPOCH FROM (
    GREATEST(minute_start, date_trunc('minute', now(), 'UTC')) + INTERVAL '1 minute' - now()))), 1)::bigint AS minute_ends_in,
  GREATEST(CEIL(EXTRACT(EPOCH FROM (
    ((GREATEST(day_start, date_trunc('day', now(), 'UTC')) AT TIME ZONE 'UTC') + INTERVAL '1 day') AT TIME ZONE 'UTC' - now()))), 1)::bigint AS day_ends_in,
  GREATEST(CEIL(EXTRACT(EPOCH FROM (
    ((GREATEST(month_start, date_trunc('month', now(), 'UTC')) AT TIME ZONE 'UTC') + INTERVAL '1 month') AT TIME ZONE 'UTC' - now()))), 1)::bigint AS month_ends_in
FROM usage_limits WHERE owner = $1::uuid
)sql";

// Makes cleanups of several server instances take turns, so that they cannot deadlock on the rows. Deleting a user's usage
// shares the lock: it may run beside another user's deletion, but not beside a cleanup, which reaches the same rows in
// another order.
constexpr const char* LOCK_CLEANUP_SQL = "SELECT pg_advisory_xact_lock(hashtextextended('usage cleanup', 0))";
constexpr const char* SHARE_CLEANUP_LOCK_SQL = "SELECT pg_advisory_xact_lock_shared(hashtextextended('usage cleanup', 0))";

// The start of the oldest bucket that is still kept. Reading and cleanup both use it, so they cannot disagree.
// Calculated in UTC for the same reason as in FIND_COUNTERS_SQL.
const char* OldestKeptSql(UsageGranularity granularity)
{
    switch (granularity)
    {
    case UsageGranularity::Day:
        return "(date_trunc('day', now() AT TIME ZONE 'UTC') - INTERVAL '33 days') AT TIME ZONE 'UTC'";
    case UsageGranularity::Month:
        return "(date_trunc('month', now() AT TIME ZONE 'UTC') - INTERVAL '12 months') AT TIME ZONE 'UTC'";
    case UsageGranularity::Hour:
        break;
    }

    return "(date_trunc('hour', now() AT TIME ZONE 'UTC') - INTERVAL '72 hours') AT TIME ZONE 'UTC'";
}

UsageRow ReadUsageRow(const drogon::orm::Row& row)
{
    const std::chrono::seconds sinceEpoch(row["start_seconds"].as<int64_t>());
    return UsageRow{ .Start = std::chrono::system_clock::time_point(sinceEpoch),
                     .Credential = row["credential"].as<std::string>(),
                     .Route = row["route"].as<std::string>(),
                     .Calls = row["calls"].as<int64_t>(),
                     .Messages = row["messages"].as<int64_t>() };
}

CallWindow MakeWindow(const PlanLimits& limits, int64_t minuteCalls, int64_t endsIn)
{
    // More calls than the limit are possible after a change to a smaller plan
    return CallWindow{ .Limit = limits.CallsPerMinute,
                       .Remaining = std::max<int64_t>(limits.CallsPerMinute - minuteCalls, 0),
                       .ResetsIn = std::chrono::seconds(endsIn) };
}

LimitReached Reached(UsageLimit limit, const drogon::orm::Row& counters, const char* endsInColumn)
{
    return LimitReached{ .Limit = limit, .RetryAfter = std::chrono::seconds(counters[endsInColumn].as<int64_t>()) };
}

CallCount RefusedCall(const PlanLimits& limits, bool enforcesMonthlyCalls, const drogon::orm::Row& counters)
{
    const int64_t minuteCalls = counters["minute_calls"].as<int64_t>();

    // The window may have ended since the refusal, so that no limit is reached any more; the caller can retry at once
    LimitReached refusal{ .Limit = UsageLimit::CallsPerMinute };
    if (minuteCalls >= limits.CallsPerMinute)
    {
        refusal = Reached(UsageLimit::CallsPerMinute, counters, "minute_ends_in");
    }
    // Checked last, because the month ends last: retrying at the end of the minute would be refused again
    if (enforcesMonthlyCalls && counters["month_calls"].as<int64_t>() >= limits.CallsPerMonth)
    {
        refusal = Reached(UsageLimit::CallsPerMonth, counters, "month_ends_in");
    }

    return CallCount{ .Window = MakeWindow(limits, minuteCalls, counters["minute_ends_in"].as<int64_t>()), .Refusal = refusal };
}

MessageCount RefusedMessage(const PlanLimits& limits, const drogon::orm::Row& counters)
{
    // As in RefusedCall(), for a window that ended since the refusal
    LimitReached refusal{ .Limit = limits.MessagesPerDay.has_value() ? UsageLimit::MessagesPerDay : UsageLimit::MessagesPerMonth };
    if (limits.MessagesPerDay.has_value() && counters["day_messages"].as<int64_t>() >= *limits.MessagesPerDay)
    {
        refusal = Reached(UsageLimit::MessagesPerDay, counters, "day_ends_in");
    }
    // The month ends last, as in RefusedCall()
    if (counters["month_messages"].as<int64_t>() >= limits.MessagesPerMonth)
    {
        refusal = Reached(UsageLimit::MessagesPerMonth, counters, "month_ends_in");
    }

    return MessageCount{ .Refusal = refusal };
}

} // namespace

UsageRepository::UsageRepository(const Options::DatabaseConfig& options, Logger& logger, size_t expiredBatchSize)
    : m_Client(drogon::orm::DbClient::newPgClient(BuildConnectionString(options), options.Connections))
    , m_Logger(logger)
    , m_ExpiredBatchSize(expiredBatchSize)
{
    m_Client->setTimeout(QUERY_TIMEOUT_SECONDS);
}

UsageRepository::~UsageRepository()
{
    // Leaves the last reference to the client to this thread; see ~PushDeviceRepository()
    m_Client->closeAll();
}

std::expected<void, Error> UsageRepository::CreateTable()
{
    // Free has no row, so the table only takes the paid plans
    const std::string createPlansSql =
        "CREATE TABLE IF NOT EXISTS user_plans ("
        "owner UUID PRIMARY KEY, "
        "plan TEXT NOT NULL CHECK (plan IN ('plus', 'pro')), "
        "paid_until TIMESTAMPTZ NOT NULL)";

    // One row per user: the current windows, used to enforce limits
    const std::string createLimitsSql =
        "CREATE TABLE IF NOT EXISTS usage_limits ("
        "owner UUID PRIMARY KEY, "
        "minute_start TIMESTAMPTZ NOT NULL, "
        "minute_calls BIGINT NOT NULL, "
        "day_start TIMESTAMPTZ NOT NULL, "
        "day_messages BIGINT NOT NULL, "
        "month_start TIMESTAMPTZ NOT NULL, "
        "month_calls BIGINT NOT NULL, "
        "month_messages BIGINT NOT NULL)";

    // The history that users see. credential is 'session' or the token hash, and route is a fixed template, never the
    // raw path.
    const std::string createRecordsSql =
        "CREATE TABLE IF NOT EXISTS usage_records ("
        "owner UUID NOT NULL, "
        "granularity TEXT NOT NULL CHECK (granularity IN ('hour', 'day', 'month')), "
        "bucket_start TIMESTAMPTZ NOT NULL, "
        "credential TEXT NOT NULL, "
        "route TEXT NOT NULL, "
        "calls BIGINT NOT NULL, "
        "messages BIGINT NOT NULL, "
        "PRIMARY KEY (owner, granularity, bucket_start, credential, route))";

    // For the removal of old records of every user
    const std::string createExpiryIndexSql = "CREATE INDEX IF NOT EXISTS usage_records_expiry ON usage_records (granularity, bucket_start)";

    try
    {
        static_cast<void>(m_Client->execSqlSync(createPlansSql));
        static_cast<void>(m_Client->execSqlSync(createLimitsSql));
        static_cast<void>(m_Client->execSqlSync(createRecordsSql));
        static_cast<void>(m_Client->execSqlSync(createExpiryIndexSql));
        return {};
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        return std::unexpected(Error{ fmt::format("could not create the usage tables: {}", e.base().what()) });
    }
}

drogon::Task<std::optional<Plan>> UsageRepository::FindPlan(uuids::uuid owner)
{
    const std::string identity = uuids::to_string(owner);
    // Postgres's clock decides, so every server instance agrees on when a plan ends
    const std::string selectSql = "SELECT plan FROM user_plans WHERE owner = $1::uuid AND paid_until > now()";

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(selectSql, identity);
        if (result.empty())
        {
            co_return Plan::Free;
        }

        const std::string name = result[0]["plan"].as<std::string>();
        const std::optional<Plan> plan = ParsePlan(name);
        if (!plan.has_value())
        {
            m_Logger.Error("[usage] {} has an unknown plan: {}", identity, name);
        }
        co_return plan;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[usage] Failed to read the plan of {}: {}", identity, e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<std::optional<CallCount>> UsageRepository::CountCall(uuids::uuid owner, std::string credential, std::string route, bool enforcesMonthlyCalls)
{
    const std::optional<Plan> plan = co_await FindPlan(owner);
    if (!plan.has_value())
    {
        co_return std::nullopt;
    }

    const std::string identity = uuids::to_string(owner);
    const PlanLimits& limits = LimitsOf(*plan);
    std::optional<std::string> monthlyLimit;
    if (enforcesMonthlyCalls)
    {
        monthlyLimit = std::to_string(limits.CallsPerMonth);
    }

    try
    {
        const drogon::orm::Result counted = co_await m_Client->execSqlCoro(COUNT_CALL_SQL, identity, credential, route, std::to_string(limits.CallsPerMinute), monthlyLimit);
        if (!counted.empty())
        {
            co_return CallCount{ .Window = MakeWindow(limits, counted[0]["minute_calls"].as<int64_t>(), counted[0]["minute_ends_in"].as<int64_t>()) };
        }

        const drogon::orm::Result counters = co_await m_Client->execSqlCoro(FIND_COUNTERS_SQL, identity);
        if (!counters.empty())
        {
            co_return RefusedCall(limits, enforcesMonthlyCalls, counters[0]);
        }
        m_Logger.Error("[usage] The counters of {} disappeared while a call was counted", identity);
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[usage] Failed to count a call of {}: {}", identity, e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<std::optional<MessageCount>> UsageRepository::CountMessage(uuids::uuid owner, std::string credential, std::string route)
{
    const std::optional<Plan> plan = co_await FindPlan(owner);
    if (!plan.has_value())
    {
        co_return std::nullopt;
    }

    const std::string identity = uuids::to_string(owner);
    const PlanLimits& limits = LimitsOf(*plan);
    std::optional<std::string> dailyCap;
    if (limits.MessagesPerDay.has_value())
    {
        dailyCap = std::to_string(*limits.MessagesPerDay);
    }

    try
    {
        const drogon::orm::Result counted = co_await m_Client->execSqlCoro(COUNT_MESSAGE_SQL, identity, credential, route, dailyCap, std::to_string(limits.MessagesPerMonth));
        if (!counted.empty())
        {
            co_return MessageCount{};
        }

        const drogon::orm::Result counters = co_await m_Client->execSqlCoro(FIND_COUNTERS_SQL, identity);
        if (!counters.empty())
        {
            co_return RefusedMessage(limits, counters[0]);
        }
        m_Logger.Error("[usage] A message of {} was counted before any call", identity);
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[usage] Failed to count a message of {}: {}", identity, e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<std::optional<UsageReport>> UsageRepository::FindUsage(uuids::uuid owner, UsageGranularity granularity)
{
    const std::optional<Plan> plan = co_await FindPlan(owner);
    if (!plan.has_value())
    {
        co_return std::nullopt;
    }

    const std::string identity = uuids::to_string(owner);
    // "C" keeps the order the same whatever the locale of the database is
    const std::string selectSql = fmt::format(
        "SELECT EXTRACT(EPOCH FROM bucket_start)::bigint AS start_seconds, credential, route, calls, messages "
        "FROM usage_records WHERE owner = $1::uuid AND granularity = $2 AND bucket_start >= {} "
        "ORDER BY bucket_start, credential COLLATE \"C\", route COLLATE \"C\"",
        OldestKeptSql(granularity));

    try
    {
        UsageReport report{ .UserPlan = *plan };

        const drogon::orm::Result counters = co_await m_Client->execSqlCoro(FIND_COUNTERS_SQL, identity);
        if (!counters.empty())
        {
            report.Current = CurrentUsage{ .CallsThisMonth = counters[0]["month_calls"].as<int64_t>(),
                                           .MessagesToday = counters[0]["day_messages"].as<int64_t>(),
                                           .MessagesThisMonth = counters[0]["month_messages"].as<int64_t>() };
        }

        const drogon::orm::Result records = co_await m_Client->execSqlCoro(selectSql, identity, std::string(GranularityName(granularity)));
        report.History.reserve(records.size());
        for (const drogon::orm::Row& row : records)
        {
            report.History.push_back(ReadUsageRow(row));
        }
        co_return report;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[usage] Failed to read the usage of {}: {}", identity, e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<bool> UsageRepository::DeleteUsage(uuids::uuid owner)
{
    const std::string identity = uuids::to_string(owner);
    // The counters are locked before the history, as the counting statements do, so that a simultaneous count cannot
    // deadlock with this
    const std::string deleteLimitsSql = "DELETE FROM usage_limits WHERE owner = $1::uuid";
    const std::string deleteRecordsSql = "DELETE FROM usage_records WHERE owner = $1::uuid";
    const std::string deletePlanSql = "DELETE FROM user_plans WHERE owner = $1::uuid";

    try
    {
        std::shared_ptr<drogon::orm::Transaction> transaction = co_await m_Client->newTransactionCoro();
        transaction->setTimeout(QUERY_TIMEOUT_SECONDS);
        static_cast<void>(co_await transaction->execSqlCoro(SHARE_CLEANUP_LOCK_SQL));
        static_cast<void>(co_await transaction->execSqlCoro(deleteLimitsSql, identity));
        static_cast<void>(co_await transaction->execSqlCoro(deleteRecordsSql, identity));
        static_cast<void>(co_await transaction->execSqlCoro(deletePlanSql, identity));

        const bool isCommitted = co_await CommitAwaiter(std::move(transaction));
        if (isCommitted)
        {
            co_return true;
        }
        m_Logger.Error("[usage] Failed to commit the deletion of the usage of {}", identity);
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[usage] Failed to delete the usage of {}: {}", identity, e.base().what());
    }

    co_return false;
}

drogon::Task<std::optional<ExpiredUsageBatch>> UsageRepository::DeleteExpiredUsage()
{
    // One search per granularity, so that each is a range of the usage_records_expiry index, and ordered like it so that
    // Postgres reads the index rather than the whole table. The rows of expired buckets are never updated, so their
    // ctid holds until they are deleted.
    const auto findExpired = [](UsageGranularity granularity) {
        return fmt::format("(SELECT ctid FROM usage_records WHERE granularity = '{}' AND bucket_start < {} ORDER BY bucket_start LIMIT $1::bigint)",
                           GranularityName(granularity), OldestKeptSql(granularity));
    };
    const std::string deleteSql = fmt::format("DELETE FROM usage_records WHERE ctid = ANY(ARRAY({} UNION ALL {} UNION ALL {} LIMIT $1::bigint))",
                                              findExpired(UsageGranularity::Hour), findExpired(UsageGranularity::Day), findExpired(UsageGranularity::Month));

    try
    {
        std::shared_ptr<drogon::orm::Transaction> transaction = co_await m_Client->newTransactionCoro();
        transaction->setTimeout(QUERY_TIMEOUT_SECONDS);
        static_cast<void>(co_await transaction->execSqlCoro(LOCK_CLEANUP_SQL));
        const drogon::orm::Result deletion = co_await transaction->execSqlCoro(deleteSql, std::to_string(m_ExpiredBatchSize));
        const size_t deleted = deletion.affectedRows();

        const bool isCommitted = co_await CommitAwaiter(std::move(transaction));
        if (isCommitted)
        {
            co_return ExpiredUsageBatch{ .Deleted = deleted, .MayHaveMore = deleted >= m_ExpiredBatchSize };
        }
        m_Logger.Error("[usage] Failed to commit the removal of old records");
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[usage] Failed to remove old records: {}", e.base().what());
    }

    co_return std::nullopt;
}

} // namespace QuikPush
