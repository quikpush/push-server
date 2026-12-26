// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

// Runs against a real Postgres when QUIKPUSH_TEST_PG_HOST is set, and is skipped otherwise. Every test uses fresh
// user ids, so tests do not see each other's rows.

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

#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>

namespace QuikPush::Tests
{

namespace
{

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

} // namespace QuikPush::Tests
