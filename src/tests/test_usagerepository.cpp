// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

// Runs against a real Postgres when QUIKPUSH_TEST_PG_HOST is set, and is skipped otherwise. Every test uses fresh
// user ids, so tests do not see each other's rows.

#include <pushserver/data/iusagestore.hpp>
#include <pushserver/data/pushdevicerepository.hpp>
#include <pushserver/data/usagerepository.hpp>
#include <pushserver/limits/planlimits.hpp>
#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <drogon/orm/DbClient.h>
#include <drogon/orm/Exception.h>
#include <drogon/orm/Result.h>
#include <drogon/orm/Row.h>
#include <drogon/utils/coroutine.h>
#include <fmt/format.h>
#include <stduuid/uuid.h>
#include <tests/support/testdatabase.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

constexpr const char* SESSION = "session";
constexpr const char* DEVICES = "GET /v1/devices";
constexpr const char* SEND = "POST /v1/messages";
constexpr const char* OLD_SEND = "POST /v1/users/{user-id}/messages"; // the name before ADR 0008, still in the history

/**
 * @brief The counters of a user's usage_limits row.
 */
struct Counters
{
    int64_t MinuteCalls = 0;
    int64_t DayMessages = 0;
    int64_t MonthCalls = 0;
    int64_t MonthMessages = 0;

    bool operator==(const Counters&) const = default;
};

/**
 * @brief A granularity with its Postgres unit and the number of buckets kept before the current one.
 */
struct Retention
{
    UsageGranularity Granularity = UsageGranularity::Hour;
    const char* Unit = "hour";
    int Kept = 0;
};

constexpr Retention HOURS{ .Granularity = UsageGranularity::Hour, .Unit = "hour", .Kept = 72 };
constexpr Retention DAYS{ .Granularity = UsageGranularity::Day, .Unit = "day", .Kept = 33 };
constexpr Retention MONTHS{ .Granularity = UsageGranularity::Month, .Unit = "month", .Kept = 12 };

int64_t Seconds(std::chrono::system_clock::time_point time)
{
    return std::chrono::duration_cast<std::chrono::seconds>(time.time_since_epoch()).count();
}

/**
 * @brief One "credential route calls messages" per row, without the start.
 */
std::vector<std::string> Lines(const std::vector<UsageRow>& rows)
{
    std::vector<std::string> lines;
    lines.reserve(rows.size());
    for (const UsageRow& row : rows)
    {
        lines.push_back(fmt::format("{} | {} | {} | {}", row.Credential, row.Route, row.Calls, row.Messages));
    }
    return lines;
}

/**
 * @brief A database of its own with its own time zone, dropped again on destruction.
 */
class TemporaryDatabase final
{
public:
    TemporaryDatabase(drogon::orm::DbClientPtr admin, const std::string& timeZone)
        : m_Admin(std::move(admin))
        , m_Name("quikpush_test_" + uuids::to_string(NewUserId()).substr(0, 8))
    {
        static_cast<void>(m_Admin->execSqlSync(fmt::format("CREATE DATABASE {}", m_Name)));
        static_cast<void>(m_Admin->execSqlSync(fmt::format("ALTER DATABASE {} SET timezone TO '{}'", m_Name, timeZone)));
    }

    ~TemporaryDatabase()
    {
        try
        {
            static_cast<void>(m_Admin->execSqlSync(fmt::format("DROP DATABASE {} WITH (FORCE)", m_Name)));
        }
        catch (const drogon::orm::DrogonDbException& e)
        {
            WARN("could not drop " << m_Name << ": " << e.base().what());
        }
    }

    TemporaryDatabase(const TemporaryDatabase&) = delete;
    TemporaryDatabase& operator=(const TemporaryDatabase&) = delete;
    TemporaryDatabase(TemporaryDatabase&&) = delete;
    TemporaryDatabase& operator=(TemporaryDatabase&&) = delete;

    [[nodiscard]] const std::string& Name() const { return m_Name; }

private:
    drogon::orm::DbClientPtr m_Admin;
    std::string m_Name;
};

/**
 * @brief Runs the cleanup batch by batch until nothing is left, as StorageCleanup does.
 */
[[nodiscard]] bool RemoveAllExpired(UsageRepository& repository)
{
    std::optional<ExpiredUsageBatch> batch;
    do
    {
        batch = drogon::sync_wait(repository.DeleteExpiredUsage());
    } while (batch.has_value() && batch->MayHaveMore);

    return batch.has_value();
}

class UsageRepositoryFixture
{
protected:
    UsageRepositoryFixture()
        : m_Options(RequireTestDatabase())
        , m_Logger(LogLevel::Fatal)
        , m_Repository(std::make_unique<UsageRepository>(m_Options, m_Logger))
    {
        const std::expected<void, Error> created = m_Repository->CreateTable();
        INFO((created.has_value() ? std::string() : created.error().Message));
        REQUIRE(created.has_value());
        m_Client = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    }

    /**
     * @brief Writes the user's row, with a paid_until that far from the database's now.
     */
    void WritePlan(const uuids::uuid& owner, const std::string& plan, std::chrono::seconds paidFor)
    {
        const std::string upsertSql =
            "INSERT INTO user_plans (owner, plan, paid_until) VALUES ($1::uuid, $2, now() + $3::bigint * INTERVAL '1 second') "
            "ON CONFLICT (owner) DO UPDATE SET plan = EXCLUDED.plan, paid_until = EXCLUDED.paid_until";
        static_cast<void>(m_Client->execSqlSync(upsertSql, uuids::to_string(owner), plan, std::to_string(paidFor.count())));
    }

    [[nodiscard]] std::optional<Plan> Find(const uuids::uuid& owner)
    {
        return drogon::sync_wait(m_Repository->FindPlan(owner));
    }

    /**
     * @brief Writes the user's counters into windows that have not started yet. The store keeps a later window start, so
     *        no window can end while the test runs.
     */
    void Seed(const uuids::uuid& owner, const Counters& counters)
    {
        const std::string upsertSql =
            "INSERT INTO usage_limits (owner, minute_start, minute_calls, day_start, day_messages, month_start, month_calls, month_messages) "
            "VALUES ($1::uuid, date_trunc('minute', now(), 'UTC') + INTERVAL '1 hour', $2::bigint, "
            "date_trunc('day', now(), 'UTC') + INTERVAL '48 hours', $3::bigint, "
            "(date_trunc('month', now() AT TIME ZONE 'UTC') + INTERVAL '2 months') AT TIME ZONE 'UTC', $4::bigint, $5::bigint) "
            "ON CONFLICT (owner) DO UPDATE SET minute_start = EXCLUDED.minute_start, minute_calls = EXCLUDED.minute_calls, "
            "day_start = EXCLUDED.day_start, day_messages = EXCLUDED.day_messages, month_start = EXCLUDED.month_start, "
            "month_calls = EXCLUDED.month_calls, month_messages = EXCLUDED.month_messages";
        static_cast<void>(m_Client->execSqlSync(upsertSql, uuids::to_string(owner), std::to_string(counters.MinuteCalls), std::to_string(counters.DayMessages), std::to_string(counters.MonthCalls), std::to_string(counters.MonthMessages)));
    }

    /**
     * @brief Writes the user's counters into the windows that are current now, unlike Seed(). A window can end while the
     *        test runs, so the caller must start over when the minute changed.
     */
    void SeedCurrent(const uuids::uuid& owner, const Counters& counters)
    {
        Seed(owner, counters);
        const std::string updateSql =
            "UPDATE usage_limits SET minute_start = date_trunc('minute', now(), 'UTC'), day_start = date_trunc('day', now(), 'UTC'), "
            "month_start = date_trunc('month', now(), 'UTC') WHERE owner = $1::uuid";
        REQUIRE(m_Client->execSqlSync(updateSql, uuids::to_string(owner)).affectedRows() == 1);
    }

    /**
     * @brief Moves a window of the user's row to the one before the current one, so that it has ended.
     * @param unit "minute", "day" or "month".
     */
    void EndWindow(const uuids::uuid& owner, const std::string& unit)
    {
        const std::string updateSql = fmt::format("UPDATE usage_limits SET {0}_start = (date_trunc('{0}', now() AT TIME ZONE 'UTC') - INTERVAL '1 {0}') AT TIME ZONE 'UTC' WHERE owner = $1::uuid", unit);
        REQUIRE(m_Client->execSqlSync(updateSql, uuids::to_string(owner)).affectedRows() == 1);
    }

    /**
     * @brief The seconds, rounded up, until the stored window ends.
     * @param unit "minute", "day" or "month".
     */
    [[nodiscard]] std::chrono::seconds UntilEnd(const uuids::uuid& owner, const std::string& unit)
    {
        const std::string selectSql = fmt::format("SELECT CEIL(EXTRACT(EPOCH FROM (((({0}_start AT TIME ZONE 'UTC') + INTERVAL '1 {0}') AT TIME ZONE 'UTC') - now())))::bigint AS ends_in FROM usage_limits WHERE owner = $1::uuid", unit);
        const drogon::orm::Result rows = m_Client->execSqlSync(selectSql, uuids::to_string(owner));
        REQUIRE(rows.size() == 1);
        return std::chrono::seconds(rows[0]["ends_in"].as<int64_t>());
    }

    [[nodiscard]] Counters ReadCounters(const uuids::uuid& owner)
    {
        const std::string selectSql = "SELECT minute_calls, day_messages, month_calls, month_messages FROM usage_limits WHERE owner = $1::uuid";
        const drogon::orm::Result rows = m_Client->execSqlSync(selectSql, uuids::to_string(owner));
        REQUIRE(rows.size() == 1);
        return Counters{ .MinuteCalls = rows[0]["minute_calls"].as<int64_t>(),
                         .DayMessages = rows[0]["day_messages"].as<int64_t>(),
                         .MonthCalls = rows[0]["month_calls"].as<int64_t>(),
                         .MonthMessages = rows[0]["month_messages"].as<int64_t>() };
    }

    /**
     * @brief The starts of the user's minute, day and month windows, in seconds.
     */
    [[nodiscard]] std::vector<int64_t> WindowStarts(const uuids::uuid& owner)
    {
        const std::string selectSql =
            "SELECT EXTRACT(EPOCH FROM minute_start)::bigint AS minute, EXTRACT(EPOCH FROM day_start)::bigint AS day, "
            "EXTRACT(EPOCH FROM month_start)::bigint AS month FROM usage_limits WHERE owner = $1::uuid";
        const drogon::orm::Result rows = m_Client->execSqlSync(selectSql, uuids::to_string(owner));
        REQUIRE(rows.size() == 1);
        return { rows[0]["minute"].as<int64_t>(), rows[0]["day"].as<int64_t>(), rows[0]["month"].as<int64_t>() };
    }

    /**
     * @brief Everything stored about the user's usage, to compare before and after.
     */
    [[nodiscard]] std::string Snapshot(const uuids::uuid& owner)
    {
        const std::string selectSql =
            "SELECT COALESCE((SELECT l::text FROM usage_limits l WHERE owner = $1::uuid), '') || "
            "COALESCE((SELECT string_agg(r::text, ';' ORDER BY r::text) FROM usage_records r WHERE owner = $1::uuid), '') AS stored";
        return m_Client->execSqlSync(selectSql, uuids::to_string(owner))[0]["stored"].as<std::string>();
    }

    /**
     * @brief The user's history added up over the buckets, one "granularity credential route calls messages" per line.
     *        Adding up keeps an hour boundary in the middle of a test from mattering.
     */
    [[nodiscard]] std::vector<std::string> History(const uuids::uuid& owner)
    {
        const std::string selectSql =
            "SELECT concat_ws(' | ', granularity, credential, route, sum(calls), sum(messages)) AS line FROM usage_records "
            "WHERE owner = $1::uuid GROUP BY granularity, credential, route ORDER BY granularity, credential, route";
        std::vector<std::string> lines;
        for (const drogon::orm::Row& row : m_Client->execSqlSync(selectSql, uuids::to_string(owner)))
        {
            lines.push_back(row["line"].as<std::string>());
        }
        return lines;
    }

    [[nodiscard]] CallCount Call(const uuids::uuid& owner, bool enforcesMonthlyCalls = true, const std::string& credential = SESSION, const std::string& route = SEND)
    {
        const std::optional<CallCount> count = drogon::sync_wait(m_Repository->CountCall(owner, credential, route, enforcesMonthlyCalls));
        REQUIRE(count.has_value());
        return *count;
    }

    [[nodiscard]] MessageCount Message(const uuids::uuid& owner, const std::string& credential = SESSION, const std::string& route = SEND)
    {
        const std::optional<MessageCount> count = drogon::sync_wait(m_Repository->CountMessage(owner, credential, route));
        REQUIRE(count.has_value());
        return *count;
    }

    /**
     * @brief Counts from many threads at once, against a limit with only a few places left.
     * @param isMessage Whether to call CountMessage() rather than CountCall().
     */
    void CheckParallel(bool isMessage, const Counters& seeded, const Counters& expected, UsageLimit limit)
    {
        constexpr size_t threadCount = 24;
        constexpr size_t freePlaces = 5;
        m_Options.Connections = 10;
        m_Repository = std::make_unique<UsageRepository>(m_Options, m_Logger);
        const uuids::uuid owner = NewUserId();
        Seed(owner, seeded);

        std::atomic<size_t> accepted = 0;
        std::atomic<size_t> refused = 0;
        {
            std::latch start(threadCount);
            std::vector<std::jthread> threads;
            threads.reserve(threadCount);
            for (size_t i = 0; i < threadCount; ++i)
            {
                threads.emplace_back([&] {
                    start.arrive_and_wait();
                    std::optional<LimitReached> refusal;
                    if (isMessage)
                    {
                        const std::optional<MessageCount> count = drogon::sync_wait(m_Repository->CountMessage(owner, SESSION, SEND));
                        if (!count.has_value())
                        {
                            return;
                        }
                        refusal = count->Refusal;
                    }
                    else
                    {
                        const std::optional<CallCount> count = drogon::sync_wait(m_Repository->CountCall(owner, SESSION, SEND, true));
                        if (!count.has_value())
                        {
                            return;
                        }
                        refusal = count->Refusal;
                    }
                    accepted += !refusal.has_value() ? 1 : 0;
                    refused += refusal.has_value() && refusal->Limit == limit ? 1 : 0;
                });
            }
        }

        CHECK(accepted == freePlaces);
        CHECK(refused == threadCount - freePlaces);
        CHECK(ReadCounters(owner) == expected);
        const std::string totals = isMessage ? " | 0 | 5" : " | 5 | 0";
        const std::string key = fmt::format(" | {} | {}{}", SESSION, SEND, totals);
        CHECK(History(owner) == std::vector<std::string>{ "day" + key, "hour" + key, "month" + key });
    }

    [[nodiscard]] UsageReport Usage(const uuids::uuid& owner, UsageGranularity granularity)
    {
        std::optional<UsageReport> report = drogon::sync_wait(m_Repository->FindUsage(owner, granularity));
        REQUIRE(report.has_value());
        // Never falls back after the REQUIRE, which the static analyzer cannot see
        return std::move(report).value_or(UsageReport{});
    }

    [[nodiscard]] bool Delete(const uuids::uuid& owner)
    {
        return drogon::sync_wait(m_Repository->DeleteUsage(owner));
    }

    [[nodiscard]] bool Cleanup()
    {
        return RemoveAllExpired(*m_Repository);
    }

    /**
     * @brief The start of the bucket that many before the current one, by the database's clock, in seconds.
     */
    [[nodiscard]] int64_t BucketStart(const std::string& unit, int bucketsAgo)
    {
        const std::string selectSql = fmt::format("SELECT EXTRACT(EPOCH FROM ((date_trunc('{0}', now() AT TIME ZONE 'UTC') - $1::integer * INTERVAL '1 {0}') AT TIME ZONE 'UTC'))::bigint AS start_seconds", unit);
        return m_Client->execSqlSync(selectSql, std::to_string(bucketsAgo))[0]["start_seconds"].as<int64_t>();
    }

    void InsertRecord(const uuids::uuid& owner, const std::string& unit, int64_t start, const std::string& credential = SESSION, const std::string& route = SEND, int64_t calls = 1, int64_t messages = 0)
    {
        const std::string insertSql =
            "INSERT INTO usage_records (owner, granularity, bucket_start, credential, route, calls, messages) "
            "VALUES ($1::uuid, $2, to_timestamp($3::bigint), $4, $5, $6::bigint, $7::bigint)";
        static_cast<void>(m_Client->execSqlSync(insertSql, uuids::to_string(owner), unit, std::to_string(start), credential, route, std::to_string(calls), std::to_string(messages)));
    }

    /**
     * @brief The starts of the user's stored records of one granularity, oldest first.
     */
    [[nodiscard]] std::vector<int64_t> StoredStarts(const uuids::uuid& owner, const std::string& unit)
    {
        const std::string selectSql = "SELECT EXTRACT(EPOCH FROM bucket_start)::bigint AS start_seconds FROM usage_records WHERE owner = $1::uuid AND granularity = $2 ORDER BY bucket_start";
        std::vector<int64_t> starts;
        for (const drogon::orm::Row& row : m_Client->execSqlSync(selectSql, uuids::to_string(owner), unit))
        {
            starts.push_back(row["start_seconds"].as<int64_t>());
        }
        return starts;
    }

    /**
     * @brief The number of rows of the user in the three tables of usage.
     */
    [[nodiscard]] std::vector<int64_t> RowCounts(const uuids::uuid& owner)
    {
        const std::string selectSql =
            "SELECT (SELECT count(*) FROM usage_limits WHERE owner = $1::uuid) AS limits, "
            "(SELECT count(*) FROM usage_records WHERE owner = $1::uuid) AS records, "
            "(SELECT count(*) FROM user_plans WHERE owner = $1::uuid) AS plans";
        const drogon::orm::Result rows = m_Client->execSqlSync(selectSql, uuids::to_string(owner));
        return { rows[0]["limits"].as<int64_t>(), rows[0]["records"].as<int64_t>(), rows[0]["plans"].as<int64_t>() };
    }

    /**
     * @brief Counts up to the limits in the windows that are current, then past them. Starts over if a new minute began
     *        in between, because days and months begin with one too.
     */
    void CheckLimitsInCurrentWindows()
    {
        uuids::uuid owner;
        int64_t minute = 0;
        std::vector<bool> refusals;
        std::optional<LimitReached> call;
        std::optional<LimitReached> message;
        std::chrono::seconds dayEndsBefore{};
        std::chrono::seconds dayEndsAfter{};
        CurrentUsage current;
        Counters counters;
        do
        {
            owner = NewUserId();
            minute = BucketStart("minute", 0);
            SeedCurrent(owner, Counters{ .MinuteCalls = 58, .DayMessages = 4'998, .MonthCalls = 100, .MonthMessages = 10'000 });

            refusals = { Call(owner).Refusal.has_value(), Call(owner).Refusal.has_value(), Message(owner).Refusal.has_value(), Message(owner).Refusal.has_value() };
            call = Call(owner).Refusal;
            dayEndsBefore = UntilEnd(owner, "day");
            message = Message(owner).Refusal;
            dayEndsAfter = UntilEnd(owner, "day");
            current = Usage(owner, UsageGranularity::Day).Current;
            counters = ReadCounters(owner);
        } while (BucketStart("minute", 0) != minute);

        CHECK(refusals == std::vector<bool>{ false, false, false, false });
        REQUIRE(call.has_value());
        CHECK(call->Limit == UsageLimit::CallsPerMinute);
        CHECK(call->RetryAfter >= std::chrono::seconds(1));
        CHECK(call->RetryAfter <= std::chrono::seconds(60));
        REQUIRE(message.has_value());
        CHECK(message->Limit == UsageLimit::MessagesPerDay);
        CHECK(message->RetryAfter <= dayEndsBefore);
        CHECK(message->RetryAfter >= dayEndsAfter);
        CHECK(counters == Counters{ .MinuteCalls = 60, .DayMessages = 5'000, .MonthCalls = 102, .MonthMessages = 10'002 });
        CHECK(current.CallsThisMonth == 102);
        CHECK(current.MessagesToday == 5'000);
        CHECK(current.MessagesThisMonth == 10'002);
    }

    /**
     * @brief Checks that a first count and a count after the windows ended store the starts of the current UTC windows.
     *        Starts over like CheckLimitsInCurrentWindows().
     */
    void CheckWindowStarts()
    {
        std::vector<int64_t> expected;
        std::vector<int64_t> afterFirstCall;
        std::vector<int64_t> afterLaterCall;
        std::vector<int64_t> afterMessage;
        do
        {
            const uuids::uuid owner = NewUserId();
            expected = { BucketStart("minute", 0), BucketStart("day", 0), BucketStart("month", 0) };
            CHECK_FALSE(Call(owner).Refusal.has_value());
            afterFirstCall = WindowStarts(owner);

            EndWindow(owner, "minute");
            EndWindow(owner, "day");
            EndWindow(owner, "month");
            CHECK_FALSE(Call(owner).Refusal.has_value());
            afterLaterCall = WindowStarts(owner);

            EndWindow(owner, "day");
            EndWindow(owner, "month");
            CHECK_FALSE(Message(owner).Refusal.has_value());
            afterMessage = WindowStarts(owner);
        } while (BucketStart("minute", 0) != expected[0]);

        CHECK(afterFirstCall == expected);
        CHECK(afterLaterCall == expected);
        CHECK(afterMessage == expected);
    }

    /**
     * @brief Waits until a statement is waiting for a lock of the transaction, for at most 3 seconds.
     * @param backend The pg_backend_pid() of the transaction.
     */
    [[nodiscard]] bool WaitUntilBlocking(const std::string& backend)
    {
        // Not through m_Client, whose only connection the transaction holds
        const drogon::orm::DbClientPtr observer = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
        const std::string blockedSql = "SELECT count(*) FROM pg_stat_activity WHERE $1::integer = ANY(pg_blocking_pids(pid))";
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool isBlocking = false;
        while (!isBlocking && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            isBlocking = observer->execSqlSync(blockedSql, backend)[0][0].as<int64_t>() > 0;
        }
        observer->closeAll();
        return isBlocking;
    }

    /**
     * @brief Puts records at the oldest bucket that is kept and at the one before it, then reads and cleans up. Starts
     *        over if a new bucket began in between, because that moves the boundary.
     */
    void CheckRetention(const Retention& retention)
    {
        uuids::uuid owner;
        int64_t current = 0;
        int64_t oldest = 0;
        int64_t expired = 0;
        std::vector<UsageRow> history;
        std::vector<int64_t> beforeCleanup;
        std::vector<int64_t> afterCleanup;
        do
        {
            owner = NewUserId();
            current = BucketStart(retention.Unit, 0);
            oldest = BucketStart(retention.Unit, retention.Kept);
            expired = BucketStart(retention.Unit, retention.Kept + 1);
            InsertRecord(owner, retention.Unit, expired);
            InsertRecord(owner, retention.Unit, oldest);
            InsertRecord(owner, retention.Unit, current);

            history = Usage(owner, retention.Granularity).History;
            beforeCleanup = StoredStarts(owner, retention.Unit);
            REQUIRE(Cleanup());
            afterCleanup = StoredStarts(owner, retention.Unit);
        } while (BucketStart(retention.Unit, 0) != current);

        INFO(retention.Unit);
        REQUIRE(history.size() == 2);
        CHECK(Seconds(history[0].Start) == oldest);
        CHECK(Seconds(history[1].Start) == current);
        // Another test process may clean up at any time, so only what must survive is certain before the cleanup
        CHECK(beforeCleanup.size() >= 2);
        CHECK(afterCleanup == std::vector<int64_t>{ oldest, current });
    }

    Options::DatabaseConfig m_Options;
    Logger m_Logger;
    std::unique_ptr<UsageRepository> m_Repository;
    drogon::orm::DbClientPtr m_Client;
};

/**
 * @brief Settings for a database at an address where nothing listens.
 */
Options::DatabaseConfig UnreachableDatabase()
{
    Options::DatabaseConfig options;
    options.Host = "127.0.0.1";
    options.Port = 1;
    options.Username = "nobody";
    options.Name = "nothing";
    options.Connections = 1;
    return options;
}

} // namespace

TEST_CASE("UsageRepository::CreateTable fails when nothing listens at the configured address", "[database]")
{
    Logger logger(LogLevel::Fatal);
    UsageRepository repository(UnreachableDatabase(), logger);

    CHECK_FALSE(repository.CreateTable().has_value());
}

TEST_CASE("FindPlan gives nothing when the database cannot be reached", "[database]")
{
    Logger logger(LogLevel::Fatal);
    UsageRepository repository(UnreachableDatabase(), logger);

    CHECK_FALSE(drogon::sync_wait(repository.FindPlan(NewUserId())).has_value());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "UsageRepository::CreateTable creates the tables and can run again", "[database]")
{
    WritePlan(NewUserId(), "plus", std::chrono::hours(1));

    REQUIRE(m_Repository->CreateTable().has_value());

    const std::string selectSql =
        "SELECT to_regclass('user_plans') IS NOT NULL AND to_regclass('usage_limits') IS NOT NULL "
        "AND to_regclass('usage_records') IS NOT NULL AND to_regclass('usage_records_expiry') IS NOT NULL AS is_complete";
    const drogon::orm::Result rows = m_Client->execSqlSync(selectSql);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["is_complete"].as<bool>());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A user without a plan row has Free", "[database]")
{
    CHECK(Find(NewUserId()) == Plan::Free);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A paid plan holds until paid_until", "[database]")
{
    const uuids::uuid plus = NewUserId();
    const uuids::uuid pro = NewUserId();
    WritePlan(plus, "plus", std::chrono::hours(1));
    WritePlan(pro, "pro", std::chrono::hours(1));

    CHECK(Find(plus) == Plan::Plus);
    CHECK(Find(pro) == Plan::Pro);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A plan whose paid_until has passed gives Free", "[database]")
{
    const uuids::uuid owner = NewUserId();
    WritePlan(owner, "pro", -std::chrono::seconds(1));

    CHECK(Find(owner) == Plan::Free);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A changed plan row takes effect on the next call", "[database]")
{
    const uuids::uuid owner = NewUserId();
    CHECK(Find(owner) == Plan::Free);

    WritePlan(owner, "plus", std::chrono::hours(1));
    CHECK(Find(owner) == Plan::Plus);

    WritePlan(owner, "pro", std::chrono::hours(1));
    CHECK(Find(owner) == Plan::Pro);

    WritePlan(owner, "pro", -std::chrono::seconds(1));
    CHECK(Find(owner) == Plan::Free);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "One user's plan does not affect another", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const uuids::uuid bob = NewUserId();
    WritePlan(alice, "pro", std::chrono::hours(1));

    CHECK(Find(bob) == Plan::Free);

    WritePlan(bob, "plus", std::chrono::hours(1));
    CHECK(Find(alice) == Plan::Pro);
    CHECK(Find(bob) == Plan::Plus);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "The user_plans table takes only the paid plans", "[database]")
{
    for (const std::string& plan : { std::string("free"), std::string("gold"), std::string("Plus"), std::string() })
    {
        INFO(plan);
        CHECK_THROWS_AS(WritePlan(NewUserId(), plan, std::chrono::hours(1)), drogon::orm::DrogonDbException);
    }
}

TEST_CASE_METHOD(UsageRepositoryFixture, "FindPlan gives nothing while the table is blocked and recovers", "[database]")
{
    const uuids::uuid owner = NewUserId();
    WritePlan(owner, "plus", std::chrono::hours(1));

    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = m_Client->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE user_plans IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(Find(owner).has_value());
    }

    CHECK(Find(owner) == Plan::Plus);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "The first call of a user is counted in the current windows", "[database]")
{
    const uuids::uuid owner = NewUserId();

    const CallCount count = Call(owner);

    CHECK_FALSE(count.Refusal.has_value());
    CHECK(count.Window.Limit == 60);
    CHECK(count.Window.Remaining == 59);
    CHECK(count.Window.ResetsIn >= std::chrono::seconds(1));
    CHECK(count.Window.ResetsIn <= std::chrono::seconds(60));
    CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 1, .MonthCalls = 1 });
    const std::string alignedSql =
        "SELECT minute_start = date_trunc('minute', minute_start, 'UTC') AND day_start = date_trunc('day', day_start, 'UTC') "
        "AND month_start = date_trunc('month', month_start, 'UTC') AS is_aligned FROM usage_limits WHERE owner = $1::uuid";
    CHECK(m_Client->execSqlSync(alignedSql, uuids::to_string(owner))[0]["is_aligned"].as<bool>());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Parallel calls cannot exceed the calls per minute", "[database]")
{
    CheckParallel(false, Counters{ .MinuteCalls = 55 }, Counters{ .MinuteCalls = 60, .MonthCalls = 5 }, UsageLimit::CallsPerMinute);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Parallel calls cannot exceed the calls per month", "[database]")
{
    CheckParallel(false, Counters{ .MonthCalls = 99'995 }, Counters{ .MinuteCalls = 5, .MonthCalls = 100'000 }, UsageLimit::CallsPerMonth);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Parallel messages cannot exceed the messages per day", "[database]")
{
    CheckParallel(true, Counters{ .DayMessages = 4'995 }, Counters{ .DayMessages = 5'000, .MonthMessages = 5 }, UsageLimit::MessagesPerDay);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Parallel messages cannot exceed the messages per month", "[database]")
{
    CheckParallel(true, Counters{ .MonthMessages = 24'995 }, Counters{ .DayMessages = 5, .MonthMessages = 25'000 }, UsageLimit::MessagesPerMonth);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "An accepted call says what is left of the minute", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .MinuteCalls = 10 });

    const std::chrono::seconds before = UntilEnd(owner, "minute");
    const CallCount count = Call(owner);
    const std::chrono::seconds after = UntilEnd(owner, "minute");

    CHECK_FALSE(count.Refusal.has_value());
    CHECK(count.Window.Limit == 60);
    CHECK(count.Window.Remaining == 49);
    CHECK(count.Window.ResetsIn <= before);
    CHECK(count.Window.ResetsIn >= after);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A refused call names the limit that is reached and changes nothing", "[database]")
{
    const uuids::uuid owner = NewUserId();
    UsageLimit limit = UsageLimit::CallsPerMinute;
    std::string unit;
    int64_t remaining = 0;

    SECTION("per minute")
    {
        Seed(owner, Counters{ .MinuteCalls = 60 });
        unit = "minute";
    }
    SECTION("per month")
    {
        Seed(owner, Counters{ .MinuteCalls = 3, .MonthCalls = 100'000 });
        limit = UsageLimit::CallsPerMonth;
        unit = "month";
        remaining = 57;
    }
    SECTION("both, so the month, which ends last")
    {
        Seed(owner, Counters{ .MinuteCalls = 60, .MonthCalls = 100'000 });
        limit = UsageLimit::CallsPerMonth;
        unit = "month";
    }

    const std::string stored = Snapshot(owner);
    const std::chrono::seconds before = UntilEnd(owner, unit);
    const std::chrono::seconds minuteBefore = UntilEnd(owner, "minute");
    const CallCount count = Call(owner);

    REQUIRE(count.Refusal.has_value());
    CHECK(count.Refusal->Limit == limit);
    CHECK(count.Refusal->RetryAfter <= before);
    CHECK(count.Refusal->RetryAfter >= UntilEnd(owner, unit));
    CHECK(count.Window.Limit == 60);
    CHECK(count.Window.Remaining == remaining);
    CHECK(count.Window.ResetsIn <= minuteBefore);
    CHECK(count.Window.ResetsIn >= UntilEnd(owner, "minute"));
    CHECK(Snapshot(owner) == stored);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A refused message names the limit that is reached and changes nothing", "[database]")
{
    const uuids::uuid owner = NewUserId();
    UsageLimit limit = UsageLimit::MessagesPerDay;
    std::string unit = "day";

    SECTION("per day")
    {
        Seed(owner, Counters{ .DayMessages = 5'000, .MonthMessages = 6'000 });
    }
    SECTION("per month")
    {
        Seed(owner, Counters{ .DayMessages = 3, .MonthMessages = 25'000 });
        limit = UsageLimit::MessagesPerMonth;
        unit = "month";
    }
    SECTION("both, so the month, which ends last")
    {
        Seed(owner, Counters{ .DayMessages = 5'000, .MonthMessages = 25'000 });
        limit = UsageLimit::MessagesPerMonth;
        unit = "month";
    }

    const std::string stored = Snapshot(owner);
    const std::chrono::seconds before = UntilEnd(owner, unit);
    const MessageCount count = Message(owner);

    REQUIRE(count.Refusal.has_value());
    CHECK(count.Refusal->Limit == limit);
    CHECK(count.Refusal->RetryAfter <= before);
    CHECK(count.Refusal->RetryAfter >= UntilEnd(owner, unit));
    CHECK(Snapshot(owner) == stored);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A new minute starts the calls per minute again", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .MinuteCalls = 60, .MonthCalls = 70 });
    REQUIRE(Call(owner).Refusal.has_value());
    EndWindow(owner, "minute");

    const CallCount count = Call(owner);

    CHECK_FALSE(count.Refusal.has_value());
    CHECK(count.Window.Remaining == 59);
    CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 1, .MonthCalls = 71 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A new day starts the messages per day again", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .DayMessages = 5'000, .MonthMessages = 6'000 });
    REQUIRE(Message(owner).Refusal.has_value());
    EndWindow(owner, "day");

    CHECK_FALSE(Message(owner).Refusal.has_value());
    CHECK(ReadCounters(owner) == Counters{ .DayMessages = 1, .MonthMessages = 6'001 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A call on a new day starts the messages per day again", "[database]")
{
    // A send counts its call first, so the call is what usually meets a new day
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .DayMessages = 5'000, .MonthMessages = 6'000 });
    EndWindow(owner, "day");

    CHECK_FALSE(Call(owner).Refusal.has_value());
    CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 1, .MonthCalls = 1, .MonthMessages = 6'000 });
    CHECK_FALSE(Message(owner).Refusal.has_value());
    CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 1, .DayMessages = 1, .MonthCalls = 1, .MonthMessages = 6'001 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Counts add up in the current windows until a limit is reached", "[database]")
{
    CheckLimitsInCurrentWindows();
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Counting starts windows at the UTC minute, day and month", "[database]")
{
    CheckWindowStarts();
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A new month starts the monthly counts again", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .DayMessages = 7, .MonthCalls = 100'000, .MonthMessages = 25'000 });
    REQUIRE(Call(owner).Refusal.has_value());
    REQUIRE(Message(owner).Refusal.has_value());
    EndWindow(owner, "month");

    SECTION("with a call")
    {
        CHECK_FALSE(Call(owner).Refusal.has_value());
        CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 1, .DayMessages = 7, .MonthCalls = 1 });
    }
    SECTION("with a message")
    {
        CHECK_FALSE(Message(owner).Refusal.has_value());
        CHECK(ReadCounters(owner) == Counters{ .DayMessages = 8, .MonthMessages = 1 });
    }
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A count in a window that has ended is not reported as reached", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .MinuteCalls = 60, .DayMessages = 5'000, .MonthCalls = 100'000, .MonthMessages = 25'000 });
    EndWindow(owner, "minute");
    EndWindow(owner, "day");

    const CallCount call = Call(owner);
    const MessageCount message = Message(owner);

    REQUIRE(call.Refusal.has_value());
    CHECK(call.Refusal->Limit == UsageLimit::CallsPerMonth);
    CHECK(call.Window.Remaining == 60);
    CHECK(call.Window.ResetsIn >= std::chrono::seconds(1));
    CHECK(call.Window.ResetsIn <= std::chrono::seconds(60));
    REQUIRE(message.Refusal.has_value());
    CHECK(message.Refusal->Limit == UsageLimit::MessagesPerMonth);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A route without the monthly quota counts above it", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .MonthCalls = 100'000 });

    CHECK_FALSE(Call(owner, false, SESSION, DEVICES).Refusal.has_value());
    CHECK_FALSE(Call(owner, false, SESSION, DEVICES).Refusal.has_value());
    const CallCount send = Call(owner);

    REQUIRE(send.Refusal.has_value());
    CHECK(send.Refusal->Limit == UsageLimit::CallsPerMonth);
    CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 2, .MonthCalls = 100'002 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Only Free has a daily message cap", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .DayMessages = 5'000, .MonthMessages = 5'000 });
    CHECK(Message(owner).Refusal.has_value());

    for (const std::string& plan : { std::string("plus"), std::string("pro") })
    {
        INFO(plan);
        WritePlan(owner, plan, std::chrono::hours(1));
        CHECK_FALSE(Message(owner).Refusal.has_value());
    }

    CHECK(ReadCounters(owner) == Counters{ .DayMessages = 5'002, .MonthMessages = 5'002 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "An expired plan has the limits of Free", "[database]")
{
    const uuids::uuid owner = NewUserId();
    WritePlan(owner, "pro", -std::chrono::seconds(1));
    Seed(owner, Counters{ .MinuteCalls = 60, .DayMessages = 5'000 });

    const CallCount call = Call(owner);
    const MessageCount message = Message(owner);

    REQUIRE(call.Refusal.has_value());
    CHECK(call.Window.Limit == 60);
    REQUIRE(message.Refusal.has_value());
    CHECK(message.Refusal->Limit == UsageLimit::MessagesPerDay);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A change of plan keeps the counts and applies the new limits", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .MinuteCalls = 60, .MonthCalls = 100'000, .MonthMessages = 25'000 });
    CHECK(Call(owner).Refusal.has_value());
    CHECK(Message(owner).Refusal.has_value());

    WritePlan(owner, "plus", std::chrono::hours(1));
    const CallCount upgraded = Call(owner);
    CHECK_FALSE(upgraded.Refusal.has_value());
    CHECK(upgraded.Window.Limit == 300);
    CHECK(upgraded.Window.Remaining == 239);
    CHECK_FALSE(Message(owner).Refusal.has_value());

    WritePlan(owner, "plus", -std::chrono::seconds(1));
    const CallCount downgraded = Call(owner);
    REQUIRE(downgraded.Refusal.has_value());
    CHECK(downgraded.Window.Limit == 60);
    CHECK(downgraded.Window.Remaining == 0);
    CHECK(Message(owner).Refusal.has_value());
    CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 61, .DayMessages = 1, .MonthCalls = 100'001, .MonthMessages = 25'001 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "The history holds what the counters count, per credential and route", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string key = "key-hash";
    Seed(owner, Counters{});

    CHECK_FALSE(Call(owner, false, SESSION, DEVICES).Refusal.has_value());
    CHECK_FALSE(Call(owner, false, SESSION, DEVICES).Refusal.has_value());
    CHECK_FALSE(Call(owner, false, key, DEVICES).Refusal.has_value());
    CHECK_FALSE(Call(owner, true, SESSION, SEND).Refusal.has_value());
    CHECK_FALSE(Message(owner, SESSION, SEND).Refusal.has_value());
    for (int i = 0; i < 3; ++i)
    {
        CHECK_FALSE(Call(owner, true, key, SEND).Refusal.has_value());
    }
    CHECK_FALSE(Message(owner, key, SEND).Refusal.has_value());
    CHECK_FALSE(Message(owner, key, SEND).Refusal.has_value());

    CHECK(ReadCounters(owner) == Counters{ .MinuteCalls = 7, .DayMessages = 3, .MonthCalls = 7, .MonthMessages = 3 });
    std::vector<std::string> expected;
    for (const std::string& granularity : { std::string("day"), std::string("hour"), std::string("month") })
    {
        expected.push_back(fmt::format("{} | {} | {} | 1 | 0", granularity, key, DEVICES));
        expected.push_back(fmt::format("{} | {} | {} | 3 | 2", granularity, key, SEND));
        expected.push_back(fmt::format("{} | {} | {} | 2 | 0", granularity, SESSION, DEVICES));
        expected.push_back(fmt::format("{} | {} | {} | 1 | 1", granularity, SESSION, SEND));
    }
    CHECK(History(owner) == expected);

    const std::string alignedSql =
        "SELECT bool_and(bucket_start = date_trunc(granularity, bucket_start, 'UTC') AND bucket_start <= now()) AS is_aligned "
        "FROM usage_records WHERE owner = $1::uuid";
    CHECK(m_Client->execSqlSync(alignedSql, uuids::to_string(owner))[0]["is_aligned"].as<bool>());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "One user's usage does not affect another", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const uuids::uuid bob = NewUserId();
    Seed(alice, Counters{ .MinuteCalls = 60, .DayMessages = 5'000, .MonthCalls = 100'000, .MonthMessages = 25'000 });
    Seed(bob, Counters{});
    const std::string stored = Snapshot(alice);

    CHECK_FALSE(Call(bob).Refusal.has_value());
    CHECK_FALSE(Message(bob).Refusal.has_value());

    CHECK(Snapshot(alice) == stored);
    CHECK(ReadCounters(bob) == Counters{ .MinuteCalls = 1, .DayMessages = 1, .MonthCalls = 1, .MonthMessages = 1 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "CountMessage gives nothing for a user whose call was never counted", "[database]")
{
    const uuids::uuid owner = NewUserId();

    CHECK_FALSE(drogon::sync_wait(m_Repository->CountMessage(owner, SESSION, SEND)).has_value());
    CHECK(Snapshot(owner).empty());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Counting gives nothing while a table is blocked and recovers", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{});
    std::string table;

    SECTION("the plans")
    {
        table = "user_plans";
    }
    SECTION("the counters")
    {
        table = "usage_limits";
    }

    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = m_Client->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE " + table + " IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(drogon::sync_wait(m_Repository->CountCall(owner, SESSION, SEND, true)).has_value());
        CHECK_FALSE(drogon::sync_wait(m_Repository->CountMessage(owner, SESSION, SEND)).has_value());
    }

    CHECK_FALSE(Call(owner).Refusal.has_value());
    CHECK_FALSE(Message(owner).Refusal.has_value());
}

TEST_CASE("Counting gives nothing when the database cannot be reached", "[database]")
{
    Logger logger(LogLevel::Fatal);
    UsageRepository repository(UnreachableDatabase(), logger);

    CHECK_FALSE(drogon::sync_wait(repository.CountCall(NewUserId(), SESSION, SEND, true)).has_value());
    CHECK_FALSE(drogon::sync_wait(repository.CountMessage(NewUserId(), SESSION, SEND)).has_value());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A user without usage has an empty report", "[database]")
{
    const UsageGranularity granularity = GENERATE(UsageGranularity::Hour, UsageGranularity::Day, UsageGranularity::Month);

    const UsageReport report = Usage(NewUserId(), granularity);

    CHECK(report.UserPlan == Plan::Free);
    CHECK(report.Current.CallsThisMonth == 0);
    CHECK(report.Current.MessagesToday == 0);
    CHECK(report.Current.MessagesThisMonth == 0);
    CHECK(report.History.empty());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "The report holds what was counted, for each granularity", "[database]")
{
    const Retention retention = GENERATE(HOURS, DAYS, MONTHS);
    const std::string key = "key-hash";
    uuids::uuid owner;
    int64_t current = 0;
    int64_t today = 0;
    UsageReport report;
    do
    {
        owner = NewUserId();
        current = BucketStart(retention.Unit, 0);
        today = BucketStart("day", 0);
        CHECK_FALSE(Call(owner, false, SESSION, DEVICES).Refusal.has_value());
        CHECK_FALSE(Call(owner, false, SESSION, DEVICES).Refusal.has_value());
        CHECK_FALSE(Call(owner, true, key, SEND).Refusal.has_value());
        CHECK_FALSE(Message(owner, key, SEND).Refusal.has_value());
        report = Usage(owner, retention.Granularity);
    } while (BucketStart(retention.Unit, 0) != current || BucketStart("day", 0) != today);

    INFO(retention.Unit);
    CHECK(report.Current.CallsThisMonth == 3);
    CHECK(report.Current.MessagesToday == 1);
    CHECK(report.Current.MessagesThisMonth == 1);
    CHECK(Lines(report.History) == std::vector<std::string>{ fmt::format("{} | {} | 1 | 1", key, SEND), fmt::format("{} | {} | 2 | 0", SESSION, DEVICES) });
    for (const UsageRow& row : report.History)
    {
        CHECK(Seconds(row.Start) == current);
        CHECK(row.Start == std::chrono::floor<std::chrono::seconds>(row.Start));
    }
}

TEST_CASE_METHOD(UsageRepositoryFixture, "History under the old name of the send route is returned and does not affect the limits", "[database]")
{
    const Retention retention = GENERATE(HOURS, DAYS, MONTHS);
    INFO(retention.Unit);
    uuids::uuid owner;
    int64_t current = 0;
    UsageReport report;
    do
    {
        owner = NewUserId();
        current = BucketStart(retention.Unit, 0);
        InsertRecord(owner, retention.Unit, current, SESSION, OLD_SEND, FREE_LIMITS.CallsPerMonth, FREE_LIMITS.MessagesPerMonth);
        CHECK_FALSE(Call(owner).Refusal.has_value());
        CHECK_FALSE(Message(owner).Refusal.has_value());
        report = Usage(owner, retention.Granularity);
    } while (BucketStart(retention.Unit, 0) != current);

    CHECK(report.Current.CallsThisMonth == 1);
    CHECK(report.Current.MessagesThisMonth == 1);
    CHECK(Lines(report.History) == std::vector<std::string>{ fmt::format("{} | {} | 1 | 1", SESSION, SEND), fmt::format("{} | {} | {} | {}", SESSION, OLD_SEND, FREE_LIMITS.CallsPerMonth, FREE_LIMITS.MessagesPerMonth) });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "The history is ordered by start, then credential and route byte by byte", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const int64_t current = BucketStart("day", 0);
    const int64_t previous = BucketStart("day", 1);
    InsertRecord(owner, "day", current, "B", "GET /b");
    InsertRecord(owner, "day", current, "a", "GET /b");
    InsertRecord(owner, "day", current, "a", "GET /B");
    InsertRecord(owner, "day", current, "_", "GET /b");
    InsertRecord(owner, "day", previous, "z", "GET /z");

    const std::vector<UsageRow> history = Usage(owner, UsageGranularity::Day).History;

    CHECK(Lines(history) == std::vector<std::string>{ "z | GET /z | 1 | 0", "B | GET /b | 1 | 0", "_ | GET /b | 1 | 0", "a | GET /B | 1 | 0", "a | GET /b | 1 | 0" });
    REQUIRE(history.size() == 5);
    CHECK(Seconds(history[0].Start) == previous);
    CHECK(Seconds(history[1].Start) == current);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "A current count of a window that has ended is 0", "[database]")
{
    const uuids::uuid owner = NewUserId();
    Seed(owner, Counters{ .DayMessages = 3, .MonthCalls = 20, .MonthMessages = 10 });
    CurrentUsage expected{ .CallsThisMonth = 20, .MessagesToday = 3, .MessagesThisMonth = 10 };

    SECTION("none has ended")
    {
    }
    SECTION("the day")
    {
        EndWindow(owner, "day");
        expected.MessagesToday = 0;
    }
    SECTION("the month")
    {
        EndWindow(owner, "month");
        expected.CallsThisMonth = 0;
        expected.MessagesThisMonth = 0;
    }

    const CurrentUsage current = Usage(owner, UsageGranularity::Day).Current;

    CHECK(current.CallsThisMonth == expected.CallsThisMonth);
    CHECK(current.MessagesToday == expected.MessagesToday);
    CHECK(current.MessagesThisMonth == expected.MessagesThisMonth);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "The report names the plan that is in force", "[database]")
{
    const uuids::uuid owner = NewUserId();
    CHECK(Usage(owner, UsageGranularity::Hour).UserPlan == Plan::Free);

    WritePlan(owner, "pro", std::chrono::hours(1));
    CHECK(Usage(owner, UsageGranularity::Hour).UserPlan == Plan::Pro);

    WritePlan(owner, "pro", -std::chrono::seconds(1));
    CHECK(Usage(owner, UsageGranularity::Hour).UserPlan == Plan::Free);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "The report of a user holds nothing of another", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const uuids::uuid bob = NewUserId();
    WritePlan(alice, "pro", std::chrono::hours(1));
    CHECK_FALSE(Call(alice).Refusal.has_value());
    CHECK_FALSE(Message(alice).Refusal.has_value());

    const UsageReport report = Usage(bob, UsageGranularity::Month);

    CHECK(report.UserPlan == Plan::Free);
    CHECK(report.Current.CallsThisMonth == 0);
    CHECK(report.Current.MessagesThisMonth == 0);
    CHECK(report.History.empty());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Reading and cleanup keep exactly the buckets within retention", "[database]")
{
    CheckRetention(GENERATE(HOURS, DAYS, MONTHS));
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Windows and retention do not depend on the time zone of the connection", "[database]")
{
    // Summer time, three hours ahead, began ten days ago, so days added in this zone across that change are off
    const drogon::orm::Result days = m_Client->execSqlSync(
        "SELECT LEAST(EXTRACT(DOY FROM (now() AT TIME ZONE 'UTC') - INTERVAL '10 days'), 365)::integer AS first, "
        "LEAST(EXTRACT(DOY FROM (now() AT TIME ZONE 'UTC') + INTERVAL '100 days'), 365)::integer AS last");
    const std::string timeZone = fmt::format("STD0DST-3,J{},J{}", days[0]["first"].as<int>(), days[0]["last"].as<int>());
    const TemporaryDatabase database(m_Client, timeZone);
    m_Options.Name = database.Name();
    m_Repository = std::make_unique<UsageRepository>(m_Options, m_Logger);
    REQUIRE(m_Repository->CreateTable().has_value());
    const drogon::orm::DbClientPtr admin = std::exchange(m_Client, drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1));
    REQUIRE(m_Client->execSqlSync("SHOW timezone")[0][0].as<std::string>() == timeZone);

    for (const Retention& retention : { HOURS, DAYS, MONTHS })
    {
        CheckRetention(retention);
    }
    CheckLimitsInCurrentWindows();
    CheckWindowStarts();

    m_Repository.reset();
    m_Client->closeAll();
}

TEST_CASE_METHOD(UsageRepositoryFixture, "DeleteUsage removes everything of one user and nothing of others", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const uuids::uuid bob = NewUserId();
    for (const uuids::uuid& owner : { alice, bob })
    {
        WritePlan(owner, "plus", std::chrono::hours(1));
        CHECK_FALSE(Call(owner).Refusal.has_value());
        CHECK_FALSE(Message(owner).Refusal.has_value());
    }
    const std::string stored = Snapshot(bob);

    CHECK(Delete(alice));

    CHECK(RowCounts(alice) == std::vector<int64_t>{ 0, 0, 0 });
    CHECK(Snapshot(bob) == stored);
    CHECK(Find(bob) == Plan::Plus);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "DeleteUsage succeeds when there is nothing to remove", "[database]")
{
    const uuids::uuid owner = NewUserId();

    CHECK(Delete(owner));
    CHECK(Delete(owner));
}

TEST_CASE_METHOD(UsageRepositoryFixture, "DeleteUsage locks the counters before the history, so a count cannot deadlock with it", "[database]")
{
    const uuids::uuid owner = NewUserId();
    CHECK_FALSE(Call(owner).Refusal.has_value());
    bool isDeleted = false;
    std::jthread deletion;

    {
        // Takes the locks in the order of a count
        const std::shared_ptr<drogon::orm::Transaction> counting = m_Client->newTransaction();
        const std::string backend = counting->execSqlSync("SELECT pg_backend_pid()")[0][0].as<std::string>();
        static_cast<void>(counting->execSqlSync("SELECT 1 FROM usage_limits WHERE owner = $1::uuid FOR UPDATE", uuids::to_string(owner)));
        deletion = std::jthread([&] { isDeleted = Delete(owner); });
        CHECK(WaitUntilBlocking(backend));

        CHECK_NOTHROW(counting->execSqlSync("UPDATE usage_records SET calls = calls + 1 WHERE owner = $1::uuid", uuids::to_string(owner)));
    }
    deletion.join();

    CHECK(isDeleted);
    CHECK(RowCounts(owner) == std::vector<int64_t>{ 0, 0, 0 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "DeleteUsage waits for a cleanup but not for another deletion", "[database]")
{
    const uuids::uuid owner = NewUserId();
    CHECK_FALSE(Call(owner).Refusal.has_value());

    SECTION("a cleanup")
    {
        bool isDeleted = false;
        std::jthread deletion;
        {
            const std::shared_ptr<drogon::orm::Transaction> cleanup = m_Client->newTransaction();
            const std::string backend = cleanup->execSqlSync("SELECT pg_backend_pid()")[0][0].as<std::string>();
            static_cast<void>(cleanup->execSqlSync("SELECT pg_advisory_xact_lock(hashtextextended('usage cleanup', 0))"));
            deletion = std::jthread([&] { isDeleted = Delete(owner); });

            CHECK(WaitUntilBlocking(backend));
        }
        deletion.join();
        CHECK(isDeleted);
    }
    SECTION("another deletion")
    {
        const std::shared_ptr<drogon::orm::Transaction> other = m_Client->newTransaction();
        static_cast<void>(other->execSqlSync("SELECT pg_advisory_xact_lock_shared(hashtextextended('usage cleanup', 0))"));

        CHECK(Delete(owner));
    }

    CHECK(RowCounts(owner) == std::vector<int64_t>{ 0, 0, 0 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Cleanup leaves the counters and plans alone", "[database]")
{
    const uuids::uuid owner = NewUserId();
    WritePlan(owner, "pro", -std::chrono::hours(24 * 1000));
    Seed(owner, Counters{ .MonthCalls = 5 });
    EndWindow(owner, "month");
    InsertRecord(owner, "month", BucketStart("month", 40));

    REQUIRE(Cleanup());

    CHECK(RowCounts(owner) == std::vector<int64_t>{ 1, 0, 1 });
    CHECK(ReadCounters(owner) == Counters{ .MonthCalls = 5 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Several instances can clean up at once", "[database]")
{
    constexpr size_t instanceCount = 6;
    const uuids::uuid owner = NewUserId();
    for (int i = 0; i < 100; ++i)
    {
        InsertRecord(owner, "hour", BucketStart("hour", 100 + i));
    }
    const int64_t current = BucketStart("hour", 0);
    InsertRecord(owner, "hour", current);
    std::vector<std::unique_ptr<UsageRepository>> instances;
    instances.reserve(instanceCount);
    for (size_t i = 0; i < instanceCount; ++i)
    {
        instances.push_back(std::make_unique<UsageRepository>(m_Options, m_Logger));
    }

    std::atomic<size_t> succeeded = 0;
    {
        std::latch start(instanceCount);
        std::vector<std::jthread> threads;
        threads.reserve(instanceCount);
        for (const std::unique_ptr<UsageRepository>& instance : instances)
        {
            threads.emplace_back([&start, &succeeded, repository = instance.get()] {
                start.arrive_and_wait();
                succeeded += RemoveAllExpired(*repository) ? 1 : 0;
            });
        }
    }

    CHECK(succeeded == instanceCount);
    CHECK(StoredStarts(owner, "hour") == std::vector<int64_t>{ current });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "FindUsage gives nothing while a table is blocked and recovers", "[database]")
{
    const uuids::uuid owner = NewUserId();
    CHECK_FALSE(Call(owner).Refusal.has_value());
    const std::string table = GENERATE("user_plans", "usage_limits", "usage_records");
    INFO(table);

    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = m_Client->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE " + table + " IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(drogon::sync_wait(m_Repository->FindUsage(owner, UsageGranularity::Day)).has_value());
    }

    CHECK(Usage(owner, UsageGranularity::Day).Current.CallsThisMonth == 1);
}

TEST_CASE_METHOD(UsageRepositoryFixture, "DeleteUsage removes nothing while a table is blocked and recovers", "[database]")
{
    const uuids::uuid owner = NewUserId();
    WritePlan(owner, "plus", std::chrono::hours(1));
    CHECK_FALSE(Call(owner).Refusal.has_value());
    const std::vector<int64_t> stored = RowCounts(owner);
    const std::string table = GENERATE("user_plans", "usage_limits", "usage_records");
    INFO(table);

    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = m_Client->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE " + table + " IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(Delete(owner));
    }

    CHECK(RowCounts(owner) == stored);
    CHECK(Delete(owner));
    CHECK(RowCounts(owner) == std::vector<int64_t>{ 0, 0, 0 });
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Cleanup fails while the history is blocked and recovers", "[database]")
{
    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = m_Client->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE usage_records IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(Cleanup());
    }

    CHECK(Cleanup());
}

TEST_CASE_METHOD(UsageRepositoryFixture, "One cleanup call deletes at most one batch and says whether more may be left", "[database]")
{
    constexpr size_t batchSize = 10;
    const size_t expired = GENERATE(size_t{ 0 }, size_t{ 9 }, size_t{ 10 }, size_t{ 11 }, size_t{ 25 });
    CAPTURE(expired);

    // A database of its own, because a call deletes the old rows of every user, which would spoil the counts
    const TemporaryDatabase database(m_Client, "UTC");
    m_Options.Name = database.Name();
    UsageRepository repository(m_Options, m_Logger, batchSize);
    REQUIRE(repository.CreateTable().has_value());
    const drogon::orm::DbClientPtr client = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    const uuids::uuid owner = NewUserId();
    // Old rows of all three granularities, and one of each that is kept
    static_cast<void>(client->execSqlSync(
        "INSERT INTO usage_records SELECT $1::uuid, (ARRAY['hour', 'day', 'month'])[1 + i % 3], now() - INTERVAL '3 years' - i * INTERVAL '1 hour', 'session', 'r', 1, 0 "
        "FROM generate_series(1, $2::integer) AS i",
        uuids::to_string(owner), std::to_string(expired)));
    static_cast<void>(client->execSqlSync(
        "INSERT INTO usage_records SELECT $1::uuid, g, date_trunc(g, now(), 'UTC'), 'session', 'r', 1, 0 FROM unnest(ARRAY['hour', 'day', 'month']) AS g",
        uuids::to_string(owner)));
    const auto countRows = [&] { return client->execSqlSync("SELECT count(*) FROM usage_records")[0][0].as<size_t>(); };

    size_t left = expired;
    std::optional<ExpiredUsageBatch> batch;
    do
    {
        batch = drogon::sync_wait(repository.DeleteExpiredUsage());
        REQUIRE(batch.has_value());
        const size_t expected = std::min(left, batchSize);
        CHECK(batch->Deleted == expected);
        CHECK(batch->MayHaveMore == (expected == batchSize));
        left -= expected;
        CHECK(countRows() == left + 3);
    } while (batch->MayHaveMore);

    CHECK(left == 0);
    client->closeAll();
}

TEST_CASE_METHOD(UsageRepositoryFixture, "Every cleanup batch takes turns with deletions", "[database]")
{
    std::optional<ExpiredUsageBatch> batch;
    std::jthread cleanup;
    {
        const std::shared_ptr<drogon::orm::Transaction> deletion = m_Client->newTransaction();
        const std::string backend = deletion->execSqlSync("SELECT pg_backend_pid()")[0][0].as<std::string>();
        static_cast<void>(deletion->execSqlSync("SELECT pg_advisory_xact_lock_shared(hashtextextended('usage cleanup', 0))"));
        cleanup = std::jthread([&] { batch = drogon::sync_wait(m_Repository->DeleteExpiredUsage()); });

        CHECK(WaitUntilBlocking(backend));
    }
    cleanup.join();

    CHECK(batch.has_value());
}

TEST_CASE("Reading, deleting and cleaning up fail when the database cannot be reached", "[database]")
{
    Logger logger(LogLevel::Fatal);
    UsageRepository repository(UnreachableDatabase(), logger);

    CHECK_FALSE(drogon::sync_wait(repository.FindUsage(NewUserId(), UsageGranularity::Hour)).has_value());
    CHECK_FALSE(drogon::sync_wait(repository.DeleteUsage(NewUserId())));
    CHECK_FALSE(drogon::sync_wait(repository.DeleteExpiredUsage()).has_value());
}

} // namespace QuikPush::Tests
