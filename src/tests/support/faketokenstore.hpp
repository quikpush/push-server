// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/itokenstore.hpp>

#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace QuikPush::Tests
{

/**
 * @brief In-memory ITokenStore that behaves like the tokens and deleted_owners tables. Thread-safe.
 */
class FakeTokenStore final : public ITokenStore
{
public:
    [[nodiscard]] drogon::Task<std::expected<std::string, TokenCreateError>> CreateToken(uuids::uuid owner, NewUserToken token) override;
    [[nodiscard]] drogon::Task<std::optional<std::vector<UserToken>>> FindTokens(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::expected<UserToken, TokenValidationError>> ValidateToken(std::string token) override;
    [[nodiscard]] drogon::Task<TokenRemoveResult> RemoveToken(uuids::uuid owner, std::string tokenHash) override;
    [[nodiscard]] drogon::Task<bool> RemoveTokens(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<bool> CancelOwnerDeletion(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<bool> CompleteOwnerDeletion(uuids::uuid owner) override;

    /**
     * @brief Makes ValidateToken() fail from now on.
     */
    void SetValidateFails(bool fails);

    /**
     * @brief Makes RemoveToken() fail from now on.
     */
    void SetRemoveFails(bool fails);

    /**
     * @brief Makes RemoveTokens() fail from now on.
     */
    void SetRemoveAllFails(bool fails);

    /**
     * @brief Makes CancelOwnerDeletion() fail from now on.
     */
    void SetCancelDeletionFails(bool fails);

    /**
     * @brief Makes CompleteOwnerDeletion() fail from now on.
     */
    void SetCompleteDeletionFails(bool fails);

    /**
     * @brief Calls this at the start of every CancelOwnerDeletion() and CompleteOwnerDeletion().
     */
    void SetOnDeletionWrite(std::function<void()> onWrite);

    /**
     * @brief Whether the user is marked, so CreateToken() refuses them.
     */
    [[nodiscard]] bool IsOwnerDeleted(uuids::uuid owner) const;

    /**
     * @brief Whether the user is marked and CompleteOwnerDeletion() was recorded.
     */
    [[nodiscard]] bool IsDeletionCompleted(uuids::uuid owner) const;

    /**
     * @brief How often RemoveToken() was called.
     */
    [[nodiscard]] size_t RemoveCallCount() const;

private:
    mutable std::mutex m_Lock; // guards everything below
    bool m_ValidateFails = false;
    bool m_RemoveAllFails = false;
    bool m_RemoveFails = false;
    bool m_CancelDeletionFails = false;
    bool m_CompleteDeletionFails = false;
    size_t m_RemoveCallCount = 0;
    std::function<void()> m_OnDeletionWrite;
    std::map<uuids::uuid, bool> m_DeletedOwners; // the value says whether the deletion completed
    std::vector<UserToken> m_Tokens;
};

} // namespace QuikPush::Tests
