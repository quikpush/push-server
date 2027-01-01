// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/fakewebpushtransport.hpp>

#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>

#include <drogon/utils/coroutine.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

drogon::Task<HttpResult> FakeWebPushTransport::Send(Url endpoint, std::string authorization, std::vector<uint8_t> body)
{
    const std::scoped_lock lock(m_Lock);
    m_Sends.push_back(RecordedWebPushSend{ .Endpoint = endpoint, .Authorization = authorization, .Body = body });

    const auto it = m_SendResponses.find(endpoint.Path);
    if (it != m_SendResponses.end() && !it->second.empty())
    {
        const HttpResult response = it->second.front();
        it->second.pop_front();
        co_return response;
    }

    co_return HttpResult{ .Status = 201, .Body = std::string() };
}

void FakeWebPushTransport::QueueSendResponse(const std::string& path, const HttpResult& response)
{
    const std::scoped_lock lock(m_Lock);
    m_SendResponses[path].push_back(response);
}

std::vector<RecordedWebPushSend> FakeWebPushTransport::GetSends() const
{
    const std::scoped_lock lock(m_Lock);
    return m_Sends;
}

std::vector<std::string> FakeWebPushTransport::GetSentPaths() const
{
    std::vector<std::string> paths;
    for (const RecordedWebPushSend& send : GetSends())
    {
        paths.push_back(send.Endpoint.Path);
    }
    std::ranges::sort(paths);
    return paths;
}

} // namespace QuikPush::Tests
