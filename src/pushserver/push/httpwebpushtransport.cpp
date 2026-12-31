// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/httpwebpushtransport.hpp>

#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>

#include <drogon/HttpRequest.h>
#include <drogon/HttpTypes.h>
#include <drogon/utils/coroutine.h>
#include <trantor/net/EventLoopThreadPool.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

// Each connection sends one request at a time, and a connection opens only once it is needed. Unlike FCM, the browsers
// are spread over several push services and hosts, each of which has connections of its own, so few for each are enough.
constexpr size_t CONNECTIONS_PER_ORIGIN = 8;
constexpr const char* TTL_SECONDS = "2419200"; // 28 days, as FCM keeps a message by default

} // namespace

HttpWebPushTransport::HttpWebPushTransport(trantor::EventLoopThreadPool& loops, size_t maxOrigins, double timeoutSeconds)
    : m_Loops(loops)
    , m_MaxOrigins(maxOrigins)
    , m_TimeoutSeconds(timeoutSeconds)
    , m_Uses(0)
{
}

drogon::Task<HttpResult> HttpWebPushTransport::Send(Url endpoint, std::string authorization, std::vector<uint8_t> body)
{
    const drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
    request->setMethod(drogon::Post);
    request->setPathEncode(false); // the path and query of an endpoint go out as the browser gave them
    request->setPath(endpoint.Path);
    request->addHeader("authorization", authorization);
    request->addHeader("ttl", TTL_SECONDS);
    request->addHeader("urgency", "high");
    request->addHeader("content-encoding", "aes128gcm");
    request->setContentTypeCode(drogon::CT_APPLICATION_OCTET_STREAM);
    request->setBody(std::string(body.begin(), body.end()));

    // Not "co_return co_await ClientsFor(...)->Send(...)": Send uses its pool after it has waited, so the pool must be
    // held here until the answer is there
    const std::shared_ptr<HttpClientPool> clients = ClientsFor(endpoint.Origin);
    HttpResult result = co_await clients->Send(request, m_TimeoutSeconds);
    co_return result;
}

std::shared_ptr<HttpClientPool> HttpWebPushTransport::ClientsFor(const std::string& origin)
{
    const std::scoped_lock lock(m_Lock);
    auto found = m_Origins.find(origin);
    if (found == m_Origins.end())
    {
        if (m_Origins.size() >= m_MaxOrigins)
        {
            m_Origins.erase(std::ranges::min_element(m_Origins, {}, [](const auto& entry) { return entry.second.LastUse; }));
        }
        found = m_Origins.emplace(origin, OriginClients{ .Clients = std::make_shared<HttpClientPool>(origin, CONNECTIONS_PER_ORIGIN, m_Loops), .LastUse = 0 }).first;
    }

    found->second.LastUse = ++m_Uses;
    return found->second.Clients;
}

} // namespace QuikPush
