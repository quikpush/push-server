// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/httpapi.hpp>

#include <pushserver/auth/permissions.hpp>
#include <pushserver/auth/usertoken.hpp>
#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/data/itokenstore.hpp>
#include <pushserver/data/iusagestore.hpp>
#include <pushserver/data/token.hpp>
#include <pushserver/http/openapidocuments.hpp>
#include <pushserver/http/openapirenderer.hpp>
#include <pushserver/http/requests.hpp>
#include <pushserver/http/routes.hpp>
#include <pushserver/kratos/types.hpp>
#include <pushserver/limits/planlimits.hpp>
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
#include <trantor/net/EventLoop.h>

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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

constexpr size_t MAX_BODY_BYTES = 65536;
constexpr size_t MAX_BEARER_TOKEN_LENGTH = 8192;
constexpr std::pair<std::string_view, std::string_view> AUTHENTICATION_HEADER{ "WWW-Authenticate", "Bearer" };
constexpr std::string_view SESSION_CREDENTIAL = "session";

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

/**
 * @brief The 401 message for a request without a usable token; the device routes word it their own way.
 */
std::string_view SelectMissingTokenMessage(Route route)
{
    switch (route)
    {
    case Route::ListDevices:
    case Route::Subscribe:
    case Route::Unsubscribe:
        return "a session token or an API key is required";
    case Route::Send:
    case Route::GetTokens:
    case Route::CreateToken:
    case Route::DeleteToken:
    case Route::GetUsage:
    case Route::DeleteAccount:
        return "a valid session token or API key is required";
    case Route::Logout:
    case Route::Validate:
        break;
    }

    return "a valid session token is required";
}

/**
 * @brief The answer to a session whose identity id is not a UUID. PUT and DELETE devices have always answered 400.
 */
drogon::HttpResponsePtr CreateInvalidIdentityResponse(Route route)
{
    if (route == Route::Subscribe || route == Route::Unsubscribe)
    {
        return CreateErrorResponse(drogon::k400BadRequest, "the user id must be a UUID");
    }

    return CreateErrorResponse(drogon::k500InternalServerError, "An issue obtaining the user's ID");
}

/**
 * @brief How a refusal for a limit of the plan is worded.
 */
struct LimitText
{
    std::string_view Name; // as the API spells the limit
    std::string_view Reason;
};

LimitText DescribeLimit(UsageLimit limit)
{
    switch (limit)
    {
    case UsageLimit::CallsPerMinute:
    default:
        return { .Name = "calls_per_minute", .Reason = "too many API calls this minute" };
        break;
    case UsageLimit::CallsPerMonth:
        return { .Name = "calls_per_month", .Reason = "the monthly quota of API calls is used up" };
    case UsageLimit::MessagesPerDay:
        return { .Name = "messages_per_day", .Reason = "the daily message cap is reached" };
    case UsageLimit::MessagesPerMonth:
        return { .Name = "messages_per_month", .Reason = "the monthly message quota is used up" };
    }
}

/**
 * @brief The 429 answer to a request that ran into a limit.
 */
drogon::HttpResponsePtr CreateLimitReachedResponse(const LimitReached& reached)
{
    const LimitText text = DescribeLimit(reached.Limit);
    nlohmann::json body;
    body["error"] = text.Reason;
    body["limit"] = text.Name;
    drogon::HttpResponsePtr response = CreateJsonResponse(drogon::k429TooManyRequests, body);
    response->addHeader("Retry-After", std::to_string(reached.RetryAfter.count()));
    return response;
}

/**
 * @brief The 503 answer to a request that could not be counted against its limits.
 */
drogon::HttpResponsePtr CreateLimitsUncheckedResponse()
{
    return CreateErrorResponse(drogon::k503ServiceUnavailable, "the limits could not be checked; try again later");
}

/**
 * @brief Awaits a task of the usage store and goes on in the given event loop. The store resumes on the thread that
 *        serves its database connections. A call to Kratos blocks its thread, which would there keep every other
 *        request from being counted, and the rest of a request does not belong there either.
 * @param loop The loop of the request, or nullptr to stay where the store resumed.
 */
template <typename Result>
drogon::Task<Result> AwaitAndReturnTo(trantor::EventLoop* loop, drogon::Task<Result> task)
{
    Result result = co_await std::move(task);
    if (loop != nullptr)
    {
        co_await drogon::switchThreadCoro(loop);
    }

    co_return result;
}

/**
 * @brief Tells the caller where the per-minute call limit stands.
 */
void AddCallWindowHeaders(const drogon::HttpResponsePtr& response, const CallWindow& window)
{
    response->addHeader("X-RateLimit-Limit", std::to_string(window.Limit));
    response->addHeader("X-RateLimit-Remaining", std::to_string(window.Remaining));
    response->addHeader("X-RateLimit-Reset", std::to_string(window.ResetsIn.count()));
}

/**
 * @brief A response that is already known, for where a task is expected.
 */
drogon::Task<drogon::HttpResponsePtr> Answer(drogon::HttpResponsePtr response)
{
    co_return response;
}

/**
 * @brief Checks that the caller has the permission that the route asks for. Sessions have every permission.
 * @return True when access is allowed, or a 403 response when the caller is not authorized.
 */
std::expected<bool, drogon::HttpResponsePtr> ValidateCallerAccess(const Caller& caller, Route route)
{
    const std::optional<TokenPermission> required = RulesOf(route).Permission;
    if (!required.has_value() || (caller.Permissions & std::to_underlying(*required)) != 0)
    {
        return true;
    }

    return std::unexpected(CreateErrorResponse(drogon::k403Forbidden, fmt::format("the API key lacks the {} permission", PermissionName(*required))));
}

/**
 * @brief The body of GET /v1/users/me/usage.
 */
nlohmann::json CreateUsageBody(const UsageReport& report, UsageGranularity granularity)
{
    const PlanLimits& limits = LimitsOf(report.UserPlan);
    nlohmann::json body;
    body["plan"] = PlanName(report.UserPlan);
    body["limits"] = { { "calls_per_minute", limits.CallsPerMinute },
                       { "calls_per_month", limits.CallsPerMonth },
                       { "messages_per_day", nullptr },
                       { "messages_per_month", limits.MessagesPerMonth } };
    if (limits.MessagesPerDay.has_value())
    {
        body["limits"]["messages_per_day"] = *limits.MessagesPerDay;
    }
    body["current"] = { { "calls_this_month", report.Current.CallsThisMonth },
                        { "messages_today", report.Current.MessagesToday },
                        { "messages_this_month", report.Current.MessagesThisMonth } };
    body["granularity"] = GranularityName(granularity);

    nlohmann::json rows = nlohmann::json::array();
    for (const UsageRow& row : report.History)
    {
        rows.push_back({ { "start", std::chrono::duration_cast<std::chrono::seconds>(row.Start.time_since_epoch()).count() },
                         { "credential", row.Credential },
                         { "route", row.Route },
                         { "calls", row.Calls },
                         { "messages", row.Messages } });
    }
    body["usage"] = std::move(rows);
    return body;
}

} // namespace

HttpApi::HttpApi(std::shared_ptr<PushServer> pushServer, std::string apiKey, size_t maxPendingSends, std::shared_ptr<IPushDeviceStore> deviceStore, std::shared_ptr<ITokenStore> tokenStore, std::shared_ptr<IUsageStore> usageStore, Logger& logger, const Options& options)
    : m_PushServer(std::move(pushServer))
    , m_ApiKey(std::move(apiKey))
    , m_Sends(maxPendingSends)
    , m_DeviceRequests(maxPendingSends)
    , m_DeviceStore(std::move(deviceStore))
    , m_TokenStore(std::move(tokenStore))
    , m_UsageStore(std::move(usageStore))
    , m_Logger(logger)
    , m_Options(options)
    , m_Cleanup(m_TokenStore, m_UsageStore, logger)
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
    auto getUsage = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return GetUsage(std::move(request)); };
    auto deleteAccount = [this](drogon::HttpRequestPtr request) -> drogon::Task<drogon::HttpResponsePtr> { return DeleteAccount(std::move(request)); };
    auto health = [](const drogon::HttpRequestPtr& /*request*/, std::function<void(const drogon::HttpResponsePtr&)>&& callback) { callback(CreateStatusResponse(drogon::k200OK, "ok")); };
    // Rendered once, because the options do not change while the server runs
    const bool enforcesMonthlyCalls = m_Options.Server.EnforceMonthlyCalls;
    auto openApiEnglish = [document = RenderOpenApi(OpenApiEnglish(), enforcesMonthlyCalls)](const drogon::HttpRequestPtr& /*request*/, std::function<void(const drogon::HttpResponsePtr&)>&& callback) { callback(CreateOpenApiResponse(document)); };
    auto openApiFrench = [document = RenderOpenApi(OpenApiFrench(), enforcesMonthlyCalls)](const drogon::HttpRequestPtr& /*request*/, std::function<void(const drogon::HttpResponsePtr&)>&& callback) { callback(CreateOpenApiResponse(document)); };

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
    app.registerHandler("/v1/auth/tokens/{token-id}", std::move(deleteToken), { drogon::Delete });

    app.registerHandler("/v1/users/me/usage", std::move(getUsage), { drogon::Get });
    app.registerHandler("/v1/users/me", std::move(deleteAccount), { drogon::Delete });
    app.registerHandler("/health", std::move(health), { drogon::Get });
    app.registerHandler("/openapi.yaml", std::move(openApiEnglish), { drogon::Get });
    app.registerHandler("/openapi.fr.yaml", std::move(openApiFrench), { drogon::Get });
}

void HttpApi::Close()
{
    m_Sends.Close();
    m_DeviceRequests.Close();
    m_Cleanup.Close();
}

size_t HttpApi::ActiveCount() const
{
    return m_Sends.ActiveCount() + m_DeviceRequests.ActiveCount() + m_Cleanup.ActiveCount();
}

drogon::Task<void> HttpApi::CleanUp()
{
    return m_Cleanup.Run();
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::ListDevices(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::ListDevices, [this](const Caller& caller) { return ListCallerDevices(caller); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Subscribe(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await ServeDeviceRequest<SubscribeRequest>(request, Route::Subscribe, &ParseSubscribeRequest, [this](const Caller& caller, SubscribeRequest body) { return SubscribeDevice(caller.Owner, std::move(body)); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Unsubscribe(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await ServeDeviceRequest<UnsubscribeRequest>(request, Route::Unsubscribe, &ParseUnsubscribeRequest, [this](const Caller& caller, UnsubscribeRequest body) { return UnsubscribeDevice(caller.Owner, std::move(body)); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::Send(drogon::HttpRequestPtr request, std::string userIdText)
{
    std::optional<OperationLimiter::Slot> slot = m_Sends.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    std::transform(userIdText.begin(), userIdText.end(), userIdText.begin(), ::tolower);

    co_return co_await Serve(request, Route::Send, [this, &request, &userIdText, &slot](const Caller& caller) { return SendForCaller(request, caller, std::move(userIdText), std::move(*slot)); });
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
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::Logout, [this](const Caller& caller) { return RevokeCallerSession(caller); });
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
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::Validate, [](const Caller& caller) {
        nlohmann::json resp;
        resp["identity_id"] = caller.IdentityId;
        return Answer(CreateJsonResponse(drogon::k200OK, resp));
    });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::GetTokens(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::GetTokens, [this](const Caller& caller) { return ListCallerTokens(caller); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::CreateToken(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::CreateToken, [this, &request](const Caller& caller) { return CreateCallerToken(request, caller); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::DeleteToken(drogon::HttpRequestPtr request, std::string tokenId)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::DeleteToken, [this, &tokenId](const Caller& caller) { return DeleteCallerToken(caller, std::move(tokenId)); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::GetUsage(drogon::HttpRequestPtr request)
{
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::GetUsage, [this, &request](const Caller& caller) { return ReadCallerUsage(request, caller); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::DeleteAccount(drogon::HttpRequestPtr request)
{
    // Held to the end, so that shutdown waits for the writes that follow the deletion of the identity
    const std::optional<OperationLimiter::Slot> slot = m_DeviceRequests.TryStart();
    if (!slot.has_value())
    {
        co_return CreateErrorResponse(drogon::k503ServiceUnavailable, "the server is busy or shutting down");
    }

    co_return co_await Serve(request, Route::DeleteAccount, [this](const Caller& caller) { return DeleteCallerAccount(caller); });
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::ListCallerDevices(Caller caller)
{
    std::optional<std::vector<PushDevice>> devices = co_await m_DeviceStore->FindDevices(caller.Owner);
    if (!devices)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching registered devices for '{}'.", caller.IdentityId));
    }

    nlohmann::json result;
    {
        result["num_devices"] = devices->size();
        nlohmann::json devicesArray = nlohmann::json::array();
        for (PushDevice& device : *devices)
        {
            nlohmann::json deviceJson;
            deviceJson["name"] = std::move(device.DeviceName);
            deviceJson["token"] = std::move(device.DeviceToken);
            deviceJson["last_seen"] = std::chrono::duration_cast<std::chrono::milliseconds>(device.LastSeen.time_since_epoch()).count();
            deviceJson["platform"] = std::move(device.Platform);
            devicesArray.push_back(std::move(deviceJson));
        }

        result["devices"] = std::move(devicesArray);
    }

    co_return CreateJsonResponse(drogon::k200OK, result);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::SubscribeDevice(uuids::uuid owner, SubscribeRequest body)
{
    const SubscribeResult result = co_await m_PushServer->Subscribe(owner, body.DeviceToken, body.Platform, body.DeviceName);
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

drogon::Task<drogon::HttpResponsePtr> HttpApi::UnsubscribeDevice(uuids::uuid owner, UnsubscribeRequest body)
{
    const UnsubscribeResult result = co_await m_PushServer->Unsubscribe(owner, body.DeviceToken);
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

drogon::Task<drogon::HttpResponsePtr> HttpApi::SendForCaller(drogon::HttpRequestPtr request, Caller caller, std::string userIdText, OperationLimiter::Slot slot)
{
    const uuids::uuid userId = caller.Owner;
    if (uuids::to_string(userId) != userIdText)
    {
        const bool isKey = caller.Credential != SESSION_CREDENTIAL;
        co_return CreateUnauthorizedResponse(isKey ? "the API key does not belong to userId" : "Session token doesn't match userId");
    }

    std::expected<SendRequest, Error> body = ParseSendRequest(request->getBody());
    if (!body.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, body.error().Message);
    }

    // Only a valid send counts, and before the wait branch so that one in the background counts as well
    const std::optional<MessageCount> count = co_await AwaitAndReturnTo(trantor::EventLoop::getEventLoopOfCurrentThread(), m_UsageStore->CountMessage(userId, caller.Credential, std::string{ RulesOf(Route::Send).Name }));
    if (!count.has_value())
    {
        co_return CreateLimitsUncheckedResponse();
    }
    if (count->Refusal.has_value())
    {
        co_return CreateLimitReachedResponse(*count->Refusal);
    }

    if (!body->Wait)
    {
        drogon::async_run([task = SendInBackground(userId, std::move(*body), std::move(slot))]() mutable { return std::move(task); });
        co_return CreateStatusResponse(drogon::k202Accepted, "accepted");
    }

    const std::expected<SendSummary, Error> summary = co_await m_PushServer->SendToUser(userId, std::move(body->Data), std::move(body->ExcludeDeviceToken));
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

drogon::Task<drogon::HttpResponsePtr> HttpApi::RevokeCallerSession(Caller caller)
{
    const KratosResult<bool> result = m_Kratos.RevokeSession(caller.SessionId);
    if (!result.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(result.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k400BadRequest, SelectErrorMessage(result.Error));
    }

    nlohmann::json resp;
    resp["session_token"] = std::move(caller.SessionToken);
    resp["success"] = *result;
    co_return CreateJsonResponse(drogon::k200OK, resp);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::ListCallerTokens(Caller caller)
{
    const uuids::uuid userId = caller.Owner;

    std::optional<std::vector<UserToken>> tokens = co_await m_TokenStore->FindTokens(userId);
    if (!tokens)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching tokens for '{}'.", uuids::to_string(userId)));
    }

    nlohmann::json result;
    {
        result["num_tokens"] = tokens->size();
        nlohmann::json tokensArray = nlohmann::json::array();
        for (UserToken& token : *tokens)
        {
            nlohmann::json tokenJson;
            tokenJson["id"] = std::move(token.TokenHash);
            tokenJson["name"] = std::move(token.Name);
            if (token.Description.has_value())
            {
                tokenJson["description"] = std::move(*token.Description);
            }
            tokenJson["created_at"] = std::chrono::duration_cast<std::chrono::seconds>(token.CreatedAt.time_since_epoch()).count();
            if (token.ExpiresAt.has_value())
            {
                tokenJson["expires_at"] = std::chrono::duration_cast<std::chrono::seconds>(token.ExpiresAt->time_since_epoch()).count();
            }
            if (token.LastUsed.has_value())
            {
                tokenJson["last_used"] = std::chrono::duration_cast<std::chrono::seconds>(token.LastUsed->time_since_epoch()).count();
            }
            tokenJson["permissions"] = token.Permissions;

            tokensArray.push_back(std::move(tokenJson));
        }
        result["tokens"] = std::move(tokensArray);
    }

    co_return CreateJsonResponse(drogon::k200OK, result);
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::CreateCallerToken(drogon::HttpRequestPtr request, Caller caller)
{
    const uuids::uuid userId = caller.Owner;

    const std::expected<NewUserToken, Error> newTokenRequest = ParseNewUserTokenRequest(request->getBody());
    if (!newTokenRequest.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, newTokenRequest.error().Message);
    }

    std::expected<std::string, TokenCreateError> token = co_await m_TokenStore->CreateToken(userId, *newTokenRequest);
    if (!token.has_value() && token.error() == TokenCreateError::OwnerDeleted)
    {
        co_return CreateErrorResponse(drogon::k409Conflict, "The account is being deleted, so no token can be created.");
    }
    else if (!token.has_value() && token.error() == TokenCreateError::DuplicateName)
    {
        co_return CreateErrorResponse(drogon::k409Conflict, fmt::format("A token with the name '{}' already exists.", newTokenRequest->Name));
    }
    else if (!token.has_value() && token.error() == TokenCreateError::LimitReached)
    {
        co_return CreateErrorResponse(drogon::k409Conflict, fmt::format("A user can have at most {} tokens. Delete one first.", MAX_TOKENS_PER_USER));
    }

    std::optional<std::string> tokenId = token.has_value() ? HashUserToken(*token) : std::nullopt;
    if (!tokenId.has_value())
    {
        const std::string errorMessage = fmt::format("Could not create token for user '{}'", uuids::to_string(userId));
        co_return CreateErrorResponse(drogon::k500InternalServerError, errorMessage);
    }

    nlohmann::json resp;
    resp["id"] = std::move(*tokenId);
    resp["token"] = std::move(*token);
    drogon::HttpResponsePtr response = CreateJsonResponse(drogon::k201Created, resp);
    // The body holds the token secret, so nothing may cache it.
    response->addHeader("Cache-Control", "no-store");
    co_return response;
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::DeleteCallerToken(Caller caller, std::string tokenId)
{
    static constexpr std::string_view ERROR_NOT_FOUND_MESSAGE = { "Token could not be found" };
    if (!IsUserTokenHash(tokenId))
    {
        co_return CreateErrorResponse(drogon::k404NotFound, ERROR_NOT_FOUND_MESSAGE);
    }

    const TokenRemoveResult removeTokenResult = co_await m_TokenStore->RemoveToken(caller.Owner, tokenId);
    switch (removeTokenResult)
    {
    case TokenRemoveResult::Removed:
        co_return CreateNoContentResponse();

    case TokenRemoveResult::NotFound:
        co_return CreateErrorResponse(drogon::k404NotFound, ERROR_NOT_FOUND_MESSAGE);

    case TokenRemoveResult::Failed:
    default:
        co_return CreateErrorResponse(drogon::k500InternalServerError, "the token could not be removed; try again later");
    }
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::ReadCallerUsage(drogon::HttpRequestPtr request, Caller caller)
{
    // Of a repeated parameter Drogon keeps the last value
    const std::optional<UsageGranularity> granularity = ParseGranularity(request->getParameter("granularity"));
    if (!granularity.has_value())
    {
        co_return CreateErrorResponse(drogon::k400BadRequest, "granularity must be hour, day or month");
    }

    // A long history takes a while to write out, which must not hold up the counting of other requests
    const std::optional<UsageReport> report = co_await AwaitAndReturnTo(trantor::EventLoop::getEventLoopOfCurrentThread(), m_UsageStore->FindUsage(caller.Owner, *granularity));
    if (!report.has_value())
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching usage for '{}'.", uuids::to_string(caller.Owner)));
    }

    co_return CreateJsonResponse(drogon::k200OK, CreateUsageBody(*report, *granularity));
}

drogon::Task<drogon::HttpResponsePtr> HttpApi::DeleteCallerAccount(Caller caller)
{
    const uuids::uuid userId = caller.Owner;

    const std::optional<std::vector<PushDevice>> devices = co_await m_DeviceStore->FindDevices(userId);
    if (!devices)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Error fetching registered devices for '{}'. Account not deleted.", caller.IdentityId));
    }

    bool failedToRemoveDevice = false;
    for (const PushDevice& device : *devices)
    {
        const PushDeviceRemoveResult removeResult = co_await m_DeviceStore->RemoveDevice(userId, device.DeviceToken);
        failedToRemoveDevice |= removeResult == PushDeviceRemoveResult::Failed;
    }

    if (failedToRemoveDevice)
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Failed to remove one or more devices from '{}'. Account not deleted.", caller.IdentityId));
    }

    // Before the identity, because nobody could remove the tokens afterwards and they would stay valid
    if (!co_await m_TokenStore->RemoveTokens(userId))
    {
        co_return CreateErrorResponse(drogon::k500InternalServerError, fmt::format("Failed to remove the tokens of '{}'. Account not deleted.", caller.IdentityId));
    }

    const KratosResult<bool> result = m_Kratos.DeleteIdentity(caller.IdentityId);

    // RemoveTokens() stopped new tokens; that is lifted for an account that is kept. A 404 means that the identity is
    // already gone, so the account is not kept. A failed write does not change what happened to the account, so it does
    // not change the answer either.
    if ((result.Success() && *result) || (!result.Success() && result.Error.Code == drogon::k404NotFound))
    {
        if (!co_await m_TokenStore->CompleteOwnerDeletion(userId))
        {
            m_Logger.Error("[account] Failed to record that the account of {} was deleted", uuids::to_string(userId));
        }

        // After the mark is completed, so that a crash in between leaves a mark by which the rows can be found
        if (!co_await m_UsageStore->DeleteUsage(userId))
        {
            m_Logger.Error("[account] Failed to delete the usage and plan of {}", uuids::to_string(userId));
        }
    }
    else if (!co_await m_TokenStore->CancelOwnerDeletion(userId))
    {
        m_Logger.Error("[account] Failed to let {} create tokens again after the account was not deleted", uuids::to_string(userId));
    }

    if (!result.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(result.Error.Code);
        co_return CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(result.Error));
    }

    nlohmann::json resp;
    resp["identity_id"] = std::move(caller.IdentityId);
    resp["success"] = *result;
    co_return CreateJsonResponse(*result ? drogon::k200OK : drogon::k400BadRequest, resp);
}

drogon::Task<std::expected<Caller, drogon::HttpResponsePtr>> HttpApi::Authenticate(drogon::HttpRequestPtr request, Route route, std::optional<std::string> bodyToken)
{
    // A key belongs in the header only, and Kratos must never see one
    const bool hasHeaderToken = ReadBearerToken(request->getHeader("authorization")).has_value();
    if (!hasHeaderToken && bodyToken.has_value() && IsUserToken(*bodyToken))
    {
        co_return std::unexpected(CreateUnauthorizedResponse("an API key must be sent in the Authorization header, not as session_token"));
    }

    const std::optional<std::string> token = ChooseSessionToken(request, bodyToken);
    if (!token.has_value())
    {
        co_return std::unexpected(CreateUnauthorizedResponse(SelectMissingTokenMessage(route)));
    }

    if (IsUserToken(*token))
    {
        // Refused before it is looked up, so the key does not count as used
        if (!RulesOf(route).AcceptsKeys)
        {
            co_return std::unexpected(CreateUnauthorizedResponse("an API key cannot be used here; a session token is required"));
        }

        co_return co_await AuthenticateKey(*token);
    }

    const KratosResult<KratosSession> session = m_Kratos.ValidateSession(*token);
    if (!session.Success())
    {
        const std::optional<drogon::HttpStatusCode> statusCode = ToHttpStatusCode(session.Error.Code);
        co_return std::unexpected(CreateErrorResponse(statusCode ? *statusCode : drogon::k503ServiceUnavailable, SelectErrorMessage(session.Error)));
    }

    const std::optional<uuids::uuid> owner = uuids::uuid::from_string(session->Identity.Id);
    if (!owner.has_value())
    {
        co_return std::unexpected(CreateInvalidIdentityResponse(route));
    }

    co_return Caller{ .Owner = *owner, .Credential = std::string{ SESSION_CREDENTIAL }, .Permissions = DEFINED_TOKEN_PERMISSIONS, .IdentityId = session->Identity.Id, .SessionId = session->Id, .SessionToken = *token };
}

drogon::Task<std::expected<Caller, drogon::HttpResponsePtr>> HttpApi::AuthenticateKey(std::string key)
{
    const std::expected<UserToken, TokenValidationError> stored = co_await m_TokenStore->ValidateToken(std::move(key));
    if (!stored.has_value())
    {
        if (stored.error() == TokenValidationError::Invalid)
        {
            co_return std::unexpected(CreateUnauthorizedResponse("the API key is not valid"));
        }

        co_return std::unexpected(CreateErrorResponse(drogon::k503ServiceUnavailable, "the API key could not be checked; try again later"));
    }

    co_return Caller{ .Owner = stored->Owner, .Credential = stored->TokenHash, .Permissions = stored->Permissions, .IdentityId = uuids::to_string(stored->Owner) };
}

template <typename Work>
drogon::Task<drogon::HttpResponsePtr> HttpApi::Serve(drogon::HttpRequestPtr request, Route route, Work work, std::optional<std::string> bodyToken)
{
    trantor::EventLoop* const requestLoop = trantor::EventLoop::getEventLoopOfCurrentThread();
    const std::expected<Caller, drogon::HttpResponsePtr> caller = co_await Authenticate(request, route, std::move(bodyToken));
    if (!caller.has_value())
    {
        co_return caller.error();
    }

    // Before every other check, so that whatever an authenticated caller is answered with counts
    const RouteRule& rules = RulesOf(route);
    const bool enforcesMonthlyCalls = m_Options.Server.EnforceMonthlyCalls && rules.EnforcesMonthlyCalls;
    const std::optional<CallCount> count = co_await AwaitAndReturnTo(requestLoop, m_UsageStore->CountCall(caller->Owner, caller->Credential, std::string{ rules.Name }, enforcesMonthlyCalls));
    if (!count.has_value())
    {
        co_return CreateLimitsUncheckedResponse();
    }

    drogon::HttpResponsePtr response;
    if (count->Refusal.has_value())
    {
        response = CreateLimitReachedResponse(*count->Refusal);
    }
    else if (const std::expected<bool, drogon::HttpResponsePtr> accessResponse = ValidateCallerAccess(*caller, route); !accessResponse.has_value())
    {
        response = accessResponse.error();
    }
    else
    {
        response = co_await work(*caller);
    }

    AddCallWindowHeaders(response, count->Window);
    co_return response;
}

template <typename Body, typename Work>
drogon::Task<drogon::HttpResponsePtr> HttpApi::ServeDeviceRequest(drogon::HttpRequestPtr request, Route route, std::expected<Body, Error> (*parse)(std::string_view), Work work)
{
    const bool hasHeaderToken = ReadBearerToken(request->getHeader("authorization")).has_value();
    std::optional<std::expected<Body, Error>> body;
    std::optional<std::string> bodyToken;
    if (!hasHeaderToken)
    {
        body = parse(request->getBody());
        if (!body->has_value())
        {
            co_return CreateErrorResponse(drogon::k400BadRequest, body->error().Message);
        }
        bodyToken = (*body)->SessionToken;
    }

    co_return co_await Serve(
        request, route,
        [&request, &body, &work, parse](const Caller& caller) {
            if (!body.has_value())
            {
                body = parse(request->getBody());
                if (!body->has_value())
                {
                    return Answer(CreateErrorResponse(drogon::k400BadRequest, body->error().Message));
                }
            }

            return work(caller, std::move(**body));
        },
        std::move(bodyToken));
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
