// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/tokenrepository.hpp>

#include <pushserver/auth/usertoken.hpp>
#include <pushserver/data/commitawaiter.hpp>
#include <pushserver/data/itokenstore.hpp>
#include <pushserver/data/pushdevicerepository.hpp>
#include <pushserver/data/token.hpp>
#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <drogon/orm/DbClient.h>
#include <drogon/orm/Exception.h>
#include <drogon/orm/Field.h>
#include <drogon/orm/Result.h>
#include <drogon/orm/Row.h>
#include <drogon/utils/coroutine.h>
#include <fmt/format.h>
#include <stduuid/uuid.h>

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

// The cleanup removes marks with these conditions in one statement and without the owner's lock: a simultaneous
// RemoveTokens() or CompleteOwnerDeletion() writes the row, so Postgres makes the removal wait and then checks the
// condition against the new row. CreateToken() only reads the mark, and a mark this old no longer has to refuse it.
std::string IsOlderThanMarkLifetime(const char* column)
{
    return fmt::format("{} < now() - INTERVAL '{} seconds'", column, std::chrono::seconds(DELETION_MARK_LIFETIME).count());
}

// Times go over as microseconds since the epoch, so no time zone or text format is involved
constexpr const char* TOKEN_COLUMNS =
    "token_hash, name, description, permissions, "
    "(EXTRACT(EPOCH FROM created_at) * 1000000)::bigint AS created_at_micros, "
    "(EXTRACT(EPOCH FROM expires_at) * 1000000)::bigint AS expires_at_micros, "
    "(EXTRACT(EPOCH FROM last_used) * 1000000)::bigint AS last_used_micros";

// Makes CreateToken(), RemoveTokens() and CompleteOwnerDeletion() for one user take turns. Always a statement of its own, because the statements
// after it must not take their snapshot before the lock is held.
constexpr const char* LOCK_OWNER_SQL = "SELECT pg_advisory_xact_lock(hashtextextended($1, 0))";

std::optional<std::chrono::system_clock::time_point> ReadTime(const drogon::orm::Field& micros)
{
    if (micros.isNull())
    {
        return std::nullopt;
    }

    const std::chrono::microseconds sinceEpoch(micros.as<int64_t>());
    return std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(sinceEpoch));
}

UserToken ReadToken(const drogon::orm::Row& row, const uuids::uuid& owner)
{
    UserToken token;
    token.TokenHash = row["token_hash"].as<std::string>();
    token.Owner = owner;
    token.Name = row["name"].as<std::string>();
    if (!row["description"].isNull())
    {
        token.Description = row["description"].as<std::string>();
    }
    token.CreatedAt = ReadTime(row["created_at_micros"]).value_or(std::chrono::system_clock::time_point{}); // the column is NOT NULL
    token.ExpiresAt = ReadTime(row["expires_at_micros"]);
    token.LastUsed = ReadTime(row["last_used_micros"]);
    token.Permissions = static_cast<uint16_t>(row["permissions"].as<int32_t>()); // the table only accepts 0 to 65535
    return token;
}

} // namespace

TokenRepository::TokenRepository(const Options::DatabaseConfig& options, Logger& logger, size_t deletionPageSize)
    : m_Client(drogon::orm::DbClient::newPgClient(BuildConnectionString(options), options.Connections))
    , m_Logger(logger)
    , m_DeletionPageSize(deletionPageSize)
{
    m_Client->setTimeout(QUERY_TIMEOUT_SECONDS);
}

TokenRepository::~TokenRepository()
{
    // Leaves the last reference to the client to this thread; see ~PushDeviceRepository()
    m_Client->closeAll();
}

std::expected<void, Error> TokenRepository::CreateTable()
{
    // The primary key starts with the owner so that its index also serves FindTokens(); the unique constraint has the
    // index for ValidateToken(). Postgres has no unsigned types, and SMALLINT cannot hold every 16-bit value.
    const std::string createSql =
        "CREATE TABLE IF NOT EXISTS tokens ("
        "token_hash TEXT NOT NULL UNIQUE, "
        "owner UUID NOT NULL, "
        "name TEXT NOT NULL, "
        "description TEXT, "
        "created_at TIMESTAMPTZ NOT NULL DEFAULT now(), "
        "expires_at TIMESTAMPTZ, "
        "last_used TIMESTAMPTZ, "
        "permissions INTEGER NOT NULL DEFAULT 0 CHECK (permissions BETWEEN 0 AND 65535), "
        "PRIMARY KEY (owner, token_hash), "
        "UNIQUE (owner, name))";

    // A row refuses new tokens for its owner, whose account is being deleted or, once completed_at is set, is gone
    const std::string createDeletedOwnersSql =
        "CREATE TABLE IF NOT EXISTS deleted_owners ("
        "owner UUID PRIMARY KEY, "
        "started_at TIMESTAMPTZ NOT NULL DEFAULT now(), "
        "completed_at TIMESTAMPTZ)";

    try
    {
        static_cast<void>(m_Client->execSqlSync(createSql));
        static_cast<void>(m_Client->execSqlSync(createDeletedOwnersSql));
        return {};
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        return std::unexpected(Error{ fmt::format("could not create the token tables: {}", e.base().what()) });
    }
}

drogon::Task<std::expected<std::string, TokenCreateError>> TokenRepository::CreateToken(uuids::uuid owner, NewUserToken token)
{
    const std::string identity = uuids::to_string(owner);

    const std::optional<std::string> secret = GenerateUserToken();
    const std::optional<std::string> hash = secret.has_value() ? HashUserToken(*secret) : std::nullopt;
    if (!hash.has_value())
    {
        m_Logger.Error("[tokens] Failed to generate a token for {}", identity);
        co_return std::unexpected(TokenCreateError::Failed);
    }

    std::optional<std::string> expiresAtMicros;
    if (token.ExpiresAt.has_value())
    {
        expiresAtMicros = std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(token.ExpiresAt->time_since_epoch()).count());
    }

    // The lock keeps simultaneous calls from all counting the same tokens and exceeding the limit, and keeps a token
    // from being stored after RemoveTokens() has deleted the others
    const std::string findDeletionSql = "SELECT 1 FROM deleted_owners WHERE owner = $1::uuid";
    const std::string insertSql = fmt::format(
        "INSERT INTO tokens (token_hash, owner, name, description, expires_at, permissions) "
        "SELECT $1::text, $2::uuid, $3::text, $4::text, 'epoch'::timestamptz + $5::bigint * INTERVAL '1 microsecond', $6::integer "
        "WHERE (SELECT count(*) FROM tokens WHERE owner = $2::uuid) < {} "
        "ON CONFLICT (owner, name) DO NOTHING",
        MAX_TOKENS_PER_USER);
    const std::string findNameSql = "SELECT 1 FROM tokens WHERE owner = $1::uuid AND name = $2";

    try
    {
        std::shared_ptr<drogon::orm::Transaction> transaction = co_await m_Client->newTransactionCoro();
        transaction->setTimeout(QUERY_TIMEOUT_SECONDS);
        static_cast<void>(co_await transaction->execSqlCoro(LOCK_OWNER_SQL, identity));
        const drogon::orm::Result deletion = co_await transaction->execSqlCoro(findDeletionSql, identity);
        if (!deletion.empty())
        {
            co_return std::unexpected(TokenCreateError::OwnerDeleted);
        }
        const drogon::orm::Result result = co_await transaction->execSqlCoro(insertSql, *hash, identity, token.Name, token.Description, expiresAtMicros, std::to_string(token.Permissions));
        if (result.affectedRows() == 0)
        {
            const drogon::orm::Result sameName = co_await transaction->execSqlCoro(findNameSql, identity, token.Name);
            co_return std::unexpected(sameName.empty() ? TokenCreateError::LimitReached : TokenCreateError::DuplicateName);
        }

        // The token must not be given out before it is certain to be stored
        const bool isCommitted = co_await CommitAwaiter(std::move(transaction));
        if (isCommitted)
        {
            co_return *secret;
        }
        m_Logger.Error("[tokens] Failed to commit a token for {}", identity);
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to store a token for {}: {}", identity, e.base().what());
    }

    co_return std::unexpected(TokenCreateError::Failed);
}

drogon::Task<std::optional<std::vector<UserToken>>> TokenRepository::FindTokens(uuids::uuid owner)
{
    const std::string identity = uuids::to_string(owner);
    const std::string selectSql = fmt::format("SELECT {} FROM tokens WHERE owner = $1::uuid ORDER BY name, token_hash", TOKEN_COLUMNS);

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(selectSql, identity);

        std::vector<UserToken> tokens;
        tokens.reserve(result.size());
        for (const drogon::orm::Row& row : result)
        {
            tokens.push_back(ReadToken(row, owner));
        }
        co_return tokens;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to read the tokens of {}: {}", identity, e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<std::expected<UserToken, TokenValidationError>> TokenRepository::ValidateToken(std::string token)
{
    if (!IsUserToken(token))
    {
        co_return std::unexpected(TokenValidationError::Invalid);
    }

    const std::optional<std::string> hash = HashUserToken(token);
    if (!hash.has_value())
    {
        m_Logger.Error("[tokens] Failed to hash a token");
        co_return std::unexpected(TokenValidationError::Failed);
    }

    // One statement checks the token and records its use, so it cannot expire or disappear in between
    const std::string validateSql = fmt::format("UPDATE tokens SET last_used = now() WHERE token_hash = $1 AND (expires_at IS NULL OR expires_at > now()) RETURNING owner, {}", TOKEN_COLUMNS);

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(validateSql, *hash);
        if (result.empty())
        {
            co_return std::unexpected(TokenValidationError::Invalid);
        }

        const std::optional<uuids::uuid> owner = uuids::uuid::from_string(result[0]["owner"].as<std::string>());
        if (owner.has_value())
        {
            co_return ReadToken(result[0], *owner);
        }
        m_Logger.Error("[tokens] A stored token has an owner that is not a UUID");
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to validate a token: {}", e.base().what());
    }

    co_return std::unexpected(TokenValidationError::Failed);
}

drogon::Task<TokenRemoveResult> TokenRepository::RemoveToken(uuids::uuid owner, std::string tokenHash)
{
    const std::string identity = uuids::to_string(owner);
    const std::string deleteSql = "DELETE FROM tokens WHERE owner = $1::uuid AND token_hash = $2";

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(deleteSql, identity, tokenHash);
        co_return result.affectedRows() > 0 ? TokenRemoveResult::Removed : TokenRemoveResult::NotFound;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to remove a token of {}: {}", identity, e.base().what());
    }

    co_return TokenRemoveResult::Failed;
}

drogon::Task<bool> TokenRepository::RemoveTokens(uuids::uuid owner)
{
    const char* const markSql =
        "INSERT INTO deleted_owners (owner) VALUES ($1::uuid) "
        "ON CONFLICT (owner) DO UPDATE SET started_at = now(), completed_at = NULL";
    co_return co_await MarkOwnerAndRemoveTokens(owner, markSql, "remove the tokens");
}

drogon::Task<bool> TokenRepository::CancelOwnerDeletion(uuids::uuid owner)
{
    const std::string identity = uuids::to_string(owner);
    const std::string deleteSql = "DELETE FROM deleted_owners WHERE owner = $1::uuid AND completed_at IS NULL";

    try
    {
        static_cast<void>(co_await m_Client->execSqlCoro(deleteSql, identity));
        co_return true;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to cancel the deletion of {}: {}", identity, e.base().what());
    }

    co_return false;
}

drogon::Task<bool> TokenRepository::CompleteOwnerDeletion(uuids::uuid owner)
{
    // Inserts too, because a simultaneous deletion that failed may have removed the mark
    const char* const markSql =
        "INSERT INTO deleted_owners (owner, completed_at) VALUES ($1::uuid, now()) "
        "ON CONFLICT (owner) DO UPDATE SET completed_at = now()";
    co_return co_await MarkOwnerAndRemoveTokens(owner, markSql, "complete the deletion");
}

drogon::Task<std::optional<std::vector<uuids::uuid>>> TokenRepository::FindCompletedDeletions(std::optional<uuids::uuid> after)
{
    const std::string selectSql = fmt::format(
        "SELECT owner FROM deleted_owners WHERE {} AND ($1::uuid IS NULL OR owner > $1::uuid) ORDER BY owner LIMIT $2::bigint",
        IsOlderThanMarkLifetime("completed_at"));
    std::optional<std::string> afterText;
    if (after.has_value())
    {
        afterText = uuids::to_string(*after);
    }

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(selectSql, afterText, std::to_string(m_DeletionPageSize));

        std::vector<uuids::uuid> owners;
        owners.reserve(result.size());
        for (const drogon::orm::Row& row : result)
        {
            const std::optional<uuids::uuid> owner = uuids::uuid::from_string(row["owner"].as<std::string>());
            if (!owner.has_value())
            {
                m_Logger.Error("[tokens] A deleted owner is not a UUID");
                co_return std::nullopt;
            }
            owners.push_back(*owner);
        }
        co_return owners;
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to read the completed deletions: {}", e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<std::optional<size_t>> TokenRepository::RemoveCompletedDeletion(uuids::uuid owner)
{
    const std::string identity = uuids::to_string(owner);
    const std::string deleteSql = fmt::format("DELETE FROM deleted_owners WHERE owner = $1::uuid AND {}", IsOlderThanMarkLifetime("completed_at"));

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(deleteSql, identity);
        co_return result.affectedRows();
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to remove the deletion mark of {}: {}", identity, e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<std::optional<size_t>> TokenRepository::RemoveUnfinishedDeletions()
{
    const std::string deleteSql = fmt::format("DELETE FROM deleted_owners WHERE completed_at IS NULL AND {}", IsOlderThanMarkLifetime("started_at"));

    try
    {
        const drogon::orm::Result result = co_await m_Client->execSqlCoro(deleteSql);
        co_return result.affectedRows();
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to remove unfinished deletion marks: {}", e.base().what());
    }

    co_return std::nullopt;
}

drogon::Task<bool> TokenRepository::MarkOwnerAndRemoveTokens(uuids::uuid owner, const char* markSql, const char* action)
{
    const std::string identity = uuids::to_string(owner);
    const std::string deleteSql = "DELETE FROM tokens WHERE owner = $1::uuid";

    try
    {
        std::shared_ptr<drogon::orm::Transaction> transaction = co_await m_Client->newTransactionCoro();
        transaction->setTimeout(QUERY_TIMEOUT_SECONDS);
        static_cast<void>(co_await transaction->execSqlCoro(LOCK_OWNER_SQL, identity));
        static_cast<void>(co_await transaction->execSqlCoro(markSql, identity));
        static_cast<void>(co_await transaction->execSqlCoro(deleteSql, identity));

        // The caller acts on the tokens being gone, so that must be certain
        const bool isCommitted = co_await CommitAwaiter(std::move(transaction));
        if (isCommitted)
        {
            co_return true;
        }
        m_Logger.Error("[tokens] Failed to commit while trying to {} of {}", action, identity);
    }
    catch (const drogon::orm::DrogonDbException& e)
    {
        m_Logger.Error("[tokens] Failed to {} of {}: {}", action, identity, e.base().what());
    }

    co_return false;
}

} // namespace QuikPush
