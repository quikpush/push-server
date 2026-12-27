// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

// Runs against a real Postgres when QUIKPUSH_TEST_PG_HOST is set, and is skipped otherwise. Every test uses fresh
// user ids, so tests do not see each other's rows.

#include <pushserver/auth/usertoken.hpp>
#include <pushserver/data/itokenstore.hpp>
#include <pushserver/data/pushdevicerepository.hpp>
#include <pushserver/data/token.hpp>
#include <pushserver/data/tokenrepository.hpp>
#include <pushserver/options.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <drogon/orm/DbClient.h>
#include <drogon/orm/Exception.h>
#include <drogon/orm/Result.h>
#include <drogon/utils/coroutine.h>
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
#include <vector>

namespace QuikPush::Tests
{

namespace
{

// The database sets some times with its own clock, which may differ a little from this one
constexpr std::chrono::seconds CLOCK_MARGIN(5);

// Postgres keeps microseconds, so expected times are cut to that precision before comparing
std::chrono::system_clock::time_point MicrosecondsAgo(std::chrono::microseconds age)
{
    return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now()) - age;
}

class TokenRepositoryFixture
{
protected:
    TokenRepositoryFixture()
        : m_Options(RequireTestDatabase())
        , m_Logger(LogLevel::Fatal)
        , m_Repository(std::make_unique<TokenRepository>(m_Options, m_Logger))
    {
        const std::expected<void, Error> created = m_Repository->CreateTable();
        INFO((created.has_value() ? std::string() : created.error().Message));
        REQUIRE(created.has_value());
    }

    [[nodiscard]] std::string Create(const uuids::uuid& owner, const NewUserToken& token)
    {
        const std::expected<std::string, TokenCreateError> created = drogon::sync_wait(m_Repository->CreateToken(owner, token));
        REQUIRE(created.has_value());
        return *created;
    }

    [[nodiscard]] TokenCreateError CreateError(const uuids::uuid& owner, const std::string& name)
    {
        const std::expected<std::string, TokenCreateError> created = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = name }));
        REQUIRE_FALSE(created.has_value());
        return created.error();
    }

    [[nodiscard]] std::vector<UserToken> Find(const uuids::uuid& owner)
    {
        const std::optional<std::vector<UserToken>> tokens = drogon::sync_wait(m_Repository->FindTokens(owner));
        REQUIRE(tokens.has_value());
        return *tokens;
    }

    [[nodiscard]] std::expected<UserToken, TokenValidationError> Validate(const std::string& token)
    {
        return drogon::sync_wait(m_Repository->ValidateToken(token));
    }

    [[nodiscard]] TokenRemoveResult Remove(const uuids::uuid& owner, const std::string& tokenHash)
    {
        return drogon::sync_wait(m_Repository->RemoveToken(owner, tokenHash));
    }

    Options::DatabaseConfig m_Options;
    Logger m_Logger;
    std::unique_ptr<TokenRepository> m_Repository;
};

/**
 * @brief For the tests of the cleanup, which reach the marks of all users. They take turns, also between test
 *        processes, so that none removes the old marks of another. Marks of other tests are too new to be reached.
 */
class DeletionMarkFixture : public TokenRepositoryFixture
{
protected:
    DeletionMarkFixture()
        : m_Client(drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1))
        , m_Turn(drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1))
    {
        static_cast<void>(m_Turn->execSqlSync("SELECT pg_advisory_lock(hashtextextended('deletion mark tests', 0))"));
    }

    ~DeletionMarkFixture()
    {
        m_Turn->closeAll(); // ends the session and with it the turn
        m_Client->closeAll();
    }

    DeletionMarkFixture(const DeletionMarkFixture&) = delete;
    DeletionMarkFixture& operator=(const DeletionMarkFixture&) = delete;
    DeletionMarkFixture(DeletionMarkFixture&&) = delete;
    DeletionMarkFixture& operator=(DeletionMarkFixture&&) = delete;

    /**
     * @brief A new user with a mark as if its deletion had started, and if isCompleted also completed, that long ago.
     */
    [[nodiscard]] uuids::uuid Mark(bool isCompleted, std::chrono::minutes age)
    {
        const uuids::uuid owner = NewUserId();
        REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));
        if (isCompleted)
        {
            REQUIRE(drogon::sync_wait(m_Repository->CompleteOwnerDeletion(owner)));
        }
        Age(owner, age);
        return owner;
    }

    void Age(const uuids::uuid& owner, std::chrono::minutes age)
    {
        const std::string updateSql =
            "UPDATE deleted_owners SET started_at = now() - $2::integer * INTERVAL '1 minute', "
            "completed_at = CASE WHEN completed_at IS NOT NULL THEN now() - $2::integer * INTERVAL '1 minute' END "
            "WHERE owner = $1::uuid";
        static_cast<void>(m_Client->execSqlSync(updateSql, uuids::to_string(owner), std::to_string(age.count())));
    }

    [[nodiscard]] bool IsMarked(const uuids::uuid& owner)
    {
        return !m_Client->execSqlSync("SELECT 1 FROM deleted_owners WHERE owner = $1::uuid", uuids::to_string(owner)).empty();
    }

    /**
     * @brief All pages of FindCompletedDeletions(), one after the other.
     */
    [[nodiscard]] std::vector<uuids::uuid> FindAll(size_t pageSize)
    {
        std::vector<uuids::uuid> owners;
        std::optional<uuids::uuid> last;
        for (;;)
        {
            const std::optional<std::vector<uuids::uuid>> page = drogon::sync_wait(m_Repository->FindCompletedDeletions(last));
            REQUIRE(page.has_value());
            if (page->empty())
            {
                return owners;
            }
            REQUIRE(page->size() <= pageSize);
            owners.insert(owners.end(), page->begin(), page->end());
            last = page->back();
        }
    }

    [[nodiscard]] std::optional<size_t> RemoveCompleted(const uuids::uuid& owner)
    {
        return drogon::sync_wait(m_Repository->RemoveCompletedDeletion(owner));
    }

    [[nodiscard]] std::optional<size_t> RemoveUnfinished()
    {
        return drogon::sync_wait(m_Repository->RemoveUnfinishedDeletions());
    }

    drogon::orm::DbClientPtr m_Client;

private:
    drogon::orm::DbClientPtr m_Turn;
};

} // namespace

TEST_CASE("TokenRepository::CreateTable fails when nothing listens at the configured address", "[database]")
{
    Options::DatabaseConfig options;
    options.Host = "127.0.0.1";
    options.Port = 1;
    options.Username = "nobody";
    options.Name = "nothing";
    options.Connections = 1;
    Logger logger(LogLevel::Fatal);
    TokenRepository repository(options, logger);

    CHECK_FALSE(repository.CreateTable().has_value());
}

TEST_CASE_METHOD(TokenRepositoryFixture, "The token repository keeps every field for a fresh instance", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::chrono::system_clock::time_point expiresAt = MicrosecondsAgo(-std::chrono::hours(2));
    const std::string secret = Create(owner, NewUserToken{ .Name = "ci", .Description = "For the build", .ExpiresAt = expiresAt, .Permissions = 65535 });

    m_Repository = std::make_unique<TokenRepository>(m_Options, m_Logger);
    REQUIRE(m_Repository->CreateTable().has_value());

    const std::vector<UserToken> tokens = Find(owner);
    REQUIRE(tokens.size() == 1);
    CHECK(tokens.front().TokenHash == HashUserToken(secret));
    CHECK(tokens.front().Owner == owner);
    CHECK(tokens.front().Name == "ci");
    CHECK(tokens.front().Description == "For the build");
    CHECK(tokens.front().ExpiresAt == expiresAt);
    CHECK_FALSE(tokens.front().LastUsed.has_value());
    CHECK(tokens.front().Permissions == 65535);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "The token repository records when a token was created and keeps that time", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::chrono::system_clock::time_point before = MicrosecondsAgo(CLOCK_MARGIN);
    const std::string secret = Create(owner, NewUserToken{ .Name = "ci" });
    const std::chrono::system_clock::time_point after = MicrosecondsAgo(-CLOCK_MARGIN);

    REQUIRE(Find(owner).size() == 1);
    const std::chrono::system_clock::time_point createdAt = Find(owner).front().CreatedAt;
    CHECK(createdAt >= before);
    CHECK(createdAt <= after);

    const std::expected<UserToken, TokenValidationError> validated = Validate(secret);

    REQUIRE(validated.has_value());
    CHECK(validated->CreatedAt == createdAt);
    CHECK(Find(owner).front().CreatedAt == createdAt);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "The token repository tells a missing description from an empty one", "[database]")
{
    const uuids::uuid owner = NewUserId();
    static_cast<void>(Create(owner, NewUserToken{ .Name = "a-missing" }));
    static_cast<void>(Create(owner, NewUserToken{ .Name = "b-empty", .Description = "" }));

    const std::vector<UserToken> tokens = Find(owner);
    REQUIRE(tokens.size() == 2);
    CHECK_FALSE(tokens[0].Description.has_value());
    CHECK_FALSE(tokens[0].ExpiresAt.has_value());
    CHECK(tokens[0].Permissions == 0);
    CHECK(tokens[1].Description == "");
}

TEST_CASE_METHOD(TokenRepositoryFixture, "The token repository keeps each user's tokens apart", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const uuids::uuid bob = NewUserId();
    static_cast<void>(Create(alice, NewUserToken{ .Name = "alice-token" }));
    static_cast<void>(Create(bob, NewUserToken{ .Name = "bob-token" }));

    REQUIRE(Find(alice).size() == 1);
    CHECK(Find(alice).front().Name == "alice-token");
    REQUIRE(Find(bob).size() == 1);
    CHECK(Find(bob).front().Name == "bob-token");
    CHECK(Find(NewUserId()).empty());
}

TEST_CASE_METHOD(TokenRepositoryFixture, "CreateToken refuses a name that the user already has and keeps the first token", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string first = Create(owner, NewUserToken{ .Name = "ci" });

    const std::expected<std::string, TokenCreateError> second = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = "ci" }));

    REQUIRE_FALSE(second.has_value());
    CHECK(second.error() == TokenCreateError::DuplicateName);
    CHECK(Find(owner).size() == 1);
    CHECK(Validate(first).has_value());
    static_cast<void>(Create(NewUserId(), NewUserToken{ .Name = "ci" }));
}

TEST_CASE_METHOD(TokenRepositoryFixture, "Only one of several simultaneous CreateToken calls with the same name succeeds", "[database]")
{
    constexpr size_t callCount = 8;
    m_Options.Connections = callCount;
    m_Repository = std::make_unique<TokenRepository>(m_Options, m_Logger);
    const uuids::uuid owner = NewUserId();

    std::atomic<size_t> created = 0;
    std::atomic<size_t> refused = 0;
    {
        std::latch start(callCount);
        std::vector<std::jthread> threads;
        threads.reserve(callCount);
        for (size_t i = 0; i < callCount; ++i)
        {
            threads.emplace_back([&] {
                start.arrive_and_wait();
                const std::expected<std::string, TokenCreateError> token = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = "ci" }));
                created += token.has_value() ? 1 : 0;
                refused += !token.has_value() && token.error() == TokenCreateError::DuplicateName ? 1 : 0;
            });
        }
    }

    CHECK(created == 1);
    CHECK(refused == callCount - 1);
    CHECK(Find(owner).size() == 1);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "CreateToken refuses a token over the limit until one is removed", "[database]")
{
    const uuids::uuid owner = NewUserId();
    for (size_t i = 0; i < MAX_TOKENS_PER_USER; ++i)
    {
        static_cast<void>(Create(owner, NewUserToken{ .Name = std::to_string(i) }));
    }

    const std::expected<std::string, TokenCreateError> refused = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = "extra" }));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == TokenCreateError::LimitReached);
    const std::expected<std::string, TokenCreateError> duplicate = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = "0" }));
    REQUIRE_FALSE(duplicate.has_value());
    CHECK(duplicate.error() == TokenCreateError::DuplicateName);
    CHECK(Find(owner).size() == MAX_TOKENS_PER_USER);

    static_cast<void>(Create(NewUserId(), NewUserToken{ .Name = "extra" })); // the limit is per user
    REQUIRE(Remove(owner, Find(owner).front().TokenHash) == TokenRemoveResult::Removed);
    static_cast<void>(Create(owner, NewUserToken{ .Name = "extra" }));
    CHECK(Find(owner).size() == MAX_TOKENS_PER_USER);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "Simultaneous CreateToken calls cannot exceed the limit", "[database]")
{
    constexpr size_t callCount = 8;
    constexpr size_t freePlaces = 3;
    m_Options.Connections = callCount;
    m_Repository = std::make_unique<TokenRepository>(m_Options, m_Logger);
    const uuids::uuid owner = NewUserId();
    for (size_t i = 0; i < MAX_TOKENS_PER_USER - freePlaces; ++i)
    {
        static_cast<void>(Create(owner, NewUserToken{ .Name = std::to_string(i) }));
    }

    std::atomic<size_t> created = 0;
    std::atomic<size_t> refused = 0;
    {
        std::latch start(callCount);
        std::vector<std::jthread> threads;
        threads.reserve(callCount);
        for (size_t i = 0; i < callCount; ++i)
        {
            threads.emplace_back([&, i] {
                start.arrive_and_wait();
                const std::expected<std::string, TokenCreateError> token = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = "extra-" + std::to_string(i) }));
                created += token.has_value() ? 1 : 0;
                refused += !token.has_value() && token.error() == TokenCreateError::LimitReached ? 1 : 0;
            });
        }
    }

    CHECK(created == freePlaces);
    CHECK(refused == callCount - freePlaces);
    CHECK(Find(owner).size() == MAX_TOKENS_PER_USER);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "RemoveTokens removes every token of the user and no other", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const uuids::uuid bob = NewUserId();
    const std::string first = Create(alice, NewUserToken{ .Name = "a" });
    const std::string second = Create(alice, NewUserToken{ .Name = "b" });
    const std::string kept = Create(bob, NewUserToken{ .Name = "a" });

    CHECK(drogon::sync_wait(m_Repository->RemoveTokens(alice)));
    CHECK(drogon::sync_wait(m_Repository->RemoveTokens(alice))); // nothing left is not a failure

    CHECK(Find(alice).empty());
    CHECK_FALSE(Validate(first).has_value());
    CHECK_FALSE(Validate(second).has_value());
    CHECK(Validate(kept).has_value());
}

TEST_CASE_METHOD(TokenRepositoryFixture, "ValidateToken returns the token and records its use", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string secret = Create(owner, NewUserToken{ .Name = "used", .ExpiresAt = MicrosecondsAgo(-std::chrono::hours(1)), .Permissions = 5 });
    static_cast<void>(Create(owner, NewUserToken{ .Name = "zz-unused" }));

    const std::expected<UserToken, TokenValidationError> validated = Validate(secret);

    REQUIRE(validated.has_value());
    CHECK(validated->Owner == owner);
    CHECK(validated->Name == "used");
    CHECK(validated->Permissions == 5);
    REQUIRE(validated->LastUsed.has_value());

    const std::vector<UserToken> tokens = Find(owner);
    REQUIRE(tokens.size() == 2);
    CHECK(tokens[0].LastUsed == validated->LastUsed);
    CHECK_FALSE(tokens[1].LastUsed.has_value());

    const std::expected<UserToken, TokenValidationError> validatedAgain = Validate(secret);
    REQUIRE(validatedAgain.has_value());
    CHECK(validatedAgain->LastUsed > validated->LastUsed);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "ValidateToken refuses an expired token and does not record its use", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string secret = Create(owner, NewUserToken{ .Name = "expired", .ExpiresAt = MicrosecondsAgo(std::chrono::seconds(1)) });

    const std::expected<UserToken, TokenValidationError> validated = Validate(secret);

    REQUIRE_FALSE(validated.has_value());
    CHECK(validated.error() == TokenValidationError::Invalid);
    REQUIRE(Find(owner).size() == 1);
    CHECK_FALSE(Find(owner).front().LastUsed.has_value());
}

TEST_CASE_METHOD(TokenRepositoryFixture, "ValidateToken refuses unknown and malformed tokens", "[database]")
{
    const std::string secret = Create(NewUserId(), NewUserToken{ .Name = "ci" });
    const std::optional<std::string> unknown = GenerateUserToken();
    const std::optional<std::string> hash = HashUserToken(secret);
    REQUIRE(unknown.has_value());
    REQUIRE(hash.has_value());

    for (const std::string& token : { *unknown, *hash, std::string(), std::string("' OR true --"), secret + "a" })
    {
        const std::expected<UserToken, TokenValidationError> validated = Validate(token);
        REQUIRE_FALSE(validated.has_value());
        CHECK(validated.error() == TokenValidationError::Invalid);
    }
}

TEST_CASE_METHOD(TokenRepositoryFixture, "RemoveToken removes only the named token, which stops working", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string removed = Create(owner, NewUserToken{ .Name = "a-removed" });
    const std::string kept = Create(owner, NewUserToken{ .Name = "b-kept" });
    const std::string removedHash = Find(owner).front().TokenHash;

    CHECK(Remove(owner, removedHash) == TokenRemoveResult::Removed);
    CHECK(Remove(owner, removedHash) == TokenRemoveResult::NotFound);

    const std::expected<UserToken, TokenValidationError> validated = Validate(removed);
    REQUIRE_FALSE(validated.has_value());
    CHECK(validated.error() == TokenValidationError::Invalid);
    CHECK(Validate(kept).has_value());
    REQUIRE(Find(owner).size() == 1);
    CHECK(Find(owner).front().Name == "b-kept");
}

TEST_CASE_METHOD(TokenRepositoryFixture, "RemoveToken does not remove another user's token", "[database]")
{
    const uuids::uuid alice = NewUserId();
    const std::string secret = Create(alice, NewUserToken{ .Name = "ci" });

    CHECK(Remove(NewUserId(), Find(alice).front().TokenHash) == TokenRemoveResult::NotFound);

    CHECK(Validate(secret).has_value());
}

TEST_CASE_METHOD(TokenRepositoryFixture, "RemoveToken finds nothing for text that is not a stored hash", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string secret = Create(owner, NewUserToken{ .Name = "ci" });

    for (const std::string& text : { secret, std::string(), std::string("' OR true --") })
    {
        CHECK(Remove(owner, text) == TokenRemoveResult::NotFound);
    }

    CHECK(Find(owner).size() == 1);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "The tokens table never holds the token itself and rejects a duplicate hash", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string secret = Create(owner, NewUserToken{ .Name = "ci" });
    const drogon::orm::DbClientPtr client = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);

    const drogon::orm::Result rows = client->execSqlSync("SELECT tokens::text AS content FROM tokens WHERE owner = $1::uuid", uuids::to_string(owner));
    REQUIRE(rows.size() == 1);
    CHECK_FALSE(rows[0]["content"].as<std::string>().contains(secret));

    // Not even for another owner, because a token must lead to exactly one user
    const std::string copySql = "INSERT INTO tokens (token_hash, owner, name) SELECT token_hash, $2::uuid, name FROM tokens WHERE owner = $1::uuid";
    CHECK_THROWS_AS(client->execSqlSync(copySql, uuids::to_string(owner), uuids::to_string(NewUserId())), drogon::orm::DrogonDbException);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "The token repository reports a blocked table as a failure and recovers", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const std::string secret = Create(owner, NewUserToken{ .Name = "ci" });

    const drogon::orm::DbClientPtr blocker = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = blocker->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE tokens IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(drogon::sync_wait(m_Repository->FindTokens(owner)).has_value());
        const std::expected<std::string, TokenCreateError> blocked = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = "blocked" }));
        REQUIRE_FALSE(blocked.has_value());
        CHECK(blocked.error() == TokenCreateError::Failed);
        CHECK_FALSE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));
        const std::expected<UserToken, TokenValidationError> validated = Validate(secret);
        REQUIRE_FALSE(validated.has_value());
        CHECK(validated.error() == TokenValidationError::Failed);
        CHECK(Remove(owner, *HashUserToken(secret)) == TokenRemoveResult::Failed);
    }

    CHECK(Validate(secret).has_value());
    CHECK(Find(owner).size() == 1);
    static_cast<void>(Create(owner, NewUserToken{ .Name = "after" })); // the failed RemoveTokens left no mark
}

TEST_CASE_METHOD(TokenRepositoryFixture, "CreateToken refuses a user after RemoveTokens until the deletion is cancelled", "[database]")
{
    const uuids::uuid owner = NewUserId();
    static_cast<void>(Create(owner, NewUserToken{ .Name = "ci" }));

    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));

    CHECK(CreateError(owner, "ci") == TokenCreateError::OwnerDeleted);
    CHECK(Find(owner).empty());
    static_cast<void>(Create(NewUserId(), NewUserToken{ .Name = "ci" })); // other users are not affected

    REQUIRE(drogon::sync_wait(m_Repository->CancelOwnerDeletion(owner)));
    static_cast<void>(Create(owner, NewUserToken{ .Name = "ci" }));
    CHECK(Find(owner).size() == 1);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "A completed deletion cannot be cancelled", "[database]")
{
    const uuids::uuid owner = NewUserId();
    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));
    REQUIRE(drogon::sync_wait(m_Repository->CompleteOwnerDeletion(owner)));

    CHECK(drogon::sync_wait(m_Repository->CancelOwnerDeletion(owner)));

    CHECK(CreateError(owner, "ci") == TokenCreateError::OwnerDeleted);
    CHECK(Find(owner).empty());
}

TEST_CASE_METHOD(TokenRepositoryFixture, "CompleteOwnerDeletion marks an unmarked user and removes their tokens", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const uuids::uuid other = NewUserId();
    const std::string secret = Create(owner, NewUserToken{ .Name = "ci" });
    static_cast<void>(Create(other, NewUserToken{ .Name = "ci" }));

    REQUIRE(drogon::sync_wait(m_Repository->CompleteOwnerDeletion(owner)));

    CHECK(Find(owner).empty());
    CHECK_FALSE(Validate(secret).has_value());
    CHECK(CreateError(owner, "ci") == TokenCreateError::OwnerDeleted);
    CHECK(Find(other).size() == 1);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "A deletion that succeeds after a simultaneous one failed leaves no token", "[database]")
{
    const uuids::uuid owner = NewUserId();
    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner))); // deletion A
    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner))); // deletion B
    REQUIRE(drogon::sync_wait(m_Repository->CancelOwnerDeletion(owner))); // B fails
    static_cast<void>(Create(owner, NewUserToken{ .Name = "ci" }));

    REQUIRE(drogon::sync_wait(m_Repository->CompleteOwnerDeletion(owner))); // A succeeds

    CHECK(Find(owner).empty());
    CHECK(CreateError(owner, "ci") == TokenCreateError::OwnerDeleted);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "A second RemoveTokens marks the user anew as not completed", "[database]")
{
    const uuids::uuid owner = NewUserId();
    const drogon::orm::DbClientPtr client = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    const std::string selectSql = "SELECT completed_at IS NOT NULL AS is_completed FROM deleted_owners WHERE owner = $1::uuid";

    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));
    REQUIRE(drogon::sync_wait(m_Repository->CompleteOwnerDeletion(owner)));
    drogon::orm::Result rows = client->execSqlSync(selectSql, uuids::to_string(owner));
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["is_completed"].as<bool>());

    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));
    rows = client->execSqlSync(selectSql, uuids::to_string(owner));
    REQUIRE(rows.size() == 1);
    CHECK_FALSE(rows[0]["is_completed"].as<bool>());
}

TEST_CASE_METHOD(TokenRepositoryFixture, "A deleted user is refused as such even with a taken name or a full list", "[database]")
{
    const uuids::uuid owner = NewUserId();
    for (size_t i = 0; i < MAX_TOKENS_PER_USER; ++i)
    {
        static_cast<void>(Create(owner, NewUserToken{ .Name = std::to_string(i) }));
    }
    // Only the mark, because RemoveTokens would also remove the tokens
    const drogon::orm::DbClientPtr client = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    static_cast<void>(client->execSqlSync("INSERT INTO deleted_owners (owner) VALUES ($1::uuid)", uuids::to_string(owner)));

    CHECK(CreateError(owner, "0") == TokenCreateError::OwnerDeleted);
    CHECK(CreateError(owner, "extra") == TokenCreateError::OwnerDeleted);
}

TEST_CASE_METHOD(TokenRepositoryFixture, "A blocked deleted_owners table makes the deletion writes fail", "[database]")
{
    const uuids::uuid owner = NewUserId();
    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));

    const drogon::orm::DbClientPtr blocker = drogon::orm::DbClient::newPgClient(BuildConnectionString(m_Options), 1);
    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = blocker->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE deleted_owners IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(drogon::sync_wait(m_Repository->CancelOwnerDeletion(owner)));
        CHECK_FALSE(drogon::sync_wait(m_Repository->CompleteOwnerDeletion(owner)));
    }
}

TEST_CASE_METHOD(TokenRepositoryFixture, "No token is left when CreateToken runs at the same time as RemoveTokens", "[database]")
{
    constexpr size_t creatorCount = 4;
    constexpr size_t ownerCount = 40;
    m_Options.Connections = creatorCount + 1;
    m_Repository = std::make_unique<TokenRepository>(m_Options, m_Logger);

    size_t created = 0;
    size_t refused = 0;
    for (size_t round = 0; round < ownerCount; ++round)
    {
        const uuids::uuid owner = NewUserId();
        // The removal waits for this many creates, so that it meets them at different points
        const size_t createsBefore = round % creatorCount;
        std::atomic<size_t> finished = 0;
        std::atomic<size_t> roundCreated = 0;
        std::atomic<size_t> roundRefused = 0;
        bool isRemoved = false;
        {
            std::latch start(creatorCount + 1);
            std::vector<std::jthread> threads;
            threads.reserve(creatorCount + 1);
            for (size_t i = 0; i < creatorCount; ++i)
            {
                threads.emplace_back([&, i] {
                    start.arrive_and_wait();
                    const std::expected<std::string, TokenCreateError> token = drogon::sync_wait(m_Repository->CreateToken(owner, NewUserToken{ .Name = std::to_string(i) }));
                    roundCreated += token.has_value() ? 1 : 0;
                    roundRefused += !token.has_value() && token.error() == TokenCreateError::OwnerDeleted ? 1 : 0;
                    ++finished;
                    finished.notify_all();
                });
            }
            threads.emplace_back([&] {
                start.arrive_and_wait();
                for (size_t seen = finished.load(); seen < createsBefore; seen = finished.load())
                {
                    finished.wait(seen);
                }
                isRemoved = drogon::sync_wait(m_Repository->RemoveTokens(owner));
            });
        }

        CAPTURE(round);
        REQUIRE(isRemoved);
        REQUIRE(roundCreated + roundRefused == creatorCount);
        REQUIRE(Find(owner).empty());
        created += roundCreated;
        refused += roundRefused;
    }

    // Both orders happened, or the test showed nothing
    CHECK(created > 0);
    CHECK(refused > 0);
}

TEST_CASE_METHOD(DeletionMarkFixture, "Only deletions completed over an hour ago are found and removed", "[database]")
{
    const uuids::uuid old = Mark(true, std::chrono::minutes(61));
    const uuids::uuid recent = Mark(true, std::chrono::minutes(59));
    const uuids::uuid unfinished = Mark(false, std::chrono::minutes(600));

    const std::vector<uuids::uuid> found = FindAll(DELETION_PAGE_SIZE);
    CHECK(std::ranges::count(found, old) == 1);
    CHECK(std::ranges::count(found, recent) == 0);
    CHECK(std::ranges::count(found, unfinished) == 0);

    CHECK(RemoveCompleted(recent) == 0);
    CHECK(RemoveCompleted(unfinished) == 0);
    CHECK(RemoveCompleted(old) == 1);
    CHECK(RemoveCompleted(old) == 0);
    CHECK(IsMarked(recent));
    CHECK(IsMarked(unfinished));
    CHECK_FALSE(IsMarked(old));
}

TEST_CASE_METHOD(DeletionMarkFixture, "Unfinished deletions are removed once they started over an hour ago", "[database]")
{
    const uuids::uuid old = Mark(false, std::chrono::minutes(61));
    const uuids::uuid recent = Mark(false, std::chrono::minutes(59));
    const uuids::uuid completed = Mark(true, std::chrono::minutes(600));

    const std::optional<size_t> removed = RemoveUnfinished();

    REQUIRE(removed.has_value());
    CHECK(*removed >= 1);
    CHECK_FALSE(IsMarked(old));
    CHECK(IsMarked(recent));
    CHECK(IsMarked(completed));
    CHECK(CreateError(recent, "ci") == TokenCreateError::OwnerDeleted);
    static_cast<void>(Create(old, NewUserToken{ .Name = "ci" }));
}

TEST_CASE_METHOD(DeletionMarkFixture, "A mark that a new deletion refreshed after it was found stays", "[database]")
{
    const uuids::uuid owner = Mark(true, std::chrono::minutes(61));
    REQUIRE(std::ranges::count(FindAll(DELETION_PAGE_SIZE), owner) == 1);

    REQUIRE(drogon::sync_wait(m_Repository->RemoveTokens(owner)));
    CHECK(RemoveCompleted(owner) == 0);
    CHECK(RemoveUnfinished().has_value());
    CHECK(IsMarked(owner));

    REQUIRE(drogon::sync_wait(m_Repository->CompleteOwnerDeletion(owner)));
    CHECK(RemoveCompleted(owner) == 0);
    CHECK(IsMarked(owner));
}

TEST_CASE_METHOD(DeletionMarkFixture, "A removal that meets a refresh not yet committed leaves the mark", "[database]")
{
    const bool isCompleted = GENERATE(false, true);
    CAPTURE(isCompleted);
    const uuids::uuid owner = Mark(isCompleted, std::chrono::minutes(61));
    std::optional<size_t> removed;
    std::jthread removal;
    {
        const std::shared_ptr<drogon::orm::Transaction> refresh = m_Client->newTransaction();
        const std::string backend = refresh->execSqlSync("SELECT pg_backend_pid()")[0][0].as<std::string>();
        static_cast<void>(refresh->execSqlSync("UPDATE deleted_owners SET started_at = now(), completed_at = NULL WHERE owner = $1::uuid", uuids::to_string(owner)));
        removal = std::jthread([&] { removed = isCompleted ? RemoveCompleted(owner) : RemoveUnfinished(); });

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
        CHECK(isBlocking);
    }
    removal.join();

    CHECK(removed.has_value());
    CHECK(IsMarked(owner));
}

TEST_CASE_METHOD(DeletionMarkFixture, "Completed deletions are given in pages that together hold all of them", "[database]")
{
    constexpr size_t pageSize = 2;
    std::vector<uuids::uuid> owners;
    owners.reserve(5);
    for (int i = 0; i < 5; ++i)
    {
        owners.push_back(Mark(true, std::chrono::minutes(61)));
    }
    m_Repository = std::make_unique<TokenRepository>(m_Options, m_Logger, pageSize);

    const std::vector<uuids::uuid> found = FindAll(pageSize);

    CHECK(std::is_sorted(found.begin(), found.end()));
    for (const uuids::uuid& owner : owners)
    {
        CHECK(std::ranges::count(found, owner) == 1);
        CHECK(RemoveCompleted(owner) == 1);
    }
}

TEST_CASE_METHOD(DeletionMarkFixture, "Several instances can remove the same marks at once", "[database]")
{
    constexpr size_t instanceCount = 6;
    const uuids::uuid completed = Mark(true, std::chrono::minutes(61));
    const uuids::uuid unfinished = Mark(false, std::chrono::minutes(61));
    std::vector<std::unique_ptr<TokenRepository>> instances;
    instances.reserve(instanceCount);
    for (size_t i = 0; i < instanceCount; ++i)
    {
        instances.push_back(std::make_unique<TokenRepository>(m_Options, m_Logger));
    }

    std::atomic<size_t> succeeded = 0;
    std::atomic<size_t> completedRemoved = 0;
    {
        std::latch start(instanceCount);
        std::vector<std::jthread> threads;
        threads.reserve(instanceCount);
        for (const std::unique_ptr<TokenRepository>& instance : instances)
        {
            threads.emplace_back([&, repository = instance.get()] {
                start.arrive_and_wait();
                const std::optional<size_t> first = drogon::sync_wait(repository->RemoveCompletedDeletion(completed));
                const std::optional<size_t> second = drogon::sync_wait(repository->RemoveUnfinishedDeletions());
                completedRemoved += first.value_or(0);
                succeeded += first.has_value() && second.has_value() ? 1 : 0;
            });
        }
    }

    CHECK(succeeded == instanceCount);
    CHECK(completedRemoved == 1);
    CHECK_FALSE(IsMarked(completed));
    CHECK_FALSE(IsMarked(unfinished));
}

TEST_CASE_METHOD(DeletionMarkFixture, "Cleaning up deletion marks fails while their table is blocked and recovers", "[database]")
{
    const uuids::uuid owner = Mark(true, std::chrono::minutes(61));
    {
        const std::shared_ptr<drogon::orm::Transaction> transaction = m_Client->newTransaction();
        static_cast<void>(transaction->execSqlSync("LOCK TABLE deleted_owners IN ACCESS EXCLUSIVE MODE"));

        CHECK_FALSE(drogon::sync_wait(m_Repository->FindCompletedDeletions(std::nullopt)).has_value());
        CHECK_FALSE(RemoveCompleted(owner).has_value());
        CHECK_FALSE(RemoveUnfinished().has_value());
    }

    CHECK(RemoveCompleted(owner) == 1);
}

TEST_CASE("Cleaning up deletion marks fails when the database cannot be reached", "[database]")
{
    Options::DatabaseConfig options;
    options.Host = "127.0.0.1";
    options.Port = 1;
    options.Username = "nobody";
    options.Name = "nothing";
    options.Connections = 1;
    Logger logger(LogLevel::Fatal);
    TokenRepository repository(options, logger);

    CHECK_FALSE(drogon::sync_wait(repository.FindCompletedDeletions(std::nullopt)).has_value());
    CHECK_FALSE(drogon::sync_wait(repository.RemoveCompletedDeletion(NewUserId())).has_value());
    CHECK_FALSE(drogon::sync_wait(repository.RemoveUnfinishedDeletions()).has_value());
}

} // namespace QuikPush::Tests
