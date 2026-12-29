// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/token.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace QuikPush
{

/**
 * @brief How many tokens a user can have, expired ones included.
 */
constexpr size_t MAX_TOKENS_PER_USER = 100;

/**
 * @brief How long the mark of ITokenStore::RemoveTokens() stays before the cleanup may remove it. Long enough that
 *        requests which were in progress when the account was deleted have finished.
 */
constexpr std::chrono::hours DELETION_MARK_LIFETIME{ 1 };

/**
 * @brief One stored token. The token itself is not kept, only its hash.
 */
struct UserToken
{
    std::string TokenHash; // see HashUserToken()
    uuids::uuid Owner{}; // the identity id
    std::string Name;
    std::optional<std::string> Description{};
    std::chrono::system_clock::time_point CreatedAt{}; // set by the store
    std::optional<std::chrono::system_clock::time_point> ExpiresAt{}; // never expires when empty
    std::optional<std::chrono::system_clock::time_point> LastUsed{}; // empty until the token is first validated
    uint16_t Permissions = 0;
};

/**
 * @brief Why ITokenStore::CreateToken did not create a token.
 */
enum class TokenCreateError : uint8_t
{
    DuplicateName, // the user already has a token with this name
    LimitReached, // the user already has MAX_TOKENS_PER_USER tokens
    Failed,
    OwnerDeleted // the user's account is being or has been deleted; takes precedence over DuplicateName and LimitReached
};

/**
 * @brief Why ITokenStore::ValidateToken did not accept a token.
 */
enum class TokenValidationError : uint8_t
{
    Invalid, // malformed, unknown or expired
    Failed // the store could not be read, so the token may still be valid
};

/**
 * @brief What ITokenStore::RemoveToken did.
 */
enum class TokenRemoveResult : uint8_t
{
    Removed,
    NotFound,
    Failed
};

/**
 * @brief Tokens that users generate, shared by every server instance.
 *
 * Calls may come from several threads at once.
 */
class ITokenStore
{
public:
    virtual ~ITokenStore() = default;

    /**
     * @brief Generates a token for a user and stores its hash. The store itself refuses a name that the user already
     *        has, a token over the limit and a user marked by RemoveTokens(), so simultaneous calls cannot get around
     *        any of these rules.
     * @return The token. It cannot be read again later, and it is a secret: never log it.
     */
    [[nodiscard]] virtual drogon::Task<std::expected<std::string, TokenCreateError>> CreateToken(uuids::uuid owner, NewUserToken token) = 0;

    /**
     * @brief Lists the tokens of a user, expired ones included, ordered by name.
     * @return The tokens, empty when there are none, or std::nullopt when the store could not be read.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<std::vector<UserToken>>> FindTokens(uuids::uuid owner) = 0;

    /**
     * @brief Checks a token that a caller presented and, when it is valid, sets its last-used time to now.
     * @param token The token itself, not its hash.
     * @return The stored token, which names the owner and the permissions.
     */
    [[nodiscard]] virtual drogon::Task<std::expected<UserToken, TokenValidationError>> ValidateToken(std::string token) = 0;

    /**
     * @brief Removes one token of a user, which stops working at once.
     * @param tokenHash The hash from UserToken, not the token itself.
     * @return NotFound also when the token belongs to another user.
     */
    [[nodiscard]] virtual drogon::Task<TokenRemoveResult> RemoveToken(uuids::uuid owner, std::string tokenHash) = 0;

    /**
     * @brief Removes every token of a user, which stop working at once, and in the same step marks the user as being
     *        deleted, so that CreateToken() refuses them. CancelOwnerDeletion() removes the mark unless
     *        CompleteOwnerDeletion() has recorded it as completed. A user who is already marked is marked anew, as not
     *        completed, even if the mark was completed.
     * @return Whether it worked, also when there was nothing to remove. On false nothing was changed.
     */
    [[nodiscard]] virtual drogon::Task<bool> RemoveTokens(uuids::uuid owner) = 0;

    /**
     * @brief Removes the mark of RemoveTokens(), for an account that was kept, so the user can create tokens again.
     *        The removed tokens stay removed. A completed mark stays, because that account is gone.
     * @return Whether the write worked, also when there was nothing to remove.
     */
    [[nodiscard]] virtual drogon::Task<bool> CancelOwnerDeletion(uuids::uuid owner) = 0;

    /**
     * @brief Records that the account of a user is gone, so CreateToken() refuses them from now on. In the same step
     *        marks the user if they are not marked and removes any token of theirs, because a simultaneous deletion
     *        that failed may have lifted the mark.
     * @return Whether it worked. On false nothing was changed.
     */
    [[nodiscard]] virtual drogon::Task<bool> CompleteOwnerDeletion(uuids::uuid owner) = 0;

    /**
     * @brief Finds users whose deletion was completed more than DELETION_MARK_LIFETIME ago, by the store's clock. One
     *        call gives only so many, ordered by id.
     * @param after Only ids after this one are given; pass the last one of the previous call to get the next ones.
     * @return The ids, empty when there are no more, or std::nullopt when the store could not be read.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<std::vector<uuids::uuid>>> FindCompletedDeletions(std::optional<uuids::uuid> after) = 0;

    /**
     * @brief Removes the mark of a user whose deletion was completed more than DELETION_MARK_LIFETIME ago. The age is
     *        checked again while removing, because a new deletion may have refreshed the mark.
     * @return How many marks were removed, 0 or 1, or std::nullopt when the store failed.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<size_t>> RemoveCompletedDeletion(uuids::uuid owner) = 0;

    /**
     * @brief Removes the marks of all deletions that started more than DELETION_MARK_LIFETIME ago and were never
     *        completed or cancelled, so that those users can create tokens again.
     * @return How many marks were removed, or std::nullopt when the store failed.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<size_t>> RemoveUnfinishedDeletions() = 0;
};

} // namespace QuikPush
