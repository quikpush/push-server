// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/httpapi.hpp>

#include <pushserver/auth/usertoken.hpp>
#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/data/itokenstore.hpp>
#include <pushserver/data/token.hpp>
#include <pushserver/http/openapidocuments.hpp>
#include <pushserver/http/requests.hpp>
#include <pushserver/kratos/types.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>
#include <pushserver/utils/secret.hpp>

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/HttpTypes.h>
#include <drogon/utils/Utilities.h>
#include <drogon/utils/coroutine.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <stduuid/uuid.h>

#include <algorithm>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

constexpr size_t MAX_BODY_BYTES = 65536;
constexpr size_t MAX_BEARER_TOKEN_LENGTH = 8192;
constexpr size_t TOKEN_ID_LENGTH = 64; // the id of a user token is its hash, see HashUserToken()
constexpr std::pair<std::string_view, std::string_view> AUTHENTICATION_HEADER{ "WWW-Authenticate", "Bearer" };

[[nodiscard]] std::optional<drogon::HttpStatusCode> ToHttpStatusCode(int code)
{
    switch (code)
    {
    case 100:
        return drogon::HttpStatusCode::k100Continue;
    case 101:
        return drogon::HttpStatusCode::k101SwitchingProtocols;
    case 102:
        return drogon::HttpStatusCode::k102Processing;
    case 103:
        return drogon::HttpStatusCode::k103EarlyHints;
    case 200:
        return drogon::HttpStatusCode::k200OK;
    case 201:
        return drogon::HttpStatusCode::k201Created;
    case 202:
        return drogon::HttpStatusCode::k202Accepted;
    case 203:
        return drogon::HttpStatusCode::k203NonAuthoritativeInformation;
    case 204:
        return drogon::HttpStatusCode::k204NoContent;
    case 205:
        return drogon::HttpStatusCode::k205ResetContent;
    case 206:
        return drogon::HttpStatusCode::k206PartialContent;
    case 207:
        return drogon::HttpStatusCode::k207MultiStatus;
    case 208:
        return drogon::HttpStatusCode::k208AlreadyReported;
    case 226:
        return drogon::HttpStatusCode::k226IMUsed;
    case 300:
        return drogon::HttpStatusCode::k300MultipleChoices;
    case 301:
        return drogon::HttpStatusCode::k301MovedPermanently;
    case 302:
        return drogon::HttpStatusCode::k302Found;
    case 303:
        return drogon::HttpStatusCode::k303SeeOther;
    case 304:
        return drogon::HttpStatusCode::k304NotModified;
    case 305:
        return drogon::HttpStatusCode::k305UseProxy;
    case 306:
        return drogon::HttpStatusCode::k306Unused;
    case 307:
        return drogon::HttpStatusCode::k307TemporaryRedirect;
    case 308:
        return drogon::HttpStatusCode::k308PermanentRedirect;
    case 400:
        return drogon::HttpStatusCode::k400BadRequest;
    case 401:
        return drogon::HttpStatusCode::k401Unauthorized;
    case 402:
        return drogon::HttpStatusCode::k402PaymentRequired;
    case 403:
        return drogon::HttpStatusCode::k403Forbidden;
    case 404:
        return drogon::HttpStatusCode::k404NotFound;
    case 405:
        return drogon::HttpStatusCode::k405MethodNotAllowed;
    case 406:
        return drogon::HttpStatusCode::k406NotAcceptable;
    case 407:
        return drogon::HttpStatusCode::k407ProxyAuthenticationRequired;
    case 408:
        return drogon::HttpStatusCode::k408RequestTimeout;
    case 409:
        return drogon::HttpStatusCode::k409Conflict;
    case 410:
        return drogon::HttpStatusCode::k410Gone;
    case 411:
        return drogon::HttpStatusCode::k411LengthRequired;
    case 412:
        return drogon::HttpStatusCode::k412PreconditionFailed;
    case 413:
        return drogon::HttpStatusCode::k413RequestEntityTooLarge;
    case 414:
        return drogon::HttpStatusCode::k414RequestURITooLarge;
    case 415:
        return drogon::HttpStatusCode::k415UnsupportedMediaType;
    case 416:
        return drogon::HttpStatusCode::k416RequestedRangeNotSatisfiable;
    case 417:
        return drogon::HttpStatusCode::k417ExpectationFailed;
    case 418:
        return drogon::HttpStatusCode::k418ImATeapot;
    case 421:
        return drogon::HttpStatusCode::k421MisdirectedRequest;
    case 422:
        return drogon::HttpStatusCode::k422UnprocessableEntity;
    case 423:
        return drogon::HttpStatusCode::k423Locked;
    case 424:
        return drogon::HttpStatusCode::k424FailedDependency;
    case 425:
        return drogon::HttpStatusCode::k425TooEarly;
    case 426:
        return drogon::HttpStatusCode::k426UpgradeRequired;
    case 428:
        return drogon::HttpStatusCode::k428PreconditionRequired;
    case 429:
        return drogon::HttpStatusCode::k429TooManyRequests;
    case 431:
        return drogon::HttpStatusCode::k431RequestHeaderFieldsTooLarge;
    case 451:
        return drogon::HttpStatusCode::k451UnavailableForLegalReasons;
    case 500:
        return drogon::HttpStatusCode::k500InternalServerError;
    case 501:
        return drogon::HttpStatusCode::k501NotImplemented;
    case 502:
        return drogon::HttpStatusCode::k502BadGateway;
    case 503:
        return drogon::HttpStatusCode::k503ServiceUnavailable;
    case 504:
        return drogon::HttpStatusCode::k504GatewayTimeout;
    case 505:
        return drogon::HttpStatusCode::k505HTTPVersionNotSupported;
    case 506:
        return drogon::HttpStatusCode::k506VariantAlsoNegotiates;
    case 507:
        return drogon::HttpStatusCode::k507InsufficientStorage;
    case 508:
        return drogon::HttpStatusCode::k508LoopDetected;
    case 510:
        return drogon::HttpStatusCode::k510NotExtended;
    case 511:
        return drogon::HttpStatusCode::k511NetworkAuthenticationRequired;
    default:
        return std::nullopt;
    }
}

drogon::HttpResponsePtr CreateJsonResponse(drogon::HttpStatusCode status, const nlohmann::json& body)
{
    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse(status, drogon::CT_APPLICATION_JSON);
    response->setBody(body.dump());
    if (status == drogon::k401Unauthorized)
    {
        response->addHeader(std::string{ AUTHENTICATION_HEADER.first }, std::string{ AUTHENTICATION_HEADER.second });
    }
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
    assert(!response->getHeader(std::string{ AUTHENTICATION_HEADER.first }).empty());
    return response;
}

drogon::HttpResponsePtr CreateNoContentResponse()
{
    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(drogon::k204NoContent);
    return response;
}

/**
 * @brief Answers with the OpenAPI description, which is public, so every website may read it.
 */
drogon::HttpResponsePtr CreateOpenApiResponse(std::string_view document)
{
    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse();
    response->setContentTypeString("application/yaml; charset=utf-8");
    response->addHeader("Access-Control-Allow-Origin", "*");
    response->addHeader("Cache-Control", "public, max-age=300");
    response->setBody(std::string{ document });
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

const std::string& SelectErrorMessage(const KratosError& error)
{
    static const std::string UNKNOWN_ERROR{ "Unknown error" };
    if (!error.Message.empty())
    {
        return error.Message;
    }
    else if (!error.Reason.empty())
    {
        return error.Reason;
    }

    return UNKNOWN_ERROR;
}

} // namespace

HttpApi::HttpApi(std::shared_ptr<PushServer> pushServer, std::string apiKey, size_t maxPendingSends, std::shared_ptr<IPushDeviceStore> deviceStore, std::shared_ptr<ITokenStore> tokenStore, Logger& logger, const Options& options)
    : m_PushServer(std::move(pushServer))
    , m_ApiKey(std::move(apiKey))
    , m_Sends(maxPendingSends)
    , m_DeviceRequests(maxPendingSends)
    , m_DeviceStore(std::move(deviceStore))
    , m_TokenStore(std::move(tokenStore))
    , m_Logger(logger)
    , m_Options(options)
    , m_Kratos(options.Kratos.AdminUrl, options.Kratos.PublicUrl)
    , m_Cors(options.Server.AllowedOrigins)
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

    // Before routing, because Drogon refuses an OPTIONS request with 403 when the path has no handler for it
    app.registerSyncAdvice([this](const drogon::HttpRequestPtr& request) -> drogon::HttpResponsePtr { return m_Cors.AnswerPreflight(request); });
    app.registerPreSendingAdvice([this](const drogon::HttpRequestPtr& request, const drogon::HttpResponsePtr& response) { m_Cors.AddHeaders(request, response); });

    // Moved in below, because Drogon keeps a mere reference to a handler that is passed as an lvalue
    auto listDevices = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return ListDevices(std::move(request)); };
    auto subscribe = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return Subscribe(std::move(request)); };
    auto unsubscribe = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return Unsubscribe(std::move(request)); };
    auto send = [this](drogon::HttpRequestPtr request, std::string userId) -> drogon::Task<drogon::HttpResponsePtr> { return Send(std::move(request), std::move(userId)); };
    auto login = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return Login(std::move(request)); };
    auto logout = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return Logout(std::move(request)); };
    auto registerUser = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return RegisterUser(std::move(request)); };
    auto validate = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return Validate(std::move(request)); };
    auto getTokens = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return GetTokens(std::move(request)); };
    auto createToken = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return CreateToken(std::move(request)); };
    auto deleteToken = [this](drogon::HttpRequestPtr request, std::string tokenId) -> drogon::Task<drogon::HttpResponsePtr> { return DeleteToken(std::move(request), std::move(tokenId)); };
    auto deleteAccount = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return DeleteAccount(std::move(request)); };
    auto health = [](const drogon::HttpRequestPtr& /*request*/, std::function<void(const drogon::HttpResponsePtr&)>&& callback) { callback(CreateStatusResponse(drogon::k200OK, "ok")); };
    auto openApiEnglish = [](const drogon::HttpRequestPtr& /*request*/, std::function<void(const drogon::HttpResponsePtr&)>&& callback) { callback(CreateOpenApiResponse(OpenApiEnglish())); };
    auto openApiFrench = [](const drogon::HttpRequestPtr& /*request*/, std::function<void(const drogon::HttpResponsePtr&)>&& callback) { callback(CreateOpenApiResponse(OpenApiFrench())); };

    app.registerHandler("/v1/devices", std::move(listDevices), { drogon::Get });
    app.registerHandler("/v1/devices", std::move(subscribe), { drogon::Put });
    app.registerHandler("/v1/devices", std::move(unsubscribe), { drogon::Delete });
    app.registerHandler("/v1/users/{user-id}/messages", std::move(send), { drogon::Post });
    app.registerHandler("/v1/auth/login", std::move(login), { drogon::Post });
    app.registerHandler("/v1/auth/logout", std::move(logout), { drogon::Post });
    app.registerHandler("/v1/auth/register", std::move(registerUser), { drogon::Post });
    app.registerHandler("/v1/auth/validate", std::move(validate), { drogon::Post });

    app.registerHandler("/v1/auth/tokens", std::move(getTokens), { drogon::Get });
    app.registerHandler("/v1/auth/tokens", std::move(createToken), { drogon::Post });
    app.registerHandler("/v1/auth/tokens/{user-id}", std::move(deleteToken), { drogon::Delete });

    app.registerHandler("/v1/users/me", std::move(deleteAccount), { drogon::Delete });
    app.registerHandler("/health", std::move(health), { drogon::Get });
    app.registerHandler("/openapi.yaml", std::move(openApiEnglish), { drogon::Get });
    app.registerHandler("/openapi.fr.yaml", std::move(openApiFrench), { drogon::Get });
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

drogon::Task<drogon::HttpResponsePtr> HttpApi::ListDevices(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    const std::optional<std::string> sessionToken = ChooseSessionToken(request, std::nullopt);
    if (!sessionToken.has_value())
    {
        co_return CreateUnauthorizedResponse("a session token is required");
    }

    std::expected<std::tuple<uuids::uuid, KratosResult<KratosSession>>, drogon::HttpResponsePtr> userIdAndSession = co_await ExtractUuidAndSession(request);
    if (!userIdAndSession.has_value())
    {
        co_return userIdAndSession.error();
    }

    const auto& [userId, session] = userIdAndSession.value();

    const std::optional<std::vector<PushDevice>> devices = co_await m_DeviceStore->FindDevices(userId);
    if (!devices)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching registered devices for '{}'.", session->Identity.Id));
    }

    nlohmann::json result;
    {
        result["num_devices"] = devices->size();
        nlohmann::json devicesArray = nlohmann::json::array();
        for (const PushDevice& device : *devices)
        {
            nlohmann::json deviceJson;
            deviceJson["name"] = device.DeviceName;
            deviceJson["token"] = device.DeviceToken;
            deviceJson["last_seen"] = std::chrono::duration_cast<std::chrono::milliseconds>(device.LastSeen.time_since_epoch()).count();
            deviceJson["platform"] = device.Platform;
            devicesArray.push_back(deviceJson);
        }

        result["devices"] = devicesArray;
    }

    co_return CreateJsonResponse(drogon::k200OK, result);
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

    const KratosResult<KratosSession> session = m_Kratos.ValidateSession(*sessionToken);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error));
    }

    const std::optional<uuids::uuid> identityId = uuids::uuid::from_string(session->Identity.Id);
    if (!identityId.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, "the user id must be a UUID");
    }

    const SubscribeResult result = co_await m_PushServer->Subscribe(*identityId, body->DeviceToken, body->Platform, body->DeviceName);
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

    const KratosResult<KratosSession> session = m_Kratos.ValidateSession(*sessionToken);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error));
    }

    const std::optional<uuids::uuid> identityId = uuids::uuid::from_string(session->Identity.Id);
    if (!identityId.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, "the user id must be a UUID");
    }

    const UnsubscribeResult result = co_await m_PushServer->Unsubscribe(*identityId, body->DeviceToken);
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
    std::optional<OperationLimiter::Slot> slot = m_Sends.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    std::transform(userIdText.begin(), userIdText.end(), userIdText.begin(), ::tolower);

    std::expected<uuids::uuid, drogon::HttpResponsePtr> userId = co_await ExtractUuid(request, userIdText);
    if (!userId.has_value())
    {
        co_return userId.error();
    }

    std::expected<SendRequest, Error> body = ParseSendRequest(request->getBody());
    if (!body.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, body.error().Message);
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

drogon::Task<drogon::HttpResponsePtr> HttpApi::Login(drogon::HttpRequestPtr request)
{
    std::expected<LoginRequest, Error> loginRequest = ParseLoginRequest(request->getBody());
    if (!loginRequest.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, loginRequest.error().Message);
    }

    const KratosResult<KratosLoginFlow> flowResult = m_Kratos.CreateLoginFlow();
    if (!flowResult.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(flowResult.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(flowResult.Error));
    }

    const KratosResult<KratosSession> sessionResult = m_Kratos.SubmitLoginPassword(flowResult->Id, loginRequest->Username, loginRequest->Password);
    if (!sessionResult.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(sessionResult.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k400BadRequest, SelectErrorMessage(sessionResult.Error));
    }

    nlohmann::json resp;
    resp["username"] = loginRequest->Username;
    resp["session_token"] = sessionResult->Token;
    resp["identity_id"] = sessionResult->Identity.Id;
    resp["email_address"] = sessionResult->Identity.Traits.RecoveryEmail;
    co_return CreateJsonResponse(drogon::k200OK, resp);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Logout(drogon::HttpRequestPtr request)
{
    const std::optional<std::string> sessionToken = ReadBearerToken(request->getHeader("authorization"));
    if (!sessionToken.has_value() || !IsWellFormedToken(*sessionToken, MAX_BEARER_TOKEN_LENGTH))
    {
        co_return CreateUnauthorizedResponse("a valid session token is required");
    }

    const KratosResult<KratosSession> session = m_Kratos.GetSession(*sessionToken);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error));
    }

    const KratosResult<bool> result = m_Kratos.RevokeSession(session->Id);
    if (!result.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(result.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k400BadRequest, SelectErrorMessage(result.Error));
    }

    nlohmann::json resp;
    resp["session_token"] = *sessionToken;
    resp["success"] = *result;
    co_return CreateJsonResponse(drogon::k200OK, resp);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::RegisterUser(drogon::HttpRequestPtr request)
{
    if (!m_Options.Server.RegistrationAllowed)
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "/v1/auth/register is not currently available");
    }

    std::expected<RegisterRequest, Error> registerRequest = ParseRegisterRequest(request->getBody());
    if (!registerRequest.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, registerRequest.error().Message);
    }

    const KratosResult<KratosIdentity> result = m_Kratos.CreateIdentity(registerRequest->Username, registerRequest->Password, registerRequest->Email);
    if (!result.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(result.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(result.Error));
    }

    nlohmann::json resp;
    resp["username"] = registerRequest->Username;
    resp["identity_id"] = result->Id;
    co_return CreateJsonResponse(drogon::k200OK, resp);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Validate(drogon::HttpRequestPtr request)
{
    const std::optional<std::string> sessionToken = ReadBearerToken(request->getHeader("authorization"));
    if (!sessionToken.has_value() || !IsWellFormedToken(*sessionToken, MAX_BEARER_TOKEN_LENGTH))
    {
        co_return CreateUnauthorizedResponse("a valid session token is required");
    }

    const KratosResult<KratosSession> result = m_Kratos.ValidateSession(*sessionToken);
    if (!result.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(result.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(result.Error));
    }

    nlohmann::json resp;
    resp["identity_id"] = result->Identity.Id;
    co_return CreateJsonResponse(drogon::k200OK, resp);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::GetTokens(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_Sends.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    const std::optional<std::string> sessionToken = ChooseSessionToken(request, std::nullopt);
    if (!sessionToken.has_value())
    {
        co_return CreateUnauthorizedResponse("a session token is required");
    }

    const KratosResult<KratosSession> session = m_Kratos.ValidateSession(*sessionToken);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error));
    }

    std::expected<uuids::uuid, drogon::HttpResponsePtr> userId = co_await ExtractUuid(request);
    if (!userId.has_value())
    {
        co_return userId.error();
    }

    const std::optional<std::vector<UserToken>> tokens = co_await m_TokenStore->FindTokens(*userId);
    if (!tokens)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching tokens for '{}'.", uuids::to_string(*userId)));
    }

    nlohmann::json result;
    {
        result["num_tokens"] = tokens->size();
        nlohmann::json tokensArray = nlohmann::json::array();
        for (const UserToken& token : *tokens)
        {
            nlohmann::json tokenJson;
            tokenJson["id"] = token.TokenHash;
            tokenJson["name"] = token.Name;
            if (token.Description.has_value())
            {
                tokenJson["description"] = token.Description;
            }
            if (token.ExpiresAt.has_value())
            {
                tokenJson["expires_at"] = std::chrono::duration_cast<std::chrono::milliseconds>(token.ExpiresAt->time_since_epoch()).count();
            }
            if (token.LastUsed.has_value())
            {
                tokenJson["last_used"] = std::chrono::duration_cast<std::chrono::milliseconds>(token.LastUsed->time_since_epoch()).count();
            }
            tokenJson["permissions"] = token.Permissions;

            tokensArray.push_back(tokenJson);
        }
        result["tokens"] = tokensArray;
    }

    co_return CreateJsonResponse(drogon::k200OK, result);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::CreateToken(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_Sends.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    const std::optional<std::string> sessionToken = ChooseSessionToken(request, std::nullopt);
    if (!sessionToken.has_value())
    {
        co_return CreateUnauthorizedResponse("a session token is required");
    }

    const KratosResult<KratosSession> session = m_Kratos.ValidateSession(*sessionToken);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error));
    }

    std::expected<uuids::uuid, drogon::HttpResponsePtr> userId = co_await ExtractUuid(request);
    if (!userId.has_value())
    {
        co_return userId.error();
    }

    const std::expected<NewUserToken, Error> newTokenRequest = ParseNewUserTokenRequest(request->getBody());
    if (!newTokenRequest.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, newTokenRequest.error().Message);
    }

    const std::optional<std::vector<UserToken>> tokens = co_await m_TokenStore->FindTokens(*userId);
    if (!tokens)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching tokens for '{}'.", uuids::to_string(*userId)));
    }

    const std::vector<UserToken>::const_iterator iter = std::find_if(tokens->begin(), tokens->end(), [&newTokenRequest](const UserToken& rhs) { return newTokenRequest->Name == rhs.Name; });
    if (iter != tokens->end())
    {
        co_return CreateErrorResponse(drogon::k409Conflict, fmt::format("A token with the name '{}' already exists.", newTokenRequest->Name));
    }

    std::optional<std::string> token = co_await m_TokenStore->CreateToken(*userId, *newTokenRequest);
    const std::optional<std::string> tokenId = token.has_value() ? HashUserToken(*token) : std::nullopt;
    if (!tokenId.has_value())
    {
        const std::string errorMessage = fmt::format("Could not create token for user '{}'", uuids::to_string(*userId));
        co_return CreateErrorResponse(drogon::k500InternalServerError, errorMessage);
    }

    nlohmann::json resp;
    resp["id"] = *tokenId;
    resp["token"] = std::move(*token);
    co_return CreateJsonResponse(drogon::k200OK, resp);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::DeleteToken(drogon::HttpRequestPtr request, std::string tokenId)
{
    const std::optional<OperationLimiter::Slot> slot = m_Sends.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    const std::optional<std::string> sessionToken = ChooseSessionToken(request, std::nullopt);
    if (!sessionToken.has_value())
    {
        co_return CreateUnauthorizedResponse("a session token is required");
    }

    const KratosResult<KratosSession> session = m_Kratos.ValidateSession(*sessionToken);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error));
    }

    std::expected<uuids::uuid, drogon::HttpResponsePtr> userId = co_await ExtractUuid(request);
    if (!userId.has_value())
    {
        co_return userId.error();
    }

    static constexpr std::string_view ERROR_NOT_FOUND_MESSAGE = { "Token could not be found" };
    if (tokenId.size() != TOKEN_ID_LENGTH)
    {
        co_return CreateErrorResponse(drogon::k404NotFound, ERROR_NOT_FOUND_MESSAGE);
    }

    const TokenRemoveResult removeTokenResult = co_await m_TokenStore->RemoveToken(*userId, tokenId);
    switch (removeTokenResult)
    {
    case TokenRemoveResult::Removed:
    {
        const nlohmann::json resp;
        co_return CreateJsonResponse(drogon::k200OK, resp);
    }
    break;

    case TokenRemoveResult::NotFound:
        co_return CreateErrorResponse(drogon::k404NotFound, ERROR_NOT_FOUND_MESSAGE);
        break;

    case TokenRemoveResult::Failed:
    default:
        static constexpr std::string_view DEFAULT_ERROR_MESSAGE = { "Unhandled case in delete token." };
        co_return CreateErrorResponse(drogon::k500InternalServerError, DEFAULT_ERROR_MESSAGE);
        break;
    }
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::DeleteAccount(drogon::HttpRequestPtr request)
{
    const std::optional<std::string> sessionToken = ReadBearerToken(request->getHeader("authorization"));
    if (!sessionToken.has_value() || !IsWellFormedToken(*sessionToken, MAX_BEARER_TOKEN_LENGTH))
    {
        co_return CreateUnauthorizedResponse("a valid session token is required");
    }

    std::expected<std::tuple<uuids::uuid, KratosResult<KratosSession>>, drogon::HttpResponsePtr> userIdAndSession = co_await ExtractUuidAndSession(request);
    if (!userIdAndSession.has_value())
    {
        co_return userIdAndSession.error();
    }

    const auto& [userId, session] = userIdAndSession.value();

    const std::optional<std::vector<PushDevice>> devices = co_await m_DeviceStore->FindDevices(userId);
    if (!devices)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching registered devices for '{}'. Account not deleted.", session->Identity.Id));
    }

    {
        const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
        if (!slot.has_value())
        {
            co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
        }

        bool failedToRemoveDevice = false;
        for (const PushDevice& device : *devices)
        {
            const PushDeviceRemoveResult removeResult = co_await m_DeviceStore->RemoveDevice(userId, device.DeviceToken);
            failedToRemoveDevice |= removeResult == PushDeviceRemoveResult::Failed;
        }

        if (failedToRemoveDevice)
        {
            co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Failed to remove one or more devices from '{}'. Account not deleted.", session->Identity.Id));
        }
    }

    const KratosResult<bool> result = m_Kratos.DeleteIdentity(session->Identity.Id);
    if (!result.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(result.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(result.Error));
    }

    nlohmann::json resp;
    resp["identity_id"] = session->Identity.Id;
    resp["success"] = *result;
    co_return CreateJsonResponse(*result ? drogon::k200OK : drogon::k400BadRequest, resp);
}

drogon::Task<std::expected<uuids::uuid, drogon::HttpResponsePtr>> HttpApi::ExtractUuid(drogon::HttpRequestPtr request, std::string_view userIdText)
{
    std::expected<std::tuple<uuids::uuid, KratosResult<KratosSession>>, drogon::HttpResponsePtr> uuidAndSession = co_await ExtractUuidAndSession(request, userIdText);
    if (!uuidAndSession.has_value())
    {
        co_return std::unexpected(uuidAndSession.error());
    }

    co_return std::get<uuids::uuid>(*uuidAndSession);
}

drogon::Task<std::expected<std::tuple<uuids::uuid, KratosResult<KratosSession>>, drogon::HttpResponsePtr>> HttpApi::ExtractUuidAndSession(drogon::HttpRequestPtr request, std::string_view expectedUserIdText)
{
    const std::optional<std::string> sessionToken = ReadBearerToken(request->getHeader("authorization"));
    if (!sessionToken.has_value() || !IsWellFormedToken(*sessionToken, MAX_BEARER_TOKEN_LENGTH))
    {
        co_return std::unexpected(CreateUnauthorizedResponse("a valid session token is required"));
    }

    const KratosResult<KratosSession> session = m_Kratos.ValidateSession(*sessionToken);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return std::unexpected(CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error)));
    }

    if (!expectedUserIdText.empty())
    {
        if (session->Identity.Id != expectedUserIdText)
        {
            co_return std::unexpected(CreateUnauthorizedResponse("Session token doesn't match userId"));
        }

        const std::optional<uuids::uuid> expectedUserId = uuids::uuid::from_string(expectedUserIdText);
        if (!expectedUserId.has_value())
        {
            co_return std::unexpected(CreateErrorResponse(drogon::k400BadRequest, "the user id must be a UUID"));
        }
    }

    const std::optional<uuids::uuid> sessionIdentityId = uuids::uuid::from_string(session->Identity.Id);
    if (!sessionIdentityId.has_value())
    {
        co_return std::unexpected(CreateErrorResponse(drogon::k500InternalServerError, "An issue obtaining the user's ID"));
    }

    co_return std::tuple<uuids::uuid, KratosResult<KratosSession>>{ *sessionIdentityId, session };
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
