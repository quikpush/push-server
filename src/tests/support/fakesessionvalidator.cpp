// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/fakesessionvalidator.hpp>

#include <pushserver/auth/isessionvalidator.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <expected>
#include <string>

namespace QuikPush::Tests
{

drogon::Task<std::expected<uuids::uuid, SessionError>> FakeSessionValidator::ResolveUserId(std::string sessionToken)
{
    if (m_IsUnavailable)
    {
        co_return std::unexpected(SessionError::Unavailable);
    }

    const auto it = m_Sessions.find(sessionToken);
    if (it == m_Sessions.end())
    {
        co_return std::unexpected(SessionError::Invalid);
    }
    co_return it->second;
}

void FakeSessionValidator::AddSession(const std::string& sessionToken, const uuids::uuid& userId)
{
    m_Sessions.insert_or_assign(sessionToken, userId);
}

void FakeSessionValidator::SetUnavailable(bool isUnavailable)
{
    m_IsUnavailable = isUnavailable;
}

} // namespace QuikPush::Tests
