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
#include <drogon/orm/DbClient.h>
#include <drogon/orm/Exception.h>
#include <drogon/orm/Result.h>
#include <drogon/orm/Row.h>
#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>
#include <tests/support/testdatabase.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

constexpr const char* SESSION = "session";
constexpr const char* DEVICES = "GET /v1/devices";
constexpr const char* SEND = "POST /v1/users/{user-id}/messages";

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
     * @brief Moves a window of the user's row to the one before the current one, so that it has ended.
     * @param unit "minute", "day" or "month".
     */
    void EndWindow(const uuids::uuid& owner, const std::string& unit)
    {
        const std::string updateSql = std::format("UPDATE usage_limits SET {0}_start = (date_trunc('{0}', now() AT TIME ZONE 'UTC') - INTERVAL '1 {0}') AT TIME ZONE 'UTC' WHERE owner = $1::uuid", unit);
        REQUIRE(m_Client->execSqlSync(updateSql, uuids::to_string(owner)).affectedRows() == 1);
    }

    /**
     * @brief The seconds, rounded up, until the stored window ends.
     * @param unit "minute", "day" or "month".
     */
    [[nodiscard]] std::chrono::seconds UntilEnd(const uuids::uuid& owner, const std::string& unit)
    {
        const std::string selectSql = std::format("SELECT CEIL(EXTRACT(EPOCH FROM (((({0}_start AT TIME ZONE 'UTC') + INTERVAL '1 {0}') AT TIME ZONE 'UTC') - now())))::bigint AS ends_in FROM usage_limits WHERE owner = $1::uuid", unit);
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
        const std::string key = std::format(" | {} | {}{}", SESSION, SEND, totals);
        CHECK(History(owner) == std::vector<std::string>{ "day" + key, "hour" + key, "month" + key });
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
        expected.push_back(std::format("{} | {} | {} | 1 | 0", granularity, key, DEVICES));
        expected.push_back(std::format("{} | {} | {} | 3 | 2", granularity, key, SEND));
        expected.push_back(std::format("{} | {} | {} | 2 | 0", granularity, SESSION, DEVICES));
        expected.push_back(std::format("{} | {} | {} | 1 | 1", granularity, SESSION, SEND));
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

} // namespace QuikPush::Tests
