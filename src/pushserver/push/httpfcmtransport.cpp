// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/httpfcmtransport.hpp>

#include <pushserver/net/httpclientpool.hpp>

#include <drogon/HttpRequest.h>
#include <drogon/HttpTypes.h>
#include <drogon/utils/coroutine.h>
#include <trantor/net/EventLoopThreadPool.h>

#include <cstddef>
#include <string>
#include <utility>

namespace QuikPush
{

namespace
{

constexpr size_t OAUTH_CONNECTIONS = 1; // PushServer runs one login at a time
constexpr size_t FCM_CONNECTIONS = 32;
constexpr double OAUTH_TIMEOUT_SECONDS = 10.0;
constexpr double FCM_TIMEOUT_SECONDS = 15.0;

drogon::HttpRequestPtr CreatePost(const std::string& path, drogon::ContentType contentType, std::string body)
{
    drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
    request->setMethod(drogon::Post);
    request->setPathEncode(false); // FCM's path has a ':' that must not be escaped
    request->setPath(path);
    request->setContentTypeCode(contentType);
    request->setBody(std::move(body));
    return request;
}

} // namespace

HttpFcmTransport::HttpFcmTransport(const std::string& oauthOrigin, const std::string& fcmOrigin, trantor::EventLoopThreadPool& loops)
    : m_OauthClients(oauthOrigin, OAUTH_CONNECTIONS, loops)
    , m_FcmClients(fcmOrigin, FCM_CONNECTIONS, loops)
{
}

drogon::Task<HttpResult> HttpFcmTransport::FetchAccessToken(std::string assertion)
{
    // A JWT holds only URL-safe Base64 and dots, so it needs no escaping
    std::string form = "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Ajwt-bearer&assertion=" + assertion;
    const drogon::HttpRequestPtr request = CreatePost("/token", drogon::CT_APPLICATION_X_FORM, std::move(form));
    co_return co_await m_OauthClients.Send(request, OAUTH_TIMEOUT_SECONDS);
}

drogon::Task<HttpResult> HttpFcmTransport::SendFcmMessage(std::string accessToken, std::string projectId, std::string payloadJson)
{
    const drogon::HttpRequestPtr request = CreatePost("/v1/projects/" + projectId + "/messages:send", drogon::CT_APPLICATION_JSON, std::move(payloadJson));
    request->addHeader("authorization", "Bearer " + accessToken);
    co_return co_await m_FcmClients.Send(request, FCM_TIMEOUT_SECONDS);
}

} // namespace QuikPush
