// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/auth/isessionvalidator.hpp>
#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>

#include <string>

namespace QuikPush
{

class Logger;

/**
 * @brief ISessionValidator that asks the configured auth service over HTTP.
 *
 * Sends an empty POST with "Authorization: Bearer <session token>". A 200 whose JSON body has an identity_id accepts
 * the session, 401 and 403 reject it, and anything else counts as the service being unavailable.
 */
class HttpSessionValidator final : public ISessionValidator
{
public:
    /**
     * @param url The auth service's URL.
     * @param loops Started event loops for the HTTP clients; they must outlive the validator.
     * @param logger Must outlive the validator.
     */
    HttpSessionValidator(const Url& url, trantor::EventLoopThreadPool& loops, Logger& logger);

    [[nodiscard]] drogon::Task<std::expected<uuids::uuid, SessionError>> ResolveUserId(std::string sessionToken) override;

private:
    std::string m_Path;
    HttpClientPool m_Clients;
    Logger& m_Logger;
};

} // namespace QuikPush
