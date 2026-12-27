// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/itokenstore.hpp>
#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>

#include <drogon/orm/DbClient.h>

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace QuikPush
{

class Logger;

/**
 * @brief How many users one call of TokenRepository::FindCompletedDeletions() gives at most.
 */
constexpr size_t DELETION_PAGE_SIZE = 100;

/**
 * @brief ITokenStore backed by the tokens and deleted_owners tables in Postgres.
 *
 * Database errors are logged and returned as failures, never thrown. Drogon reconnects lost connections by itself.
 */
class TokenRepository final : public ITokenStore
{
public:
    /**
     * @brief Starts connecting in the background; call CreateTable() before any other method.
     * @param options The database settings.
     * @param logger Must outlive the repository.
     * @param deletionPageSize How many users FindCompletedDeletions() gives at most, at least 1.
     */
    TokenRepository(const Options::DatabaseConfig& options, Logger& logger, size_t deletionPageSize = DELETION_PAGE_SIZE);
    ~TokenRepository() override;

    TokenRepository(const TokenRepository&) = delete;
    TokenRepository& operator=(const TokenRepository&) = delete;
    TokenRepository(TokenRepository&&) = delete;
    TokenRepository& operator=(TokenRepository&&) = delete;

    /**
     * @brief Creates the tokens and deleted_owners tables if they do not exist. Blocks, so it is only for startup.
     * @return An Error when the database cannot be reached within a few seconds or rejects the statement.
     */
    [[nodiscard]] std::expected<void, Error> CreateTable();

    [[nodiscard]] drogon::Task<std::expected<std::string, TokenCreateError>> CreateToken(uuids::uuid owner, NewUserToken token) override;
    [[nodiscard]] drogon::Task<std::optional<std::vector<UserToken>>> FindTokens(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::expected<UserToken, TokenValidationError>> ValidateToken(std::string token) override;
    [[nodiscard]] drogon::Task<TokenRemoveResult> RemoveToken(uuids::uuid owner, std::string tokenHash) override;
    [[nodiscard]] drogon::Task<bool> RemoveTokens(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<bool> CancelOwnerDeletion(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<bool> CompleteOwnerDeletion(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::optional<std::vector<uuids::uuid>>> FindCompletedDeletions(std::optional<uuids::uuid> after) override;
    [[nodiscard]] drogon::Task<std::optional<size_t>> RemoveCompletedDeletion(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::optional<size_t>> RemoveUnfinishedDeletions() override;

private:
    /**
     * @brief Under the owner's lock and in one transaction, runs markSql, which writes the owner's deleted_owners row,
     *        and removes the owner's tokens.
     * @param action What failed, for the log.
     * @return Whether the commit is confirmed.
     */
    [[nodiscard]] drogon::Task<bool> MarkOwnerAndRemoveTokens(uuids::uuid owner, const char* markSql, const char* action);

    drogon::orm::DbClientPtr m_Client;
    Logger& m_Logger;
    size_t m_DeletionPageSize;
};

} // namespace QuikPush
