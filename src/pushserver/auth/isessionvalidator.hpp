// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <cstdint>
#include <expected>
#include <string>

namespace QuikPush
{

/**
 * @brief Why a session token could not be resolved to a user.
 */
enum class SessionError : uint8_t
{
    Invalid,    // the auth service rejected the token
    Unavailable // the auth service could not be asked or gave an unusable answer; the token may be fine
};

/**
 * @brief Resolves a client session token to the user that owns it.
 *
 * The production implementation asks the configured auth service; tests use an in-memory map.
 */
class ISessionValidator
{
public:
    virtual ~ISessionValidator() = default;

    /**
     * @brief Validates a session token.
     * @param sessionToken The token the client sent; it is never logged.
     * @return The user's id, or why there is none.
     */
    [[nodiscard]] virtual drogon::Task<std::expected<uuids::uuid, SessionError>> ResolveUserId(std::string sessionToken) = 0;
};

} // namespace QuikPush
