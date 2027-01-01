// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>
#include <pushserver/push/iwebpushtransport.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace QuikPush
{

/**
 * @brief IWebPushTransport over HTTP, with keep-alive connections to each push service. Thread-safe.
 */
class HttpWebPushTransport final : public IWebPushTransport
{
public:
    /**
     * @brief How many origins connections are kept for. A wildcard host of a push service lets users make up origins.
     */
    static constexpr size_t MAX_ORIGINS = 100;

    /**
     * @brief How long a push service has to answer.
     */
    static constexpr double TIMEOUT_SECONDS = 15.0;

    /**
     * @param loops Started event loops for the HTTP clients; they must outlive the transport.
     * @param maxOrigins MAX_ORIGINS except in tests; at least 1. The least recently used origin is dropped.
     * @param timeoutSeconds TIMEOUT_SECONDS except in tests.
     */
    explicit HttpWebPushTransport(trantor::EventLoopThreadPool& loops, size_t maxOrigins = MAX_ORIGINS, double timeoutSeconds = TIMEOUT_SECONDS);

    [[nodiscard]] drogon::Task<HttpResult> Send(Url endpoint, std::string authorization, std::vector<uint8_t> body) override;

private:
    struct OriginClients
    {
        std::shared_ptr<HttpClientPool> Clients;
        uint64_t LastUse = 0; // the higher, the later
    };

    /**
     * @brief The clients of an origin, created on first use. The caller must hold on to them until its request is done,
     *        because another origin may push them out of the map meanwhile.
     */
    [[nodiscard]] std::shared_ptr<HttpClientPool> ClientsFor(const std::string& origin);

    trantor::EventLoopThreadPool& m_Loops;
    size_t m_MaxOrigins;
    double m_TimeoutSeconds;

    std::mutex m_Lock; // guards everything below
    std::map<std::string, OriginClients> m_Origins;
    uint64_t m_Uses;
};

} // namespace QuikPush
