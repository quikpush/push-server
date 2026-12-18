// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <drogon/HttpClient.h>
#include <drogon/utils/coroutine.h>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace trantor // NOLINT
{
class EventLoopThreadPool;
} // namespace trantor

namespace QuikPush
{

/**
 * @brief What an HTTP server answered.
 */
struct HttpResult
{
    /** @brief The HTTP status code, or 0 when there was no response (connection, TLS or timeout failure). */
    int32_t Status = 0;

    /** @brief The response body, or the failure text when Status is 0. */
    std::string Body;
};

/**
 * @brief Keep-alive HTTP clients for one server, used in turn. Thread-safe.
 *
 * A Drogon client has one connection and sends one request at a time. Several clients let requests run in parallel,
 * and a client whose request got no response is replaced, because that connection would hold up every later request.
 */
class HttpClientPool final
{
public:
    /**
     * @param origin Scheme, host and optional port; see Url::Origin. Certificates are always checked for https.
     * @param size The number of clients. Each connects when it is first used.
     * @param loops Started event loops to run the clients on; they must outlive the pool and its requests.
     */
    HttpClientPool(std::string origin, size_t size, trantor::EventLoopThreadPool& loops);

    /**
     * @brief Sends one request. Never throws on a network failure; see HttpResult::Status.
     * @param request The request; its path and headers must be set.
     * @param timeoutSeconds How long to wait for the response, including the wait for a free connection.
     */
    [[nodiscard]] drogon::Task<HttpResult> Send(drogon::HttpRequestPtr request, double timeoutSeconds);

private:
    [[nodiscard]] drogon::HttpClientPtr CreateClient() const;

    std::string m_Origin;
    trantor::EventLoopThreadPool& m_Loops;

    std::mutex m_Lock; // guards everything below
    std::vector<drogon::HttpClientPtr> m_Clients;
    size_t m_NextClient;
};

} // namespace QuikPush
