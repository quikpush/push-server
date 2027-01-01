// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>

#include <drogon/orm/DbClient.h>

#include <expected>
#include <string>

namespace QuikPush
{

class Logger;

/**
 * @brief How long a client waits for a query. Longer than the statement timeout that BuildConnectionString() sets.
 */
constexpr double QUERY_TIMEOUT_SECONDS = 7.0;

/**
 * @brief Builds the libpq connection string for the configured database, quoting every value.
 */
[[nodiscard]] std::string BuildConnectionString(const Options::DatabaseConfig& options);

/**
 * @brief IPushDeviceStore backed by the push_devices table in Postgres.
 *
 * Database errors are logged and returned as failures, never thrown. Drogon reconnects lost connections by itself.
 */
class PushDeviceRepository final : public IPushDeviceStore
{
public:
    /**
     * @brief Starts connecting in the background; call CreateTable() before any other method.
     * @param options The database settings.
     * @param logger Must outlive the repository.
     */
    PushDeviceRepository(const Options::DatabaseConfig& options, Logger& logger);
    ~PushDeviceRepository() override;

    PushDeviceRepository(const PushDeviceRepository&) = delete;
    PushDeviceRepository& operator=(const PushDeviceRepository&) = delete;
    PushDeviceRepository(PushDeviceRepository&&) = delete;
    PushDeviceRepository& operator=(PushDeviceRepository&&) = delete;

    /**
     * @brief Creates the push_devices table if it does not exist. An existing table is left as it is, so changes to its
     *        columns are made by hand. Blocks, so it is only for startup.
     * @return An Error when the database cannot be reached within a few seconds or rejects the statement.
     */
    [[nodiscard]] std::expected<void, Error> CreateTable();

    [[nodiscard]] drogon::Task<PushDeviceUpsertResult> UpsertDevice(std::string_view deviceName, uuids::uuid userId, PushDevice device) override;
    [[nodiscard]] drogon::Task<PushDeviceRemoveResult> RemoveDevice(uuids::uuid userId, std::string deviceToken) override;
    [[nodiscard]] drogon::Task<std::optional<std::vector<PushDevice>>> FindDevices(uuids::uuid userId) override;

private:
    drogon::orm::DbClientPtr m_Client;
    Logger& m_Logger;
};

} // namespace QuikPush
