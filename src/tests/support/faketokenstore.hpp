// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/itokenstore.hpp>

#include <cstddef>
#include <mutex>
#include <vector>

namespace QuikPush::Tests
{

/**
 * @brief In-memory ITokenStore that behaves like the tokens table. Thread-safe.
 */
class FakeTokenStore final : public ITokenStore
{
public:
    [[nodiscard]] drogon::Task<std::expected<std::string, TokenCreateError>> CreateToken(uuids::uuid owner, NewUserToken token) override;
    [[nodiscard]] drogon::Task<std::optional<std::vector<UserToken>>> FindTokens(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::expected<UserToken, TokenValidationError>> ValidateToken(std::string token) override;
    [[nodiscard]] drogon::Task<TokenRemoveResult> RemoveToken(uuids::uuid owner, std::string tokenHash) override;
    [[nodiscard]] drogon::Task<bool> RemoveTokens(uuids::uuid owner) override;

    /**
     * @brief Makes RemoveToken() fail from now on.
     */
    void SetRemoveFails(bool fails);

    /**
     * @brief Makes RemoveTokens() fail from now on.
     */
    void SetRemoveAllFails(bool fails);

    /**
     * @brief How often RemoveToken() was called.
     */
    [[nodiscard]] size_t RemoveCallCount() const;

private:
    mutable std::mutex m_Lock; // guards everything below
    bool m_RemoveAllFails = false;
    bool m_RemoveFails = false;
    size_t m_RemoveCallCount = 0;
    std::vector<UserToken> m_Tokens;
};

} // namespace QuikPush::Tests
