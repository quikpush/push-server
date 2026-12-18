// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/auth/isessionvalidator.hpp>

#include <map>
#include <string>

namespace QuikPush::Tests
{

/**
 * @brief ISessionValidator backed by a map from token to user; unknown tokens are invalid sessions.
 *
 * Set it up before the server under test uses it; it is not locked.
 */
class FakeSessionValidator final : public ISessionValidator
{
public:
    [[nodiscard]] drogon::Task<std::expected<uuids::uuid, SessionError>> ResolveUserId(std::string sessionToken) override;

    void AddSession(const std::string& sessionToken, const uuids::uuid& userId);

    /**
     * @brief Makes every token fail as if the auth service were down.
     */
    void SetUnavailable(bool isUnavailable);

private:
    std::map<std::string, uuids::uuid> m_Sessions;
    bool m_IsUnavailable = false;
};

} // namespace QuikPush::Tests
