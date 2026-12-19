// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/net/httpclientpool.hpp>

#include <drogon/HttpClient.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/utils/coroutine.h>
#include <trantor/net/EventLoopThreadPool.h>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>

namespace QuikPush
{

HttpClientPool::HttpClientPool(std::string origin, size_t size, trantor::EventLoopThreadPool& loops)
    : m_Origin(std::move(origin))
    , m_Loops(loops)
    , m_Clients(size)
    , m_NextClient(0)
{
}

drogon::Task<HttpResult> HttpClientPool::Send(drogon::HttpRequestPtr request, double timeoutSeconds)
{
    size_t index = 0;
    drogon::HttpClientPtr client;
    {
        const std::scoped_lock lock(m_Lock);
        index = m_NextClient;
        m_NextClient = (m_NextClient + 1) % m_Clients.size();
        if (m_Clients[index] == nullptr)
        {
            m_Clients[index] = CreateClient();
        }
        client = m_Clients[index];
    }

    HttpResult result;
    try
    {
        const drogon::HttpResponsePtr response = co_await client->sendRequestCoro(std::move(request), timeoutSeconds);
        result.Status = static_cast<int32_t>(response->getStatusCode());
        result.Body = std::string(response->getBody());
        co_return result;
    }
    catch (const drogon::HttpException& e)
    {
        result.Body = e.what();
    }

    const std::scoped_lock lock(m_Lock);
    if (m_Clients[index] == client)
    {
        m_Clients[index] = nullptr;
    }
    co_return result;
}

drogon::HttpClientPtr HttpClientPool::CreateClient() const
{
    drogon::HttpClientPtr client = drogon::HttpClient::newHttpClient(m_Origin, m_Loops.getNextLoop());
    client->setUserAgent("QuikPush");
    return client;
}

} // namespace QuikPush
