// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/usagerepository.hpp>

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
#include <stduuid/uuid.h>

#include <expected>
#include <format>
#include <optional>
#include <string>

namespace QuikPush
{

UsageRepository::UsageRepository(const Options::DatabaseConfig& options, Logger& logger)
    : m_Client(drogon::orm::DbClient::newPgClient(BuildConnectionString(options), options.Connections))
    , m_Logger(logger)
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
        return std::unexpected(Error{ std::format("could not create the usage tables: {}", e.base().what()) });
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

} // namespace QuikPush
