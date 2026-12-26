// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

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

namespace QuikPush
{

class Logger;
class IPushDeviceStore;
class ITokenStore;

/**
 * @brief Who sent an authenticated request.
 */
struct Caller
{
    std::optional<uuids::uuid> Owner; // empty only on logout and validate, for an identity id that is not a UUID
    std::string Credential;           // "session"
    uint16_t Permissions = 0;         // TokenPermission bits
    std::string IdentityId;           // as Kratos gave it
    std::string SessionId;
    std::string SessionToken; // never log it
};

/**
 * @brief The server's HTTP endpoints. Each checks the caller, parses the request and hands it to PushServer.
 *
 * It must stay alive until the framework has stopped and ActiveCount() is 0.
 */
class HttpApi final
{
public:
    /**
     * @param pushServer Does the work.
     * @param apiKey The key that backends send pushes with.
     * @param maxPendingSends How many sends may be in progress, in the background or waited for, before new ones are
     *                        refused. The same limit applies separately to device and token
     *                        requests together.
     * @param deviceStore Holds the registered devices.
     * @param tokenStore Holds the tokens that users generate.
     * @param logger Must outlive the API.
     */
    HttpApi(std::shared_ptr<PushServer> pushServer, std::string apiKey, size_t maxPendingSends, std::shared_ptr<IPushDeviceStore> deviceStore, std::shared_ptr<ITokenStore> tokenStore, Logger& logger, const Options& options);

    /**
     * @brief Adds the routes, JSON error pages and body size limit to the framework, before it runs.
     */
    void Register(drogon::HttpAppFramework& app);

    /**
     * @brief Refuses new work with 503 from now on; the work in progress goes on.
     */
    void Close();

    /**
     * @brief How many device requests, token requests and sends are in progress.
     */
    [[nodiscard]] size_t ActiveCount() const;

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
     * @brief POST /v1/users/{user-id}/messages
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> Send(drogon::HttpRequestPtr request, std::string userIdText);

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
     * @brief DELETE /v1/users/me
     */
    [[nodiscard]] drogon::Task<drogon::HttpResponsePtr> DeleteAccount(drogon::HttpRequestPtr request);

private:
    /**
     * @brief Finds out who sent the request, with the session token in the Authorization header or else in the body.
     * @param route Selects the error answers.
     * @param bodyToken The session_token of the body, on the routes that take one there.
     * @return The caller, or the response that refuses the request.
     */
    [[nodiscard]] drogon::Task<std::expected<Caller, drogon::HttpResponsePtr>> Authenticate(drogon::HttpRequestPtr request, Route route, std::optional<std::string> bodyToken = std::nullopt);

private:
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
    Logger& m_Logger;
    const Options& m_Options;

    KratosClient m_Kratos;
    CorsPolicy m_Cors;
};

} // namespace QuikPush
