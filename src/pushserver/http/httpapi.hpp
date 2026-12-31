// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/storagecleanup.hpp>
#include <pushserver/http/cors.hpp>
#include <pushserver/http/requests.hpp>
#include <pushserver/http/routes.hpp>
#include <pushserver/kratos/kratosclient.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/utils/operationlimiter.hpp>

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace QuikPush
{

class Logger;
class IPushDeviceStore;
class ITokenStore;
class IUsageStore;

/**
 * @brief Who sent an authenticated request.
 */
struct Caller
{
    uuids::uuid Owner{};
    std::string Credential{}; // "session", or the hash of the API key
    uint16_t Permissions = 0; // TokenPermission bits
    std::string IdentityId{}; // as Kratos gave it; for a key the owner's UUID
    std::string SessionId{};  // empty for a key
    std::string SessionToken{}; // empty for a key; never log it
};

/**
 * @brief The server's HTTP endpoints. Each checks the caller, parses the request and hands it to PushServer.
 *
 * Every authenticated request is counted against the limits of its user's plan, and the answers to it carry the
 * X-RateLimit headers.
 *
 * It must stay alive until the framework has stopped and ActiveCount() is 0.
 */
class HttpApi final
{
public:
    /**
     * @param pushServer Does the work.
     * @param apiKey server.api_key, which is not used yet. It is not one of the API keys that users generate.
     * @param maxPendingSends How many sends may be in progress, in the background or waited for, before new ones are
     *                        refused. The same limit applies separately to all other authenticated requests
     *                        together.
     * @param deviceStore Holds the registered devices.
     * @param tokenStore Holds the tokens that users generate.
     * @param usageStore Counts requests against the limits of the user's plan.
     * @param logger Must outlive the API.
     */
    HttpApi(std::shared_ptr<PushServer> pushServer, std::string apiKey, size_t maxPendingSends, std::shared_ptr<IPushDeviceStore> deviceStore, std::shared_ptr<ITokenStore> tokenStore, std::shared_ptr<IUsageStore> usageStore, Logger& logger, const Options& options);

    /**
     * @brief Adds the routes, JSON error pages and body size limit to the framework, before it runs.
     */
    void Register(drogon::HttpAppFramework& app);

    /**
     * @brief Refuses new work with 503 from now on; the work in progress goes on, except that a cleanup stops after the
     *        step it is in.
     */
    void Close();

    /**
     * @brief How many authenticated requests, sends and cleanups are in progress.
     */
    [[nodiscard]] size_t ActiveCount() const;

    /**
     * @brief Removes what is stored longer than needed; see StorageCleanup::Run().
     */
    [[nodiscard]] drogon::Task<void> CleanUp();

    /**
     * @brief GET /v1/devices
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> ListDevices(drogon::HttpRequestPtr request);

    /**
     * @brief PUT /v1/devices
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Subscribe(drogon::HttpRequestPtr request);

    /**
     * @brief DELETE /v1/devices
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Unsubscribe(drogon::HttpRequestPtr request);

    /**
     * @brief POST /v1/messages. Sends to the devices of the caller.
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Send(drogon::HttpRequestPtr request);

    /**
     * @brief POST /v1/auth/login
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Login(drogon::HttpRequestPtr request);

    /**
     * @brief POST /v1/auth/logout
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Logout(drogon::HttpRequestPtr request);

    /**
     * @brief POST /v1/auth/register
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> RegisterUser(drogon::HttpRequestPtr request);

    /**
     * @brief POST /v1/auth/validate
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Validate(drogon::HttpRequestPtr request);

    /**
     * @brief GET /v1/auth/tokens. Its times are in seconds since the epoch.
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> GetTokens(drogon::HttpRequestPtr request);

    /**
     * @brief POST /v1/auth/tokens
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> CreateToken(drogon::HttpRequestPtr request);

    /**
     * @brief DELETE /v1/auth/tokens/{token-id}
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> DeleteToken(drogon::HttpRequestPtr request, std::string tokenId);

    /**
     * @brief GET /v1/users/me/usage?granularity=hour|day|month. Its times are in seconds since the epoch.
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> GetUsage(drogon::HttpRequestPtr request);

    /**
     * @brief DELETE /v1/users/me
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> DeleteAccount(drogon::HttpRequestPtr request);

    /**
     * @brief GET /v1/vapid/public-key
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> GetVapidPublicKey(drogon::HttpRequestPtr request);

private:
    /**
     * @brief Finds out who sent the request: an API key or session token in the Authorization header, or else a session
     *        token in the body. What the caller may do is checked separately.
     * @param route Says whether keys are accepted and selects the error answers.
     * @param bodyToken The session_token of the body, on the routes that take one there.
     * @return The caller, or the response that refuses the request.
     */
    [[nodiscard]] drogon::Task<std::expected<Caller, drogon::HttpResponsePtr>> Authenticate(drogon::HttpRequestPtr request, Route route, std::optional<std::string> bodyToken = std::nullopt);

    /**
     * @brief Checks the key in the Authorization header of a route that accepts keys.
     */
    [[nodiscard]] drogon::Task<std::expected<Caller, drogon::HttpResponsePtr>> AuthenticateKey(std::string key);

    /**
     * @brief Takes an authenticated request through the steps that all routes share, in this order: authenticate, count
     *        the call, check the permission, and then do the work of the route. The caller of this function holds the
     *        operation slot, because counting writes to the database.
     * @param work Called with the Caller once the request may go on; returns the task that answers it.
     * @param bodyToken The session_token of the body, as for Authenticate().
     * @return The answer. Every answer to a request that was counted or refused by a limit has the X-RateLimit headers.
     */
    template <typename Work>
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Serve(drogon::HttpRequestPtr request, Route route, Work work, std::optional<std::string> bodyToken = std::nullopt);

    /**
     * @brief Serve() for the device routes, which also parses their body. With a bearer token in the header the body
     *        is parsed after the other checks; without one first, because it holds the session token.
     * @param parse Parses the body of the route.
     * @param work Called with the Caller and the parsed body.
     */
    template <typename Body, typename Work>
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> ServeDeviceRequest(drogon::HttpRequestPtr request, Route route, std::expected<Body, Error> (*parse)(std::string_view), Work work);

    // The work of the routes, called once Serve() let the request through
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> ListCallerDevices(Caller caller);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> SubscribeDevice(uuids::uuid owner, SubscribeRequest body);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> UnsubscribeDevice(uuids::uuid owner, UnsubscribeRequest body);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> SendForCaller(drogon::HttpRequestPtr request, Caller caller, OperationLimiter::Slot slot);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> RevokeCallerSession(Caller caller);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> ListCallerTokens(Caller caller);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> CreateCallerToken(drogon::HttpRequestPtr request, Caller caller);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> DeleteCallerToken(Caller caller, std::string tokenId);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> ReadCallerUsage(drogon::HttpRequestPtr request, Caller caller);
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> DeleteCallerAccount(Caller caller);

    /**
     * @brief Sends and logs the outcome; the slot counts the send as pending until it is done.
     */
    [[nodiscard]] drogon::Task<void> SendInBackground(uuids::uuid userId, SendRequest request, OperationLimiter::Slot slot);

    std::shared_ptr<PushServer> m_PushServer;
    std::string m_ApiKey;
    OperationLimiter m_Sends;
    OperationLimiter m_DeviceRequests;
    std::shared_ptr<IPushDeviceStore> m_DeviceStore;
    std::shared_ptr<ITokenStore> m_TokenStore;
    std::shared_ptr<IUsageStore> m_UsageStore;
    Logger& m_Logger;
    const Options& m_Options;
    StorageCleanup m_Cleanup;

    KratosClient m_Kratos;
    CorsPolicy m_Cors;
};

} // namespace QuikPush
