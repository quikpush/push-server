// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/httpsessionvalidator.hpp>

#include <pushserver/auth/isessionvalidator.hpp>
#include <pushserver/auth/sessionidentity.hpp>
#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>
#include <pushserver/utils/logger.hpp>

#include <drogon/HttpRequest.h>
#include <drogon/HttpTypes.h>
#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>
#include <trantor/net/EventLoopThreadPool.h>

#include <cstddef>
#include <expected>
#include <optional>

namespace QuikPush
{

namespace
{

constexpr size_t AUTH_CONNECTIONS = 16;
constexpr double AUTH_TIMEOUT_SECONDS = 5.0;

} // namespace

HttpSessionValidator::HttpSessionValidator(const Url& url, trantor::EventLoopThreadPool& loops, Logger& logger)
    : m_Path(url.Path)
    , m_Clients(url.Origin, AUTH_CONNECTIONS, loops)
    , m_Logger(logger)
{
}

drogon::Task<std::expected<uuids::uuid, SessionError>> HttpSessionValidator::ResolveUserId(std::string sessionToken)
{
    const drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
    request->setMethod(drogon::Post);
    request->setPathEncode(false);
    request->setPath(m_Path);
    request->addHeader("authorization", "Bearer " + sessionToken);

    const HttpResult response = co_await m_Clients.Send(request, AUTH_TIMEOUT_SECONDS);
    if (response.Status == 401 || response.Status == 403)
    {
        co_return std::unexpected(SessionError::Invalid);
    }

    if (response.Status == 0)
    {
        m_Logger.Error("[auth] The auth service did not answer: {}", response.Body);
        co_return std::unexpected(SessionError::Unavailable);
    }

    if (response.Status != 200)
    {
        m_Logger.Error("[auth] The auth service answered HTTP {}", response.Status);
        co_return std::unexpected(SessionError::Unavailable);
    }

    const std::optional<uuids::uuid> userId = ParseSessionIdentity(response.Body);
    if (!userId.has_value())
    {
        m_Logger.Error("[auth] The auth service accepted a session without a valid identity_id");
        co_return std::unexpected(SessionError::Unavailable);
    }

    co_return *userId;
}

} // namespace QuikPush
