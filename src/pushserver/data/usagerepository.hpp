// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/iusagestore.hpp>
#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>

#include <drogon/orm/DbClient.h>

#include <expected>
#include <optional>
#include <string>

namespace QuikPush
{

class Logger;

/**
 * @brief IUsageStore backed by the user_plans, usage_limits and usage_records tables in Postgres.
 *
 * Database errors are logged and returned as failures, never thrown. Drogon reconnects lost connections by itself.
 */
class UsageRepository final : public IUsageStore
{
public:
    /**
     * @brief Starts connecting in the background; call CreateTable() before any other method.
     * @param options The database settings.
     * @param logger Must outlive the repository.
     */
    UsageRepository(const Options::DatabaseConfig& options, Logger& logger);
    ~UsageRepository() override;

    UsageRepository(const UsageRepository&) = delete;
    UsageRepository& operator=(const UsageRepository&) = delete;
    UsageRepository(UsageRepository&&) = delete;
    UsageRepository& operator=(UsageRepository&&) = delete;

    /**
     * @brief Creates the user_plans, usage_limits and usage_records tables if they do not exist. Blocks, so it is only
     *        for startup.
     * @return An Error when the database cannot be reached within a few seconds or rejects a statement.
     */
    [[nodiscard]] std::expected<void, Error> CreateTable();

    [[nodiscard]] drogon::Task<std::optional<Plan>> FindPlan(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::optional<CallCount>> CountCall(uuids::uuid owner, std::string credential, std::string route, bool enforcesMonthlyCalls) override;
    [[nodiscard]] drogon::Task<std::optional<MessageCount>> CountMessage(uuids::uuid owner, std::string credential, std::string route) override;
    [[nodiscard]] drogon::Task<std::optional<UsageReport>> FindUsage(uuids::uuid owner, UsageGranularity granularity) override;
    [[nodiscard]] drogon::Task<bool> DeleteUsage(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<bool> DeleteExpiredUsage() override;

private:
    drogon::orm::DbClientPtr m_Client;
    Logger& m_Logger;
};

} // namespace QuikPush
