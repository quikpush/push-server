// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/httpapi.hpp>

#include <pushserver/utils/logger.hpp>
#include <pushserver/utils/secret.hpp>

#include <nlohmann/json.hpp>

#include <exception>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

namespace QuikPush
{

namespace
{

constexpr size_t MAX_BODY_BYTES = 65536;
constexpr size_t MAX_BEARER_TOKEN_LENGTH = 8192;

drogon::HttpResponsePtr CreateJsonResponse(drogon::HttpStatusCode status, const nlohmann::json& body)
{
    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse(status, drogon::CT_APPLICATION_JSON);
    response->setBody(body.dump());
    return response;
}

drogon::HttpResponsePtr CreateErrorResponse(drogon::HttpStatusCode status, std::string_view message)
{
    nlohmann::json body;
    body["error"] = message;
    return CreateJsonResponse(status, body);
}

drogon::HttpResponsePtr CreateStatusResponse(drogon::HttpStatusCode status, std::string_view message)
{
    nlohmann::json body;
    body["status"] = message;
    return CreateJsonResponse(status, body);
}

drogon::HttpResponsePtr CreateUnauthorizedResponse(std::string_view message)
{
    drogon::HttpResponsePtr response = CreateErrorResponse(drogon::k401Unauthorized, message);
    response->addHeader("WWW-Authenticate", "Bearer");
    return response;
}

drogon::HttpResponsePtr CreateNoContentResponse()
{
    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(drogon::k204NoContent);
    return response;
}

/**
 * @brief Picks the session token: the Authorization header wins over the body.
 * @return The token, or std::nullopt when there is none or it could not be passed on in a header.
 */
std::optional<std::string> ChooseSessionToken(const drogon::HttpRequestPtr& request, const std::optional<std::string>& bodyToken)
{
    const std::optional<std::string> headerToken = ReadBearerToken(request->getHeader("authorization"));
    if (!headerToken.has_value())
    {
        return bodyToken;
    }

    return IsWellFormedToken(*headerToken, MAX_BEARER_TOKEN_LENGTH) ? headerToken : std::nullopt;
}

} // namespace

HttpApi::HttpApi(std::shared_ptr<PushServer> pushServer, std::string apiKey, size_t maxPendingSends, Logger& logger)
    : m_PushServer(std::move(pushServer))
    , m_ApiKey(std::move(apiKey))
    , m_Sends(maxPendingSends)
    , m_DeviceRequests(maxPendingSends)
    , m_Logger(logger)
{
}

void HttpApi::Register(drogon::HttpAppFramework& app)
{
    // Equal limits keep bodies, which hold tokens, from ever being buffered in a temporary file
    app.setClientMaxBodySize(MAX_BODY_BYTES);
    app.setClientMaxMemoryBodySize(MAX_BODY_BYTES);
    app.enableServerHeader(false);

    const std::function<drogon::HttpResponsePtr(drogon::HttpStatusCode)> createErrorPage = [](drogon::HttpStatusCode status) { return CreateErrorResponse(status, drogon::statusCodeToString(status)); };
    app.setCustomErrorHandler(std::function<drogon::HttpResponsePtr(drogon::HttpStatusCode)>(createErrorPage));

    // Moved in below, because Drogon keeps a mere reference to a handler that is passed as an lvalue
    auto subscribe = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return Subscribe(std::move(request)); };
    auto unsubscribe = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return Unsubscribe(std::move(request)); };
    auto send = [this](drogon::HttpRequestPtr request, std::string userId) -> drogon::Task<drogon::HttpResponsePtr> { return Send(std::move(request), std::move(userId)); };
    auto health = [](const drogon::HttpRequestPtr& /*request*/, std::function<void(const drogon::HttpResponsePtr&)>&& callback) { callback(CreateStatusResponse(drogon::k200OK, "ok")); };

    app.registerHandler("/v1/devices", std::move(subscribe), { drogon::Put });
    app.registerHandler("/v1/devices", std::move(unsubscribe), { drogon::Delete });
    app.registerHandler("/v1/users/{user-id}/messages", std::move(send), { drogon::Post });
    app.registerHandler("/health", std::move(health), { drogon::Get });
}

void HttpApi::Close()
{
    m_Sends.Close();
    m_DeviceRequests.Close();
}

size_t HttpApi::ActiveCount() const
{
    return m_Sends.ActiveCount() + m_DeviceRequests.ActiveCount();
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Subscribe(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    const std::expected<SubscribeRequest, Error> body = ParseSubscribeRequest(request->getBody());
    if (!body.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, body.error().Message);
    }

    const std::optional<std::string> sessionToken = ChooseSessionToken(request, body->SessionToken);
    if (!sessionToken.has_value())
    {
        co_return CreateUnauthorizedResponse("a session token is required");
    }

    const SubscribeResult result = co_await m_PushServer->Subscribe(*sessionToken, body->DeviceToken, body->Platform);
    switch (result)
    {
    case SubscribeResult::Subscribed:
        co_return CreateNoContentResponse();
    case SubscribeResult::InvalidSession:
        co_return CreateUnauthorizedResponse("the session token is not valid");
    case SubscribeResult::Unavailable:
        break;
    }

    co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the device could not be registered; try again later");
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Unsubscribe(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    const std::expected<UnsubscribeRequest, Error> body = ParseUnsubscribeRequest(request->getBody());
    if (!body.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, body.error().Message);
    }

    const std::optional<std::string> sessionToken = ChooseSessionToken(request, body->SessionToken);
    if (!sessionToken.has_value())
    {
        co_return CreateUnauthorizedResponse("a session token is required");
    }

    const UnsubscribeResult result = co_await m_PushServer->Unsubscribe(*sessionToken, body->DeviceToken);
    switch (result)
    {
    case UnsubscribeResult::Unsubscribed:
        co_return CreateNoContentResponse();
    case UnsubscribeResult::InvalidSession:
        co_return CreateUnauthorizedResponse("the session token is not valid");
    case UnsubscribeResult::NotFound:
        co_return CreateErrorResponse(drogon::k404NotFound, "the device is not registered for this user");
    case UnsubscribeResult::Unavailable:
        break;
    }

    co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the device could not be removed; try again later");
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Send(drogon::HttpRequestPtr request, std::string userIdText)
{
    const std::optional<std::string> apiKey = ReadBearerToken(request->getHeader("authorization"));
    if (!apiKey.has_value() || !SecretsEqual(*apiKey, m_ApiKey))
    {
        co_return CreateUnauthorizedResponse("a valid API key is required");
    }

    const std::optional<uuids::uuid> userId = uuids::uuid::from_string(userIdText);
    if (!userId.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, "the user id must be a UUID");
    }

    std::expected<SendRequest, Error> body = ParseSendRequest(request->getBody());
    if (!body.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, body.error().Message);
    }

    std::optional<OperationLimiter::Slot> slot = m_Sends.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "too many sends are pending or the server is shutting down");
    }

    if (!body->Wait)
    {
        drogon::async_run([task = SendInBackground(*userId, std::move(*body), std::move(*slot))]() mutable { return std::move(task); });
        co_return CreateStatusResponse(drogon::k202Accepted, "accepted");
    }

    const std::expected<SendSummary, Error> summary = co_await m_PushServer->SendToUser(*userId, std::move(body->Data), std::move(body->ExcludeDeviceToken));
    if (!summary.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the push could not be sent; try again later");
    }

    nlohmann::json counts;
    counts["sent"] = summary->Sent;
    counts["failed"] = summary->Failed;
    counts["removed"] = summary->Removed;
    counts["skipped"] = summary->Skipped;
    co_return CreateJsonResponse(drogon::k200OK, counts);
}

drogon::Task<void> HttpApi::SendInBackground(uuids::uuid userId, SendRequest request, [[maybe_unused]] OperationLimiter::Slot slot)
{
    const std::string identity = uuids::to_string(userId);
    try
    {
        const std::expected<SendSummary, Error> summary = co_await m_PushServer->SendToUser(userId, std::move(request.Data), std::move(request.ExcludeDeviceToken));
        if (!summary.has_value())
        {
            m_Logger.Error("[push] A push to {} was not sent: {}", identity, summary.error().Message);
            co_return;
        }

        m_Logger.Info("[push] Push to {}: {} sent, {} failed, {} removed, {} skipped", identity, summary->Sent, summary->Failed, summary->Removed, summary->Skipped);
    }
    catch (const std::exception& e)
    {
        // Nobody awaits this task, so an escaping exception would end the process
        m_Logger.Error("[push] A push to {} was not sent: {}", identity, e.what());
    }
}

} // namespace QuikPush
